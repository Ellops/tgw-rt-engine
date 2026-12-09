#include "tgw/wire_codec.hpp"
#include "test_harness.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {

std::string to_hex(std::span<const std::uint8_t> bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const std::uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4U) & 0x0FU]);
    out.push_back(kHex[b & 0x0FU]);
  }
  return out;
}

void test_golden_telemetry_wire_parity() {
  const tgw::Frame frame = tgw::Frame::make_telemetry(
      0x32000001U, 1U, 1733580000000ULL, tgw::kFlagCalibrated,
      tgw::TelemetrySample{
          .temperature_c = 42.5f,
          .current_a = 3.25f,
          .vibration_g = 0.35f,
          .battery_mv = 3720U,
          .rssi_dbm = -58,
      });

  std::array<std::uint8_t, 64> buf{};
  std::size_t written = 0;
  TGW_ASSERT_EQ(tgw::encode_frame(frame, buf, written), tgw::WireError::Ok);
  TGW_ASSERT_EQ(written, tgw::kTelemetryFrameLen);

  const std::string hex = to_hex(std::span<const std::uint8_t>(buf.data(), written));
  const std::string expected =
      "54470101320000010000000100000193a16b8b00040010422a0000405000003eb333330e88ffc61cb2";
  TGW_ASSERT_EQ(hex, expected);

  tgw::Frame decoded{};
  TGW_ASSERT_EQ(tgw::decode_frame(std::span<const std::uint8_t>(buf.data(), written), decoded),
                tgw::WireError::Ok);
  TGW_ASSERT_EQ(decoded.device_uid, 0x32000001U);
  TGW_ASSERT_EQ(decoded.sequence, 1U);
  TGW_ASSERT_EQ(decoded.timestamp_ms, 1733580000000ULL);
  TGW_ASSERT_EQ(decoded.flags, tgw::kFlagCalibrated);
  const auto& s = std::get<tgw::TelemetrySample>(decoded.payload);
  TGW_ASSERT_NEAR(s.temperature_c, 42.5f, 1e-6);
  TGW_ASSERT_NEAR(s.current_a, 3.25f, 1e-6);
  TGW_ASSERT_NEAR(s.vibration_g, 0.35f, 1e-6);
  TGW_ASSERT_EQ(s.battery_mv, 3720U);
  TGW_ASSERT_EQ(s.rssi_dbm, -58);
}

void test_heartbeat_ack_nack_roundtrip() {
  std::array<std::uint8_t, 64> buf{};
  std::size_t written = 0;

  const auto hb = tgw::Frame::make_heartbeat(0xAABBCCDDU, 77U, 123456789ULL, 86400U);
  TGW_ASSERT_EQ(tgw::encode_frame(hb, buf, written), tgw::WireError::Ok);
  TGW_ASSERT_EQ(written, tgw::kHeartbeatFrameLen);

  tgw::Frame dec{};
  TGW_ASSERT_EQ(tgw::decode_frame(std::span<const std::uint8_t>(buf.data(), written), dec),
                tgw::WireError::Ok);
  TGW_ASSERT_EQ(dec.msg_type, tgw::MsgType::Heartbeat);
  TGW_ASSERT_EQ(std::get<tgw::HeartbeatPayload>(dec.payload).uptime_secs, 86400U);

  const auto nack = tgw::Frame::make_ack(0xAABBCCDDU, 77U, tgw::AckStatus::BadCrc, true);
  TGW_ASSERT_EQ(tgw::encode_frame(nack, buf, written), tgw::WireError::Ok);
  TGW_ASSERT_EQ(written, tgw::kAckFrameLen);
  TGW_ASSERT_EQ(tgw::decode_frame(std::span<const std::uint8_t>(buf.data(), written), dec),
                tgw::WireError::Ok);
  TGW_ASSERT_EQ(dec.msg_type, tgw::MsgType::Nack);
  TGW_ASSERT_EQ(std::get<tgw::AckPayload>(dec.payload).acked_seq, 77U);
  TGW_ASSERT_EQ(std::get<tgw::AckPayload>(dec.payload).status, tgw::AckStatus::BadCrc);
}

