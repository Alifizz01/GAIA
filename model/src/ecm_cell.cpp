#include "gaia/ecm_cell.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "gaia/data_dir.hpp"
#include "gaia/ocv.hpp"

namespace gaia {

// ---------------------------------------------------------------- lookups
double ecm_interp(double x, const std::vector<double>& xs, const std::vector<double>& ys) {
  const std::size_t n = xs.size();
  if (x != x) return x;
  if (n == 1) return ys[0];
  if (x > xs[n - 1]) return ys[n - 1];
  if (x < xs[0]) return ys[0];
  const std::size_t j = static_cast<std::size_t>(std::upper_bound(xs.begin(), xs.end(), x) - xs.begin()) - 1;
  if (j == n - 1) return ys[n - 1];
  if (xs[j] == x) return ys[j];
  const double slope = (ys[j + 1] - ys[j]) / (xs[j + 1] - xs[j]);
  return slope * (x - xs[j]) + ys[j];
}

// ---------------------------------------------------------------- parameter loader
static std::string change_case(std::string s, bool to_upper) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [to_upper](unsigned char c) { return to_upper ? std::toupper(c) : std::tolower(c); });
  return s;
}

// numpy.loadtxt(path, delimiter=",", skiprows=1) for the two column OCV table. ocv.cpp has the same reader but
// keeps it private, and this cell needs the table without the monotone fix.
static void read_ocv_table(const std::string& path, std::vector<double>& soc, std::vector<double>& volt) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open OCV table " + path);
  std::string line;
  bool header = true;
  while (std::getline(f, line)) {
    if (header) {
      header = false;
      continue;
    }
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (line.empty()) continue;
    const std::size_t comma = line.find(',');
    if (comma == std::string::npos) throw std::runtime_error("bad row in " + path + ": " + line);
    soc.push_back(std::strtod(line.substr(0, comma).c_str(), nullptr));
    volt.push_back(std::strtod(line.substr(comma + 1).c_str(), nullptr));
  }
  if (soc.size() < 2) throw std::runtime_error("OCV table " + path + " has fewer than 2 rows");
}

static void need(bool ok, const std::string& path, const std::string& what) {
  if (!ok) throw std::runtime_error("bad parameter file " + path + ": " + what);
}

EcmParams load_ecm_params(const std::string& chemistry) {
  const std::string up = change_case(chemistry, true);
  if (std::find(CHEMISTRIES.begin(), CHEMISTRIES.end(), up) == CHEMISTRIES.end())
    throw std::invalid_argument("unknown chemistry '" + chemistry + "': available ['NMC', 'LFP', 'NCA']");
  const std::string lo = change_case(chemistry, false);
  const std::string path = data_path("ecm/" + lo + ".json");
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open parameter file " + path);

  nlohmann::json j;
  EcmParams p;
  try {
    j = nlohmann::json::parse(f);
    p.chemistry = j.at("chemistry").get<std::string>();
    p.parameter_set = j.at("parameter_set").get<std::string>();
    p.capacity_ah = j.at("capacity_ah").get<double>();
    p.v_min = j.at("v_min").get<double>();
    p.v_max = j.at("v_max").get<double>();
    p.r0_soc_pct = j.at("r0_soc_pct").get<std::vector<double>>();
    p.r0_ohm = j.at("r0_ohm").get<std::vector<double>>();
    p.R1 = j.at("R1").get<double>();
    p.C1 = j.at("C1").get<double>();
    p.R2 = j.at("R2").get<double>();
    p.C2 = j.at("C2").get<double>();
    p.K_lag_h = j.at("K_lag_h").get<double>();
    p.tau_lag_s = j.at("tau_lag_s").get<double>();
    if (!j.at("R_th").is_null()) p.R_th = j.at("R_th").get<double>();
    if (!j.at("C_th").is_null()) p.C_th = j.at("C_th").get<double>();
    p.T_amb = j.at("T_amb").get<double>();
    p.dc_resistance_10s_50pct_mohm = j.at("dc_resistance_10s_50pct_mohm").get<double>();
  } catch (const nlohmann::json::exception& e) {
    throw std::runtime_error("bad parameter file " + path + ": " + e.what());
  }
  read_ocv_table(data_path("ocv_" + lo + ".csv"), p.ocv_soc_pct, p.ocv_v);

  need(p.capacity_ah > 0.0, path, "capacity_ah must be positive");
  need(p.r0_soc_pct.size() == p.r0_ohm.size() && !p.r0_ohm.empty(), path, "r0_soc_pct and r0_ohm differ in length");
  need(p.R1 > 0.0 && p.C1 > 0.0 && p.R2 > 0.0 && p.C2 > 0.0, path, "R1, C1, R2, C2 must be positive");
  need(p.tau_lag_s > 0.0, path, "tau_lag_s must be positive");
  need(p.R_th.has_value() == p.C_th.has_value(), path, "R_th and C_th must both be set or both null");
  need(!p.R_th || (*p.R_th > 0.0 && *p.C_th > 0.0), path, "R_th and C_th must be positive");
  return p;
}

