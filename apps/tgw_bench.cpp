#include "tgw/rt_pipeline.hpp"
#include "tgw/spsc_ring.hpp"
#include "tgw/wire_codec.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

namespace {

template <typename T>
inline void do_not_optimize(const T& val) {
  static volatile std::uintptr_t sink = 0;
  sink ^= reinterpret_cast<std::uintptr_t>(&val);
}

void bench_spsc_throughput() {
  constexpr std::uint64_t kMessages = 2'000'000ULL;
  auto ring_ptr = std::make_unique<tgw::SpscRing<std::uint64_t, 65536>>();
  auto& ring = *ring_ptr;
  std::atomic<bool> start{false};

  std::thread producer([&]() {
    while (!start.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    for (std::uint64_t i = 0; i < kMessages; ++i) {
      while (!ring.try_push(i)) {
        std::this_thread::yield();
      }
    }
  });

  std::uint64_t checksum = 0;
  const auto t0 = std::chrono::steady_clock::now();
  start.store(true, std::memory_order_release);

  std::uint64_t received = 0;
  std::uint64_t val = 0;
  while (received < kMessages) {
    if (ring.try_pop(val)) {
      checksum += val;
      ++received;
    }
  }
  const auto t1 = std::chrono::steady_clock::now();
  producer.join();

  const double secs = std::chrono::duration<double>(t1 - t0).count();
  const double mops = (static_cast<double>(kMessages) / secs) / 1e6;
  const double ns_per_op = (secs * 1e9) / static_cast<double>(kMessages);
  do_not_optimize(checksum);

  std::cout << "[1] SPSC Ring (2-thread, 2M msgs, 64K cap): "
            << std::fixed << std::setprecision(2) << mops << " M msg/s | "
            << std::setprecision(1) << ns_per_op << " ns/msg\n";
}

void bench_wire_codec() {
  constexpr std::uint64_t kFrames = 1'000'000ULL;
  const tgw::Frame frame = tgw::Frame::make_telemetry(
      0x32000001U, 1U, 1733580000000ULL, tgw::kFlagCalibrated,
      tgw::TelemetrySample{42.5f, 3.25f, 0.35f, 3720U, -58});

  std::array<std::uint8_t, 64> buf{};
  tgw::Frame decoded{};
  std::size_t written = 0;
  std::uint64_t accum = 0;

  const auto t0 = std::chrono::steady_clock::now();
  for (std::uint64_t i = 0; i < kFrames; ++i) {
    const auto err_enc = tgw::encode_frame(frame, buf, written);
    const auto err_dec = tgw::decode_frame(std::span<const std::uint8_t>(buf.data(), written), decoded);
    accum += static_cast<std::uint64_t>(err_enc) + static_cast<std::uint64_t>(err_dec) + written;
  }
  const auto t1 = std::chrono::steady_clock::now();
  do_not_optimize(accum);

  const double secs = std::chrono::duration<double>(t1 - t0).count();
  const double mfps = (static_cast<double>(kFrames) / secs) / 1e6;
  const double mbps = (static_cast<double>(kFrames * tgw::kTelemetryFrameLen) / secs) / (1024.0 * 1024.0);
  const double ns_per_pair = (secs * 1e9) / static_cast<double>(kFrames);

  std::cout << "[2] TGW1 Encode+CRC16+Decode (1M x 41B):     "
            << std::fixed << std::setprecision(2) << mfps << " M roundtrips/s | "
            << std::setprecision(1) << mbps << " MiB/s | "
            << ns_per_pair << " ns/roundtrip\n";
}

void bench_rt_pipeline() {
  constexpr std::uint64_t kSamples = 200'000ULL;
  auto pipeline_ptr = std::make_unique<tgw::RtPipeline<65536>>();
  auto& pipeline = *pipeline_ptr;
  std::vector<std::uint64_t> latencies;
  latencies.reserve(kSamples);

  pipeline.start();

  std::thread consumer([&]() {
    tgw::EncodedPacket pkt{};
    while (latencies.size() < kSamples) {
      if (pipeline.try_receive(pkt)) {
        latencies.push_back(pkt.latency_ns);
      } else {
        std::this_thread::yield();
      }
    }
  });

  const auto t0 = std::chrono::steady_clock::now();
  for (std::uint64_t i = 1; i <= kSamples; ++i) {
    tgw::RawSensorSample s{
        .device_uid = 0x32000001U,
        .sequence = static_cast<std::uint32_t>(i),
        .timestamp_ms = 1733580000000ULL + i,
        .enqueue_ns = tgw::steady_now_ns(),
        .temperature_c = 42.5f,
        .current_a = 3.25f,
        .vibration_g = 0.35f,
        .battery_mv = 3720U,
        .rssi_dbm = -58,
        .base_flags = tgw::kFlagCalibrated,
    };
    pipeline.submit_blocking(s);
  }

  consumer.join();
  const auto t1 = std::chrono::steady_clock::now();
  pipeline.stop();

  std::sort(latencies.begin(), latencies.end());
  const auto p50 = latencies[latencies.size() * 50 / 100];
  const auto p99 = latencies[latencies.size() * 99 / 100];
  const auto p999 = latencies[latencies.size() * 999 / 1000];

  const double secs = std::chrono::duration<double>(t1 - t0).count();
  const double kfps = (static_cast<double>(kSamples) / secs) / 1e3;

  std::cout << "[3] 2-Stage RT Pipeline (DSP+Encode, 200K): "
            << std::fixed << std::setprecision(1) << kfps << " K frames/s | "
            << "p50=" << p50 << "ns p99=" << p99 << "ns p99.9=" << p999 << "ns\n";
}

} // namespace

int main() {
  std::cout << "=== tgw-rt-engine Microbenchmarks ===\n";
  bench_spsc_throughput();
  bench_wire_codec();
  bench_rt_pipeline();
  return 0;
}