void test_crc_corruption_and_non_finite_rejected() {
  const auto frame = tgw::Frame::make_telemetry(
      0x32000001U, 2U, 1733580000001ULL, 0U,
      tgw::TelemetrySample{25.0f, 1.5f, 0.1f, 3800U, -62});
  std::array<std::uint8_t, 64> buf{};
  std::size_t written = 0;
  TGW_ASSERT_EQ(tgw::encode_frame(frame, buf, written), tgw::WireError::Ok);

  buf[25] ^= 0x01U;
  tgw::Frame out{};
  TGW_ASSERT_EQ(tgw::decode_frame(std::span<const std::uint8_t>(buf.data(), written), out),
                tgw::WireError::CrcMismatch);

  const auto nan_frame = tgw::Frame::make_telemetry(
      0x32000001U, 3U, 1733580000002ULL, 0U,
      tgw::TelemetrySample{std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.1f, 3800U, -62});
  TGW_ASSERT_EQ(tgw::encode_frame(nan_frame, buf, written), tgw::WireError::NonFiniteFloat);
}

void test_stream_framer_resync_and_fragmentation() {
  const auto f1 = tgw::Frame::make_telemetry(
      0x32000001U, 10U, 1733580000010ULL, tgw::kFlagCalibrated,
      tgw::TelemetrySample{40.0f, 2.0f, 0.2f, 3700U, -60});
  const auto f2 = tgw::Frame::make_heartbeat(0x32000001U, 11U, 1733580000020ULL, 999U);

  std::array<std::uint8_t, 64> b1{};
  std::array<std::uint8_t, 64> b2{};
  std::size_t w1 = 0;
  std::size_t w2 = 0;
  TGW_ASSERT_EQ(tgw::encode_frame(f1, b1, w1), tgw::WireError::Ok);
  TGW_ASSERT_EQ(tgw::encode_frame(f2, b2, w2), tgw::WireError::Ok);

  // Leading noise including stray 'T' + valid f1 + corrupted frame + valid f2.
  std::vector<std::uint8_t> stream{0x00, 0xFF, 'T', 0x12, 'n', 'o', 'i'};
  stream.insert(stream.end(), b1.begin(), b1.begin() + static_cast<std::ptrdiff_t>(w1));

  std::array<std::uint8_t, 64> bad_b1 = b1;
  bad_b1[24] ^= 0x80U;
  stream.insert(stream.end(), bad_b1.begin(), bad_b1.begin() + static_cast<std::ptrdiff_t>(w1));
  stream.insert(stream.end(), b2.begin(), b2.begin() + static_cast<std::ptrdiff_t>(w2));

  tgw::StreamFramer<2048> framer;
  std::vector<tgw::Frame> extracted;
  std::size_t crc_errs = 0;

  // Feed 1 byte at a time to exercise maximal TCP fragmentation.
  for (const std::uint8_t byte : stream) {
    TGW_ASSERT(framer.feed(std::span<const std::uint8_t>(&byte, 1)));
    while (true) {
      tgw::Frame f{};
      const auto err = framer.next_frame(f);
      if (err == tgw::WireError::Ok) {
        extracted.push_back(f);
      } else if (err == tgw::WireError::CrcMismatch) {
        ++crc_errs;
      } else if (err == tgw::WireError::IncompleteFrame) {
        break;
      } else {
        TGW_ASSERT(false);
      }
    }
  }

  TGW_ASSERT_EQ(extracted.size(), 2U);
  TGW_ASSERT_EQ(extracted[0].sequence, 10U);
  TGW_ASSERT_EQ(extracted[1].sequence, 11U);
  TGW_ASSERT_EQ(crc_errs, 1U);
  TGW_ASSERT_EQ(framer.crc_errors(), 1U);
  TGW_ASSERT(framer.noise_bytes_dropped() >= 7U);
}

} // namespace

int main() {
  std::cout << "Running test_wire_codec...\n";
  TGW_RUN_TEST(test_golden_telemetry_wire_parity);
  TGW_RUN_TEST(test_heartbeat_ack_nack_roundtrip);
  TGW_RUN_TEST(test_crc_corruption_and_non_finite_rejected);
  TGW_RUN_TEST(test_stream_framer_resync_and_fragmentation);
  std::cout << "test_wire_codec: ALL PASSED\n";
  return 0;
}
