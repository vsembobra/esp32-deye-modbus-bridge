#include "ModbusTcpProtocol.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using modbus_tcp::Exchange;
using modbus_tcp::FrameBuffer;
using modbus_tcp::Status;

int failures = 0;

void check(bool condition, const char* name) {
  std::cout << (condition ? "PASS " : "FAIL ") << name << '\n';
  if (!condition) ++failures;
}

Bytes tcp(const Bytes& payload) {
  Bytes adu{0xAC, 0x57, 0, 0, static_cast<uint8_t>(payload.size() >> 8),
            static_cast<uint8_t>(payload.size())};
  adu.insert(adu.end(), payload.begin(), payload.end());
  return adu;
}

Bytes rtu(Bytes payload) {
  uint16_t crc = 0xFFFF;
  for (uint8_t byte : payload) {
    for (uint8_t mask = 1; mask != 0; mask <<= 1) {
      const bool feedback = static_cast<bool>(crc & 1) != static_cast<bool>(byte & mask);
      crc >>= 1;
      if (feedback) crc ^= 0xA001;
    }
  }
  payload.push_back(static_cast<uint8_t>(crc));
  payload.push_back(static_cast<uint8_t>(crc >> 8));
  return payload;
}

Bytes reply(const Bytes& request, const Exchange& exchange) {
  std::array<uint8_t, 260> response{};
  const size_t size = modbus_tcp::reply(request.data(), request.size(), response.data(), exchange);
  if (size > response.size()) return {};
  return {response.begin(), response.begin() + size};
}

Exchange rawResponse(const Bytes& incoming) {
  return [incoming](const uint8_t*, size_t, uint8_t* response, size_t& size) -> uint8_t {
    if (incoming.size() > size) return 0x0B;
    std::copy(incoming.begin(), incoming.end(), response);
    size = incoming.size();
    return 0;
  };
}

void expectException(const Bytes& payload, uint8_t code, const char* name) {
  bool exchanged = false;
  const auto result = reply(tcp(payload),
                            [&](const uint8_t*, size_t, uint8_t*, size_t&) -> uint8_t {
                              exchanged = true;
                              return 0x0B;
                            });
  check(!exchanged && result == tcp({payload[0], static_cast<uint8_t>(payload[1] | 0x80), code}),
        name);
}

Status append(FrameBuffer& frame, const Bytes& bytes) {
  Status status = Status::NeedMore;
  for (uint8_t byte : bytes) status = frame.append(byte);
  return status;
}

void testFraming() {
  const Bytes first = tcp({1, 3, 0, 0, 0, 1});
  FrameBuffer frame;
  const bool firstPart = append(frame, {first.begin(), first.begin() + 5}) == Status::NeedMore;
  const bool secondPart = append(frame, {first.begin() + 5, first.end() - 1}) == Status::NeedMore;
  check(firstPart && secondPart && frame.append(first.back()) == Status::Complete &&
            Bytes(frame.data(), frame.data() + frame.size()) == first,
        "fragmented MBAP completes only on its last byte");

  const Bytes second = tcp({3, 4, 0, 0, 0, 2});
  Bytes stream = first;
  stream.insert(stream.end(), second.begin(), second.end());
  frame.clear();
  std::vector<Bytes> frames;
  for (uint8_t byte : stream) {
    if (frame.append(byte) == Status::Complete) {
      frames.emplace_back(frame.data(), frame.data() + frame.size());
      frame.clear();
    }
  }
  check(frames == std::vector<Bytes>{first, second} && frame.size() == 0,
        "coalesced MBAP frames split across buffer resets");

  const Bytes header{0, 0, 0, 0, 0, 0};
  auto expectRejectedHeader = [&](size_t index, uint8_t value, const char* name) {
    Bytes invalid = header;
    invalid[5] = 2;
    invalid[index] = value;
    frame.clear();
    check(append(frame, invalid) == Status::Invalid, name);
  };
  expectRejectedHeader(2, 1, "rejects nonzero high protocol ID byte");
  expectRejectedHeader(3, 1, "rejects nonzero low protocol ID byte");
  expectRejectedHeader(5, 0, "rejects zero MBAP length");
  expectRejectedHeader(5, 1, "rejects MBAP length without a function byte");
  expectRejectedHeader(5, 255, "rejects MBAP length greater than 254");
  expectRejectedHeader(4, 1, "rejects MBAP length greater than 255");

  frame.clear();
  const Bytes maximum = tcp(Bytes(254, 0x01));
  check(append(frame, {maximum.begin(), maximum.end() - 1}) == Status::NeedMore &&
            frame.append(maximum.back()) == Status::Complete && frame.size() == 260 &&
            Bytes(frame.data(), frame.data() + frame.size()) == maximum,
        "accepts a full 260-byte MBAP ADU");
  check(frame.append(0) == Status::Invalid, "rejects an append before clearing a complete frame");
  frame.clear();
  check(append(frame, first) == Status::Complete, "clearing invalid state accepts a new ADU");
}

