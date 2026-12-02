#include "gaia/cell_lab.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace gaia {

std::string to_string(CellMode mode) { return mode == CellMode::Discharge ? "discharge" : "charge"; }

std::string to_string(StopReason reason) {
  switch (reason) {
    case StopReason::LowerCutoff: return "lower cut-off";
    case StopReason::UpperCutoff: return "upper cut-off";
    case StopReason::SocLimit: return "SOC limit";
    case StopReason::MaxTime: return "maximum time";
  }
  return "";
}

static std::string upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
  return s;
}

static void require_finite_positive(double x, const char* what) {
  if (!std::isfinite(x) || !(x > 0.0)) throw std::invalid_argument(std::string(what) + " must be a positive number");
}

CellRun run_cell(const CellRequest& req) {
  require_finite_positive(req.c_rate, "c_rate");
  require_finite_positive(req.dt_s, "dt_s");
  if (req.max_time_s) require_finite_positive(*req.max_time_s, "max_time_s");
  if (req.start_soc_pct && !std::isfinite(*req.start_soc_pct))
    throw std::invalid_argument("start_soc_pct must be a finite number");
  if (req.ambient_k) require_finite_positive(*req.ambient_k, "ambient_k");

  EcmParams params = req.params ? *req.params : load_ecm_params(req.chemistry);
  if (req.thermal && !params.has_thermal())
    throw std::invalid_argument("thermal model refused: the parameter set of " + upper(req.chemistry) +
                                " has no thermal constants (R_th, C_th)");
  if (req.ambient_k) params.T_amb = *req.ambient_k;

  const bool discharge = req.mode == CellMode::Discharge;
  const double current = (discharge ? 1.0 : -1.0) * req.c_rate * params.capacity_ah;  // A
  const double start_soc = req.start_soc_pct ? *req.start_soc_pct : (discharge ? 100.0 : 0.0);
  const double max_time = req.max_time_s ? *req.max_time_s : 2.0 * 3600.0 / req.c_rate;
  if (max_time / req.dt_s > 5.0e6) throw std::invalid_argument("run_cell: more than 5 million samples, raise dt_s");

  EcmCell cell(params, start_soc, req.thermal);
  CellRun run;
  run.request = req;
  run.chemistry = upper(params.chemistry);
  run.nominal_capacity_ah = params.capacity_ah;
  run.v_min = params.v_min;
  run.v_max = params.v_max;

  double t = 0.0, ah = 0.0, wh = 0.0;
  for (std::size_t k = 0;; ++k) {
    const double v = cell.voltage(current);
    if (k > 0) wh += std::fabs(current) * (t - run.t_s.back()) / 3600.0 * 0.5 * (run.voltage_v.back() + v);
    run.t_s.push_back(t);
    run.current_a.push_back(current);
    run.voltage_v.push_back(v);
    run.soc_pct.push_back(cell.soc_pct());
    run.temperature_k.push_back(cell.temperature_k());
    run.capacity_ah.push_back(ah);
    run.energy_wh.push_back(wh);

    char text[200];
    if (req.use_cutoffs && discharge && v <= params.v_min) {
      run.stop_reason = StopReason::LowerCutoff;
      std::snprintf(text, sizeof text, "stopped at the lower cut-off %g V after %.1f s", params.v_min, t);
      run.stop_text = text;
      break;
    }
    if (req.use_cutoffs && !discharge && v >= params.v_max) {
      run.stop_reason = StopReason::UpperCutoff;
      std::snprintf(text, sizeof text, "stopped at the upper cut-off %g V after %.1f s", params.v_max, t);
      run.stop_text = text;
      break;
    }
    if (req.use_cutoffs && ((discharge && run.soc_pct.back() <= req.soc_floor_pct) ||
                            (!discharge && run.soc_pct.back() >= req.soc_ceiling_pct))) {
      run.stop_reason = StopReason::SocLimit;
      std::snprintf(text, sizeof text, "stopped at SOC %.1f %% after %.1f s at %.3f V, the %s cut-off %g V was not reached",
                    run.soc_pct.back(), t, v, discharge ? "lower" : "upper", discharge ? params.v_min : params.v_max);
      run.stop_text = text;
      break;
    }
    if (t >= max_time) {
      run.stop_reason = StopReason::MaxTime;
      std::snprintf(text, sizeof text, "stopped at the maximum time %.1f s without reaching a cut-off", max_time);
      run.stop_text = text;
      break;
    }
    const double t_next = std::min(static_cast<double>(k + 1) * req.dt_s, max_time);
    const double dt = t_next - t;
    cell.step(current, dt);
    ah += std::fabs(current) * dt / 3600.0;
    t = t_next;
  }
  return run;
}

