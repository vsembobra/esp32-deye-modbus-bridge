#include "ModbusTcpProtocol.h"

#include <cstring>

namespace modbus_tcp {
namespace {

constexpr std::size_t kMbapPrefixSize = 6;  // Excludes the Unit ID in the MBAP length.
constexpr std::size_t kCrcSize = 2;
constexpr std::size_t kMaxRtuSize = 256;
constexpr std::size_t kRawResponseCapacity = 320;
constexpr std::uint8_t kExceptionFlag = 0x80;
constexpr std::size_t kExceptionResponseSize = 3 + kCrcSize;
constexpr std::uint16_t kMaxReadRegisters = 125;
constexpr std::uint8_t kIllegalFunction = 0x01;
constexpr std::uint8_t kIllegalAddress = 0x02;
constexpr std::uint8_t kIllegalValue = 0x03;
constexpr std::uint8_t kGatewayPathUnavailable = 0x0A;
constexpr std::uint8_t kTargetFailedToRespond = 0x0B;

std::uint16_t word(const std::uint8_t* bytes) {
  return (static_cast<std::uint16_t>(bytes[0]) << 8) | bytes[1];
}

// Returns zero for a malformed MBAP prefix.
std::size_t aduSize(const std::uint8_t* adu) {
  const std::size_t length = word(adu + 4);
  if (word(adu + 2) != 0 || length < 2 || length > kMaxAduSize - kMbapPrefixSize) return 0;
  return kMbapPrefixSize + length;
}

std::uint16_t crc16(const std::uint8_t* data, std::size_t length) {
  std::uint16_t crc = 0xFFFF;
  for (std::size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
  }
  return crc;
}

bool validCrc(const std::uint8_t* frame, std::size_t length) {
  const std::size_t end = length - kCrcSize;
  const std::uint16_t crc = crc16(frame, end);
  return frame[end] == (crc & 0xFF) && frame[end + 1] == (crc >> 8);
}

bool validUnit(std::uint8_t unit) {
  return unit >= 1 && unit <= 247;
}

// Derive the frame boundary independently of the request being answered.
std::size_t rtuResponseSize(const std::uint8_t* frame) {
  if (!validUnit(frame[0])) return 0;
  const std::uint8_t function = frame[1] & ~kExceptionFlag;
  const bool exception = (frame[1] & kExceptionFlag) != 0;
  if (function == 6 || function == 16) return exception ? kExceptionResponseSize : 6 + kCrcSize;
  if (function != 3 && function != 4) return 0;
  if (exception) return kExceptionResponseSize;

  const std::uint8_t byteCount = frame[2];
  if (byteCount == 0 || byteCount > 2 * kMaxReadRegisters || byteCount % 2 != 0) return 0;
  return 3 + byteCount + kCrcSize;
}

std::uint8_t validateRequest(const std::uint8_t* payload, std::size_t length,
                             std::uint8_t& readByteCount) {
  if (!validUnit(payload[0])) return kGatewayPathUnavailable;
  const std::uint8_t function = payload[1];
  if (function == 6) return length == 6 ? 0 : kIllegalValue;

  const bool read = function == 3 || function == 4;
  if (!read && function != 16) return kIllegalFunction;
  if (read ? length != 6 : length < 7) return kIllegalValue;

  const std::uint16_t quantity = word(payload + 4);
  if (quantity == 0 || quantity > (read ? kMaxReadRegisters : 123)) return kIllegalValue;
  const std::size_t byteCount = 2 * quantity;
  if (!read && (payload[6] != byteCount || length != 7 + byteCount)) return kIllegalValue;

  const std::uint32_t first = word(payload + 2);
  if (first + quantity > 0x10000) return kIllegalAddress;
  if (read) readByteCount = static_cast<std::uint8_t>(byteCount);
  return 0;
}

std::size_t writeReply(const std::uint8_t* adu, std::uint8_t* response,
                       const std::uint8_t* payload, std::size_t length) {
  response[0] = adu[0];
  response[1] = adu[1];
  response[2] = 0;
  response[3] = 0;
  response[4] = static_cast<std::uint8_t>(length >> 8);
  response[5] = static_cast<std::uint8_t>(length);
  std::memcpy(response + kMbapPrefixSize, payload, length);
  return kMbapPrefixSize + length;
}

std::size_t writeException(const std::uint8_t* adu, std::uint8_t* response, std::uint8_t code) {
  const std::uint8_t payload[] = {
      adu[kMbapPrefixSize], static_cast<std::uint8_t>(adu[kMbapPrefixSize + 1] | kExceptionFlag),
      code};
  return writeReply(adu, response, payload, sizeof(payload));
}

}  // namespace

Status FrameBuffer::append(std::uint8_t byte) {
  if (status_ != Status::NeedMore) {
    status_ = Status::Invalid;
    return status_;
  }
  data_[size_++] = byte;
  if (size_ == kMbapPrefixSize) {
    frameSize_ = aduSize(data_);
    if (frameSize_ == 0) status_ = Status::Invalid;
  }
  if (size_ == frameSize_) status_ = Status::Complete;
  return status_;
}

void FrameBuffer::clear() {
  size_ = 0;
  frameSize_ = 0;
  status_ = Status::NeedMore;
}

std::size_t reply(const std::uint8_t* adu, std::size_t length, std::uint8_t* response,
                  const Exchange& exchange) {
  if (length < kMbapPrefixSize + 2 || aduSize(adu) != length) return 0;

  const std::uint8_t* payload = adu + kMbapPrefixSize;
  const std::size_t payloadSize = length - kMbapPrefixSize;
  std::uint8_t readByteCount = 0;
  const std::uint8_t requestError = validateRequest(payload, payloadSize, readByteCount);
  if (requestError) return writeException(adu, response, requestError);
  if (!exchange) return writeException(adu, response, kTargetFailedToRespond);

  std::uint8_t rtuRequest[kMaxRtuSize];
  std::memcpy(rtuRequest, payload, payloadSize);
  const std::uint16_t crc = crc16(rtuRequest, payloadSize);
  rtuRequest[payloadSize] = static_cast<std::uint8_t>(crc);
  rtuRequest[payloadSize + 1] = static_cast<std::uint8_t>(crc >> 8);

  std::uint8_t rawResponse[kRawResponseCapacity];
  std::size_t rawLength = sizeof(rawResponse);
  const std::uint8_t exchangeError =
      exchange(rtuRequest, payloadSize + kCrcSize, rawResponse, rawLength);
  if (exchangeError) return writeException(adu, response, exchangeError);
  if (rawLength > sizeof(rawResponse)) return writeException(adu, response, kTargetFailedToRespond);

  const std::uint8_t unit = payload[0];
  const std::uint8_t function = payload[1];

  // Slide through noise one byte at a time. Consume recognized frames in full
  // so their register data cannot be mistaken for a separate RTU response.
  for (std::size_t offset = 0; offset + kExceptionResponseSize <= rawLength;) {
    const std::uint8_t* frame = rawResponse + offset;
    const std::size_t frameSize = rtuResponseSize(frame);
    if (frameSize == 0 || frameSize > rawLength - offset || !validCrc(frame, frameSize)) {
      ++offset;
      continue;
    }
    offset += frameSize;
    if (frame[0] != unit) continue;
    if (frame[1] == (function | kExceptionFlag)) {
      return writeReply(adu, response, frame, frameSize - kCrcSize);
    }
    if (frame[1] != function) continue;
    const bool matches = readByteCount ? frame[2] == readByteCount :
                                        std::memcmp(frame + 2, payload + 2, 4) == 0;
    if (matches) {
      return writeReply(adu, response, frame, frameSize - kCrcSize);
    }
  }
  return writeException(adu, response, kTargetFailedToRespond);
}

}  // namespace modbus_tcp
