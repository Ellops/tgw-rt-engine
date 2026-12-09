#include "tgw/dsp_filter.hpp"
#include "test_harness.hpp"

#include <iostream>
#include <limits>

namespace {

void test_ema_and_steady_rms() {
  tgw::DspFilter filter(tgw::DspConfig{
      .ema_alpha = 0.5f,
      .max_temp_c = 80.0f,
      .max_current_a = 15.0f,
      .max_vib_rms_g = 2.0f,
      .z_score_threshold = 4.0f,
      .min_battery_mv = 3300U,
      .warmup_samples = 6,
  });

  tgw::RawSensorSample s{};
  s.temperature_c = 40.0f;
  s.current_a = 4.0f;
  s.vibration_g = 0.5f;
  s.battery_mv = 3700U;

  const auto r1 = filter.process(s);
  TGW_ASSERT_NEAR(r1.sample.temperature_c, 40.0f, 1e-4);
  TGW_ASSERT_NEAR(r1.vibration_rms_g, 0.5f, 1e-4);
  TGW_ASSERT(!r1.anomaly_detected);

  // Step input on temperature: 40 -> 60 with alpha=0.5 should yield 50.0C.
  s.temperature_c = 60.0f;
  s.vibration_g = -0.5f; // Alternating +/-0.5g has exact RMS = 0.5g.
  const auto r2 = filter.process(s);
  TGW_ASSERT_NEAR(r2.sample.temperature_c, 50.0f, 1e-4);
  TGW_ASSERT_NEAR(r2.vibration_rms_g, 0.5f, 1e-4);
  TGW_ASSERT(!r2.anomaly_detected);
}

void test_welford_zscore_spike_detection() {
  tgw::DspFilter filter(tgw::DspConfig{
      .ema_alpha = 0.25f,
      .max_temp_c = 90.0f,
      .max_current_a = 20.0f,
      .max_vib_rms_g = 5.0f, // High RMS cap so z-score triggers independently.
      .z_score_threshold = 3.5f,
      .min_battery_mv = 3300U,
      .warmup_samples = 8,
  });

  // Feed 16 steady baseline vibration samples around 0.25g +/- 0.01g.
  for (int i = 0; i < 16; ++i) {
    tgw::RawSensorSample s{};
    s.sequence = static_cast<std::uint32_t>(i + 1);
    s.temperature_c = 42.0f;
    s.current_a = 3.0f;
    s.vibration_g = (i % 2 == 0) ? 0.24f : 0.26f;
    const auto r = filter.process(s);
    TGW_ASSERT(!r.anomaly_detected);
  }

  // Sudden vibration spike to 1.25g must trigger z-score fault.
  tgw::RawSensorSample spike{};
  spike.sequence = 17;
  spike.temperature_c = 42.0f;
  spike.current_a = 3.0f;
  spike.vibration_g = 1.25f;
  const auto r_spike = filter.process(spike);
  TGW_ASSERT(r_spike.anomaly_detected);
  TGW_ASSERT((r_spike.flags & tgw::kFlagFault) != 0U);
  TGW_ASSERT(r_spike.vibration_z_score > 3.5f);

  // Returning to baseline should immediately clear anomaly without poisoned stats.
  tgw::RawSensorSample normal{};
  normal.sequence = 18;
  normal.temperature_c = 42.0f;
  normal.current_a = 3.0f;
  normal.vibration_g = 0.25f;
  const auto r_normal = filter.process(normal);
  TGW_ASSERT(!r_normal.anomaly_detected);
}

void test_threshold_low_battery_and_nan_safety() {
  tgw::DspFilter filter;

  tgw::RawSensorSample low_batt{};
  low_batt.temperature_c = 40.0f;
  low_batt.current_a = 2.0f;
  low_batt.vibration_g = 0.2f;
  low_batt.battery_mv = 3100U;
  const auto r_batt = filter.process(low_batt);
  TGW_ASSERT((r_batt.flags & tgw::kFlagLowBattery) != 0U);
  TGW_ASSERT(!r_batt.anomaly_detected);

  tgw::RawSensorSample bad_nan{};
  bad_nan.temperature_c = std::numeric_limits<float>::quiet_NaN();
  bad_nan.current_a = 2.0f;
  bad_nan.vibration_g = 0.2f;
  const auto r_nan = filter.process(bad_nan);
  TGW_ASSERT(r_nan.anomaly_detected);
  TGW_ASSERT((r_nan.flags & tgw::kFlagFault) != 0U);

  // Ensure NaN did not poison filter state for subsequent valid samples.
  tgw::RawSensorSample good{};
  good.temperature_c = 42.0f;
  good.current_a = 2.0f;
  good.vibration_g = 0.2f;
  const auto r_good = filter.process(good);
  TGW_ASSERT(!r_good.anomaly_detected);
  TGW_ASSERT_NEAR(r_good.sample.temperature_c, 40.5f, 1e-4);
}

} // namespace

int main() {
  std::cout << "Running test_dsp_filter...\n";
  TGW_RUN_TEST(test_ema_and_steady_rms);
  TGW_RUN_TEST(test_welford_zscore_spike_detection);
  TGW_RUN_TEST(test_threshold_low_battery_and_nan_safety);
  std::cout << "test_dsp_filter: ALL PASSED\n";
  return 0;
}