std::optional<ReferenceTrace> reference_for(const CellRequest& req) {
  const ReferenceManifest m = load_reference_manifest();
  const std::string chem = upper(req.chemistry);
  const double signed_rate = (req.mode == CellMode::Discharge ? 1.0 : -1.0) * req.c_rate;
  if (req.ambient_k && std::fabs(*req.ambient_k - m.t_init_k) > 1e-9) return std::nullopt;
  const std::string thermal = req.thermal ? "lumped" : "isothermal";
  for (const auto& e : m.files) {
    // trace a = isothermal CC discharge, b = lumped thermal CC discharge, e = charge (c, the DFN overlay, is not a match)
    if (e.chemistry != chem || e.model != "SPMe" || !e.c_rate) continue;
    if (e.trace != "a" && e.trace != "b" && e.trace != "e") continue;
    if (e.thermal != thermal || std::fabs(*e.c_rate - signed_rate) > 1e-9) continue;
    ReferenceTrace t = load_reference_trace(e);
    if (req.start_soc_pct) {
      const double want = req.mode == CellMode::Discharge ? 100.0 : t.soc_pct.front();
      const double tol = req.mode == CellMode::Discharge ? 1e-9 : 0.5;
      if (std::fabs(*req.start_soc_pct - want) > tol) return std::nullopt;
    }
    return t;
  }
  return std::nullopt;
}

CellComparison compare(const CellRun& run, const ReferenceTrace& ref) {
  if (run.t_s.empty()) throw std::invalid_argument("compare: empty run");
  if (ref.t_s.empty() || ref.voltage_v.size() != ref.t_s.size() || ref.soc_pct.size() != ref.t_s.size())
    throw std::invalid_argument("compare: the reference needs t_s, voltage_v and soc_pct");
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const bool with_temp = run.request.thermal && ref.info.thermal == "lumped" && ref.temperature_k.size() == ref.t_s.size();
  CellComparison c;
  std::vector<double> v_model, v_ref, soc_ref;
  double sq_t = 0.0, max_t = 0.0;
  for (std::size_t k = 0; k < ref.t_s.size(); ++k) {
    if (ref.t_s[k] > run.t_s.back()) {
      ++c.points_beyond_run;
      continue;
    }
    v_model.push_back(ecm_interp(ref.t_s[k], run.t_s, run.voltage_v));
    v_ref.push_back(ref.voltage_v[k]);
    soc_ref.push_back(ref.soc_pct[k]);
    if (with_temp) {
      const double d = ecm_interp(ref.t_s[k], run.t_s, run.temperature_k) - ref.temperature_k[k];
      sq_t += d * d;
      max_t = std::max(max_t, std::fabs(d));
    }
  }
  const VoltageError e = voltage_error(v_model, v_ref, soc_ref);
  c.points_10_100 = e.points_10_100;
  c.points_full = e.points_full;
  c.rms_mv_10_100 = e.rms_mv_10_100;
  c.max_mv_10_100 = e.max_mv_10_100;
  c.rms_mv_full = e.rms_mv_full;
  c.max_mv_full = e.max_mv_full;
  c.temp_rms_k = with_temp && !v_ref.empty() ? std::sqrt(sq_t / static_cast<double>(v_ref.size())) : nan;
  c.temp_max_k = with_temp && !v_ref.empty() ? max_t : nan;
  return c;
}

}  // namespace gaia
