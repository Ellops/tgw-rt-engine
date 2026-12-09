#include "tgw/rt_pipeline.hpp"
#include "tgw/spsc_ring.hpp"
#include "tgw/wire_codec.hpp"
#include "test_harness.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

namespace {

struct StressItem {
  std::uint64_t seq{0};
  std::uint64_t tag{0};
};

void test_spsc_million_item_fifo_stress() {
  constexpr std::uint64_t kCount = 1'000'000ULL;
  tgw::SpscRing<StressItem, 4096> ring;

  std::exception_ptr prod_err;
  std::exception_ptr cons_err;

  std::thread producer([&]() {
    try {
      for (std::uint64_t i = 0; i < kCount; ++i) {
        const StressItem item{i, (i * 0x9E3779B97F4A7C15ULL) ^ 0xA5A5A5A5A5A5A5A5ULL};
        while (!ring.try_push(item)) {
          std::this_thread::yield();
        }
      }
    } catch (...) {
      prod_err = std::current_exception();
    }
  });

  std::thread consumer([&]() {
    try {
      StressItem out{};
      for (std::uint64_t expected = 0; expected < kCount; ++expected) {
        while (!ring.try_pop(out)) {
          std::this_thread::yield();
        }
        TGW_ASSERT_EQ(out.seq, expected);
        TGW_ASSERT_EQ(out.tag,
                      (expected * 0x9E3779B97F4A7C15ULL) ^ 0xA5A5A5A5A5A5A5A5ULL);
      }
    } catch (...) {
      cons_err = std::current_exception();
    }
  });

  producer.join();
  consumer.join();
  if (prod_err) std::rethrow_exception(prod_err);
  if (cons_err) std::rethrow_exception(cons_err);
  TGW_ASSERT(ring.empty_approx());
}

void test_spsc_batch_concurrent_stress() {
  constexpr std::uint64_t kTotal = 500'000ULL;
  tgw::SpscRing<std::uint64_t, 2048> ring;

  std::thread producer([&]() {
    std::array<std::uint64_t, 64> batch{};
    std::uint64_t next = 0;
    while (next < kTotal) {
      const std::size_t n =
          static_cast<std::size_t>(std::min<std::uint64_t>(batch.size(), kTotal - next));
      for (std::size_t i = 0; i < n; ++i) {
        batch[i] = next + i;
      }
      const std::size_t pushed = ring.try_push_batch(
          std::span<const std::uint64_t>(batch.data(), n));
      next += pushed;
      if (pushed == 0) {
        std::this_thread::yield();
      }
    }
  });

  std::thread consumer([&]() {
    std::array<std::uint64_t, 37> out{};
    std::uint64_t expected = 0;
    while (expected < kTotal) {
      const std::size_t popped = ring.try_pop_batch(out);
      for (std::size_t i = 0; i < popped; ++i) {
        TGW_ASSERT_EQ(out[i], expected++);
      }
      if (popped == 0) {
        std::this_thread::yield();
      }
    }
  });

  producer.join();
  consumer.join();
  TGW_ASSERT(ring.empty_approx());
}

void test_rt_pipeline_end_to_end_concurrent() {
  constexpr std::uint32_t kSamples = 20'000U;
  auto pipeline_ptr = std::make_unique<tgw::RtPipeline<2048>>();
  auto& pipeline = *pipeline_ptr;
  pipeline.start();

  std::exception_ptr cons_err;
  std::thread consumer([&]() {
    try {
      tgw::EncodedPacket pkt{};
      tgw::Frame decoded{};
      for (std::uint32_t expected_seq = 1; expected_seq <= kSamples; ++expected_seq) {
        while (!pipeline.try_receive(pkt)) {
          std::this_thread::yield();
        }
        TGW_ASSERT_EQ(pkt.len, tgw::kTelemetryFrameLen);
        TGW_ASSERT_EQ(pkt.sequence, expected_seq);
        TGW_ASSERT_EQ(tgw::decode_frame(pkt.span(), decoded), tgw::WireError::Ok);
        TGW_ASSERT_EQ(decoded.sequence, expected_seq);
        if (expected_seq == 15000U) {
          TGW_ASSERT(pkt.anomaly);
          TGW_ASSERT((decoded.flags & tgw::kFlagFault) != 0U);
        }
      }
    } catch (...) {
      cons_err = std::current_exception();
    }
  });

  for (std::uint32_t seq = 1; seq <= kSamples; ++seq) {
    tgw::RawSensorSample s{
        .device_uid = 0x32000001U,
        .sequence = seq,
        .timestamp_ms = 1733580000000ULL + seq,
        .enqueue_ns = tgw::steady_now_ns(),
        .temperature_c = (seq == 15000U) ? 195.0f : 42.0f,
        .current_a = (seq == 15000U) ? 24.0f : 3.2f,
        .vibration_g = (seq == 15000U) ? 3.5f : 0.3f,
        .battery_mv = 3700U,
        .rssi_dbm = -58,
        .base_flags = tgw::kFlagCalibrated,
    };
    pipeline.submit_blocking(s);
  }

  consumer.join();
  pipeline.stop();
  if (cons_err) std::rethrow_exception(cons_err);

  const auto st = pipeline.stats();
  TGW_ASSERT_EQ(st.submitted, kSamples);
  TGW_ASSERT_EQ(st.processed, kSamples);
  TGW_ASSERT_EQ(st.dropped_in, 0U);
  TGW_ASSERT_EQ(st.dropped_out, 0U);
  TGW_ASSERT_EQ(st.encode_errors, 0U);
  TGW_ASSERT(st.anomalies >= 1U);
}

} // namespace

int main() {
  std::cout << "Running test_concurrency_stress...\n";
  TGW_RUN_TEST(test_spsc_million_item_fifo_stress);
  TGW_RUN_TEST(test_spsc_batch_concurrent_stress);
  TGW_RUN_TEST(test_rt_pipeline_end_to_end_concurrent);
  std::cout << "test_concurrency_stress: ALL PASSED\n";
  return 0;
}
