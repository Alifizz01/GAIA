// The recorded reference traces: PyBaMM runs and the prototype's own ECM output, as CSV files in
// data_dir()/reference with their list in data_dir()/reference/manifest.json (written by reference/make_reference.py
// and reference/fit_ecm.py). Nothing here is cached, so set_data_dir() takes effect on the next call.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace gaia {

// One entry of "files" (PyBaMM traces) or "ecm_files" (prototype output) of manifest.json.
struct ReferenceFile {
  std::string file;                    // e.g. "nmc_cc_1C_iso.csv"
  std::string name;                    // file name without "<chem>_" and ".csv", e.g. "cc_1C_iso", "benchmark"
  int rows = 0;                        // rows the CSV must have
  std::vector<std::string> columns;    // header the CSV must have
  std::string chemistry;               // "NMC", "LFP", "NCA"
  std::string parameter_set;           // PyBaMM parameter set
  double capacity_ah = 0.0;            // Ah
  std::string trace;                   // "a" CC discharge, "b" thermal, "c" DFN, "d" pulse, "e" charge, "f" benchmark, "ecm"
  std::string model;                   // "SPMe", "DFN" or "ECM prototype (reference/ecm.py)"
  std::optional<double> c_rate;        // positive = discharge, negative = charge (none for pulse, benchmark, ecm)
  std::string thermal;                 // "isothermal" or "lumped" ("" for the ecm files)
  std::string description;
};

struct ReferenceManifest {
  double t_init_k = 298.15;                                       // K, start and ambient temperature of the recordings
  std::map<std::string, std::pair<double, double>> cutoffs_v;     // chemistry -> (v_min, v_max) in V
  double benchmark_duration_s = 2700.0;                           // s
  double benchmark_initial_soc_guess_pct = 80.0;                  // %
  double benchmark_voltage_noise_v = 0.005;                       // V
  double benchmark_current_noise_frac = 0.02;                     // of capacity
  double benchmark_current_offset_frac = 0.01;                    // of capacity
  // "benchmark_rmse_after_10min_pct": chemistry -> {"COULOMB_COUNTING", "KALMAN_FILTER", "AEKF"} -> % SOC
  std::map<std::string, std::map<std::string, double>> benchmark_rmse_after_10min_pct;
  std::vector<ReferenceFile> files;      // PyBaMM traces
  std::vector<ReferenceFile> ecm_files;  // prototype output (<chem>_ecm_1c.csv, <chem>_ecm_benchmark.csv)
};

// A loaded CSV. Columns the file does not have stay empty.
struct ReferenceTrace {
  ReferenceFile info;
  std::vector<double> t_s;             // s
  std::vector<double> current_a;       // A, positive = discharge
  std::vector<double> voltage_v;       // V
  std::vector<double> soc_pct;         // %
  std::vector<double> temperature_k;   // K (not in the ecm files)
  std::vector<double> meas_current_a;  // A  (benchmark files only: noisy measurement, seed 0)
  std::vector<double> meas_voltage_v;  // V  (benchmark files only)
  std::vector<double> est_cc_pct;      // %  (benchmark files only: Python Coulomb counting)
  std::vector<double> est_ekf_pct;     // %  (benchmark files only: Python EKF)
  std::vector<double> est_aekf_pct;    // %  (benchmark files only: Python adaptive EKF)
};

// Throws std::runtime_error if manifest.json is missing or malformed.
ReferenceManifest load_reference_manifest();

// Names of the PyBaMM traces of a chemistry in manifest order, e.g. "cc_0p5C_iso", ..., "charge_0p5C", "benchmark".
// The prototype's files are "ecm_1c" and "ecm_benchmark" (not listed here, but accepted by load_reference_trace).
std::vector<std::string> reference_trace_names(const std::string& chemistry);

// Chemistry in any letter case, name as in ReferenceFile::name. Throws std::invalid_argument for a name the manifest
// does not list, std::runtime_error when the file is missing, has other columns than the manifest, or its row count
// differs from the manifest.
ReferenceTrace load_reference_trace(const std::string& chemistry, const std::string& name);
ReferenceTrace load_reference_trace(const ReferenceFile& entry);

}  // namespace gaia