void testReads() {
  const Bytes request = tcp({1, 3, 0, 0, 0, 1});
  const Bytes expectedRtu{0x01, 0x03, 0x00, 0x00, 0x00, 0x01, 0x84, 0x0A};
  const Bytes incoming = rtu({1, 3, 2, 0x12, 0x34});
  bool matchedRequest = false;
  const Bytes result = reply(request,
                             [&](const uint8_t* outgoing, size_t length, uint8_t* response,
                                 size_t& size) -> uint8_t {
                               matchedRequest = Bytes(outgoing, outgoing + length) == expectedRtu;
                               return rawResponse(incoming)(outgoing, length, response, size);
                             });
  check(matchedRequest, "FC03 MBAP conversion adds the expected low-first RTU CRC");
  check(result == Bytes({0xAC, 0x57, 0, 0, 0, 5, 1, 3, 2, 0x12, 0x34}),
        "FC03 TCP reply preserves its transaction and unit IDs");

  Bytes maxRead{247, 4, 250};
  for (unsigned i = 0; i < 250; ++i) maxRead.push_back(static_cast<uint8_t>(i));
  Bytes noisy(60, 0xFF);
  const Bytes maxReadRtu = rtu(maxRead);
  noisy.insert(noisy.end(), maxReadRtu.begin(), maxReadRtu.end());
  check(reply(tcp({247, 4, 0xFF, 0x83, 0, 125}), rawResponse(noisy)) == tcp(maxRead),
        "FC04 accepts 125 registers ending at address 65535, after RTU noise");
}

void testWrites() {
  const Bytes single{12, 6, 0xFF, 0xFF, 0x12, 0x34};
  bool singleMatched = false;
  const Bytes singleReply = reply(tcp(single),
                                  [&](const uint8_t* outgoing, size_t length, uint8_t* response,
                                      size_t& size) -> uint8_t {
                                    singleMatched = Bytes(outgoing, outgoing + length) == rtu(single);
                                    return rawResponse(rtu(single))(outgoing, length, response, size);
                                  });
  check(singleMatched && singleReply == tcp(single), "FC06 forwards raw value and returns write echo");

  const Bytes multipleAck{17, 16, 0xFF, 0x85, 0, 123};
  Bytes multiple = multipleAck;
  multiple.push_back(246);
  for (unsigned i = 0; i < 246; ++i) multiple.push_back(static_cast<uint8_t>(i));
  bool multipleMatched = false;
  const Bytes multipleReply = reply(tcp(multiple),
                                    [&](const uint8_t* outgoing, size_t length, uint8_t* response,
                                        size_t& size) -> uint8_t {
                                      multipleMatched = Bytes(outgoing, outgoing + length) == rtu(multiple);
                                      return rawResponse(rtu(multipleAck))(outgoing, length, response, size);
                                    });
  check(multipleMatched && multipleReply == tcp(multipleAck),
        "FC16 forwards 123 registers ending at address 65535 and returns matching range");
}

