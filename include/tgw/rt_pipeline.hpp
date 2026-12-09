#pragma once

#include "tgw/dsp_filter.hpp"
#include "tgw/spsc_ring.hpp"
#include "tgw/wire_codec.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <thread>

namespace tgw {

struct EncodedPacket {
  std::array<std::uint8_t, 64> bytes{};
  std::uint8_t len{0U};
  std::uint8_t flags{0U};
  std::uint32_t sequence{0U};
  std::uint64_t latency_ns{0U};
  float temperature_c{0.0f};
  float vibration_rms_g{0.0f};
  float vibration_z_score{0.0f};
  bool anomaly{false};

  [[nodiscard]] std::span<const std::uint8_t> span() const noexcept {
    return std::span<const std::uint8_t>(bytes.data(), len);
  }
};

struct PipelineStats {
  std::uint64_t submitted{0U};
  std::uint64_t processed{0U};
  std::uint64_t anomalies{0U};
  std::uint64_t dropped_in{0U};
  std::uint64_t dropped_out{0U};
  std::uint64_t encode_errors{0U};
};

[[nodiscard]] inline std::uint64_t steady_now_ns() noexcept {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

/// Two-stage lock-free real-time telemetry pipeline:
///   [Producer Thread] -> SpscRing<RawSensorSample> -> [RT DSP/Encode Worker] -> SpscRing<EncodedPacket> -> [Consumer/I/O Thread]
template <std::size_t RingCap = 1024>
class RtPipeline {
public:
  explicit RtPipeline(DspConfig dsp_cfg = {}) noexcept : filter_(dsp_cfg) {}

  RtPipeline(const RtPipeline&) = delete;
  RtPipeline& operator=(const RtPipeline&) = delete;
  RtPipeline(RtPipeline&&) = delete;
  RtPipeline& operator=(RtPipeline&&) = delete;

  ~RtPipeline() { stop(); }

  void start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    stop_requested_.store(false, std::memory_order_release);
    worker_ = std::thread([this]() { worker_loop(); });
  }

  /// Signals the worker to drain all queued input samples and join cleanly.
  void stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
      return;
    }
    stop_requested_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  /// Non-blocking real-time enqueue: drops and increments `dropped_in` if the input ring is full.
  [[nodiscard]] bool try_submit(RawSensorSample raw) noexcept {
    if (raw.enqueue_ns == 0U) {
      raw.enqueue_ns = steady_now_ns();
    }
    if (!in_ring_.try_push(raw)) {
      dropped_in_.fetch_add(1U, std::memory_order_relaxed);
      return false;
    }
    submitted_.fetch_add(1U, std::memory_order_relaxed);
    return true;
  }

  /// Reliable enqueue with yield backpressure when `in_ring` is temporarily full.
  void submit_blocking(RawSensorSample raw) noexcept {
    if (raw.enqueue_ns == 0U) {
      raw.enqueue_ns = steady_now_ns();
    }
    while (!in_ring_.try_push(raw)) {
      std::this_thread::yield();
    }
    submitted_.fetch_add(1U, std::memory_order_relaxed);
  }

  [[nodiscard]] bool try_receive(EncodedPacket& out) noexcept {
    return out_ring_.try_pop(out);
  }

  [[nodiscard]] PipelineStats stats() const noexcept {
    return PipelineStats{
        .submitted = submitted_.load(std::memory_order_acquire),
        .processed = processed_.load(std::memory_order_acquire),
        .anomalies = anomalies_.load(std::memory_order_acquire),
        .dropped_in = dropped_in_.load(std::memory_order_acquire),
        .dropped_out = dropped_out_.load(std::memory_order_acquire),
        .encode_errors = encode_errors_.load(std::memory_order_acquire),
    };
  }

  [[nodiscard]] std::size_t in_depth_approx() const noexcept {
    return in_ring_.size_approx();
  }

  [[nodiscard]] std::size_t out_depth_approx() const noexcept {
    return out_ring_.size_approx();
  }

private:
  void process_one(const RawSensorSample& raw) noexcept {
    const FilteredResult filtered = filter_.process(raw);
    const Frame frame = Frame::make_telemetry(
        raw.device_uid, raw.sequence, raw.timestamp_ms, filtered.flags, filtered.sample);

    EncodedPacket pkt{};
    std::size_t written = 0U;
    if (encode_frame(frame, pkt.bytes, written) != WireError::Ok) {
      encode_errors_.fetch_add(1U, std::memory_order_relaxed);
      return;
    }

    const std::uint64_t now = steady_now_ns();
    pkt.len = static_cast<std::uint8_t>(written);
    pkt.flags = filtered.flags;
    pkt.sequence = raw.sequence;
    pkt.latency_ns = (now >= raw.enqueue_ns) ? (now - raw.enqueue_ns) : 0U;
    pkt.temperature_c = filtered.sample.temperature_c;
    pkt.vibration_rms_g = filtered.vibration_rms_g;
    pkt.vibration_z_score = filtered.vibration_z_score;
    pkt.anomaly = filtered.anomaly_detected;

    processed_.fetch_add(1U, std::memory_order_relaxed);
    if (filtered.anomaly_detected) {
      anomalies_.fetch_add(1U, std::memory_order_relaxed);
    }

    while (!out_ring_.try_push(pkt)) {
      if (stop_requested_.load(std::memory_order_acquire)) {
        dropped_out_.fetch_add(1U, std::memory_order_relaxed);
        return;
      }
      std::this_thread::yield();
    }
  }

  void worker_loop() noexcept {
    RawSensorSample raw{};
    while (true) {
      if (in_ring_.try_pop(raw)) {
        process_one(raw);
        continue;
      }
      if (stop_requested_.load(std::memory_order_acquire)) {
        // One final drain check after stop signal to catch concurrent pushes before stop().
        while (in_ring_.try_pop(raw)) {
          process_one(raw);
        }
        break;
      }
      std::this_thread::yield();
    }
  }

  DspFilter filter_;
  SpscRing<RawSensorSample, RingCap> in_ring_;
  SpscRing<EncodedPacket, RingCap> out_ring_;

  std::atomic<bool> running_{false};
  std::atomic<bool> stop_requested_{false};
  std::thread worker_;

  std::atomic<std::uint64_t> submitted_{0U};
  std::atomic<std::uint64_t> processed_{0U};
  std::atomic<std::uint64_t> anomalies_{0U};
  std::atomic<std::uint64_t> dropped_in_{0U};
  std::atomic<std::uint64_t> dropped_out_{0U};
  std::atomic<std::uint64_t> encode_errors_{0U};
};

} // namespace tgw
