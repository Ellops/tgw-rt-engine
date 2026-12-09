#pragma once

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

namespace tgw {

/// Wait-free / lock-free single-producer single-consumer (SPSC) ring buffer.
///
/// Key design properties:
/// - Zero dynamic allocations after construction (inline aligned storage).
/// - Producer and consumer indices live on separate 64-byte cache lines to
///   eliminate false sharing under concurrent access.
/// - Producer and consumer cache the remote index locally, issuing an acquire
///   load only when the local cached view appears full/empty.
/// - Supports full `Capacity` usable slots (power-of-two masking over monotonic
///   indices).
template <typename T, std::size_t Capacity>
  requires(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0 &&
           std::is_nothrow_destructible_v<T>)
class SpscRing {
  static_assert(std::atomic<std::size_t>::is_always_lock_free,
                "SpscRing requires lock-free std::size_t atomics");

public:
  static constexpr std::size_t kCacheLineSize = 64;
  static constexpr std::size_t kMask = Capacity - 1;

  SpscRing() noexcept = default;

  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;
  SpscRing(SpscRing&&) = delete;
  SpscRing& operator=(SpscRing&&) = delete;

  ~SpscRing() noexcept {
    const std::size_t r = read_idx_.load(std::memory_order_relaxed);
    const std::size_t w = write_idx_.load(std::memory_order_relaxed);
    for (std::size_t i = r; i != w; ++i) {
      std::destroy_at(slot_ptr(i & kMask));
    }
  }

  [[nodiscard]] static constexpr std::size_t capacity() noexcept {
    return Capacity;
  }

  /// Producer-only: constructs an element in-place if space is available.
  template <typename... Args>
    requires std::constructible_from<T, Args...>
  [[nodiscard]] bool try_emplace(Args&&... args) noexcept(
      std::is_nothrow_constructible_v<T, Args...>) {
    const std::size_t w = write_idx_.load(std::memory_order_relaxed);
    if (w - cached_read_idx_ == Capacity) {
      cached_read_idx_ = read_idx_.load(std::memory_order_acquire);
      if (w - cached_read_idx_ == Capacity) {
        return false;
      }
    }

    std::construct_at(slot_ptr(w & kMask), std::forward<Args>(args)...);
    write_idx_.store(w + 1, std::memory_order_release);
    return true;
  }

  /// Producer-only: pushes a copy of `value`.
  [[nodiscard]] bool try_push(const T& value) noexcept(
      std::is_nothrow_copy_constructible_v<T>) {
    return try_emplace(value);
  }

  /// Producer-only: pushes `value` by move.
  [[nodiscard]] bool try_push(T&& value) noexcept(
      std::is_nothrow_move_constructible_v<T>) {
    return try_emplace(std::move(value));
  }

  /// Producer-only: pushes up to `items.size()` elements with a single release store.
  [[nodiscard]] std::size_t try_push_batch(std::span<const T> items) noexcept(
      std::is_nothrow_copy_constructible_v<T>) {
    if (items.empty()) {
      return 0;
    }

    const std::size_t w = write_idx_.load(std::memory_order_relaxed);
    std::size_t avail = Capacity - (w - cached_read_idx_);
    if (avail == 0) {
      cached_read_idx_ = read_idx_.load(std::memory_order_acquire);
      avail = Capacity - (w - cached_read_idx_);
      if (avail == 0) {
        return 0;
      }
    }

    const std::size_t count = std::min(avail, items.size());
    for (std::size_t i = 0; i < count; ++i) {
      std::construct_at(slot_ptr((w + i) & kMask), items[i]);
    }
    write_idx_.store(w + count, std::memory_order_release);
    return count;
  }

  /// Consumer-only: pops one element into `out` if non-empty.
  [[nodiscard]] bool try_pop(T& out) noexcept(
      std::is_nothrow_move_assignable_v<T>) {
    const std::size_t r = read_idx_.load(std::memory_order_relaxed);
    if (r == cached_write_idx_) {
      cached_write_idx_ = write_idx_.load(std::memory_order_acquire);
      if (r == cached_write_idx_) {
        return false;
      }
    }

    T* elem = slot_ptr(r & kMask);
    out = std::move(*elem);
    std::destroy_at(elem);
    read_idx_.store(r + 1, std::memory_order_release);
    return true;
  }

  /// Consumer-only: pops up to `out.size()` elements with a single release store.
  [[nodiscard]] std::size_t try_pop_batch(std::span<T> out) noexcept(
      std::is_nothrow_move_assignable_v<T>) {
    if (out.empty()) {
      return 0;
    }

    const std::size_t r = read_idx_.load(std::memory_order_relaxed);
    std::size_t avail = cached_write_idx_ - r;
    if (avail == 0) {
      cached_write_idx_ = write_idx_.load(std::memory_order_acquire);
      avail = cached_write_idx_ - r;
      if (avail == 0) {
        return 0;
      }
    }

    const std::size_t count = std::min(avail, out.size());
    for (std::size_t i = 0; i < count; ++i) {
      T* elem = slot_ptr((r + i) & kMask);
      out[i] = std::move(*elem);
      std::destroy_at(elem);
    }
    read_idx_.store(r + count, std::memory_order_release);
    return count;
  }

  /// Approximate current occupancy (safe for monitoring from either side).
  [[nodiscard]] std::size_t size_approx() const noexcept {
    const std::size_t w = write_idx_.load(std::memory_order_acquire);
    const std::size_t r = read_idx_.load(std::memory_order_acquire);
    return w - r;
  }

  [[nodiscard]] bool empty_approx() const noexcept {
    return size_approx() == 0;
  }

private:
  [[nodiscard]] T* slot_ptr(std::size_t idx) noexcept {
    return std::launder(reinterpret_cast<T*>(storage_ + idx * sizeof(T)));
  }

  alignas(kCacheLineSize) std::atomic<std::size_t> write_idx_{0};
  std::size_t cached_read_idx_{0};

  alignas(kCacheLineSize) std::atomic<std::size_t> read_idx_{0};
  std::size_t cached_write_idx_{0};

  alignas(kCacheLineSize) alignas(T) std::byte storage_[Capacity * sizeof(T)];
};

} // namespace tgw
