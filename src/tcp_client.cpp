#include "tgw/tcp_client.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace tgw {

namespace {

#ifdef _WIN32
constexpr SOCKET kInvalidSock = INVALID_SOCKET;

struct WinsockInit {
  WinsockInit() noexcept {
    WSADATA wsa{};
    ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
  }
  ~WinsockInit() {
    if (ok) {
      WSACleanup();
    }
  }
  bool ok{false};
};

bool ensure_wsa() noexcept {
  static WinsockInit instance;
  return instance.ok;
}
#else
constexpr int kInvalidSock = -1;
#endif

} // namespace

TcpClient::TcpClient() noexcept = default;

TcpClient::~TcpClient() { close(); }

TcpClient::TcpClient(TcpClient&& other) noexcept
    : sock_(other.sock_), framer_(other.framer_) {
  other.sock_ = kInvalidSock;
  other.framer_.clear();
}

TcpClient& TcpClient::operator=(TcpClient&& other) noexcept {
  if (this != &other) {
    close();
    sock_ = other.sock_;
    framer_ = other.framer_;
    other.sock_ = kInvalidSock;
    other.framer_.clear();
  }
  return *this;
}

bool TcpClient::is_connected() const noexcept { return sock_ != kInvalidSock; }

void TcpClient::close() noexcept {
  if (sock_ != kInvalidSock) {
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(sock_));
#else
    ::close(sock_);
#endif
    sock_ = kInvalidSock;
  }
  framer_.clear();
}

bool TcpClient::connect_to(std::string_view host, std::uint16_t port,
                           std::string& err_out) {
  close();
#ifdef _WIN32
  if (!ensure_wsa()) {
    err_out = "WSAStartup failed";
    return false;
  }
#endif

  const std::string host_str(host);
  const std::string port_str = std::to_string(port);

  struct addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  struct addrinfo* res = nullptr;
  const int gai_rc = getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &res);
  if (gai_rc != 0 || res == nullptr) {
    err_out = "getaddrinfo failed for " + host_str + ":" + port_str;
    return false;
  }

  for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
#ifdef _WIN32
    const SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (s == INVALID_SOCKET) {
      continue;
    }
    if (connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
      sock_ = static_cast<std::uintptr_t>(s);
      break;
    }
    closesocket(s);
#else
    const int s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (s < 0) {
      continue;
    }
    if (::connect(s, p->ai_addr, p->ai_addrlen) == 0) {
      sock_ = s;
      break;
    }
    ::close(s);
#endif
  }

  freeaddrinfo(res);
  if (!is_connected()) {
    err_out = "failed to connect to " + host_str + ":" + port_str;
    return false;
  }
  return true;
}

bool TcpClient::send_all(std::span<const std::uint8_t> data, std::string& err_out) {
  if (!is_connected()) {
    err_out = "socket is not connected";
    return false;
  }

  std::size_t sent_total = 0;
  while (sent_total < data.size()) {
    const std::size_t rem = data.size() - sent_total;
#ifdef _WIN32
    const int n = ::send(static_cast<SOCKET>(sock_),
                         reinterpret_cast<const char*>(data.data() + sent_total),
                         static_cast<int>(rem), 0);
    if (n <= 0) {
      err_out = "Winsock send() failed: " + std::to_string(WSAGetLastError());
      return false;
    }
#else
    const ssize_t n = ::send(sock_, data.data() + sent_total, rem, 0);
    if (n <= 0) {
      err_out = std::string("POSIX send() failed: ") + std::strerror(errno);
      return false;
    }
#endif
    sent_total += static_cast<std::size_t>(n);
  }
  return true;
}

bool TcpClient::recv_frame(Frame& out, int timeout_ms, std::string& err_out) {
  if (!is_connected()) {
    err_out = "socket is not connected";
    return false;
  }

  while (true) {
    const WireError frame_err = framer_.next_frame(out);
    if (frame_err == WireError::Ok) {
      return true;
    }
    if (frame_err != WireError::IncompleteFrame) {
      err_out = std::string("wire decode error: ") + std::string(to_string(frame_err));
      return false;
    }

#ifdef _WIN32
    WSAPOLLFD pfd{};
    pfd.fd = static_cast<SOCKET>(sock_);
    pfd.events = POLLRDNORM;
    const int prc = WSAPoll(&pfd, 1, timeout_ms);
    if (prc == 0) {
      err_out = "timeout waiting for gateway ACK";
      return false;
    }
    if (prc < 0) {
      err_out = "WSAPoll failed";
      return false;
    }
#else
    struct pollfd pfd{};
    pfd.fd = sock_;
    pfd.events = POLLIN;
    const int prc = ::poll(&pfd, 1, timeout_ms);
    if (prc == 0) {
      err_out = "timeout waiting for gateway ACK";
      return false;
    }
    if (prc < 0) {
      err_out = "poll failed";
      return false;
    }
#endif

    std::array<std::uint8_t, 512> rx{};
#ifdef _WIN32
    const int n = ::recv(static_cast<SOCKET>(sock_),
                         reinterpret_cast<char*>(rx.data()),
                         static_cast<int>(rx.size()), 0);
#else
    const ssize_t n = ::recv(sock_, rx.data(), rx.size(), 0);
#endif
    if (n <= 0) {
      err_out = "connection closed by peer";
      return false;
    }

    if (!framer_.feed(std::span<const std::uint8_t>(rx.data(), static_cast<std::size_t>(n)))) {
      err_out = "stream framer buffer overflow";
      return false;
    }
  }
}

} // namespace tgw
