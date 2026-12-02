// Equivalent-circuit cell (C++ port of reference/ecm.py): OCV + R0(soc) + two RC pairs + one diffusion-lag
// state + lumped thermal. The parameters are fitted to the recorded PyBaMM traces (data/ecm/<chem>.json).
//
// Definition (the header of reference/ecm.py is the complete reference). Current I is in A, positive =
// discharge, and held constant over a step (zero-order hold: the value at sample k drives k -> k+1).
//   soc[k+1] = soc[k] - I[k] * dt[k] / (3600 * Q)              fraction of the nominal capacity, NOT clamped
//   v1[k+1]  = v1[k] * a1 + R1 * (1 - a1) * I[k],  a1 = exp(-dt / (R1 * C1))     (v2 the same with R2, C2)
//   x[k+1]   = x[k] * a3 + (1 - a3) * I[k],        a3 = exp(-dt / tau_lag_s)     (diffusion lag, x[0] = 0)
//   soc_s[k] = soc[k] - K_lag_h * x[k] / Q                     surface SOC (K_lag_h = 0 switches the lag off)
//   V[k]     = OCV(soc_s[k]) - I[k] * R0(soc[k]) - v1[k] - v2[k]
//   T[k+1]   = T[k] + dt * (I[k] * (OCV(soc[k]) - V[k]) - (T[k] - T_amb) / R_th) / C_th
// OCV(100 * soc_s) comes from data_dir()/ocv_<chem>.csv as stored (NO monotone fix of OCVCurve), R0(100 * soc)
// from the 11 node table of the parameter file; both are linear interpolation clamped at the ends.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace gaia {

// Everything the cell needs. Every field is a plain value and a calibration knob: change it after loading.
struct EcmParams {
  std::string chemistry;            // "NMC", "LFP", "NCA"
  std::string parameter_set;        // PyBaMM parameter set the cell was fitted to, e.g. "Chen2020"
  double capacity_ah = 0.0;         // Ah, nominal capacity and SOC reference
  double v_min = 0.0, v_max = 0.0;  // V, cut-off voltages of the parameter set
  std::vector<double> ocv_soc_pct;  // % ascending (the OCV table, as stored)
  std::vector<double> ocv_v;        // V
  std::vector<double> r0_soc_pct;   // % nodes 0, 10, ..., 100
  std::vector<double> r0_ohm;       // ohm
  double R1 = 0.0, C1 = 0.0;        // ohm, farad
  double R2 = 0.0, C2 = 0.0;        // ohm, farad
  double K_lag_h = 0.0;             // h, size of the diffusion lag (0 = off)
  double tau_lag_s = 1.0;           // s, time constant of the diffusion lag
  std::optional<double> R_th;       // K/W, none = this parameter set has no thermal model
  std::optional<double> C_th;       // J/K, none = this parameter set has no thermal model
  double T_amb = 298.15;            // K, ambient and start temperature
  double dc_resistance_10s_50pct_mohm = 0.0;  // mOhm, datasheet-style DC resistance of the fit (10 s, 50 % SOC)

  bool has_thermal() const { return R_th.has_value() && C_th.has_value(); }
};

// data_dir()/ecm/<chemistry>.json plus data_dir()/ocv_<chemistry>.csv. The "ocv_file" entry of the json
// ("data/ocv_nmc.csv") is not used as a path, so that set_data_dir() moves both files together.
// Chemistry in any letter case. Throws std::invalid_argument for an unknown chemistry and
// std::runtime_error when a file is missing or malformed.
EcmParams load_ecm_params(const std::string& chemistry);

// numpy.interp for a scalar: linear between the nodes, the first / last value outside. xs ascending.
double ecm_interp(double x, const std::vector<double>& xs, const std::vector<double>& ys);

// The cell. The state is public so a caller can read or set it (for example a start state other than relaxed).
// simplification: resistances do not depend on temperature or on current, so the fit holds near 25 degC and
// degrades towards 2C and near empty (the numbers are in data/ecm/fit_report.json).
// simplification: the RC pairs and R0 are the same for charge and discharge.
class EcmCell {
 public:
  // soc0_pct: start SOC in % (not clamped). Relaxed start (v1 = v2 = lag = 0), temperature = t0_k or params.T_amb.
  // thermal = true on parameters without R_th / C_th throws std::invalid_argument (never a silent isothermal run).
  EcmCell(const EcmParams& params, double soc0_pct = 100.0, bool thermal = false,
          std::optional<double> t0_k = std::nullopt);

  // Terminal voltage V[k] in V of the present state while current_a (A, positive = discharge) flows.
  double voltage(double current_a) const;

  // Advance one step: current_a (A) held for dt_s (s, >= 0). Updates soc, v1, v2, lag_x and, with thermal, temp_k.
  void step(double current_a, double dt_s);

  double soc_pct() const { return 100.0 * soc; }                      // %, not clamped
  double surface_soc_pct() const;                                     // % (soc minus the lag term)
  double temperature_k() const { return temp_k; }                     // K (constant with thermal off)

  EcmParams params;
  bool thermal;
  double soc;     // fraction of the nominal capacity, not clamped
  double v1;      // V over RC pair 1
  double v2;      // V over RC pair 2
  double lag_x;   // A, filtered current of the diffusion lag
  double temp_k;  // K
};

// What ecm_simulate returns: arrays of the length of the input trace (temperature_k empty without thermal).
struct EcmTrace {
  std::vector<double> soc_pct;
  std::vector<double> voltage_v;
  std::vector<double> temperature_k;
};

// Replay a current trace (A, positive = discharge) on sample times t (s, strictly increasing), like ecm.simulate().
// Sample k gets V[k] for current[k]; the step to k+1 holds current[k]. Throws std::invalid_argument on
// different lengths, a time that does not increase, or thermal without thermal parameters.
EcmTrace ecm_simulate(const EcmParams& params, const std::vector<double>& t, const std::vector<double>& current,
                      double soc0_pct = 100.0, bool thermal = false, std::optional<double> t0_k = std::nullopt);

// Voltage error (model minus reference) in mV, like ecm.error_summary(): RMS and maximum absolute value over the
// reference SOC range 10 % to 100 % (both ends included) and over the full trace. A range without points gives NaN.
struct VoltageError {
  int points_10_100 = 0;
  int points_full = 0;
  double rms_mv_10_100 = 0.0;
  double max_mv_10_100 = 0.0;
  double rms_mv_full = 0.0;
  double max_mv_full = 0.0;
};
VoltageError voltage_error(const std::vector<double>& v_model, const std::vector<double>& v_ref,
                           const std::vector<double>& soc_ref_pct);

}  // namespace gaia
