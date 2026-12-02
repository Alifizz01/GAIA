#include "gaia/soc_benchmark.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <random>
#include <stdexcept>

#include "gaia/ecm_cell.hpp"
#include "gaia/numeric.hpp"
#include "gaia/ocv.hpp"
#include "gaia/reference_data.hpp"

namespace gaia {

std::string to_string(TruthSource source) { return source == TruthSource::RecordedPyBaMM ? "recorded PyBaMM" : "ECM cell"; }

std::string to_string(ResistanceMode mode) {
  switch (mode) {
    case ResistanceMode::Default: return "default";
    case ResistanceMode::Datasheet: return "datasheet";
    case ResistanceMode::Explicit: return "explicit";
  }
  return "";
}

static std::string upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
  return s;
}

static void validate(const SocBenchmarkRequest& r) {
  const std::string chem = upper(r.chemistry);
  if (std::find(CHEMISTRIES.begin(), CHEMISTRIES.end(), chem) == CHEMISTRIES.end())
    throw std::invalid_argument("unknown chemistry '" + r.chemistry + "': available ['NMC', 'LFP', 'NCA']");
  if (!std::isfinite(r.duration_s) || !(r.duration_s > 0.0)) throw std::invalid_argument("duration_s must be positive");
  if (!std::isfinite(r.initial_soc_guess_pct)) throw std::invalid_argument("initial_soc_guess_pct must be finite");
  if (!std::isfinite(r.voltage_noise_v) || r.voltage_noise_v < 0.0) throw std::invalid_argument("voltage_noise_v must be >= 0");
  if (!std::isfinite(r.current_noise_frac) || r.current_noise_frac < 0.0)
    throw std::invalid_argument("current_noise_frac must be >= 0");
  if (!std::isfinite(r.current_offset_frac)) throw std::invalid_argument("current_offset_frac must be finite");
  if (r.resistance == ResistanceMode::Explicit && !(std::isfinite(r.resistance_ohm) && r.resistance_ohm > 0.0))
    throw std::invalid_argument("resistance_ohm must be a positive number in ResistanceMode::Explicit");
}

std::pair<std::vector<double>, std::vector<double>> soc_load_profile(double capacity_ah, double duration_s, double dt_s) {
  if (!(dt_s > 0.0) || !(duration_s > 0.0)) throw std::invalid_argument("soc_load_profile: duration_s and dt_s must be positive");
  static const double pattern[6][2] = {{120, 1.0}, {60, 0.0}, {90, 2.0}, {60, 0.5}, {45, 0.0}, {75, 1.5}};  // s, C-rate
  double period = 0.0;
  for (const auto& p : pattern) period += p[0];
  const std::size_t n = static_cast<std::size_t>(std::ceil(duration_s / dt_s));  // numpy.arange(0, duration, dt)
  std::vector<double> t(n), current(n, 0.0);
  for (std::size_t k = 0; k < n; ++k) {
    t[k] = static_cast<double>(k) * dt_s;
    double x = py_mod(t[k], period);
    for (const auto& p : pattern) {
      if (x < p[0]) {
        current[k] = p[1] * capacity_ah;
        break;
      }
      x -= p[0];
    }
  }
  return {t, current};
}

SocTruth soc_truth(const SocBenchmarkRequest& r) {
  validate(r);
  SocTruth truth;
  if (r.truth == TruthSource::RecordedPyBaMM) {
    const ReferenceManifest m = load_reference_manifest();
    if (std::fabs(r.duration_s - m.benchmark_duration_s) > 1e-9)
      throw std::invalid_argument("the recorded PyBaMM truth has a fixed " + std::to_string(m.benchmark_duration_s) +
                                  " s profile, use TruthSource::EcmCell for another duration");
    const ReferenceTrace t = load_reference_trace(r.chemistry, "benchmark");
    truth.capacity_ah = t.info.capacity_ah;
    truth.t_s = t.t_s;
    truth.current_a = t.current_a;
    truth.voltage_v = t.voltage_v;
    truth.soc_pct = t.soc_pct;
  } else {
    const EcmParams p = load_ecm_params(r.chemistry);
    truth.capacity_ah = p.capacity_ah;
    auto [t, current] = soc_load_profile(p.capacity_ah, r.duration_s);
    const EcmTrace out = ecm_simulate(p, t, current, 100.0, false);
    truth.t_s = std::move(t);
    truth.current_a = std::move(current);
    truth.voltage_v = out.voltage_v;
    truth.soc_pct = out.soc_pct;
  }
  return truth;
}

