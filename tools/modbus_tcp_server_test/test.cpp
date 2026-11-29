#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <vector>

#include "ModbusTcpServer.h"

namespace {

using Bytes = std::vector<uint8_t>;

struct Connection {
  Bytes incoming;
  Bytes outgoing;
  size_t writeLimit = 260;
  bool peerClosed = false;
  bool serverClosed = false;
};

class Client {
public:
  Client() = default;
  explicit Client(std::shared_ptr<Connection> connection)
      : _connection(connection) {}

  explicit operator bool() const { return _connection != nullptr; }

  int read(uint8_t* buffer, size_t capacity) {
    auto& incoming = _connection->incoming;
    if (incoming.empty()) return _connection->peerClosed ? -1 : 0;
    const size_t count = std::min(capacity, incoming.size());
    std::copy_n(incoming.begin(), count, buffer);
    incoming.erase(incoming.begin(), incoming.begin() + count);
    return static_cast<int>(count);
  }

  int write(const uint8_t* buffer, size_t size) {
    if (_connection->peerClosed) return -1;
    const size_t count = std::min(size, _connection->writeLimit);
    _connection->outgoing.insert(_connection->outgoing.end(), buffer, buffer + count);
    return static_cast<int>(count);
  }

  void stop() {
    if (_connection) _connection->serverClosed = true;
    _connection.reset();
  }

private:
  std::shared_ptr<Connection> _connection;
};

struct Listener {
  bool listening = false;
  bool allowStart = true;
  std::deque<Client> pending;

  bool start() {
    listening = allowStart;
    return listening;
  }

  void stop() {
    listening = false;
    for (auto& client : pending) client.stop();
    pending.clear();
  }

  Client accept() {
    assert(listening);
    if (pending.empty()) return {};
    auto client = pending.front();
    pending.pop_front();
    return client;
  }

  std::shared_ptr<Connection> connect() {
    assert(listening);
    auto connection = std::make_shared<Connection>();
    pending.emplace_back(connection);
    return connection;
  }
};

// FC06 returns the eight-byte request unchanged on the RTU bus.
uint8_t exchange(const uint8_t* request, size_t size, uint8_t* response,
                 size_t& responseSize) {
  assert(size == 8 && request[1] == 6);
  std::memcpy(response, request, size);
  responseSize = size;
  return 0;
}

class Fixture {
public:
  Listener listener;
  modbustcp::Server<Listener, Client> server{listener, exchange};

  Fixture() { poll(0); }

