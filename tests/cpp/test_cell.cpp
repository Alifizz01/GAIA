// Test of the equivalent-circuit cell, the cell lab and the SOC benchmark (ctest name: cell_reference).
//
// Targets are the recorded files, not a JSON dump: data/reference/*.csv (PyBaMM traces and the output of the
// Python prototype reference/ecm.py), data/reference/manifest.json and data/ecm/fit_report.json.
//   a. EcmCell reproduces the prototype's voltage and SOC (<chem>_ecm_benchmark.csv, <chem>_ecm_1c.csv), 1e-9 absolute
//   b. the three estimators reproduce the Python estimators on the recorded measurements (<chem>_benchmark.csv)
//   c. the cell replayed on every recorded trace gives the RMS and maximum error that fit_report.json states
//   d. cell lab behaviour (capacity, rate, cut-offs, thermal, reference_for, compare)
//   e. benchmark behaviour with generated noise (determinism, seeds, Coulomb counting, noise statistics)
//   f. the test can fail: the same checks on a copy of the data with one changed parameter must report failures
// Also closed-form checks of the cell, reference data errors, argument errors and timing.
//
// usage: test_cell            run everything, exit code 1 on any failure
//        test_cell --table    print the SOC benchmark table (RMSE after 10 min and final error per estimator)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "gaia/cell_lab.hpp"
#include "gaia/data_dir.hpp"
#include "gaia/ecm_cell.hpp"
#include "gaia/reference_data.hpp"
#include "gaia/soc_benchmark.hpp"

using namespace gaia;
namespace fs = std::filesystem;
using json = nlohmann::json;

// ---------------------------------------------------------------- tolerances (each one is explained where it is used)
static const double TOL_ECM = 1e-9;        // a: V and % SOC, absolute. The CSV stores 9 decimals, so it holds a rounding of 5e-10.
static const double TOL_FIT_MV = 0.05;     // c: mV, the brief's limit
static const double TOL_FIT_K = 1e-3;      // c: K, the temperature error of the thermal traces
static const double TOL_EST_PCT = 2e-4;    // b: % SOC, estimator traces against the CSV (see group_b for the reason)
static const double TOL_RMSE_PCT = 5e-5;   // b: % SOC, RMSE against manifest.json (measured worst case 7.4e-6)

static const char* const CHEMS[3] = {"NMC", "LFP", "NCA"};

// ---------------------------------------------------------------- bookkeeping
static bool g_quiet = false;  // true during the negative controls: their failures are expected, not printed

struct Result {
  int checks = 0;
  int failures = 0;
  std::string detail;  // the numbers of the group, one line
  void expect(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
      ++failures;
      if (!g_quiet) std::fprintf(stderr, "  FAIL %s\n", what.c_str());
    }
  }
  void note(const std::string& s) { detail += (detail.empty() ? "" : "; ") + s; }
};

static int g_checks = 0, g_failures = 0;

static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
  char buf[256];
  std::snprintf(buf, sizeof buf, f, a, b, c, d);
  return buf;
}

static void report(const std::string& name, const Result& r) {
  g_checks += r.checks;
  g_failures += r.failures;
  std::printf("%s %-34s %3d checks  %s\n", r.failures ? "FAIL" : "ok  ", name.c_str(), r.checks, r.detail.c_str());
}

static double max_abs_diff(const std::vector<double>& a, const std::vector<double>& b) {
  double m = 0.0;
  if (a.size() != b.size()) return std::numeric_limits<double>::infinity();
  for (std::size_t i = 0; i < a.size(); ++i) m = std::max(m, std::fabs(a[i] - b[i]));
  return m;
}

static bool throws_with(const std::function<void()>& f, const std::string& what_part, const std::string& type) {
  try {
    f();
  } catch (const std::invalid_argument& e) {
    return type == "invalid_argument" && std::string(e.what()).find(what_part) != std::string::npos;
  } catch (const std::runtime_error& e) {
    return type == "runtime_error" && std::string(e.what()).find(what_part) != std::string::npos;
  } catch (...) {
    return false;
  }
  return false;
}

// ---------------------------------------------------------------- a. cell against the prototype
static Result group_a(const std::string& chem) {
  Result r;
  const EcmParams p = load_ecm_params(chem);
  double worst_v = 0.0, worst_soc = 0.0, worst_api = 0.0;
  for (const char* name : {"ecm_benchmark", "ecm_1c"}) {
    const ReferenceTrace tr = load_reference_trace(chem, name);
    const EcmTrace sim = ecm_simulate(p, tr.t_s, tr.current_a, tr.soc_pct.front());
    // the step API driven by hand, as the app would
    EcmCell cell(p, tr.soc_pct.front());
    std::vector<double> v(tr.t_s.size()), soc(tr.t_s.size());
    for (std::size_t k = 0; k < tr.t_s.size(); ++k) {
      v[k] = cell.voltage(tr.current_a[k]);
      soc[k] = cell.soc_pct();
      if (k + 1 < tr.t_s.size()) cell.step(tr.current_a[k], tr.t_s[k + 1] - tr.t_s[k]);
    }
    const double dv = max_abs_diff(sim.voltage_v, tr.voltage_v), ds = max_abs_diff(sim.soc_pct, tr.soc_pct);
    worst_v = std::max(worst_v, dv);
    worst_soc = std::max(worst_soc, ds);
    worst_api = std::max({worst_api, max_abs_diff(v, sim.voltage_v), max_abs_diff(soc, sim.soc_pct)});
    r.expect(dv <= TOL_ECM, std::string(name) + " " + chem + ": voltage differs by " + fmt("%.3g", dv));
    r.expect(ds <= TOL_ECM, std::string(name) + " " + chem + ": SOC differs by " + fmt("%.3g", ds));
  }
  r.expect(worst_api == 0.0, chem + ": step API and ecm_simulate differ");
  r.note(chem + " max|dV| " + fmt("%.2e", worst_v) + " V, max|dSOC| " + fmt("%.2e", worst_soc) + " %");
  return r;
}

