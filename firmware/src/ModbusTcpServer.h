#pragma once

#include <utility>

#include "ModbusTcpProtocol.h"

namespace modbustcp {

bool begin();

constexpr size_t kMaxClients = 2;

// Listener supplies start/stop/accept. A Client supplies nonblocking read and
// write (positive byte count, zero for would-block, negative for closed/error).
template <typename Listener, typename Client>
class Server {
public:
  Server(Listener& listener, modbus_tcp::Exchange exchange)
      : _listener(listener), _exchange(std::move(exchange)) {}

  // The current interface addresses identify the network. Zero means offline.
  void poll(uint64_t network, uint32_t now) {
    if (network != _network) {
      if (_listening) {
        for (auto& slot : _clients) slot.close();
        _listener.stop();
        _listening = false;
      }
      _network = network;
      _lastListenAttempt = now - kListenRetryMs;
    }
    if (!_network) return;
    if (!_listening) {
      if (now - _lastListenAttempt < kListenRetryMs) return;
      _lastListenAttempt = now;
      _listening = _listener.start();
      if (!_listening) return;
    }

    ClientSlot* freeSlot = nullptr;
    for (auto& slot : _clients) {
      if (slot.socket) service(slot, now);
      if (!slot.socket && !freeSlot) freeSlot = &slot;
    }
    auto incoming = _listener.accept();
    if (!incoming) return;
    if (!freeSlot) {
      incoming.stop();
      return;
    }
    freeSlot->socket = std::move(incoming);
    freeSlot->lastActivity = now;
    service(*freeSlot, now);
  }

private:
  static constexpr uint32_t kListenRetryMs = 1000;
  static constexpr uint32_t kIdleTimeoutMs = 60000;
  static constexpr uint32_t kFrameTimeoutMs = 5000;

  struct ClientSlot {
    Client socket;
    modbus_tcp::FrameBuffer frame;
    uint8_t received[modbus_tcp::kMaxAduSize];
    size_t receiveOffset = 0;
    size_t receiveLength = 0;
    uint8_t response[modbus_tcp::kMaxAduSize];
    size_t responseOffset = 0;
    size_t responseLength = 0;
    uint32_t frameStarted = 0;
    uint32_t lastActivity = 0;

    void close() {
      socket.stop();
      frame.clear();
      receiveOffset = receiveLength = 0;
      responseOffset = responseLength = 0;
    }
  };

  void service(ClientSlot& slot, uint32_t now) {
    if (now - slot.lastActivity >= kIdleTimeoutMs ||
        (slot.frame.size() && now - slot.frameStarted >= kFrameTimeoutMs)) {
      slot.close();
      return;
    }
    if (slot.responseLength) {
      writeResponse(slot, now);
      return;
    }
    if (slot.receiveOffset == slot.receiveLength) {
      const auto count = slot.socket.read(slot.received, sizeof(slot.received));
      if (count < 0) slot.close();
      if (count <= 0) return;
      slot.receiveOffset = 0;
      slot.receiveLength = static_cast<size_t>(count);
      slot.lastActivity = now;
    }
    // Leave any following ADU in this socket's buffer for the next pass.
    while (slot.receiveOffset < slot.receiveLength) {
      if (!slot.frame.size()) slot.frameStarted = now;
      const auto status = slot.frame.append(slot.received[slot.receiveOffset++]);
      if (status == modbus_tcp::Status::Invalid) {
        slot.close();
        return;
      }
      if (status == modbus_tcp::Status::Complete) {
        slot.responseLength = modbus_tcp::reply(slot.frame.data(), slot.frame.size(),
                                                slot.response, _exchange);
        slot.frame.clear();
        if (slot.responseLength) writeResponse(slot, now);
        return;
      }
    }
  }

  void writeResponse(ClientSlot& slot, uint32_t now) {
    const auto count = slot.socket.write(slot.response + slot.responseOffset,
                                         slot.responseLength - slot.responseOffset);
    if (count < 0) slot.close();
    if (count <= 0) return;
    slot.lastActivity = now;
    slot.responseOffset += static_cast<size_t>(count);
    if (slot.responseOffset == slot.responseLength) {
      slot.responseOffset = slot.responseLength = 0;
    }
  }

  Listener& _listener;
  modbus_tcp::Exchange _exchange;
  ClientSlot _clients[kMaxClients];
  uint64_t _network = 0;
  uint32_t _lastListenAttempt = 0;
  bool _listening = false;
};

}  // namespace modbustcp
