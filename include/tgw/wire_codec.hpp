#pragma once

#include "tgw/crc16.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <variant>

namespace tgw {

inline constexpr std::array<std::uint8_t, 2> kMagic{'T', 'G'};
inline constexpr std::uint8_t kProtocolVersion = 0x01U;
inline constexpr std::size_t kHeaderLen = 23;
inline constexpr std::size_t kCrcLen = 2;
inline constexpr std::size_t kMaxPayloadLen = 1024;
inline constexpr std::size_t kTelemetryPayloadLen = 16;
inline constexpr std::size_t kHeartbeatPayloadLen = 4;
inline constexpr std::size_t kAckPayloadLen = 5;

inline constexpr std::size_t kTelemetryFrameLen = kHeaderLen + kTelemetryPayloadLen + kCrcLen;
inline constexpr std::size_t kHeartbeatFrameLen = kHeaderLen + kHeartbeatPayloadLen + kCrcLen;
inline constexpr std::size_t kAckFrameLen = kHeaderLen + kAckPayloadLen + kCrcLen;

inline constexpr std::uint8_t kFlagLowBattery = 0x01U;
inline constexpr std::uint8_t kFlagFault = 0x02U;
inline constexpr std::uint8_t kFlagCalibrated = 0x04U;

enum class MsgType : std::uint8_t {
  Telemetry = 0x01U,
  Heartbeat = 0x02U,
  Ack = 0x03U,
  Nack = 0x04U,
};

enum class AckStatus : std::uint8_t {
  Ok = 0U,
  BadCrc = 1U,
  UnknownDevice = 2U,
  Malformed = 3U,
};

enum class WireError : std::uint8_t {
  Ok = 0U,
  BufferTooSmall,
  IncompleteFrame,
  InvalidMagic,
  UnsupportedVersion,
  UnknownMsgType,
  PayloadTooLarge,
  MalformedPayload,
  NonFiniteFloat,
  CrcMismatch,
};

[[nodiscard]] constexpr std::string_view to_string(WireError err) noexcept {
  switch (err) {
    case WireError::Ok: return "Ok";
    case WireError::BufferTooSmall: return "BufferTooSmall";
    case WireError::IncompleteFrame: return "IncompleteFrame";
    case WireError::InvalidMagic: return "InvalidMagic";
    case WireError::UnsupportedVersion: return "UnsupportedVersion";
    case WireError::UnknownMsgType: return "UnknownMsgType";
    case WireError::PayloadTooLarge: return "PayloadTooLarge";
    case WireError::MalformedPayload: return "MalformedPayload";
    case WireError::NonFiniteFloat: return "NonFiniteFloat";
    case WireError::CrcMismatch: return "CrcMismatch";
  }
  return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string(AckStatus status) noexcept {
  switch (status) {
    case AckStatus::Ok: return "Ok";
    case AckStatus::BadCrc: return "BadCrc";
    case AckStatus::UnknownDevice: return "UnknownDevice";
    case AckStatus::Malformed: return "Malformed";
  }
  return "Unknown";
}

struct TelemetrySample {
  float temperature_c{0.0f};
  float current_a{0.0f};
  float vibration_g{0.0f};
  std::uint16_t battery_mv{0U};
  std::int16_t rssi_dbm{0};

  [[nodiscard]] bool operator==(const TelemetrySample&) const noexcept = default;
};

struct HeartbeatPayload {
  std::uint32_t uptime_secs{0U};

  [[nodiscard]] bool operator==(const HeartbeatPayload&) const noexcept = default;
};

struct AckPayload {
  std::uint32_t acked_seq{0U};
  AckStatus status{AckStatus::Ok};

  [[nodiscard]] bool operator==(const AckPayload&) const noexcept = default;
};

struct FrameHeader {
  std::uint8_t version{kProtocolVersion};
  MsgType msg_type{MsgType::Telemetry};
  std::uint32_t device_uid{0U};
  std::uint32_t sequence{0U};
  std::uint64_t timestamp_ms{0U};
  std::uint8_t flags{0U};
  std::uint16_t payload_len{0U};
};

using FramePayload = std::variant<TelemetrySample, HeartbeatPayload, AckPayload>;

struct Frame {
  std::uint8_t version{kProtocolVersion};
  MsgType msg_type{MsgType::Telemetry};
  std::uint32_t device_uid{0U};
  std::uint32_t sequence{0U};
  std::uint64_t timestamp_ms{0U};
  std::uint8_t flags{0U};
  FramePayload payload{TelemetrySample{}};

  [[nodiscard]] static Frame make_telemetry(std::uint32_t device_uid, std::uint32_t sequence,
                                            std::uint64_t timestamp_ms, std::uint8_t flags,
                                            TelemetrySample sample) noexcept {
    return Frame{
        .version = kProtocolVersion,
        .msg_type = MsgType::Telemetry,
        .device_uid = device_uid,
        .sequence = sequence,
        .timestamp_ms = timestamp_ms,
        .flags = flags,
        .payload = sample,
    };
  }

  [[nodiscard]] static Frame make_heartbeat(std::uint32_t device_uid, std::uint32_t sequence,
                                            std::uint64_t timestamp_ms,
                                            std::uint32_t uptime_secs) noexcept {
    return Frame{
        .version = kProtocolVersion,
        .msg_type = MsgType::Heartbeat,
        .device_uid = device_uid,
        .sequence = sequence,
        .timestamp_ms = timestamp_ms,
        .flags = 0U,
        .payload = HeartbeatPayload{.uptime_secs = uptime_secs},
    };
  }

  [[nodiscard]] static Frame make_ack(std::uint32_t device_uid, std::uint32_t acked_seq,
                                      AckStatus status, bool is_nack = false) noexcept {
    return Frame{
        .version = kProtocolVersion,
        .msg_type = is_nack ? MsgType::Nack : MsgType::Ack,
        .device_uid = device_uid,
        .sequence = acked_seq,
        .timestamp_ms = 0U,
        .flags = 0U,
        .payload = AckPayload{.acked_seq = acked_seq, .status = status},
    };
  }
};

/// Encodes `frame` into `out` with zero heap allocations.
[[nodiscard]] WireError encode_frame(const Frame& frame, std::span<std::uint8_t> out,
                                     std::size_t& written) noexcept;

/// Decodes a complete `TGW1` frame slice from `buf`, verifying magic, version, length, and CRC-16.
[[nodiscard]] WireError decode_frame(std::span<const std::uint8_t> buf, Frame& out) noexcept;

/// Zero-heap streaming resynchronization framer over arbitrary TCP/serial byte chunks.
template <std::size_t BufCap = 2048>
  requires(BufCap >= kHeaderLen + kMaxPayloadLen + kCrcLen)
class StreamFramer {
public:
  StreamFramer() noexcept = default;

  /// Appends `chunk` into the internal staging buffer. Returns false if capacity is exceeded.
  [[nodiscard]] bool feed(std::span<const std::uint8_t> chunk) noexcept {
    if (chunk.size() > BufCap - len_) {
      return false;
    }
    if (!chunk.empty()) {
      std::copy(chunk.begin(), chunk.end(), buf_.begin() + static_cast<std::ptrdiff_t>(len_));
      len_ += chunk.size();
    }
    return true;
  }

  /// Attempts to extract the next valid `TGW1` frame from the staged stream.
  /// Automatically skips leading line noise to the `TG` preamble and recovers from CRC errors.
  [[nodiscard]] WireError next_frame(Frame& out) noexcept {
    while (true) {
      if (len_ < 2) {
        return WireError::IncompleteFrame;
      }

      const std::size_t magic_pos = find_magic();
      if (magic_pos == len_) {
        const std::size_t keep = (buf_[len_ - 1] == kMagic[0]) ? 1U : 0U;
        const std::size_t drop = len_ - keep;
        noise_bytes_dropped_ += drop;
        if (keep == 1U) {
          buf_[0] = kMagic[0];
        }
        len_ = keep;
        return WireError::IncompleteFrame;
      }

      if (magic_pos > 0) {
        consume(magic_pos);
        noise_bytes_dropped_ += magic_pos;
      }

      if (len_ < kHeaderLen + kCrcLen) {
        return WireError::IncompleteFrame;
      }

      const std::uint8_t version = buf_[2];
      const auto payload_len =
          static_cast<std::size_t>((static_cast<unsigned int>(buf_[21]) << 8U) |
                                   static_cast<unsigned int>(buf_[22]));

      if (version != kProtocolVersion || payload_len > kMaxPayloadLen) {
        // False magic match in line noise; advance 1 byte to resync.
        consume(1);
        ++noise_bytes_dropped_;
        continue;
      }

      const std::size_t frame_len = kHeaderLen + payload_len + kCrcLen;
      if (len_ < frame_len) {
        return WireError::IncompleteFrame;
      }

      const WireError err =
          decode_frame(std::span<const std::uint8_t>(buf_.data(), frame_len), out);
      if (err == WireError::Ok) {
        consume(frame_len);
        return WireError::Ok;
      }

      if (err == WireError::CrcMismatch) {
        ++crc_errors_;
      } else {
        ++malformed_frames_;
      }
      // Advance past the bad "TG" preamble and continue scanning for the next frame.
      consume(2);
      noise_bytes_dropped_ += 2;
      return err;
    }
  }

  void clear() noexcept {
    len_ = 0;
  }

  [[nodiscard]] std::size_t buffered_bytes() const noexcept { return len_; }
  [[nodiscard]] std::size_t noise_bytes_dropped() const noexcept { return noise_bytes_dropped_; }
  [[nodiscard]] std::size_t crc_errors() const noexcept { return crc_errors_; }
  [[nodiscard]] std::size_t malformed_frames() const noexcept { return malformed_frames_; }

private:
  [[nodiscard]] std::size_t find_magic() const noexcept {
    for (std::size_t i = 0; i + 1 < len_; ++i) {
      if (buf_[i] == kMagic[0] && buf_[i + 1] == kMagic[1]) {
        return i;
      }
    }
    return len_;
  }

  void consume(std::size_t n) noexcept {
    if (n >= len_) {
      len_ = 0;
      return;
    }
    const std::size_t remaining = len_ - n;
    for (std::size_t i = 0; i < remaining; ++i) {
      buf_[i] = buf_[n + i];
    }
    len_ = remaining;
  }

  std::array<std::uint8_t, BufCap> buf_{};
  std::size_t len_{0};
  std::size_t noise_bytes_dropped_{0};
  std::size_t crc_errors_{0};
  std::size_t malformed_frames_{0};
};

} // namespace tgw
