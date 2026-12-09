#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace tgw {

/// Generates the 256-entry CRC-16/CCITT-FALSE lookup table at compile time.
consteval std::array<std::uint16_t, 256> make_crc16_table() noexcept {
  std::array<std::uint16_t, 256> table{};
  for (std::size_t i = 0; i < 256; ++i) {
    unsigned int crc = static_cast<unsigned int>(i) << 8U;
    for (int bit = 0; bit < 8; ++bit) {
      if ((crc & 0x8000U) != 0U) {
        crc = ((crc << 1U) ^ 0x1021U) & 0xFFFFU;
      } else {
        crc = (crc << 1U) & 0xFFFFU;
      }
    }
    table[i] = static_cast<std::uint16_t>(crc);
  }
  return table;
}

inline constexpr std::array<std::uint16_t, 256> kCrc16Table = make_crc16_table();

/// Computes CRC-16/CCITT-FALSE (poly = 0x1021, init = 0xFFFF) over `data`.
[[nodiscard]] constexpr std::uint16_t crc16_ccitt(
    std::span<const std::uint8_t> data) noexcept {
  unsigned int crc = 0xFFFFU;
  for (const std::uint8_t byte : data) {
    const auto idx =
        static_cast<std::size_t>(((crc >> 8U) ^ static_cast<unsigned int>(byte)) & 0xFFU);
    crc = ((crc << 8U) ^ static_cast<unsigned int>(kCrc16Table[idx])) & 0xFFFFU;
  }
  return static_cast<std::uint16_t>(crc);
}

namespace detail {
consteval std::uint16_t check_crc16_vector() noexcept {
  constexpr std::array<std::uint8_t, 9> kVec{'1', '2', '3', '4', '5',
                                             '6', '7', '8', '9'};
  return crc16_ccitt(kVec);
}
} // namespace detail

static_assert(detail::check_crc16_vector() == 0x29B1U,
              "CRC-16/CCITT-FALSE check value for \"123456789\" must be 0x29B1");

} // namespace tgw