// ---------------------------------------------------------------- b. estimators against Python
// The recorded measurements carry 6 decimals, but the Python estimators saw the unrounded doubles, so the inputs
// here differ from the Python inputs by up to 5e-7 A or V per sample. The filters amplify that (the EKF and AEKF
// traces differ by up to 7.7e-5 % SOC in the first run of this test; Coulomb counting only by 1.6e-6 %, it just
// integrates). The tolerance 2e-4 % SOC is the measured worst case with a factor 2.6 of margin, and far below
// any difference that matters (0.01 % SOC). Each group prints its own worst case.
static Result group_b(const std::string& chem, double initial_guess_pct = 80.0) {
  Result r;
  const ReferenceTrace tr = load_reference_trace(chem, "benchmark");
  const ReferenceManifest man = load_reference_manifest();
  SocTruth truth;
  truth.capacity_ah = tr.info.capacity_ah;
  truth.t_s = tr.t_s;
  truth.current_a = tr.current_a;
  truth.voltage_v = tr.voltage_v;
  truth.soc_pct = tr.soc_pct;
  SocMeasurements meas{tr.meas_current_a, tr.meas_voltage_v};
  SocBenchmarkRequest req;
  req.chemistry = chem;
  req.initial_soc_guess_pct = initial_guess_pct;
  const SocBenchmarkResult res = run_soc_benchmark_measured(req, truth, meas);
  const std::vector<double>* want[3] = {&tr.est_cc_pct, &tr.est_ekf_pct, &tr.est_aekf_pct};
  std::string line = chem;
  for (int m = 0; m < 3; ++m) {
    const SocEstimatorResult& e = res.estimators[static_cast<std::size_t>(m)];
    const double d = max_abs_diff(e.soc_pct, *want[m]);
    const double expected_rmse = man.benchmark_rmse_after_10min_pct.at(chem).at(e.name);
    const double dr = std::fabs(e.rmse_after_10min_pct - expected_rmse);
    r.expect(d <= TOL_EST_PCT, chem + " " + e.name + ": trace differs from the CSV by " + fmt("%.3g", d) + " %");
    r.expect(dr <= TOL_RMSE_PCT, chem + " " + e.name + ": RMSE " + fmt("%.9g", e.rmse_after_10min_pct) + " vs manifest " +
                                     fmt("%.9g", expected_rmse));
    line += " " + e.name.substr(0, 3) + " trace " + fmt("%.1e", d) + " rmse " + fmt("%.1e", dr);
  }
  r.note(line);
  return r;
}

// ---------------------------------------------------------------- c. stated error reproduced
static Result group_c(const std::string& chem) {
  Result r;
  const EcmParams p = load_ecm_params(chem);
  std::ifstream f(data_path("ecm/fit_report.json"));
  if (!f) throw std::runtime_error("cannot open fit_report.json");
  const json rep = json::parse(f);
  const json& traces = rep.at("chemistries").at(chem).at("traces");
  double worst_mv = 0.0, worst_k = 0.0;
  int n = 0;
  for (const auto& [name, stated] : traces.items()) {
    const ReferenceTrace tr = load_reference_trace(chem, name);
    const bool thermal = name.find("thermal") != std::string::npos;
    const EcmTrace sim = ecm_simulate(p, tr.t_s, tr.current_a, tr.soc_pct.front(), thermal,
                                      thermal ? std::optional<double>(tr.temperature_k.front()) : std::nullopt);
    const VoltageError e = voltage_error(sim.voltage_v, tr.voltage_v, tr.soc_pct);
    const double d[4] = {std::fabs(e.rms_mv_10_100 - stated.at("rms_mv_10_100").get<double>()),
                         std::fabs(e.max_mv_10_100 - stated.at("max_mv_10_100").get<double>()),
                         std::fabs(e.rms_mv_full - stated.at("rms_mv_full").get<double>()),
                         std::fabs(e.max_mv_full - stated.at("max_mv_full").get<double>())};
    for (double x : d) worst_mv = std::max(worst_mv, x);
    r.expect(*std::max_element(d, d + 4) <= TOL_FIT_MV, chem + " " + name + ": error differs from fit_report by " +
                                                           fmt("%.3g", *std::max_element(d, d + 4)) + " mV");
    r.expect(e.points_10_100 == stated.at("points_10_100").get<int>() && e.points_full == stated.at("points_full").get<int>(),
             chem + " " + name + ": point counts differ");
    if (thermal) {
      double sq = 0.0, mx = 0.0;
      for (std::size_t k = 0; k < tr.t_s.size(); ++k) {
        const double dt = sim.temperature_k[k] - tr.temperature_k[k];
        sq += dt * dt;
        mx = std::max(mx, std::fabs(dt));
      }
      const double rms = std::sqrt(sq / static_cast<double>(tr.t_s.size()));
      const double dk = std::max(std::fabs(rms - stated.at("temp_rms_k").get<double>()),
                                 std::fabs(mx - stated.at("temp_max_k").get<double>()));
      worst_k = std::max(worst_k, dk);
      r.expect(dk <= TOL_FIT_K, chem + " " + name + ": temperature error differs from fit_report by " + fmt("%.3g", dk) + " K");
    }
    ++n;
  }
  r.expect(n >= 7, chem + ": fewer traces in fit_report than expected");
  r.note(chem + " " + std::to_string(n) + " traces, max diff " + fmt("%.2e", worst_mv) + " mV, " + fmt("%.2e", worst_k) + " K");
  return r;
}

// ---------------------------------------------------------------- closed-form checks of the cell (port of the ecm.py self-check)
static EcmParams flat_cell() {
  EcmParams p;
  p.chemistry = "TEST";
  p.capacity_ah = 1e6;  // soc almost constant
  p.R1 = 0.02;
  p.C1 = 1000.0;
  p.R2 = 0.05;
  p.C2 = 10000.0;
  p.K_lag_h = 0.0;
  p.tau_lag_s = 100.0;
  p.R_th = 5.0;
  p.C_th = 100.0;
  p.T_amb = 298.15;
  p.ocv_soc_pct = {0.0, 100.0};
  p.ocv_v = {3.7, 3.7};
  for (int i = 0; i <= 10; ++i) p.r0_soc_pct.push_back(10.0 * i);
  p.r0_ohm.assign(11, 0.01);
  return p;
}

