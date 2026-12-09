#include "tgw/wire_codec.hpp"

#include <bit>
#include <cmath>

namespace tgw {

namespace {

constexpr void write_u16_be(std::uint8_t* dst, std::uint16_t v) noexcept {
  const auto uv = static_cast<unsigned int>(v);
  dst[0] = static_cast<std::uint8_t>((uv >> 8U) & 0xFFU);
  dst[1] = static_cast<std::uint8_t>(uv & 0xFFU);
}

constexpr void write_u32_be(std::uint8_t* dst, std::uint32_t v) noexcept {
  dst[0] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
  dst[1] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
  dst[2] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
  dst[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

constexpr void write_u64_be(std::uint8_t* dst, std::uint64_t v) noexcept {
  for (int i = 0; i < 8; ++i) {
    const auto shift = static_cast<unsigned>((7 - i) * 8);
    dst[i] = static_cast<std::uint8_t>((v >> shift) & 0xFFU);
  }
}

[[nodiscard]] constexpr std::uint16_t read_u16_be(const std::uint8_t* src) noexcept {
  return static_cast<std::uint16_t>((static_cast<unsigned int>(src[0]) << 8U) |
                                    static_cast<unsigned int>(src[1]));
}

[[nodiscard]] constexpr std::uint32_t read_u32_be(const std::uint8_t* src) noexcept {
  return (static_cast<std::uint32_t>(src[0]) << 24U) |
         (static_cast<std::uint32_t>(src[1]) << 16U) |
         (static_cast<std::uint32_t>(src[2]) << 8U) |
         static_cast<std::uint32_t>(src[3]);
}

[[nodiscard]] constexpr std::uint64_t read_u64_be(const std::uint8_t* src) noexcept {
  std::uint64_t v = 0U;
  for (int i = 0; i < 8; ++i) {
    v = (v << 8U) | static_cast<std::uint64_t>(src[i]);
  }
  return v;
}

[[nodiscard]] constexpr std::size_t expected_payload_len(MsgType type) noexcept {
  switch (type) {
    case MsgType::Telemetry: return kTelemetryPayloadLen;
    case MsgType::Heartbeat: return kHeartbeatPayloadLen;
    case MsgType::Ack:
    case MsgType::Nack: return kAckPayloadLen;
  }
  return 0;
}

} // namespace

WireError encode_frame(const Frame& frame, std::span<std::uint8_t> out,
                       std::size_t& written) noexcept {
  written = 0;

  if (frame.version != kProtocolVersion) {
    return WireError::UnsupportedVersion;
  }

  std::size_t payload_len = 0;
  switch (frame.msg_type) {
    case MsgType::Telemetry:
      if (!std::holds_alternative<TelemetrySample>(frame.payload)) {
        return WireError::MalformedPayload;
      }
      {
        const auto& s = std::get<TelemetrySample>(frame.payload);
        if (!std::isfinite(s.temperature_c) || !std::isfinite(s.current_a) ||
            !std::isfinite(s.vibration_g)) {
          return WireError::NonFiniteFloat;
        }
      }
      payload_len = kTelemetryPayloadLen;
      break;
    case MsgType::Heartbeat:
      if (!std::holds_alternative<HeartbeatPayload>(frame.payload)) {
        return WireError::MalformedPayload;
      }
      payload_len = kHeartbeatPayloadLen;
      break;
    case MsgType::Ack:
    case MsgType::Nack:
      if (!std::holds_alternative<AckPayload>(frame.payload)) {
        return WireError::MalformedPayload;
      }
      payload_len = kAckPayloadLen;
      break;
    default:
      return WireError::UnknownMsgType;
  }

  if (payload_len > kMaxPayloadLen) {
    return WireError::PayloadTooLarge;
  }

  const std::size_t total_len = kHeaderLen + payload_len + kCrcLen;
  if (out.size() < total_len) {
    return WireError::BufferTooSmall;
  }

  std::uint8_t* dst = out.data();
  dst[0] = kMagic[0];
  dst[1] = kMagic[1];
  dst[2] = frame.version;
  dst[3] = static_cast<std::uint8_t>(frame.msg_type);
  write_u32_be(dst + 4, frame.device_uid);
  write_u32_be(dst + 8, frame.sequence);
  write_u64_be(dst + 12, frame.timestamp_ms);
  dst[20] = frame.flags;
  write_u16_be(dst + 21, static_cast<std::uint16_t>(payload_len));

  std::uint8_t* p = dst + kHeaderLen;
  switch (frame.msg_type) {
    case MsgType::Telemetry: {
      const auto& s = std::get<TelemetrySample>(frame.payload);
      write_u32_be(p + 0, std::bit_cast<std::uint32_t>(s.temperature_c));
      write_u32_be(p + 4, std::bit_cast<std::uint32_t>(s.current_a));
      write_u32_be(p + 8, std::bit_cast<std::uint32_t>(s.vibration_g));
      write_u16_be(p + 12, s.battery_mv);
      write_u16_be(p + 14, static_cast<std::uint16_t>(s.rssi_dbm));
      break;
    }
    case MsgType::Heartbeat: {
      const auto& hb = std::get<HeartbeatPayload>(frame.payload);
      write_u32_be(p, hb.uptime_secs);
      break;
    }
    case MsgType::Ack:
    case MsgType::Nack: {
      const auto& ack = std::get<AckPayload>(frame.payload);
      write_u32_be(p, ack.acked_seq);
      p[4] = static_cast<std::uint8_t>(ack.status);
      break;
    }
  }

  const std::size_t crc_offset = kHeaderLen + payload_len;
  const std::uint16_t crc = crc16_ccitt(out.subspan(2, crc_offset - 2));
  write_u16_be(dst + crc_offset, crc);

  written = total_len;
  return WireError::Ok;
}

WireError decode_frame(std::span<const std::uint8_t> buf, Frame& out) noexcept {
  if (buf.size() < kHeaderLen + kCrcLen) {
    return WireError::IncompleteFrame;
  }

  if (buf[0] != kMagic[0] || buf[1] != kMagic[1]) {
    return WireError::InvalidMagic;
  }

  const std::uint8_t version = buf[2];
  if (version != kProtocolVersion) {
    return WireError::UnsupportedVersion;
  }

  const std::uint8_t msg_raw = buf[3];
  if (msg_raw < static_cast<std::uint8_t>(MsgType::Telemetry) ||
      msg_raw > static_cast<std::uint8_t>(MsgType::Nack)) {
    return WireError::UnknownMsgType;
  }
  const auto msg_type = static_cast<MsgType>(msg_raw);

  const std::uint16_t payload_len = read_u16_be(buf.data() + 21);
  if (payload_len > kMaxPayloadLen) {
    return WireError::PayloadTooLarge;
  }

  const std::size_t expected_len = kHeaderLen + static_cast<std::size_t>(payload_len) + kCrcLen;
  if (buf.size() < expected_len) {
    return WireError::IncompleteFrame;
  }
  if (buf.size() > expected_len) {
    return WireError::MalformedPayload;
  }

  const std::size_t crc_offset = kHeaderLen + static_cast<std::size_t>(payload_len);
  const std::uint16_t expected_crc = crc16_ccitt(buf.subspan(2, crc_offset - 2));
  const std::uint16_t actual_crc = read_u16_be(buf.data() + crc_offset);
  if (expected_crc != actual_crc) {
    return WireError::CrcMismatch;
  }

  if (static_cast<std::size_t>(payload_len) != expected_payload_len(msg_type)) {
    return WireError::MalformedPayload;
  }

  out.version = version;
  out.msg_type = msg_type;
  out.device_uid = read_u32_be(buf.data() + 4);
  out.sequence = read_u32_be(buf.data() + 8);
  out.timestamp_ms = read_u64_be(buf.data() + 12);
  out.flags = buf[20];

  const std::uint8_t* p = buf.data() + kHeaderLen;
  switch (msg_type) {
    case MsgType::Telemetry: {
      TelemetrySample s{};
      s.temperature_c = std::bit_cast<float>(read_u32_be(p + 0));
      s.current_a = std::bit_cast<float>(read_u32_be(p + 4));
      s.vibration_g = std::bit_cast<float>(read_u32_be(p + 8));
      s.battery_mv = read_u16_be(p + 12);
      s.rssi_dbm = static_cast<std::int16_t>(read_u16_be(p + 14));
      if (!std::isfinite(s.temperature_c) || !std::isfinite(s.current_a) ||
          !std::isfinite(s.vibration_g)) {
        return WireError::NonFiniteFloat;
      }
      out.payload = s;
      break;
    }
    case MsgType::Heartbeat: {
      out.payload = HeartbeatPayload{.uptime_secs = read_u32_be(p)};
      break;
    }
    case MsgType::Ack:
    case MsgType::Nack: {
      const std::uint8_t status_raw = p[4];
      if (status_raw > static_cast<std::uint8_t>(AckStatus::Malformed)) {
        return WireError::MalformedPayload;
      }
      out.payload = AckPayload{
          .acked_seq = read_u32_be(p),
          .status = static_cast<AckStatus>(status_raw),
      };
      break;
    }
  }

  return WireError::Ok;
}

} // namespace tgw