void testRequestValidation() {
  expectException({0, 3, 0, 0, 0, 1}, 0x0A, "broadcast Unit ID is rejected before exchange");
  expectException({248, 3, 0, 0, 0, 1}, 0x0A, "out of range Unit ID is rejected before exchange");
  expectException({1, 1, 0, 0, 0, 1}, 0x01, "unsupported FC01 returns illegal function");
  expectException({1, 3, 0, 0, 0}, 0x03, "short FC03 PDU is rejected");
  expectException({1, 4, 0, 0, 0, 1, 0}, 0x03, "overlong FC04 PDU is rejected");
  expectException({1, 3, 0, 0, 0, 0}, 0x03, "zero FC03 quantity is rejected");
  expectException({1, 4, 0, 0, 0, 126}, 0x03, "FC04 quantity over 125 is rejected");
  expectException({1, 3, 0xFF, 0xFF, 0, 2}, 0x02, "FC03 register range cannot wrap");
  expectException({1, 6, 0, 0, 0}, 0x03, "short FC06 PDU is rejected");
  expectException({1, 6, 0, 0, 0, 1, 0}, 0x03, "overlong FC06 PDU is rejected");
  expectException({1, 16, 0, 0, 0, 1}, 0x03, "FC16 PDU must include its byte count");
  expectException({1, 16, 0, 0, 0, 0, 0}, 0x03, "zero FC16 quantity is rejected");
  expectException({1, 16, 0, 0, 0, 124, 248}, 0x03, "FC16 quantity over 123 is rejected");
  expectException({1, 16, 0, 0, 0, 1, 1, 0}, 0x03, "FC16 byte count must equal twice quantity");
  expectException({1, 16, 0, 0, 0, 1, 2, 0}, 0x03, "FC16 rejects missing data");
  expectException({1, 16, 0, 0, 0, 1, 2, 0, 1, 0}, 0x03, "FC16 rejects trailing data");
  expectException({1, 16, 0xFF, 0xFF, 0, 2, 4, 0, 1, 0, 2}, 0x02,
                  "FC16 register range cannot wrap");

  const Bytes valid = tcp({1, 3, 0, 0, 0, 1});
  bool exchanged = false;
  Exchange exchange = [&](const uint8_t*, size_t, uint8_t*, size_t&) -> uint8_t {
    exchanged = true;
    return 0x0B;
  };
  Bytes badPid = valid;
  badPid[3] = 1;
  Bytes extra = valid;
  extra.push_back(0);
  Bytes overlong = tcp(Bytes(255, 0));
  check(reply(badPid, exchange).empty() && !exchanged, "reply rejects a nonzero MBAP protocol ID");
  check(reply({valid.begin(), valid.end() - 1}, exchange).empty() && !exchanged,
        "reply rejects an incomplete MBAP frame");
  check(reply(extra, exchange).empty() && !exchanged, "reply rejects trailing MBAP bytes");
  check(reply(overlong, exchange).empty() && !exchanged, "reply rejects an ADU over 260 bytes");
  check(reply(tcp({1}), exchange).empty() && !exchanged, "reply rejects missing function code");
}