static Result group_closed_form() {
  Result r;
  EcmParams p = flat_cell();
  std::vector<double> t, one;
  for (int k = 0; k <= 600; ++k) {
    t.push_back(k);
    one.push_back(1.0);
  }
  const EcmTrace out = ecm_simulate(p, t, one, 100.0, true);
  const double exact = 3.7 - 0.01 - 0.02 * (1 - std::exp(-600 / 20.0)) - 0.05 * (1 - std::exp(-600 / 500.0));
  const double e1 = std::fabs(out.voltage_v[600] - exact);
  r.expect(e1 < 1e-9, "step response differs from the closed form by " + fmt("%.3g", e1));
  std::vector<double> tl, ol;
  for (int k = 0; k <= 20000; ++k) {
    tl.push_back(k);
    ol.push_back(1.0);
  }
  const double rise = ecm_simulate(p, tl, ol, 100.0, true).temperature_k.back() - 298.15;
  const double steady = 1.0 * (0.01 + 0.02 + 0.05) * 5.0;  // I^2 (R0 + R1 + R2) R_th
  r.expect(std::fabs(rise - steady) < 5e-3, "steady temperature rise " + fmt("%.5f", rise) + " K, expected " + fmt("%.5f", steady));
  // lag: 10 s at 1 A on a linear OCV (3 V at 0 %, 4 V at 100 %), Q = 10 Ah, K_lag = 0.5 h, tau = 100 s
  EcmParams q = flat_cell();
  q.capacity_ah = 10.0;
  q.K_lag_h = 0.5;
  q.ocv_v = {3.0, 4.0};
  std::vector<double> t10, o10;
  for (int k = 0; k <= 10; ++k) {
    t10.push_back(k);
    o10.push_back(1.0);
  }
  const EcmTrace lag = ecm_simulate(q, t10, o10, 50.0);
  const double soc = 0.5 - 10.0 * 1.0 / (3600.0 * 10.0);
  const double x = 1.0 - std::exp(-10.0 / 100.0);
  const double soc_s = soc - 0.5 * x / 10.0;
  const double v_lag = 3.0 + soc_s - 0.01 - 0.02 * (1 - std::exp(-10 / 20.0)) - 0.05 * (1 - std::exp(-10 / 500.0));
  const double e2 = std::fabs(lag.voltage_v[10] - v_lag);
  r.expect(e2 < 1e-9, "lag response differs from the closed form by " + fmt("%.3g", e2));
  // unclamped SOC: more than the nominal capacity can be drawn
  EcmCell cell(q, 10.0);
  cell.step(10.0, 3600.0);  // 10 Ah from 10 %
  r.expect(cell.soc_pct() < -85.0 && cell.soc_pct() > -95.0, "SOC is clamped: " + fmt("%.3f", cell.soc_pct()));
  // thermal without constants is an error, never a silent isothermal run
  EcmParams none = q;
  none.R_th.reset();
  none.C_th.reset();
  r.expect(throws_with([&] { EcmCell c(none, 100.0, true); }, "thermal", "invalid_argument"), "thermal without constants did not throw");
  r.expect(throws_with([&] { ecm_simulate(none, t10, o10, 100.0, true); }, "thermal", "invalid_argument"),
           "ecm_simulate: thermal without constants did not throw");
  // lookups clamp at the ends
  r.expect(ecm_interp(-5.0, {0.0, 10.0}, {1.0, 2.0}) == 1.0 && ecm_interp(15.0, {0.0, 10.0}, {1.0, 2.0}) == 2.0 &&
               std::fabs(ecm_interp(5.0, {0.0, 10.0}, {1.0, 2.0}) - 1.5) < 1e-15,
           "ecm_interp clamping");
  r.note("step " + fmt("%.1e", e1) + " V, lag " + fmt("%.1e", e2) + " V, thermal rise " + fmt("%.4f", rise) + " K (steady " + fmt("%.4f", steady) + ")");
  return r;
}

// ---------------------------------------------------------------- reference data errors
static void copy_data(const fs::path& to) {
  fs::remove_all(to);
  fs::copy(data_dir(), to, fs::copy_options::recursive);
}

static void write_json(const fs::path& path, const json& j) {
  std::ofstream f(path);
  f << j.dump(1) << "\n";
}

// Runs fn with set_data_dir(dir) and puts the old setting back.
static void with_data_dir(const fs::path& dir, const std::function<void()>& fn) {
  const std::string saved = data_dir();
  set_data_dir(dir.string());
  try {
    fn();
  } catch (...) {
    set_data_dir(saved);
    throw;
  }
  set_data_dir(saved);
}

static Result group_reference_errors(const fs::path& tmp) {
  Result r;
  const ReferenceManifest m = load_reference_manifest();
  r.expect(m.files.size() == 25 && m.ecm_files.size() == 6, "manifest does not list 25 PyBaMM and 6 prototype files");
  std::size_t listed = 0;
  for (const char* c : CHEMS) {
    for (const auto& name : reference_trace_names(c)) {
      const ReferenceTrace t = load_reference_trace(c, name);  // throws on a bad row count or header
      r.expect(!t.t_s.empty() && t.t_s.size() == static_cast<std::size_t>(t.info.rows), std::string(c) + " " + name + ": rows");
      ++listed;
    }
  }
  r.expect(throws_with([] { load_reference_trace("NMC", "no_such_trace"); }, "no trace", "invalid_argument"), "unknown trace name");
  // a copy with a missing file and a file with a missing row
  copy_data(tmp);
  fs::remove(tmp / "reference" / "lfp_cc_2C_iso.csv");
  {
    std::ifstream in(tmp / "reference" / "nmc_cc_1C_iso.csv");
    std::vector<std::string> lines;
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    in.close();
    std::ofstream out(tmp / "reference" / "nmc_cc_1C_iso.csv");
    for (std::size_t i = 0; i + 1 < lines.size(); ++i) out << lines[i] << "\n";
  }
  bool missing = false, rows = false;
  with_data_dir(tmp, [&] {
    missing = throws_with([] { load_reference_trace("LFP", "cc_2C_iso"); }, "missing", "runtime_error");
    rows = throws_with([] { load_reference_trace("NMC", "cc_1C_iso"); }, "999 rows, the manifest says 1000", "runtime_error");
  });
  r.expect(missing, "a missing trace file gives no clear error");
  r.expect(rows, "a wrong row count gives no clear error");
  r.note(std::to_string(listed) + " traces loaded, missing file and wrong row count rejected");
  return r;
}

