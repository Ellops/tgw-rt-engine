#pragma once

#include "tgw/wire_codec.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace tgw {

/// Minimal cross-platform TCP client (Winsock2 / POSIX) for streaming TGW1 frames
/// to `Ellops/telemetry-gateway` and reading binary ACK/NACK responses.
class TcpClient {
public:
  TcpClient() noexcept;
  ~TcpClient();

  TcpClient(const TcpClient&) = delete;
  TcpClient& operator=(const TcpClient&) = delete;
  TcpClient(TcpClient&& other) noexcept;
  TcpClient& operator=(TcpClient&& other) noexcept;

  [[nodiscard]] bool connect_to(std::string_view host, std::uint16_t port,
                                std::string& err_out);
  void close() noexcept;
  [[nodiscard]] bool is_connected() const noexcept;

  [[nodiscard]] bool send_all(std::span<const std::uint8_t> data,
                              std::string& err_out);
  [[nodiscard]] bool recv_frame(Frame& out, int timeout_ms, std::string& err_out);

private:
#ifdef _WIN32
  std::uintptr_t sock_{~std::uintptr_t{0}};
#else
  int sock_{-1};
#endif
  StreamFramer<2048> framer_{};
};

} // namespace tgw