// ---------------------------------------------------------------- the cell
EcmCell::EcmCell(const EcmParams& params_, double soc0_pct, bool thermal_, std::optional<double> t0_k)
    : params(params_),
      thermal(thermal_),
      soc(soc0_pct / 100.0),
      v1(0.0),
      v2(0.0),
      lag_x(0.0),
      temp_k(t0_k ? *t0_k : params_.T_amb) {
  if (thermal && !params.has_thermal())
    throw std::invalid_argument("this parameter set (" + params.chemistry + ") has no thermal constants (R_th, C_th)");
}

double EcmCell::surface_soc_pct() const { return 100.0 * (soc - params.K_lag_h * lag_x / params.capacity_ah); }

double EcmCell::voltage(double current_a) const {
  const double soc_s = soc - params.K_lag_h * lag_x / params.capacity_ah;
  const double r0 = ecm_interp(100.0 * soc, params.r0_soc_pct, params.r0_ohm);
  return ecm_interp(100.0 * soc_s, params.ocv_soc_pct, params.ocv_v) - current_a * r0 - v1 - v2;
}

void EcmCell::step(double current_a, double dt_s) {
  if (!(dt_s >= 0.0)) throw std::invalid_argument("EcmCell::step: dt_s must be >= 0");
  if (thermal) {
    // heat = I * (OCV(soc) - V) with the unlagged OCV, so every loss is counted: ohmic, RC and the lag.
    // simplification: no reversible (entropic) heat and no feedback of temperature on any resistance.
    const double ocv = ecm_interp(100.0 * soc, params.ocv_soc_pct, params.ocv_v);
    const double heat = current_a * (ocv - voltage(current_a));
    temp_k = temp_k + dt_s * (heat - (temp_k - params.T_amb) / *params.R_th) / *params.C_th;
  }
  const double a1 = std::exp(-dt_s / (params.R1 * params.C1));
  const double a2 = std::exp(-dt_s / (params.R2 * params.C2));
  const double a3 = std::exp(-dt_s / params.tau_lag_s);
  soc = soc - current_a * dt_s / (3600.0 * params.capacity_ah);
  v1 = v1 * a1 + params.R1 * (1.0 - a1) * current_a;
  v2 = v2 * a2 + params.R2 * (1.0 - a2) * current_a;
  lag_x = lag_x * a3 + (1.0 - a3) * current_a;
}

EcmTrace ecm_simulate(const EcmParams& params, const std::vector<double>& t, const std::vector<double>& current,
                      double soc0_pct, bool thermal, std::optional<double> t0_k) {
  if (t.size() != current.size()) throw std::invalid_argument("ecm_simulate: t and current differ in length");
  EcmCell cell(params, soc0_pct, thermal, t0_k);
  const std::size_t n = t.size();
  EcmTrace out;
  out.soc_pct.resize(n);
  out.voltage_v.resize(n);
  if (thermal) out.temperature_k.resize(n);
  for (std::size_t k = 0; k < n; ++k) {
    out.soc_pct[k] = cell.soc_pct();
    out.voltage_v[k] = cell.voltage(current[k]);
    if (thermal) out.temperature_k[k] = cell.temp_k;
    if (k + 1 < n) {
      const double dt = t[k + 1] - t[k];
      if (!(dt > 0.0)) throw std::invalid_argument("ecm_simulate: t must be strictly increasing");
      cell.step(current[k], dt);
    }
  }
  return out;
}

VoltageError voltage_error(const std::vector<double>& v_model, const std::vector<double>& v_ref,
                           const std::vector<double>& soc_ref_pct) {
  if (v_model.size() != v_ref.size() || v_ref.size() != soc_ref_pct.size())
    throw std::invalid_argument("voltage_error: arrays differ in length");
  VoltageError e;
  double sq_band = 0.0, sq_full = 0.0, max_band = 0.0, max_full = 0.0;
  for (std::size_t k = 0; k < v_ref.size(); ++k) {
    const double d = (v_model[k] - v_ref[k]) * 1000.0;
    sq_full += d * d;
    max_full = std::max(max_full, std::fabs(d));
    if (soc_ref_pct[k] >= 10.0 && soc_ref_pct[k] <= 100.0) {
      sq_band += d * d;
      max_band = std::max(max_band, std::fabs(d));
      ++e.points_10_100;
    }
  }
  e.points_full = static_cast<int>(v_ref.size());
  const double nan = std::numeric_limits<double>::quiet_NaN();
  e.rms_mv_10_100 = e.points_10_100 ? std::sqrt(sq_band / e.points_10_100) : nan;
  e.max_mv_10_100 = e.points_10_100 ? max_band : nan;
  e.rms_mv_full = e.points_full ? std::sqrt(sq_full / e.points_full) : nan;
  e.max_mv_full = e.points_full ? max_full : nan;
  return e;
}

}  // namespace gaia