// ---------------------------------------------------------------- d. cell lab behaviour
static double voltage_at_charge(const CellRun& run, double ah) { return ecm_interp(ah, run.capacity_ah, run.voltage_v); }

static Result group_d(const std::string& chem) {
  Result r;
  const ReferenceManifest man = load_reference_manifest();
  CellRequest req;
  req.chemistry = chem;
  const auto ref1 = reference_for(req);
  r.expect(ref1.has_value(), chem + ": no recorded 1C trace");
  if (!ref1) return r;

  // 1C discharge delivers the nominal capacity within 2 %, or the run says why not. "Says why" is checked against the
  // recording: the run must stop on its own (cut-off or SOC limit, not the time limit) and deliver what the recorded
  // PyBaMM trace delivers (LFP: Prada2013 reaches its cut-off at 15.7 % SOC, so it delivers 84.3 % of its nominal capacity).
  CellRun r1 = run_cell(req);
  const double q = r1.nominal_capacity_ah;
  const double frac = r1.capacity_ah.back() / q;
  const double rec_frac = (100.0 - ref1->soc_pct.back()) / 100.0;
  const bool within = std::fabs(frac - 1.0) <= 0.02;
  const bool explained = r1.stop_reason != StopReason::MaxTime && std::fabs(frac - rec_frac) <= 0.02;
  r.expect(within || explained, chem + ": 1C delivers " + fmt("%.2f", 100.0 * frac) + " % of nominal, recording " + fmt("%.2f", 100.0 * rec_frac) +
                                    " %, " + r1.stop_text);
  // the discharge stops on its own: at the lower cut-off, or (cell never gets there) at the SOC floor, with a text that says so
  const bool at_cutoff = r1.stop_reason == StopReason::LowerCutoff && r1.voltage_v.back() <= r1.v_min && r1.voltage_v[r1.voltage_v.size() - 2] > r1.v_min;
  const bool at_floor = r1.stop_reason == StopReason::SocLimit && r1.voltage_v.back() > r1.v_min && r1.soc_pct.back() <= 0.0 &&
                        r1.stop_text.find("not reached") != std::string::npos;
  r.expect(at_cutoff || at_floor, chem + ": 1C discharge stop is neither cut-off nor explained SOC limit: " + r1.stop_text);
  r.expect(r1.energy_wh.back() > 0.0 && r1.energy_wh.back() < r1.v_max * r1.capacity_ah.back(), chem + ": energy");
  r.note("1C: " + r1.stop_text + ", delivered " + fmt("%.2f", 100.0 * frac) + " % (recorded " + fmt("%.2f", 100.0 * rec_frac) + " %)");

  // a higher rate gives a lower voltage at the same delivered charge
  CellRequest half = req, two = req;
  half.c_rate = 0.5;
  two.c_rate = 2.0;
  const CellRun rh = run_cell(half), r2 = run_cell(two);
  bool ordered = true;
  for (double f : {0.2, 0.5, 0.8}) {
    const double vh = voltage_at_charge(rh, f * q), v1 = voltage_at_charge(r1, f * q), v2 = voltage_at_charge(r2, f * q);
    ordered = ordered && vh > v1 && v1 > v2;
  }
  r.expect(ordered, chem + ": voltage is not ordered 0.5C > 1C > 2C at the same delivered charge");

  // any positive rate, not only the recorded ones
  CellRequest odd = req;
  odd.c_rate = 0.7;
  const CellRun r07 = run_cell(odd);
  r.expect(r07.stop_reason != StopReason::MaxTime && std::fabs(r07.capacity_ah.back() / q - 1.0) < 0.2, chem + ": 0.7C " + r07.stop_text);

  // charge: at the upper cut-off, or (cell never gets there) at the SOC ceiling, with a text that says so
  CellRequest chg = req;
  chg.mode = CellMode::Charge;
  chg.c_rate = 0.5;
  const CellRun rc = run_cell(chg);
  const bool c_cut = rc.stop_reason == StopReason::UpperCutoff && rc.voltage_v.back() >= rc.v_max && rc.voltage_v[rc.voltage_v.size() - 2] < rc.v_max;
  const bool c_ceil = rc.stop_reason == StopReason::SocLimit && rc.voltage_v.back() < rc.v_max && rc.soc_pct.back() >= 100.0 &&
                      rc.stop_text.find("not reached") != std::string::npos;
  r.expect((c_cut || c_ceil) && rc.current_a.front() < 0.0, chem + ": 0.5C charge stop is neither cut-off nor explained SOC limit: " + rc.stop_text);
  r.note("0.5C charge: " + rc.stop_text);

  // the cut-off logic itself, with a cut-off inside the voltage range of the cell (v_min / v_max set to the voltage the run has after half the nominal capacity)
  {
    EcmParams p = load_ecm_params(chem);
    const double mid_d = voltage_at_charge(r1, 0.5 * q);  // voltage of the 1C discharge after half the capacity
    const double mid_c = voltage_at_charge(rc, 0.5 * q);  // voltage of the 0.5C charge after half the capacity
    CellRequest d = req;
    p.v_min = mid_d;
    d.params = p;
    const CellRun rd = run_cell(d);
    r.expect(rd.stop_reason == StopReason::LowerCutoff && rd.voltage_v.back() <= mid_d && rd.voltage_v[rd.voltage_v.size() - 2] > mid_d &&
                 rd.capacity_ah.back() > 0.1 * q && rd.capacity_ah.back() < 0.9 * q,
             chem + ": discharge does not stop at a lower cut-off of " + fmt("%.3f", mid_d) + " V: " + rd.stop_text);
    p = load_ecm_params(chem);
    p.v_max = mid_c;
    CellRequest c = chg;
    c.params = p;
    const CellRun rcu = run_cell(c);
    r.expect(rcu.stop_reason == StopReason::UpperCutoff && rcu.voltage_v.back() >= mid_c && rcu.voltage_v[rcu.voltage_v.size() - 2] < mid_c &&
                 rcu.capacity_ah.back() > 0.1 * q && rcu.capacity_ah.back() < 0.9 * q,
             chem + ": charge does not stop at an upper cut-off of " + fmt("%.3f", mid_c) + " V: " + rcu.stop_text);
  }

  // maximum time: the run ends there and says so
  CellRequest shortrun = req;
  shortrun.max_time_s = 100.0;
  const CellRun rs = run_cell(shortrun);
  r.expect(rs.stop_reason == StopReason::MaxTime && rs.t_s.back() == 100.0, chem + ": max_time_s not honoured");
  // a step that does not divide the time still ends exactly at max_time_s
  shortrun.dt_s = 7.0;
  r.expect(run_cell(shortrun).t_s.back() == 100.0, chem + ": last step does not land on max_time_s");
  // the cell is exact for a constant current, so the step size does not matter
  CellRequest fine = req;
  fine.max_time_s = 600.0;
  CellRequest coarse = fine;
  coarse.dt_s = 10.0;
  const double dv = std::fabs(run_cell(fine).voltage_v.at(600) - run_cell(coarse).voltage_v.at(60));  // fine has dt 1 s
  r.expect(dv < 1e-9, chem + ": voltage at 600 s depends on the step: " + fmt("%.3g", dv));

  // thermal: raises the temperature for NMC and NCA, refused for LFP
  CellRequest th = req;
  th.thermal = true;
  if (chem == "LFP") {
    r.expect(throws_with([&] { run_cell(th); }, "thermal", "invalid_argument"), "LFP thermal is not refused");
  } else {
    const CellRun rt = run_cell(th);
    const double rise = rt.temperature_k.back() - rt.temperature_k.front();
    r.expect(rise > 0.0 && rt.temperature_k.front() == 298.15, chem + ": thermal rise " + fmt("%.4f", rise) + " K");
    r.expect(r1.temperature_k.back() == r1.temperature_k.front(), chem + ": isothermal run changes temperature");
    // against the recorded lumped-thermal trace, whole trace, the error the fit report states
    const auto ref_t = reference_for(th);
    r.expect(ref_t.has_value(), chem + ": no recorded thermal trace");
    if (ref_t) {
      CellRequest whole = th;
      whole.use_cutoffs = false;
      whole.dt_s = 0.1;
      whole.max_time_s = ref_t->t_s.back();
      const CellComparison ct = compare(run_cell(whole), *ref_t);
      std::ifstream f(data_path("ecm/fit_report.json"));
      const json st = json::parse(f).at("chemistries").at(chem).at("traces").at("cc_1C_thermal");
      const double dk = std::fabs(ct.temp_rms_k - st.at("temp_rms_k").get<double>());
      r.expect(dk < 0.05, chem + ": thermal compare temperature RMS " + fmt("%.4f", ct.temp_rms_k) + " K vs report " +
                              fmt("%.4f", st.at("temp_rms_k").get<double>()));
      r.note("1C thermal +" + fmt("%.4f", rise) + " K (recorded +" + fmt("%.4f", ref_t->temperature_k.back() - ref_t->temperature_k.front()) +
             " K at its end), temp RMS " + fmt("%.3f", ct.temp_rms_k) + " K");
    }
  }

  // reference_for: every recorded SPMe discharge / thermal / charge trace is found, a rate that was not recorded is not
  int found = 0;
  for (const auto& e : man.files) {
    if (e.chemistry != chem || e.model != "SPMe" || !e.c_rate || (e.trace != "a" && e.trace != "b" && e.trace != "e")) continue;
    CellRequest q2 = req;
    q2.mode = *e.c_rate < 0 ? CellMode::Charge : CellMode::Discharge;
    q2.c_rate = std::fabs(*e.c_rate);
    q2.thermal = e.thermal == "lumped";
    const auto ref = reference_for(q2);
    r.expect(ref.has_value() && ref->info.file == e.file, chem + ": reference_for did not find " + e.file);
    ++found;
  }
  r.expect(found == (chem == "LFP" ? 4 : 6), chem + ": found " + std::to_string(found) + " recorded traces");
  r.expect(!reference_for(odd).has_value(), chem + ": reference_for(0.7C) returned a trace");
  CellRequest chg07 = chg;
  chg07.c_rate = 0.7;
  r.expect(!reference_for(chg07).has_value(), chem + ": reference_for(charge 0.7C) returned a trace");
  CellRequest warm = req;
  warm.ambient_k = 313.15;
  r.expect(!reference_for(warm).has_value(), chem + ": reference_for(40 degC) returned a 25 degC trace");
  CellRequest half_full = req;
  half_full.start_soc_pct = 50.0;
  r.expect(!reference_for(half_full).has_value(), chem + ": reference_for(start 50 %) returned a trace from 100 %");
  if (chem == "LFP") r.expect(!reference_for(th).has_value(), "LFP: reference_for(thermal) returned a trace");

  // compare(): the whole recorded 1C trace, no cut-off, fine step, against the fit report
  {
    CellRequest whole = req;
    whole.use_cutoffs = false;
    whole.dt_s = 0.1;
    whole.max_time_s = ref1->t_s.back();
    const CellRun rw = run_cell(whole);
    const CellComparison cmp = compare(rw, *ref1);
    std::ifstream f(data_path("ecm/fit_report.json"));
    const json st = json::parse(f).at("chemistries").at(chem).at("traces").at("cc_1C_iso");
    const double d_rms = std::fabs(cmp.rms_mv_10_100 - st.at("rms_mv_10_100").get<double>());
    const double d_max = std::fabs(cmp.max_mv_10_100 - st.at("max_mv_10_100").get<double>());
    const double d_full = std::fabs(cmp.max_mv_full - st.at("max_mv_full").get<double>());
    // the run is interpolated linearly from a 0.1 s grid onto the 3.5 s reference grid: that is the only difference
    r.expect(cmp.points_beyond_run == 0 && cmp.points_full == 1000, chem + ": compare dropped reference points");
    r.expect(std::max({d_rms, d_max, d_full}) < 0.05, chem + ": compare differs from fit_report by " + fmt("%.3g", std::max({d_rms, d_max, d_full})) + " mV");
    r.note("compare(1C) rms10-100 " + fmt("%.3f", cmp.rms_mv_10_100) + " mV (report " + fmt("%.3f", st.at("rms_mv_10_100").get<double>()) +
           "), max " + fmt("%.3f", cmp.max_mv_10_100) + " mV, diff to report " + fmt("%.1e", std::max({d_rms, d_max, d_full})) + " mV");
    // the default run (stops on its own) also compares; reference points after the stop are counted, not compared
    const CellComparison stop = compare(r1, *ref1);
    r.expect(stop.points_beyond_run + stop.points_full == 1000 && std::isfinite(stop.rms_mv_10_100), chem + ": compare of a stopped run");
  }
  return r;
}

