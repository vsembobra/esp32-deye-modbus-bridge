#include "ModbusTcpServer.h"

#include <Arduino.h>
#include <WiFi.h>
#include <cerrno>
#include <fcntl.h>
#include <lwip/sockets.h>

#include "ModbusEngine.h"

namespace modbustcp {
namespace {

constexpr uint16_t kPort = 502;
constexpr uint32_t kTaskStackBytes = 6144;
constexpr uint32_t kPollIntervalMs = 5;

// Use one nonblocking socket operation per read/write. WiFiClient::write
// can retry internally for seconds when the peer stops reading.
class Client {
public:
  Client() = default;
  explicit Client(int socket) : _socket(socket) {}
  ~Client() { stop(); }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  Client(Client&& other) noexcept : _socket(other._socket) { other._socket = -1; }
  Client& operator=(Client&& other) noexcept {
    if (this != &other) {
      stop();
      _socket = other._socket;
      other._socket = -1;
    }
    return *this;
  }

  explicit operator bool() const { return _socket >= 0; }
  void stop() {
    if (_socket >= 0) lwip_close(_socket);
    _socket = -1;
  }

  int read(uint8_t* buffer, size_t length) {
    const auto count = lwip_recv(_socket, buffer, length, MSG_DONTWAIT);
    if (count > 0) return count;
    if (count < 0 && wouldBlock()) return 0;
    return -1;  // End of stream or socket error.
  }

  int write(const uint8_t* buffer, size_t length) {
    const auto count = lwip_send(_socket, buffer, length, MSG_DONTWAIT);
    if (count >= 0) return count;
    return wouldBlock() ? 0 : -1;
  }

private:
  static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }

  int _socket = -1;
};

class Listener {
public:
  Listener() = default;
  ~Listener() { stop(); }
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;

  bool start() {
    if (_socket >= 0) return true;
    const uint32_t station = WiFi.status() == WL_CONNECTED ? uint32_t(WiFi.localIP()) : 0;
    if (!station) return false;
    _socket = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (_socket < 0) return false;
    const int enabled = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = station;
    address.sin_port = htons(kPort);
    if (lwip_setsockopt(_socket, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) < 0 ||
        lwip_bind(_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        lwip_listen(_socket, kMaxClients) < 0 ||
        lwip_fcntl(_socket, F_SETFL, O_NONBLOCK) < 0) {
      stop();
      Serial.println("[modbus-tcp] listen failed");
      return false;
    }
    Serial.printf("[modbus-tcp] listening on port %u\n", static_cast<unsigned>(kPort));
    return true;
  }

  void stop() {
    if (_socket >= 0) lwip_close(_socket);
    _socket = -1;
  }
  Client accept() {
    const int socket = lwip_accept(_socket, nullptr, nullptr);
    // Own the descriptor before setup: Arduino 2.0.17 WiFiServer::accept
    // leaks it when SO_KEEPALIVE or TCP_NODELAY fails.
    Client client(socket);
    if (!client) return client;
    const int enabled = 1;
    if (lwip_setsockopt(socket, SOL_SOCKET, SO_KEEPALIVE, &enabled, sizeof(enabled)) < 0 ||
        lwip_setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) < 0 ||
        lwip_fcntl(socket, F_SETFL, O_NONBLOCK) < 0)
      return {};  // client closes this descriptor before the caller can accept another.
    return client;
  }

private:
  int _socket = -1;
};

uint64_t activeNetwork() {
  // The fallback AP is for setup; raw inverter access belongs on the home LAN.
  return WiFi.status() == WL_CONNECTED ? uint32_t(WiFi.localIP()) : 0;
}

void run(void*) {
  static Listener listener;
  static Server<Listener, Client> server(
      listener, [](const uint8_t* request, size_t length, uint8_t* response,
                   size_t& responseLength) {
        return engine.exchangeRaw(request, length, response, responseLength);
      });
  constexpr auto interval = pdMS_TO_TICKS(kPollIntervalMs);
  while (true) {
    server.poll(activeNetwork(), millis());
    vTaskDelay(interval ? interval : 1);
  }
}

}  // namespace

bool begin() {
  static TaskHandle_t task = nullptr;
  return task || xTaskCreate(run, "modbus-tcp", kTaskStackBytes, nullptr, 1, &task) == pdPASS;
}

}  // namespace modbustcp