void testResponseValidation() {
  const Bytes request = tcp({1, 3, 0, 0, 0, 1});
  const Bytes noResponse = tcp({1, 0x83, 0x0B});
  const Bytes valid{1, 3, 2, 0x12, 0x34};
  Bytes corrupt = rtu(valid);
  corrupt.back() ^= 1;
  check(reply(request, rawResponse(corrupt)) == noResponse, "corrupt CRC returns target timeout");
  check(reply(request, rawResponse(rtu({2, 3, 2, 0x12, 0x34}))) == noResponse,
        "response from the wrong Unit ID is rejected");
  check(reply(request, rawResponse(rtu({1, 4, 2, 0x12, 0x34}))) == noResponse,
        "response with the wrong function is rejected");
  const Bytes wrongByteCount = rtu({1, 3, 4, 0x12, 0x34});
  check(reply(request, rawResponse(wrongByteCount)) == noResponse,
        "response byte count must match the read quantity despite a valid CRC");
  check(reply(tcp({1, 6, 0, 0, 0, 1}), rawResponse(rtu({1, 6, 0, 0, 0, 2}))) ==
            tcp({1, 0x86, 0x0B}),
        "FC06 write echo must match the value despite a valid CRC");
  check(reply(tcp({1, 16, 0, 0, 0, 1, 2, 0, 7}), rawResponse(rtu({1, 16, 0, 1, 0, 1}))) ==
            tcp({1, 0x90, 0x0B}),
        "FC16 write acknowledgement must match the start despite a valid CRC");

  Bytes noisy{0xAB, 0xCD};
  for (const Bytes& frame : {wrongByteCount, corrupt, rtu(valid), Bytes{0xFE}}) {
    noisy.insert(noisy.end(), frame.begin(), frame.end());
  }
  check(reply(request, rawResponse(noisy)) == tcp(valid), "scanning skips mismatched or corrupt frames");

  const Bytes exception{1, 0x83, 0x02};
  Bytes noisyException{0xFF};
  const Bytes rtuException = rtu(exception);
  noisyException.insert(noisyException.end(), rtuException.begin(), rtuException.end());
  check(reply(request, rawResponse(noisyException)) == tcp(exception),
        "device exception code survives RTU-to-TCP conversion");
  check(reply(request, rawResponse(rtu({1, 0x84, 0x02}))) == noResponse,
        "exception with the wrong function is rejected");
  check(reply(request, rawResponse({})) == noResponse, "empty RTU response returns target timeout");
  check(reply(request, {}) == noResponse, "missing RTU exchange returns target timeout");

  const auto excessive = [](const uint8_t*, size_t, uint8_t*, size_t& size) -> uint8_t {
    ++size;
    return 0;
  };
  check(reply(request, excessive) == noResponse, "callback length exceeding its capacity is rejected");

  auto checkGatewayCode = [&](uint8_t code, const char* name) {
    const auto exchange = [code](const uint8_t*, size_t, uint8_t*, size_t&) { return code; };
    check(reply(request, exchange) == tcp({1, 0x83, code}), name);
  };
  checkGatewayCode(0x06, "RTU bus busy exception is forwarded");
  checkGatewayCode(0x0A, "RTU unconfigured unit exception is forwarded");
  checkGatewayCode(0x0B, "RTU target timeout exception is forwarded");
}

void testResponseFrameBoundaries() {
  const Bytes request = tcp({1, 3, 0, 0, 0, 1});
  const Bytes genuine{1, 3, 2, 0x12, 0x34};
  const Bytes genuineRtu = rtu(genuine);
  const Bytes embedded{1, 3, 2, 0x56, 0x78};

  auto outerFrame = [](uint8_t unit, uint8_t function, const Bytes& embeddedRtu) {
    Bytes frame{unit, function, static_cast<uint8_t>(embeddedRtu.size() + 1)};
    frame.insert(frame.end(), embeddedRtu.begin(), embeddedRtu.end());
    frame.push_back(0xFF);  // Pad register data to an even byte count.
    return rtu(frame);
  };
  auto appendGenuine = [&](Bytes bytes) {
    bytes.insert(bytes.end(), genuineRtu.begin(), genuineRtu.end());
    return rawResponse(bytes);
  };

  const Bytes foreignRead = outerFrame(2, 4, rtu(embedded));
  check(reply(request, appendGenuine(foreignRead)) == tcp(genuine),
        "valid foreign read data cannot supply the active read reply");
  const Bytes foreignWithException = outerFrame(2, 3, rtu({1, 0x83, 0x02}));
  check(reply(request, appendGenuine(foreignWithException)) == tcp(genuine),
        "valid foreign read data cannot supply the active device exception");
  const Bytes differentQuantity = outerFrame(1, 3, rtu(embedded));
  check(reply(request, appendGenuine(differentQuantity)) == tcp(genuine),
        "valid wrong-quantity read data cannot supply the active read reply");

  Bytes corruptOuter = outerFrame(2, 4, genuineRtu);
  corruptOuter.back() ^= 1;
  check(reply(request, rawResponse(corruptOuter)) == tcp(genuine),
        "CRC-invalid outer bytes do not hide a valid read reply");
}

}  // namespace

int main() {
  testFraming();
  testReads();
  testWrites();
  testRequestValidation();
  testResponseValidation();
  testResponseFrameBoundaries();
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