// ---------------------------------------------------------------- e. benchmark behaviour with generated noise
static bool same_result(const SocBenchmarkResult& a, const SocBenchmarkResult& b) {
  if (a.measurements.current_a != b.measurements.current_a || a.measurements.voltage_v != b.measurements.voltage_v) return false;
  for (int m = 0; m < 3; ++m)
    if (a.estimators[m].soc_pct != b.estimators[m].soc_pct || a.estimators[m].rmse_after_10min_pct != b.estimators[m].rmse_after_10min_pct ||
        a.estimators[m].final_error_pct != b.estimators[m].final_error_pct)
      return false;
  return true;
}

static void mean_std(const std::vector<double>& v, double& mean, double& sd) {
  double s = 0.0;
  for (double x : v) s += x;
  mean = s / static_cast<double>(v.size());
  double q = 0.0;
  for (double x : v) q += (x - mean) * (x - mean);
  sd = std::sqrt(q / static_cast<double>(v.size()));
}

static Result group_e(const std::string& chem, TruthSource source) {
  Result r;
  const std::string tag = chem + (source == TruthSource::EcmCell ? " ecm" : " rec");
  SocBenchmarkRequest req;
  req.chemistry = chem;
  req.truth = source;
  const SocBenchmarkResult a = run_soc_benchmark(req), b = run_soc_benchmark(req);
  r.expect(same_result(a, b), tag + ": same seed gives another result");
  SocBenchmarkRequest other = req;
  other.seed = 1;
  const SocBenchmarkResult c = run_soc_benchmark(other);
  r.expect(!same_result(a, c) && a.measurements.current_a != c.measurements.current_a &&
               a.estimator(SOCEstimationMethod::AEKF).soc_pct != c.estimator(SOCEstimationMethod::AEKF).soc_pct,
           tag + ": another seed gives the same result");
  r.expect(a.truth.t_s.size() == 2700u && a.truth.soc_pct.front() == 100.0,
           tag + ": truth length or start");
  const SocEstimatorResult& cc = a.estimator(SOCEstimationMethod::COULOMB_COUNTING);
  r.expect(cc.final_error_pct > 15.0 && cc.rmse_after_10min_pct > 15.0,
           tag + ": Coulomb counting lost its starting error: final " + fmt("%.2f", cc.final_error_pct));
  const SocEstimatorResult& ekf = a.estimator(SOCEstimationMethod::KALMAN_FILTER);
  r.expect(ekf.final_error_pct < cc.final_error_pct, tag + ": EKF no better than Coulomb counting at the end");
  r.note(tag + " CC final " + fmt("%.2f", cc.final_error_pct) + " EKF " + fmt("%.2f", ekf.final_error_pct) + " AEKF " +
         fmt("%.2f", a.estimator(SOCEstimationMethod::AEKF).final_error_pct));
  return r;
}

