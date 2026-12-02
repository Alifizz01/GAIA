// The SOC benchmark (C++ port of gaia/soc_benchmark.py without PyBaMM): a truth cell is driven by the pulsed load,
// its current and voltage are measured with noise and a current offset, and the three estimators of
// gaia/soc_estimation.hpp (Coulomb counting, EKF, adaptive EKF) start from a wrong SOC. Replaces soc_benchmark of
// gaia/api.py. Plain data in, plain data out: the app draws the plots itself.
//
// The truth is either the recorded PyBaMM trace (data/reference/<chem>_benchmark.csv, the fixed 2700 s profile) or
// the C++ equivalent-circuit cell driven by the same load for any duration.
//
// Conventions: current in A (positive = discharge), voltage in V, SOC in %, time in s.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "gaia/soc_estimation.hpp"

namespace gaia {

enum class TruthSource {
  RecordedPyBaMM,  // the recorded benchmark trace of the chemistry (fixed 2700 s profile)
  EcmCell          // EcmCell driven by soc_load_profile(), starting at 100 % SOC, any duration
};
std::string to_string(TruthSource source);  // "recorded PyBaMM", "ECM cell"

// What resistance the two Kalman filters assume for R0 (their R1 stays 0.03 / capacity in every mode).
enum class ResistanceMode {
  Default,    // their own guess, 0.06 / capacity_ah ohm
  Datasheet,  // dc_resistance_10s_50pct_mohm of the parameter file (data/ecm/<chem>.json), converted to ohm
  Explicit    // resistance_ohm of the request
};
std::string to_string(ResistanceMode mode);  // "default", "datasheet", "explicit"

struct SocBenchmarkRequest {
  std::string chemistry = "NMC";                         // "NMC", "LFP", "NCA"
  TruthSource truth = TruthSource::RecordedPyBaMM;
  double duration_s = 2700.0;                            // s. The recorded truth has exactly 2700 s (other values: error)
  double initial_soc_guess_pct = 80.0;                   // %, start value of every estimator (the truth starts at 100 %)
  double voltage_noise_v = 0.005;                        // V, standard deviation of the voltage noise
  double current_noise_frac = 0.02;                      // standard deviation of the current noise, fraction of capacity
  double current_offset_frac = 0.01;                     // constant current sensor offset, fraction of capacity
  std::uint64_t seed = 0;                                // seed of std::mt19937_64
  ResistanceMode resistance = ResistanceMode::Default;
  double resistance_ohm = 0.0;                           // ohm, used only with ResistanceMode::Explicit (> 0)
};

struct SocTruth {
  double capacity_ah = 0.0;        // Ah
  std::vector<double> t_s;         // s
  std::vector<double> current_a;   // A
  std::vector<double> voltage_v;   // V
  std::vector<double> soc_pct;     // %
};

struct SocMeasurements {
  std::vector<double> current_a;   // A, truth + noise + offset
  std::vector<double> voltage_v;   // V, truth + noise
};

struct SocEstimatorResult {
  SOCEstimationMethod method = SOCEstimationMethod::COULOMB_COUNTING;
  std::string name;                // "COULOMB_COUNTING", "KALMAN_FILTER", "AEKF" (the Python enum names)
  std::vector<double> soc_pct;     // % at every sample
  double rmse_after_10min_pct = 0.0;  // % SOC, root mean square error over the samples with t >= 600 s (NaN when none)
  double final_error_pct = 0.0;       // % SOC, |estimate - truth| at the last sample
};

struct SocBenchmarkResult {
  std::string chemistry;           // upper case
  double capacity_ah = 0.0;        // Ah
  TruthSource truth_source = TruthSource::RecordedPyBaMM;
  ResistanceMode resistance = ResistanceMode::Default;
  double kalman_r0_ohm = 0.0;      // ohm, the R0 the Kalman filters assumed
  double settle_time_s = 600.0;    // s, the window left out of the RMSE
  SocTruth truth;
  SocMeasurements measurements;
  std::array<SocEstimatorResult, 3> estimators;  // order: COULOMB_COUNTING, KALMAN_FILTER, AEKF

  const SocEstimatorResult& estimator(SOCEstimationMethod method) const { return estimators[static_cast<std::size_t>(method)]; }
};

// gaia.soc_benchmark.load_profile: bursts of 1C 120 s, rest 60 s, 2C 90 s, 0.5C 60 s, rest 45 s, 1.5C 75 s,
// repeated every 450 s. Returns (t, current) with t = 0, dt, 2 dt, ... below duration_s.
std::pair<std::vector<double>, std::vector<double>> soc_load_profile(double capacity_ah, double duration_s = 3600.0,
                                                                     double dt_s = 1.0);

// The truth of the request: the recorded trace or the ECM cell on soc_load_profile (start 100 %, isothermal).
// std::invalid_argument for a bad request, std::runtime_error when the recorded files are missing or inconsistent.
SocTruth soc_truth(const SocBenchmarkRequest& request);

// current + N(0, current_noise_frac * capacity) + current_offset_frac * capacity and voltage + N(0, voltage_noise_v).
// Noise: std::mt19937_64(seed) and std::normal_distribution, all current samples first, then all voltage samples
// (the order of the Python). It cannot equal NumPy's default_rng(seed) sequence: the generators differ, so a C++
// result with seed 0 is another noise realisation than the recorded seed 0 measurements.
SocMeasurements make_measurements(const std::vector<double>& truth_current_a, const std::vector<double>& truth_voltage_v,
                                  double capacity_ah, const SocBenchmarkRequest& request);

// truth + generated noise + the three estimators + RMSE and final error, computed like run_benchmark.
SocBenchmarkResult run_soc_benchmark(const SocBenchmarkRequest& request);

// The same with ready-made measurements (no noise is generated; seed and the noise fields of the request are ignored).
// This is what the exactness test uses with the measurements recorded in data/reference/<chem>_benchmark.csv.
// std::invalid_argument when the arrays differ in length.
SocBenchmarkResult run_soc_benchmark_measured(const SocBenchmarkRequest& request, const SocTruth& truth,
                                              const SocMeasurements& measurements);

}  // namespace gaia
