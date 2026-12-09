#include "tgw/spsc_ring.hpp"
#include "test_harness.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <memory>

namespace {

void test_empty_and_full_exact_capacity() {
  tgw::SpscRing<int, 4> ring;
  TGW_ASSERT_EQ(ring.capacity(), 4U);
  TGW_ASSERT(ring.empty_approx());

  int out = -1;
  TGW_ASSERT(!ring.try_pop(out));

  TGW_ASSERT(ring.try_push(10));
  TGW_ASSERT(ring.try_push(20));
  TGW_ASSERT(ring.try_push(30));
  TGW_ASSERT(ring.try_push(40));
  TGW_ASSERT_EQ(ring.size_approx(), 4U);
  // Full at exact Capacity (4), not Capacity - 1.
  TGW_ASSERT(!ring.try_push(50));

  TGW_ASSERT(ring.try_pop(out));
  TGW_ASSERT_EQ(out, 10);
  TGW_ASSERT(ring.try_push(50));

  for (int expected : {20, 30, 40, 50}) {
    TGW_ASSERT(ring.try_pop(out));
    TGW_ASSERT_EQ(out, expected);
  }
  TGW_ASSERT(!ring.try_pop(out));
}

void test_wraparound_and_cached_indices() {
  tgw::SpscRing<std::uint32_t, 8> ring;
  for (std::uint32_t round = 0; round < 10; ++round) {
    for (std::uint32_t i = 0; i < 8; ++i) {
      TGW_ASSERT(ring.try_push(round * 100U + i));
    }
    TGW_ASSERT(!ring.try_push(9999U));

    std::uint32_t out = 0;
    for (std::uint32_t i = 0; i < 8; ++i) {
      TGW_ASSERT(ring.try_pop(out));
      TGW_ASSERT_EQ(out, round * 100U + i);
    }
    TGW_ASSERT(!ring.try_pop(out));
  }
}

void test_batch_push_pop() {
  tgw::SpscRing<int, 8> ring;
  const std::array<int, 5> batch1{1, 2, 3, 4, 5};
  const std::array<int, 5> batch2{6, 7, 8, 9, 10};

  TGW_ASSERT_EQ(ring.try_push_batch(batch1), 5U);
  TGW_ASSERT_EQ(ring.try_push_batch(batch2), 3U); // Only 3 slots left.

  std::array<int, 6> out{};
  TGW_ASSERT_EQ(ring.try_pop_batch(out), 6U);
  for (int i = 0; i < 6; ++i) {
    TGW_ASSERT_EQ(out[static_cast<std::size_t>(i)], i + 1);
  }

  std::array<int, 4> out2{};
  TGW_ASSERT_EQ(ring.try_pop_batch(out2), 2U);
  TGW_ASSERT_EQ(out2[0], 7);
  TGW_ASSERT_EQ(out2[1], 8);
}

struct TrackedObj {
  static inline std::atomic<int> live_count{0};
  int value{0};

  explicit TrackedObj(int v = 0) noexcept : value(v) {
    live_count.fetch_add(1, std::memory_order_relaxed);
  }
  TrackedObj(const TrackedObj& o) noexcept : value(o.value) {
    live_count.fetch_add(1, std::memory_order_relaxed);
  }
  TrackedObj(TrackedObj&& o) noexcept : value(o.value) {
    o.value = -1;
    live_count.fetch_add(1, std::memory_order_relaxed);
  }
  TrackedObj& operator=(const TrackedObj& o) noexcept = default;
  TrackedObj& operator=(TrackedObj&& o) noexcept {
    value = o.value;
    o.value = -1;
    return *this;
  }
  ~TrackedObj() noexcept {
    live_count.fetch_sub(1, std::memory_order_relaxed);
  }
};

void test_move_only_and_destructor_cleanup() {
  {
    tgw::SpscRing<std::unique_ptr<int>, 4> ptr_ring;
    TGW_ASSERT(ptr_ring.try_emplace(std::make_unique<int>(42)));
    TGW_ASSERT(ptr_ring.try_push(std::make_unique<int>(99)));

    std::unique_ptr<int> out;
    TGW_ASSERT(ptr_ring.try_pop(out));
    TGW_ASSERT(out != nullptr && *out == 42);
    // Leave 99 in the ring to verify ~SpscRing destroys remaining element cleanly.
  }

  TrackedObj::live_count.store(0, std::memory_order_relaxed);
  {
    tgw::SpscRing<TrackedObj, 8> obj_ring;
    TGW_ASSERT(obj_ring.try_emplace(1));
    TGW_ASSERT(obj_ring.try_emplace(2));
    TGW_ASSERT(obj_ring.try_emplace(3));
    TGW_ASSERT_EQ(TrackedObj::live_count.load(), 3);

    TrackedObj popped(0);
    TGW_ASSERT_EQ(TrackedObj::live_count.load(), 4);
    TGW_ASSERT(obj_ring.try_pop(popped));
    TGW_ASSERT_EQ(popped.value, 1);
    TGW_ASSERT_EQ(TrackedObj::live_count.load(), 3); // popped + 2 remaining in ring
  }
  TGW_ASSERT_EQ(TrackedObj::live_count.load(), 0);
}

} // namespace

int main() {
  std::cout << "Running test_spsc_ring...\n";
  TGW_RUN_TEST(test_empty_and_full_exact_capacity);
  TGW_RUN_TEST(test_wraparound_and_cached_indices);
  TGW_RUN_TEST(test_batch_push_pop);
  TGW_RUN_TEST(test_move_only_and_destructor_cleanup);
  std::cout << "test_spsc_ring: ALL PASSED\n";
  return 0;
}