static Result group_noise(const std::string& chem) {
  Result r;
  const EcmParams p = load_ecm_params(chem);
  const std::size_t n = 5000;
  const std::vector<double> zero_i(n, 3.0), zero_v(n, 3.7);
  SocBenchmarkRequest req;
  req.chemistry = chem;
  const SocMeasurements m = make_measurements(zero_i, zero_v, p.capacity_ah, req);
  std::vector<double> ni(n), nv(n);
  for (std::size_t k = 0; k < n; ++k) {
    ni[k] = m.current_a[k] - zero_i[k];
    nv[k] = m.voltage_v[k] - zero_v[k];
  }
  double mi, si, mv, sv;
  mean_std(ni, mi, si);
  mean_std(nv, mv, sv);
  const double want_si = req.current_noise_frac * p.capacity_ah, want_off = req.current_offset_frac * p.capacity_ah;
  const double eps = std::sqrt(static_cast<double>(n));
  r.expect(std::fabs(si / want_si - 1.0) < 0.05, chem + ": current noise sigma " + fmt("%.5f", si) + " vs " + fmt("%.5f", want_si));
  r.expect(std::fabs(sv / req.voltage_noise_v - 1.0) < 0.05, chem + ": voltage noise sigma " + fmt("%.6f", sv));
  // the mean of 5000 samples has a standard error of sigma / sqrt(n): the offset must lie within 4 of them
  r.expect(std::fabs(mi - want_off) < 4.0 * want_si / eps, chem + ": current offset " + fmt("%.5f", mi) + " vs " + fmt("%.5f", want_off));
  r.expect(std::fabs(mv) < 4.0 * req.voltage_noise_v / eps, chem + ": voltage noise mean " + fmt("%.6f", mv));
  r.note(chem + " sigma_i " + fmt("%.2f", 100.0 * (si / want_si - 1.0)) + " %, sigma_v " + fmt("%.2f", 100.0 * (sv / req.voltage_noise_v - 1.0)) +
         " % off target");
  return r;
}

