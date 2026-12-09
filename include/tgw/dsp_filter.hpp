#pragma once

#include "tgw/wire_codec.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace tgw {

struct RawSensorSample {
  std::uint32_t device_uid{0U};
  std::uint32_t sequence{0U};
  std::uint64_t timestamp_ms{0U};
  std::uint64_t enqueue_ns{0U};
  float temperature_c{0.0f};
  float current_a{0.0f};
  float vibration_g{0.0f};
  std::uint16_t battery_mv{3700U};
  std::int16_t rssi_dbm{-58};
  std::uint8_t base_flags{kFlagCalibrated};
};

struct DspConfig {
  float ema_alpha{0.25f};
  float max_temp_c{75.0f};
  float max_current_a{15.0f};
  float max_vib_rms_g{2.0f};
  float z_score_threshold{3.5f};
  std::uint16_t min_battery_mv{3300U};
  std::size_t warmup_samples{8};
};

struct FilteredResult {
  TelemetrySample sample{};
  std::uint8_t flags{0U};
  float vibration_rms_g{0.0f};
  float vibration_z_score{0.0f};
  bool anomaly_detected{false};
};

/// Zero-heap deterministic DSP & anomaly filter combining:
/// - Exponential Moving Average (EMA) on temperature & motor current
/// - 16-sample circular sliding RMS on vibration
/// - Online Welford mean/variance z-score spike detection
class DspFilter {
public:
  static constexpr std::size_t kRmsWindow = 16;

  explicit DspFilter(DspConfig cfg = {}) noexcept;

  void reset() noexcept;

  [[nodiscard]] FilteredResult process(const RawSensorSample& raw) noexcept;

  [[nodiscard]] const DspConfig& config() const noexcept { return cfg_; }
  [[nodiscard]] std::size_t samples_processed() const noexcept { return count_; }

private:
  DspConfig cfg_{};
  bool initialized_{false};
  float ema_temp_{0.0f};
  float ema_current_{0.0f};

  std::array<float, kRmsWindow> vib_sq_window_{};
  std::size_t rms_pos_{0};
  std::size_t rms_filled_{0};
  double vib_sq_sum_{0.0};

  std::size_t count_{0};
  double welford_mean_{0.0};
  double welford_m2_{0.0};
};

} // namespace tgw