SocMeasurements make_measurements(const std::vector<double>& truth_current_a, const std::vector<double>& truth_voltage_v,
                                  double capacity_ah, const SocBenchmarkRequest& r) {
  if (truth_current_a.size() != truth_voltage_v.size()) throw std::invalid_argument("make_measurements: arrays differ in length");
  const std::size_t n = truth_current_a.size();
  std::mt19937_64 rng(r.seed);
  std::normal_distribution<double> z(0.0, 1.0);  // N(0,1) scaled by the sigma, so a sigma of 0 is allowed
  SocMeasurements m;
  m.current_a.resize(n);
  m.voltage_v.resize(n);
  for (std::size_t k = 0; k < n; ++k)
    m.current_a[k] = truth_current_a[k] + r.current_noise_frac * capacity_ah * z(rng) + r.current_offset_frac * capacity_ah;
  for (std::size_t k = 0; k < n; ++k) m.voltage_v[k] = truth_voltage_v[k] + r.voltage_noise_v * z(rng);
  return m;
}

SocBenchmarkResult run_soc_benchmark_measured(const SocBenchmarkRequest& r, const SocTruth& truth,
                                              const SocMeasurements& meas) {
  validate(r);
  const std::size_t n = truth.t_s.size();
  if (truth.current_a.size() != n || truth.voltage_v.size() != n || truth.soc_pct.size() != n ||
      meas.current_a.size() != n || meas.voltage_v.size() != n)
    throw std::invalid_argument("run_soc_benchmark_measured: the truth and measurement arrays differ in length");
  if (n == 0) throw std::invalid_argument("run_soc_benchmark_measured: no samples");

  SocBenchmarkResult res;
  res.chemistry = upper(r.chemistry);
  res.capacity_ah = truth.capacity_ah;
  res.truth_source = r.truth;
  res.resistance = r.resistance;
  res.truth = truth;
  res.measurements = meas;

  SOCModel model;
  model.chemistry = res.chemistry;
  res.kalman_r0_ohm = 0.06 / truth.capacity_ah;  // the Kalman filters' own guess
  if (r.resistance == ResistanceMode::Datasheet) {
    res.kalman_r0_ohm = load_ecm_params(r.chemistry).dc_resistance_10s_50pct_mohm / 1000.0;
    model.r0 = res.kalman_r0_ohm;
  } else if (r.resistance == ResistanceMode::Explicit) {
    res.kalman_r0_ohm = r.resistance_ohm;
    model.r0 = r.resistance_ohm;
  }

  const SOCEstimationMethod methods[3] = {SOCEstimationMethod::COULOMB_COUNTING, SOCEstimationMethod::KALMAN_FILTER,
                                          SOCEstimationMethod::AEKF};
  const char* names[3] = {"COULOMB_COUNTING", "KALMAN_FILTER", "AEKF"};
  for (int m = 0; m < 3; ++m) {
    SOCEstimator est(methods[m], truth.capacity_ah, r.initial_soc_guess_pct, model);
    SocEstimatorResult& out = res.estimators[static_cast<std::size_t>(m)];
    out.method = methods[m];
    out.name = names[m];
    out.soc_pct.resize(n);
    for (std::size_t k = 0; k < n; ++k) {
      const double dt = truth.t_s[k] - (k == 0 ? 0.0 : truth.t_s[k - 1]);  // numpy.diff(t, prepend=0)
      out.soc_pct[k] = methods[m] == SOCEstimationMethod::COULOMB_COUNTING
                           ? est.update(meas.current_a[k], std::nullopt, dt)
                           : est.update(meas.current_a[k], meas.voltage_v[k], dt);
    }
    std::vector<double> sq;
    for (std::size_t k = 0; k < n; ++k)
      if (truth.t_s[k] >= res.settle_time_s) {
        const double d = out.soc_pct[k] - truth.soc_pct[k];
        sq.push_back(d * d);
      }
    out.rmse_after_10min_pct = std::sqrt(np_mean(sq));  // NaN when no sample is that late
    out.final_error_pct = std::fabs(out.soc_pct[n - 1] - truth.soc_pct[n - 1]);
  }
  return res;
}

SocBenchmarkResult run_soc_benchmark(const SocBenchmarkRequest& r) {
  const SocTruth truth = soc_truth(r);
  const SocMeasurements meas = make_measurements(truth.current_a, truth.voltage_v, truth.capacity_ah, r);
  return run_soc_benchmark_measured(r, truth, meas);
}

}  // namespace gaia
