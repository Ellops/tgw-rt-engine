#include "tgw/dsp_filter.hpp"

#include <algorithm>
#include <cmath>

namespace tgw {

DspFilter::DspFilter(DspConfig cfg) noexcept : cfg_(cfg) {
  cfg_.ema_alpha = std::clamp(cfg_.ema_alpha, 0.01f, 1.0f);
  if (cfg_.warmup_samples < 2) {
    cfg_.warmup_samples = 2;
  }
}

void DspFilter::reset() noexcept {
  initialized_ = false;
  ema_temp_ = 0.0f;
  ema_current_ = 0.0f;
  vib_sq_window_.fill(0.0f);
  rms_pos_ = 0;
  rms_filled_ = 0;
  vib_sq_sum_ = 0.0;
  count_ = 0;
  welford_mean_ = 0.0;
  welford_m2_ = 0.0;
}

FilteredResult DspFilter::process(const RawSensorSample& raw) noexcept {
  FilteredResult out{};
  out.flags = raw.base_flags;

  if (!std::isfinite(raw.temperature_c) || !std::isfinite(raw.current_a) ||
      !std::isfinite(raw.vibration_g)) {
    out.flags |= kFlagFault;
    out.anomaly_detected = true;
    out.sample = TelemetrySample{
        .temperature_c = initialized_ ? ema_temp_ : 0.0f,
        .current_a = initialized_ ? ema_current_ : 0.0f,
        .vibration_g = 0.0f,
        .battery_mv = raw.battery_mv,
        .rssi_dbm = raw.rssi_dbm,
    };
    if (raw.battery_mv < cfg_.min_battery_mv) {
      out.flags |= kFlagLowBattery;
    }
    return out;
  }

  // 1. EMA smoothing for temperature and current.
  if (!initialized_) {
    ema_temp_ = raw.temperature_c;
    ema_current_ = raw.current_a;
    initialized_ = true;
  } else {
    const float a = cfg_.ema_alpha;
    ema_temp_ = a * raw.temperature_c + (1.0f - a) * ema_temp_;
    ema_current_ = a * raw.current_a + (1.0f - a) * ema_current_;
  }

  // 2. O(1) circular sliding RMS for vibration magnitude.
  const float vib_sq = raw.vibration_g * raw.vibration_g;
  if (rms_filled_ < kRmsWindow) {
    vib_sq_window_[rms_pos_] = vib_sq;
    vib_sq_sum_ += static_cast<double>(vib_sq);
    ++rms_filled_;
  } else {
    vib_sq_sum_ -= static_cast<double>(vib_sq_window_[rms_pos_]);
    vib_sq_window_[rms_pos_] = vib_sq;
    vib_sq_sum_ += static_cast<double>(vib_sq);
    if (vib_sq_sum_ < 0.0) {
      vib_sq_sum_ = 0.0;
    }
  }
  rms_pos_ = (rms_pos_ + 1) % kRmsWindow;

  const auto rms = static_cast<float>(
      std::sqrt(vib_sq_sum_ / static_cast<double>(rms_filled_)));

  // 3. Evaluate z-score against prior Welford baseline before updating stats.
  float z_score = 0.0f;
  bool z_anomaly = false;
  const double abs_vib = static_cast<double>(std::fabs(raw.vibration_g));

  if (count_ >= cfg_.warmup_samples) {
    const double variance = welford_m2_ / static_cast<double>(count_ - 1);
    const double stddev = std::max(std::sqrt(variance), 1e-4);
    const double z = std::fabs(abs_vib - welford_mean_) / stddev;
    z_score = static_cast<float>(z);
    if (z_score > cfg_.z_score_threshold) {
      z_anomaly = true;
    }
  }

  // Update Welford baseline only on non-anomalous samples so large fault spikes
  // do not mask subsequent anomalous frames.
  if (!z_anomaly) {
    ++count_;
    const double delta = abs_vib - welford_mean_;
    welford_mean_ += delta / static_cast<double>(count_);
    const double delta2 = abs_vib - welford_mean_;
    welford_m2_ += delta * delta2;
  }

  // 4. Threshold & fault evaluation.
  const bool threshold_fault =
      (ema_temp_ > cfg_.max_temp_c) || (ema_current_ > cfg_.max_current_a) ||
      (rms > cfg_.max_vib_rms_g) || z_anomaly;

  if (threshold_fault) {
    out.flags |= kFlagFault;
  }
  if (raw.battery_mv < cfg_.min_battery_mv) {
    out.flags |= kFlagLowBattery;
  }

  out.vibration_rms_g = rms;
  out.vibration_z_score = z_score;
  out.anomaly_detected = threshold_fault;
  out.sample = TelemetrySample{
      .temperature_c = ema_temp_,
      .current_a = ema_current_,
      .vibration_g = rms,
      .battery_mv = raw.battery_mv,
      .rssi_dbm = raw.rssi_dbm,
  };
  return out;
}

} // namespace tgw