static Result group_resistance_and_args() {
  Result r;
  SocBenchmarkRequest req;
  req.chemistry = "NMC";
  const SocBenchmarkResult def = run_soc_benchmark(req);
  req.resistance = ResistanceMode::Datasheet;
  const SocBenchmarkResult ds = run_soc_benchmark(req);
  SocBenchmarkRequest ex = req;
  ex.resistance = ResistanceMode::Explicit;
  ex.resistance_ohm = load_ecm_params("NMC").dc_resistance_10s_50pct_mohm / 1000.0;
  const SocBenchmarkResult exr = run_soc_benchmark(ex);
  r.expect(std::fabs(def.kalman_r0_ohm - 0.06 / 5.0) < 1e-15, "default R0 is not 0.06 / capacity");
  r.expect(def.estimator(SOCEstimationMethod::KALMAN_FILTER).soc_pct != ds.estimator(SOCEstimationMethod::KALMAN_FILTER).soc_pct,
           "datasheet resistance changes nothing");
  r.expect(def.estimator(SOCEstimationMethod::COULOMB_COUNTING).soc_pct == ds.estimator(SOCEstimationMethod::COULOMB_COUNTING).soc_pct,
           "the resistance changed Coulomb counting");
  r.expect(ds.estimator(SOCEstimationMethod::AEKF).soc_pct == exr.estimator(SOCEstimationMethod::AEKF).soc_pct &&
               ds.estimator(SOCEstimationMethod::KALMAN_FILTER).rmse_after_10min_pct == exr.estimator(SOCEstimationMethod::KALMAN_FILTER).rmse_after_10min_pct,
           "explicit = datasheet value gives another result");

  // argument errors
  CellRequest c;
  c.c_rate = 0.0;
  r.expect(throws_with([&] { run_cell(c); }, "c_rate", "invalid_argument"), "c_rate 0 accepted");
  c.c_rate = -1.0;
  r.expect(throws_with([&] { run_cell(c); }, "c_rate", "invalid_argument"), "negative c_rate accepted");
  c.c_rate = 1.0;
  c.dt_s = 0.0;
  r.expect(throws_with([&] { run_cell(c); }, "dt_s", "invalid_argument"), "dt_s 0 accepted");
  c.dt_s = 1.0;
  c.chemistry = "XYZ";
  r.expect(throws_with([&] { run_cell(c); }, "unknown chemistry", "invalid_argument"), "unknown chemistry accepted");
  SocBenchmarkRequest b;
  b.duration_s = 1000.0;  // recorded truth is fixed
  r.expect(throws_with([&] { run_soc_benchmark(b); }, "fixed", "invalid_argument"), "other duration accepted for the recorded truth");
  b.truth = TruthSource::EcmCell;
  const SocBenchmarkResult longer = run_soc_benchmark(b);
  r.expect(longer.truth.t_s.size() == 1000, "ECM truth ignores the duration");
  b.resistance = ResistanceMode::Explicit;
  b.resistance_ohm = -1.0;
  r.expect(throws_with([&] { run_soc_benchmark(b); }, "resistance_ohm", "invalid_argument"), "negative resistance accepted");
  b.resistance_ohm = 0.02;
  b.duration_s = 7200.0;
  const SocBenchmarkResult l2 = run_soc_benchmark(b);
  r.expect(l2.truth.t_s.size() == 7200 && std::isfinite(l2.estimators[2].rmse_after_10min_pct), "7200 s ECM benchmark");
  SocBenchmarkRequest sh;
  sh.truth = TruthSource::EcmCell;
  sh.duration_s = 300.0;  // shorter than the 10 minute window: no RMSE sample
  r.expect(std::isnan(run_soc_benchmark(sh).estimators[1].rmse_after_10min_pct), "RMSE of a run shorter than 600 s is not NaN");
  r.note("datasheet R0 " + fmt("%.5f", ds.kalman_r0_ohm) + " ohm, default " + fmt("%.5f", def.kalman_r0_ohm) + " ohm");
  return r;
}

// ---------------------------------------------------------------- f. the test can fail
static Result group_negative(const fs::path& tmp) {
  Result r;
  // a copy of the data with R1 of the NMC cell 1 % higher
  copy_data(tmp);
  {
    const fs::path file = tmp / "ecm" / "nmc.json";
    std::ifstream in(file);
    json j = json::parse(in);
    in.close();
    j["R1"] = j["R1"].get<double>() * 1.01;
    write_json(file, j);
  }
  g_quiet = true;  // the failures below are the point of this group
  Result a, c;
  with_data_dir(tmp, [&] {
    a = group_a("NMC");
    c = group_c("NMC");
  });
  r.expect(a.failures > 0, "group a did not notice R1 + 1 %");
  r.expect(c.failures > 0, "group c did not notice R1 + 1 %");
  // the estimator check with a start guess of 79 % instead of 80 %
  const Result b = group_b("NMC", 79.0);
  r.expect(b.failures > 0, "group b did not notice another start guess");
  // lag switched off in the copy: the LFP fit must fall apart
  {
    const fs::path file = tmp / "ecm" / "lfp.json";
    std::ifstream in(file);
    json j = json::parse(in);
    in.close();
    j["K_lag_h"] = 0.0;
    write_json(file, j);
  }
  Result lfp;
  with_data_dir(tmp, [&] { lfp = group_c("LFP"); });
  r.expect(lfp.failures > 0, "group c did not notice K_lag_h = 0");
  g_quiet = false;
  r.note("R1 + 1 %: a " + std::to_string(a.failures) + " and c " + std::to_string(c.failures) + " failures; guess 79 %: b " +
         std::to_string(b.failures) + "; K_lag_h = 0: c(LFP) " + std::to_string(lfp.failures) + " (all expected, all detected)");
  return r;
}