  void poll(uint32_t now) { server.poll(1, now); }
};

Bytes request(uint8_t transaction) {
  return {0x42, transaction, 0, 0, 0, 6, 1, 6, 0x12, 0x34, 0xAB, 0xCD};
}

void append(Bytes& stream, const Bytes& bytes) {
  stream.insert(stream.end(), bytes.begin(), bytes.end());
}

void fragmentedFrameWaitsForAllBytes() {
  Fixture fixture;
  auto client = fixture.listener.connect();
  const auto frame = request(1);
  client->incoming = Bytes(frame.begin(), frame.begin() + 5);
  fixture.poll(1);
  assert(client->outgoing.empty());

  client->incoming = Bytes(frame.begin() + 5, frame.begin() + 9);
  fixture.poll(2);
  assert(client->outgoing.empty());

  client->incoming = Bytes(frame.begin() + 9, frame.end());
  fixture.poll(3);
  assert(client->outgoing == frame);
}

void coalescedFramesShareTimeWithOtherClient() {
  Fixture fixture;
  auto first = fixture.listener.connect();
  fixture.poll(1);
  auto second = fixture.listener.connect();
  fixture.poll(2);

  first->incoming = request(1);
  append(first->incoming, request(2));
  second->incoming = request(3);
  fixture.poll(3);
  assert(first->outgoing == request(1));
  assert(second->outgoing == request(3));

  fixture.poll(4);
  auto expected = request(1);
  append(expected, request(2));
  assert(first->outgoing == expected);
}

void limitsConcurrentClientsAndReusesClosedSlot() {
  Fixture fixture;
  auto first = fixture.listener.connect();
  fixture.poll(1);
  auto second = fixture.listener.connect();
  fixture.poll(2);
  auto third = fixture.listener.connect();
  third->incoming = request(3);
  fixture.poll(3);
  assert(third->serverClosed && third->outgoing.empty());

  first->peerClosed = true;
  auto replacement = fixture.listener.connect();
  replacement->incoming = request(4);
  fixture.poll(4);
  assert(first->serverClosed);
  assert(!second->serverClosed);
  assert(replacement->outgoing == request(4));
}

void incompleteDeadlineStartsAtFirstByte() {
  Fixture fixture;
  auto client = fixture.listener.connect();
  client->incoming = {0x42};
  fixture.poll(1);
  client->incoming = {1};
  fixture.poll(5000);
  assert(!client->serverClosed);

  fixture.poll(5001);
  assert(client->serverClosed && client->outgoing.empty());
}

void invalidHeaderClosesOnlyThatConnection() {
  Fixture fixture;
  auto invalid = fixture.listener.connect();
  invalid->incoming = {0x42, 1, 0, 1, 0, 6};
  append(invalid->incoming, request(2));
  fixture.poll(1);
  assert(invalid->serverClosed && invalid->outgoing.empty());

  auto valid = fixture.listener.connect();
  valid->incoming = request(3);
  fixture.poll(2);
  assert(valid->outgoing == request(3));
}

void idleDeadlineAppliesAcrossMillisWrap() {
  Fixture fixture;
  auto client = fixture.listener.connect();
  const uint32_t opened = UINT32_MAX - 1000;
  fixture.poll(opened);
  fixture.poll(opened + 59999u);
  assert(!client->serverClosed);

  fixture.poll(opened + 60000u);
  assert(client->serverClosed);
}

void blockedWriteResumesInOrder() {
  Fixture fixture;
  auto first = fixture.listener.connect();
  fixture.poll(1);
  auto second = fixture.listener.connect();
  fixture.poll(2);
  first->incoming = request(1);
  append(first->incoming, request(2));
  first->writeLimit = 3;
  fixture.poll(3);
  assert((first->outgoing == Bytes{0x42, 1, 0}));

  first->writeLimit = 0;
  second->incoming = request(3);
  fixture.poll(4);
  assert(first->outgoing.size() == 3);
  assert(second->outgoing == request(3));

  first->writeLimit = 260;
  fixture.poll(5);
  assert(first->outgoing == request(1));
  fixture.poll(6);
  auto expected = request(1);
  append(expected, request(2));
  assert(first->outgoing == expected);
}

void disconnectDuringWriteDoesNotLeakIntoReplacement() {
  Fixture fixture;
  auto client = fixture.listener.connect();
  client->incoming = request(1);
  client->writeLimit = 6;
  fixture.poll(1);
  assert(client->outgoing.size() == 6);

  client->peerClosed = true;
  auto replacement = fixture.listener.connect();
  replacement->incoming = request(2);
  fixture.poll(2);
  assert(client->serverClosed && client->outgoing.size() == 6);
  assert(replacement->outgoing == request(2));
}

void networkLossResetsListenerAndClientState() {
  Fixture fixture;
  auto client = fixture.listener.connect();
  client->incoming = {0x42};
  fixture.poll(1);

  fixture.server.poll(0, 2);
  assert(!fixture.listener.listening && client->serverClosed);
  fixture.server.poll(2, 3);
  assert(fixture.listener.listening);

  auto replacement = fixture.listener.connect();
  replacement->incoming = request(2);
  fixture.server.poll(2, 4);
  assert(replacement->outgoing == request(2));

  fixture.server.poll(3, 5);
  assert(fixture.listener.listening && replacement->serverClosed);
}

void failedListenRetriesWithoutNetworkTransition() {
  Listener listener;
  listener.allowStart = false;
  modbustcp::Server<Listener, Client> server{listener, exchange};
  server.poll(1, 0);
  assert(!listener.listening);

  listener.allowStart = true;
  server.poll(1, 1000);
  assert(listener.listening);
}

}  // namespace

int main() {
  fragmentedFrameWaitsForAllBytes();
  coalescedFramesShareTimeWithOtherClient();
  limitsConcurrentClientsAndReusesClosedSlot();
  incompleteDeadlineStartsAtFirstByte();
  invalidHeaderClosesOnlyThatConnection();
  idleDeadlineAppliesAcrossMillisWrap();
  blockedWriteResumesInOrder();
  disconnectDuringWriteDoesNotLeakIntoReplacement();
  networkLossResetsListenerAndClientState();
  failedListenRetriesWithoutNetworkTransition();
  std::puts("Modbus TCP server tests passed");
}
