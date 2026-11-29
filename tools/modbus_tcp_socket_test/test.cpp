// Compile the real target adapter; replace only Wi-Fi, task and socket I/O.
#include "../../firmware/src/ModbusTcpServer.cpp"
#include <cstdlib>
#include <iostream>
#include <set>

namespace {
enum class Fault { None, Socket, Reuse, Bind, Listen, ListenerFlags, KeepAlive, NoDelay, ClientFlags };
Fault fault = Fault::None;
std::set<int> openDescriptors;
int nextDescriptor = 3;
int listenerDescriptor = -1;
bool pendingAccept = false;
int receiveResult = -1;
int sendResult = -1;

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; std::exit(1); \
} } while (false)

void setupNetworkDoesNotExposeRawModbus() {
  WiFi.stationStatus = 0;
  WiFi.mode = WIFI_MODE_AP;
  WiFi.accessPointIP = 2;
  {
    modbustcp::Listener listener;
    CHECK(modbustcp::activeNetwork() == 0);
    CHECK(!listener.start());
    CHECK(openDescriptors.empty());
  }
  WiFi.stationStatus = WL_CONNECTED;
  WiFi.stationIP = 0;
  CHECK(modbustcp::activeNetwork() == 0);
  WiFi.stationIP = 1;
  WiFi.mode = 1;
  WiFi.accessPointIP = 0;
  CHECK(modbustcp::activeNetwork() == WiFi.stationIP);
}

void failedAcceptedSocketSetupDoesNotLeak() {
  for (auto failure : {Fault::KeepAlive, Fault::NoDelay, Fault::ClientFlags}) {
    {
      modbustcp::Listener listener;
      CHECK(listener.start());
      fault = failure;
      pendingAccept = true;
      auto client = listener.accept();
      CHECK(!client);
      CHECK(openDescriptors.size() == 1);
      listener.stop();
      CHECK(openDescriptors.empty());
    }
    fault = Fault::None;
  }
}

void failedListenerSetupClosesAndCanRetry() {
  for (auto failure : {Fault::Socket, Fault::Reuse, Fault::Bind, Fault::Listen, Fault::ListenerFlags}) {
    modbustcp::Listener listener;
    fault = failure;
    CHECK(!listener.start());
    CHECK(openDescriptors.empty());
    fault = Fault::None;
    CHECK(listener.start());
    CHECK(openDescriptors.size() == 1);
    listener.stop();
    CHECK(openDescriptors.empty());
  }
}

void acceptedSocketsHaveOneOwner() {
  {
    modbustcp::Listener listener;
    CHECK(listener.start());
    CHECK(!listener.accept());  // No pending connection is not an owned socket.
    CHECK(openDescriptors.size() == 1);
    pendingAccept = true;
    auto client = listener.accept();
    CHECK(client && openDescriptors.size() == 2);
    auto moved = std::move(client);
    CHECK(!client && moved);
    pendingAccept = true;
    auto replacement = listener.accept();
    CHECK(openDescriptors.size() == 3);
    replacement = std::move(moved);
    CHECK(!moved && replacement && openDescriptors.size() == 2);
    replacement.stop();
    replacement.stop();
    CHECK(openDescriptors.size() == 1);
    pendingAccept = true;
    auto finalClient = listener.accept();
    CHECK(finalClient && openDescriptors.size() == 2);
  }
  CHECK(openDescriptors.empty());
}

void nonblockingIoDistinguishesWaitAndDisconnect() {
  modbustcp::Listener listener;
  CHECK(listener.start());
  pendingAccept = true;
  auto client = listener.accept();
  uint8_t bytes[5]{};
  errno = EAGAIN;
  CHECK(client.read(bytes, sizeof(bytes)) == 0);
  CHECK(client.write(bytes, sizeof(bytes)) == 0);
  receiveResult = 0;
  CHECK(client.read(bytes, sizeof(bytes)) == -1);
  receiveResult = -1;
  errno = ECONNRESET;
  CHECK(client.read(bytes, sizeof(bytes)) == -1);
  CHECK(client.write(bytes, sizeof(bytes)) == -1);
  receiveResult = 3;
  sendResult = 2;
  CHECK(client.read(bytes, sizeof(bytes)) == 3);
  CHECK(client.write(bytes, sizeof(bytes)) == 2);
}
}  // namespace

Logger Serial;
Wifi WiFi;
ModbusEngine engine;
uint8_t ModbusEngine::exchangeRaw(const uint8_t*, size_t, uint8_t*, size_t&) { return 0x0B; }

int lwip_socket(int, int, int) {
  if (fault == Fault::Socket) return -1;
  listenerDescriptor = nextDescriptor++;
  openDescriptors.insert(listenerDescriptor);
  return listenerDescriptor;
}
int lwip_bind(int, const sockaddr* address, socklen_t size) {
  CHECK(size == sizeof(sockaddr_in));
  CHECK(ntohs(reinterpret_cast<const sockaddr_in*>(address)->sin_port) == 502);
  CHECK(reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr == WiFi.stationIP);
  return fault == Fault::Bind ? -1 : 0;
}
int lwip_listen(int, int backlog) { CHECK(backlog == 2); return fault == Fault::Listen ? -1 : 0; }
int lwip_accept(int, sockaddr*, socklen_t*) {
  if (!pendingAccept) { errno = EAGAIN; return -1; }
  pendingAccept = false;
  const int fd = nextDescriptor++;
  openDescriptors.insert(fd);
  return fd;
}
int lwip_fcntl(int fd, int command, int flags) {
  CHECK(command == F_SETFL && flags == O_NONBLOCK);
  return fault == (fd == listenerDescriptor ? Fault::ListenerFlags : Fault::ClientFlags) ? -1 : 0;
}
int lwip_setsockopt(int, int, int option, const void*, socklen_t) {
  if ((option == SO_REUSEADDR && fault == Fault::Reuse) ||
      (option == SO_KEEPALIVE && fault == Fault::KeepAlive) ||
      (option == TCP_NODELAY && fault == Fault::NoDelay)) return -1;
  return 0;
}
int lwip_close(int fd) { CHECK(openDescriptors.erase(fd) == 1); return 0; }
int lwip_recv(int, void*, size_t, int flags) { CHECK(flags == MSG_DONTWAIT); return receiveResult; }
int lwip_send(int, const void*, size_t, int flags) { CHECK(flags == MSG_DONTWAIT); return sendResult; }

int main() {
  setupNetworkDoesNotExposeRawModbus();
  failedAcceptedSocketSetupDoesNotLeak();
  failedListenerSetupClosesAndCanRetry();
  acceptedSocketsHaveOneOwner();
  nonblockingIoDistinguishesWaitAndDisconnect();
  CHECK(openDescriptors.empty());
  std::cout << "Modbus socket adapter tests passed\n";
}