// ---------------------------------------------------------------- the table (requirement 6)
static void print_table() {
  const ReferenceManifest man = load_reference_manifest();
  const char* est_names[3] = {"COULOMB_COUNTING", "KALMAN_FILTER", "AEKF"};
  std::printf("SOC benchmark: RMSE after 10 min and final error, in %% SOC. Start guess 80 %%, voltage noise 0.005 V,\n");
  std::printf("current noise 0.02 C, current offset 0.01 C. Noise: std::mt19937_64 seeds 0, 1, 2 (not NumPy's sequence).\n");
  std::printf("'recorded' = the noisy measurements recorded in data/reference/<chem>_benchmark.csv (PyBaMM truth only,\n");
  std::printf("one realisation, no seed). Default R0 = 0.06 / capacity, Datasheet R0 = dc_resistance_10s_50pct_mohm.\n\n");
  std::printf("%-4s %-15s %-9s %-9s | %-16s | %10s %10s %10s %10s | %10s\n", "chem", "truth", "R0 mode", "R0 [ohm]", "estimator",
              "seed 0", "seed 1", "seed 2", "mean", "recorded");
  for (int quantity = 0; quantity < 2; ++quantity) {
    std::printf("\n%s\n", quantity == 0 ? "RMSE after 10 min [% SOC]" : "Final error [% SOC]");
    for (const char* chem : CHEMS) {
      for (TruthSource source : {TruthSource::RecordedPyBaMM, TruthSource::EcmCell}) {
        for (ResistanceMode mode : {ResistanceMode::Default, ResistanceMode::Datasheet}) {
          SocBenchmarkResult seeds[3];
          for (int s = 0; s < 3; ++s) {
            SocBenchmarkRequest req;
            req.chemistry = chem;
            req.truth = source;
            req.resistance = mode;
            req.seed = static_cast<std::uint64_t>(s);
            seeds[s] = run_soc_benchmark(req);
          }
          SocBenchmarkResult recorded;
          const bool have_recorded = source == TruthSource::RecordedPyBaMM;
          if (have_recorded) {
            const ReferenceTrace tr = load_reference_trace(chem, "benchmark");
            SocTruth truth{tr.info.capacity_ah, tr.t_s, tr.current_a, tr.voltage_v, tr.soc_pct};
            SocBenchmarkRequest req;
            req.chemistry = chem;
            req.resistance = mode;
            recorded = run_soc_benchmark_measured(req, truth, SocMeasurements{tr.meas_current_a, tr.meas_voltage_v});
          }
          for (int m = 0; m < 3; ++m) {
            double v[3];
            for (int s = 0; s < 3; ++s)
              v[s] = quantity == 0 ? seeds[s].estimators[m].rmse_after_10min_pct : seeds[s].estimators[m].final_error_pct;
            char rec[32] = "n/a";
            if (have_recorded)
              std::snprintf(rec, sizeof rec, "%.6f", quantity == 0 ? recorded.estimators[m].rmse_after_10min_pct : recorded.estimators[m].final_error_pct);
            std::printf("%-4s %-15s %-9s %-9.5f | %-16s | %10.6f %10.6f %10.6f %10.6f | %10s\n", chem, to_string(source).c_str(),
                        to_string(mode).c_str(), seeds[0].kalman_r0_ohm, est_names[m], v[0], v[1], v[2], (v[0] + v[1] + v[2]) / 3.0, rec);
          }
        }
      }
    }
  }
  std::printf("\nPython (NumPy seed 0, PyBaMM truth, default R0) RMSE after 10 min from manifest.json, for comparison:\n");
  for (const char* chem : CHEMS)
    std::printf("%-4s CC %.6f  EKF %.6f  AEKF %.6f\n", chem, man.benchmark_rmse_after_10min_pct.at(chem).at("COULOMB_COUNTING"),
                man.benchmark_rmse_after_10min_pct.at(chem).at("KALMAN_FILTER"), man.benchmark_rmse_after_10min_pct.at(chem).at("AEKF"));
}

// ---------------------------------------------------------------- timing
static void timing() {
  using clock = std::chrono::steady_clock;
  const EcmParams p = load_ecm_params("NMC");
  EcmCell cell(p, 100.0);
  const long steps = 10'000'000;
  volatile double sink = 0.0;
  auto t0 = clock::now();
  for (long k = 0; k < steps; ++k) {
    const double current = (k / 1000) % 2 ? -5.0 : 5.0;  // stays near 100 %: no run-away
    cell.step(current, 1.0);
    sink = sink + cell.voltage(current);
  }
  const double step_ns = std::chrono::duration<double, std::nano>(clock::now() - t0).count() / static_cast<double>(steps);
  // the same loop without the voltage read, to see the step alone
  EcmCell cell2(p, 100.0);
  t0 = clock::now();
  for (long k = 0; k < steps; ++k) cell2.step((k / 1000) % 2 ? -5.0 : 5.0, 1.0);
  const double step_only_ns = std::chrono::duration<double, std::nano>(clock::now() - t0).count() / static_cast<double>(steps);
  sink = sink + cell2.soc;
  std::printf("timing: EcmCell step + voltage read %.1f ns, step alone %.1f ns (mean of %ld steps)\n", step_ns, step_only_ns, steps);
  for (TruthSource source : {TruthSource::RecordedPyBaMM, TruthSource::EcmCell}) {
    SocBenchmarkRequest req;
    req.truth = source;
    const int runs = 50;
    t0 = clock::now();
    for (int i = 0; i < runs; ++i) {
      req.seed = static_cast<std::uint64_t>(i);
      sink = sink + run_soc_benchmark(req).estimators[2].rmse_after_10min_pct;
    }
    std::printf("timing: run_soc_benchmark NMC 2700 s, %s truth: %.3f ms (mean of %d runs, files read every time)\n", to_string(source).c_str(),
                std::chrono::duration<double, std::milli>(clock::now() - t0).count() / runs, runs);
  }
  (void)sink;
}

int main(int argc, char** argv) {
  try {
    if (argc > 1 && std::strcmp(argv[1], "--table") == 0) {
      print_table();
      return 0;
    }
    const fs::path tmp = fs::temp_directory_path() / "gaia_test_cell_data";
    std::printf("data dir: %s\n", data_dir().c_str());
    report("closed form (ecm.py self-check)", group_closed_form());
    for (const char* chem : CHEMS) report(std::string("a. cell vs prototype ") + chem, group_a(chem));
    for (const char* chem : CHEMS) report(std::string("b. estimators vs Python ") + chem, group_b(chem));
    for (const char* chem : CHEMS) report(std::string("c. stated error ") + chem, group_c(chem));
    report("reference data errors", group_reference_errors(tmp));
    for (const char* chem : CHEMS) report(std::string("d. cell lab ") + chem, group_d(chem));
    for (const char* chem : CHEMS)
      for (TruthSource source : {TruthSource::RecordedPyBaMM, TruthSource::EcmCell})
        report(std::string("e. benchmark ") + chem + (source == TruthSource::EcmCell ? " ecm truth" : " rec truth"), group_e(chem, source));
    for (const char* chem : CHEMS) report(std::string("e. noise statistics ") + chem, group_noise(chem));
    report("e. resistance modes, arguments", group_resistance_and_args());
    report("f. the test can fail", group_negative(tmp));
    fs::remove_all(tmp);
    timing();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "exception: %s\n", e.what());
    return 1;
  }
  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
