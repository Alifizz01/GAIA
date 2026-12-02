// Golden test of the model layer: replays every scenario of tests/golden/model.json (written by
// tests/golden/dump_model.py from the Python package) through the C++ classes and compares every number
// with relative tolerance 1e-6 (absolute 1e-9 near zero), strings and booleans exactly.
// Then a few checks the Python cannot give: sensor noise and cell variation against their sigma, the data
// folder lookup, the enum texts.
//
// usage: test_model [golden.json]      (the path compiled in by CMake is the default)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "gaia/battery_balancing.hpp"
#include "gaia/battery_pack.hpp"
#include "gaia/battery_specs.hpp"
#include "gaia/bms_controller.hpp"
#include "gaia/charging_discharging_simulation.hpp"
#include "gaia/data_dir.hpp"
#include "gaia/fault_injection.hpp"
#include "gaia/hardware_interface.hpp"
#include "gaia/ocv.hpp"
#include "gaia/protection_system.hpp"
#include "gaia/soc_estimation.hpp"

#ifndef GAIA_GOLDEN_JSON
#error "GAIA_GOLDEN_JSON must be defined by CMake"
#endif

using json = nlohmann::json;
using namespace gaia;

// ---------------------------------------------------------------- comparison
namespace golden {

struct Stats {
  long compared = 0;      // numbers compared with the reference
  long exact = 0;         // strings, booleans and nulls compared with the reference
  long failures = 0;
  long checks = 0;        // extra assertions that are not golden comparisons
  double max_rel = 0.0;   // largest |a-b| / max(|a|,|b|) over numbers with max(|a|,|b|) >= 1e-6
  double max_abs = 0.0;   // largest |a-b| over all numbers
  std::string worst;      // where max_rel happened
};

static Stats& stats() {
  static Stats s;
  return s;
}

static void fail(const std::string& what) {
  Stats& s = stats();
  ++s.failures;
  if (s.failures <= 40) std::fprintf(stderr, "FAIL %s\n", what.c_str());
}

static void check(bool ok, const std::string& what) {  // an extra assertion
  ++stats().checks;
  if (!ok) fail("check: " + what);
}

static void cmp(const json& exp, const json& got, const std::string& path) {
  Stats& s = stats();
  if (exp.is_number() && got.is_number()) {
    ++s.compared;
    const double e = exp.get<double>(), a = got.get<double>();
    const double diff = std::fabs(e - a), scale = std::max(std::fabs(e), std::fabs(a));
    s.max_abs = std::max(s.max_abs, diff);
    if (scale >= 1e-6 && diff / scale > s.max_rel) {
      s.max_rel = diff / scale;
      s.worst = path;
    }
    if (!(diff <= std::max(1e-9, 1e-6 * scale))) fail(path + ": expected " + exp.dump() + ", got " + got.dump());
    return;
  }
  if (exp.is_object() && got.is_object()) {
    for (auto it = exp.begin(); it != exp.end(); ++it) {
      if (!got.contains(it.key())) {
        fail(path + "." + it.key() + ": missing in the C++ result");
        continue;
      }
      cmp(it.value(), got.at(it.key()), path + "." + it.key());
    }
    for (auto it = got.begin(); it != got.end(); ++it)
      if (!exp.contains(it.key())) fail(path + "." + it.key() + ": not in the reference");
    return;
  }
  if (exp.is_array() && got.is_array()) {
    if (exp.size() != got.size()) {
      fail(path + ": array length " + std::to_string(exp.size()) + " expected, got " + std::to_string(got.size()));
      return;
    }
    for (std::size_t i = 0; i < exp.size(); ++i) cmp(exp[i], got[i], path + "[" + std::to_string(i) + "]");
    return;
  }
  ++s.exact;
  if (!(exp == got)) fail(path + ": expected " + exp.dump() + ", got " + got.dump());
}

// Does the C++ exception match the Python exception class recorded in the reference?
static bool error_matches(const std::string& py_class, const std::exception& e) {
  if (py_class == "ValueError") return dynamic_cast<const std::invalid_argument*>(&e) != nullptr;
  if (py_class == "KeyError" || py_class == "IndexError") return dynamic_cast<const std::out_of_range*>(&e) != nullptr;
  if (py_class == "FileNotFoundError") return dynamic_cast<const std::runtime_error*>(&e) != nullptr;
  return true;
}

static int finish(const char* what) {
  const Stats& s = stats();
  std::printf("%s: compared %ld numbers and %ld strings/booleans/nulls with the Python reference, "
              "largest relative difference %.3e (at %s), largest absolute difference %.3e, "
              "%ld extra checks, %ld failures\n",
              what, s.compared, s.exact, s.max_rel, s.worst.empty() ? "-" : s.worst.c_str(), s.max_abs, s.checks,
              s.failures);
  if (s.compared == 0) {
    std::printf("%s: nothing was compared\n", what);
    return 1;
  }
  return s.failures == 0 ? 0 : 1;
}

}  // namespace golden

using golden::check;
using golden::cmp;
using golden::fail;

// ---------------------------------------------------------------- scenario replay
static void replay(const json& sc, const std::function<void(const json&)>& setup,
                   const std::function<json(const json&)>& run) {
  const std::string id = sc.at("module").get<std::string>() + "/" + sc.at("name").get<std::string>();
  if (sc.contains("error")) {
    try {
      setup(sc.at("setup"));
      fail(id + ": setup should have thrown " + sc.at("error").get<std::string>());
    } catch (const std::exception& e) {
      ++golden::stats().exact;
      if (!golden::error_matches(sc.at("error"), e))
        fail(id + ": setup threw '" + e.what() + "', which is not a " + sc.at("error").get<std::string>());
    }
    return;
  }
  setup(sc.at("setup"));
  std::size_t k = 0;
  for (const json& op : sc.at("ops")) {
    const std::string path = id + "#" + std::to_string(k++) + ":" + op.at("op").get<std::string>();
    if (op.contains("error")) {
      try {
        run(op);
        fail(path + ": should have thrown " + op.at("error").get<std::string>());
      } catch (const std::exception& e) {
        ++golden::stats().exact;
        if (!golden::error_matches(op.at("error"), e))
          fail(path + ": threw '" + e.what() + "', which is not a " + op.at("error").get<std::string>());
      }
    } else {
      try {
        cmp(op.at("out"), run(op), path);
      } catch (const std::exception& e) {
        fail(path + ": unexpected exception: " + e.what());
      }
    }
  }
}

// ---------------------------------------------------------------- struct -> json (the keys of the Python dicts)
static json obj() { return json::object(); }
static json arr() { return json::array(); }

static json vec(const std::vector<double>& v) {
  json a = arr();
  for (double x : v) a.push_back(x);
  return a;
}

static json j_cell(const CellState& c) {
  json o = obj();
  o["voltage"] = c.voltage;
  o["soc"] = c.soc;
  o["temperature"] = c.temperature;
  o["current"] = c.current;
  o["soh"] = c.soh;
  o["internal_resistance"] = c.internal_resistance;
  o["capacity"] = c.capacity;
  return o;
}

static json j_imbalance(const CellImbalance& c) {
  json o = obj();
  o["max_soc_diff"] = c.max_soc_diff;
  o["min_soc"] = c.min_soc;
  o["max_soc"] = c.max_soc;
  o["avg_soc"] = c.avg_soc;
  o["min_voltage"] = c.min_voltage;
  o["max_voltage"] = c.max_voltage;
  o["voltage_std"] = c.voltage_std;
  o["min_temperature"] = c.min_temperature;
  o["max_temperature"] = c.max_temperature;
  o["temperature_std"] = c.temperature_std;
  return o;
}

static json j_stats(const PackStatistics& s) {
  json o = obj();
  o["pack_voltage"] = s.pack_voltage;
  o["pack_current"] = s.pack_current;
  o["pack_soc"] = s.pack_soc;
  o["pack_soh"] = s.pack_soh;
  o["pack_power"] = s.pack_power;
  o["configuration"] = s.configuration;
  o["total_cells"] = s.total_cells;
  o["imbalance"] = j_imbalance(s.imbalance);
  o["faulty_cells"] = s.faulty_cells;
  return o;
}

static json j_pairs(const std::vector<std::pair<int, int>>& v) {
  json a = arr();
  for (auto& p : v) a.push_back(json::array({p.first, p.second}));
  return a;
}

static json j_fault_values(const std::vector<ProtectionFaultType>& f) {
  json a = arr();
  for (auto x : f) a.push_back(to_string(x));
  return a;
}

static json j_details(const ProtectionDetails& d) {
  json o = obj();
  if (d.voltage) {
    json v = obj();
    v["max_voltage"] = d.voltage->max_voltage;
    v["min_voltage"] = d.voltage->min_voltage;
    json fc = arr();
    for (const auto& c : d.voltage->fault_cells) {
      json e = obj();
      e["cell"] = c.cell;
      e["fault"] = c.fault;
      e["voltage"] = c.voltage;
      fc.push_back(e);
    }
    v["fault_cells"] = fc;
    o["voltage"] = v;
  }
  if (d.current) {
    json c = obj();
    c["current"] = d.current->current;
    if (d.current->short_circuit) c["short_circuit"] = true;
    if (d.current->rise_rate) c["rise_rate"] = *d.current->rise_rate;
    if (d.current->overcurrent_type) c["overcurrent_type"] = *d.current->overcurrent_type;
    o["current"] = c;
  }
  if (d.temperature) {
    json t = obj();
    t["max_temperature"] = d.temperature->max_temperature;
    t["min_temperature"] = d.temperature->min_temperature;
    json fs = arr();
    for (const auto& s : d.temperature->fault_sensors) {
      json e = obj();
      e["sensor"] = s.sensor;
      e["fault"] = s.fault;
      e["temperature"] = s.temperature;
      fs.push_back(e);
    }
    t["fault_sensors"] = fs;
    o["temperature"] = t;
  }
  if (d.imbalance) {
    json i = obj();
    i["voltage_diff"] = d.imbalance->voltage_diff;
    i["soc_diff"] = d.imbalance->soc_diff;
    i["imbalance"] = j_imbalance(d.imbalance->imbalance);
    if (d.imbalance->fault) i["fault"] = *d.imbalance->fault;
    o["imbalance"] = i;
  }
  return o;
}

static json j_result(const ProtectionResult& r) {
  json o = obj();
  o["has_fault"] = r.has_fault;
  o["level"] = to_string(r.level);
  o["faults"] = j_fault_values(r.faults);
  o["details"] = j_details(r.details);
  return o;
}

static json j_opt(const std::optional<double>& v) { return v ? json(*v) : json(nullptr); }

static json j_fault(const Fault& f) {
  json o = obj();
  o["fault_type"] = to_string(f.fault_type);
  o["cell_position"] = f.cell_position ? json::array({f.cell_position->first, f.cell_position->second}) : json(nullptr);
  o["severity"] = f.severity;
  o["start_time"] = f.start_time;
  o["duration"] = j_opt(f.duration);
  json p = obj();
  for (auto& kv : f.parameters) p[kv.first] = kv.second;
  o["parameters"] = p;
  return o;
}

static json j_charge_profile(const ChargingProfile& p) {
  json o = obj();
  o["mode"] = to_string(p.mode);
  o["cc_current"] = p.cc_current;
  o["cv_voltage"] = p.cv_voltage;
  o["termination_current"] = p.termination_current;
  o["max_time"] = j_opt(p.max_time);
  o["temperature_limit"] = p.temperature_limit;
  return o;
}

static json j_discharge_profile(const DischargingProfile& p) {
  json o = obj();
  o["mode"] = to_string(p.mode);
  o["current"] = j_opt(p.current);
  o["power"] = j_opt(p.power);
  o["resistance"] = j_opt(p.resistance);
  o["min_voltage"] = p.min_voltage;
  o["max_time"] = j_opt(p.max_time);
  return o;
}

static json j_sim_cell(const SimCellState& c) {
  json o = obj();
  o["capacity"] = c.capacity;
  o["internal_resistance"] = c.internal_resistance;
  o["r1"] = c.r1;
  o["tau"] = c.tau;
  o["thermal_mass"] = c.thermal_mass;
  o["h_a"] = c.h_a;
  o["soc"] = c.soc;
  o["v_rc"] = c.v_rc;
  o["temperature"] = c.temperature;
  o["current"] = c.current;
  o["soh"] = c.soh;
  o["voltage"] = c.voltage;
  o["leak_current"] = c.leak_current;  // the Python adds the key on demand; the reference lists 0.0 when absent
  return o;
}

static std::optional<double> get_opt(const json& j, const char* key) {
  if (!j.contains(key) || j.at(key).is_null()) return std::nullopt;
  return j.at(key).get<double>();
}

// ---------------------------------------------------------------- ocv
static void module_ocv(const json& sc) {
  std::optional<OCVCurve> own;
  const OCVCurve* c = nullptr;
  replay(
      sc,
      [&](const json& s) {
        if (s.contains("chemistry")) {
          c = &ocv_curve(s.at("chemistry").get<std::string>());
        } else {
          const json& syn = s.at("synthetic");
          own.emplace(syn.at("soc").get<std::vector<double>>(), syn.at("ocv").get<std::vector<double>>(),
                      syn.value("chemistry", std::string()));
          c = &*own;
        }
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "ocv") return c->ocv(op.at("x"));
        if (n == "soc_from_ocv") return c->soc_from_ocv(op.at("x"));
        if (n == "slope") return op.contains("h") ? c->slope(op.at("x"), op.at("h")) : c->slope(op.at("x"));
        if (n == "v_min") return c->v_min();
        if (n == "v_max") return c->v_max();
        if (n == "table") {
          json o = obj();
          o["soc"] = vec(c->soc);
          o["v"] = vec(c->v);
          o["chemistry"] = c->chemistry;
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- battery_pack
static void module_pack(const json& sc) {
  std::unique_ptr<BatteryPack> p;
  replay(
      sc,
      [&](const json& s) {
        if (s.contains("initial_temperature"))
          p = std::make_unique<BatteryPack>(s.at("series"), s.at("parallel"), "NMC", "SPM", s.at("initial_temperature"));
        else
          p = std::make_unique<BatteryPack>(s.at("series"), s.at("parallel"));
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "update") {
          std::optional<double> soh;
          if (op.contains("soh")) soh = op.at("soh").get<double>();
          p->update_cell_state(op.at("s"), op.at("p"), op.at("voltage"), op.at("soc"), op.at("temperature"),
                               op.at("current"), soh);
          return nullptr;
        }
        if (n == "voltage") return p->get_pack_voltage();
        if (n == "current") return p->get_pack_current();
        if (n == "soc") return p->get_pack_soc();
        if (n == "soh") return p->get_pack_soh();
        if (n == "imbalance") return j_imbalance(p->get_cell_imbalance());
        if (n == "faulty") {
          if (!op.contains("voltage_threshold") && !op.contains("temp_threshold")) return j_pairs(p->detect_faulty_cells());
          return j_pairs(p->detect_faulty_cells(op.value("voltage_threshold", 0.5), op.value("temp_threshold", 60.0)));
        }
        if (n == "stats") return j_stats(p->get_pack_statistics());
        if (n == "cells") {
          json a = arr();
          for (const auto& g : p->cells) {
            json row = arr();
            for (const auto& c : g) row.push_back(j_cell(c));
            a.push_back(row);
          }
          return a;
        }
        if (n == "attrs") {
          json o = obj();
          o["cells_in_series"] = p->cells_in_series;
          o["cells_in_parallel"] = p->cells_in_parallel;
          o["total_cells"] = p->total_cells;
          o["nominal_voltage_per_cell"] = p->nominal_voltage_per_cell;
          o["nominal_capacity_per_cell"] = p->nominal_capacity_per_cell;
          o["pack_voltage"] = p->pack_voltage;
          o["pack_capacity"] = p->pack_capacity;
          o["balancing_enabled"] = p->balancing_enabled;
          o["balancing_threshold"] = p->balancing_threshold;
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- soc_estimation
static SOCModel soc_model(const json& m) {
  SOCModel model;
  model.chemistry = m.value("chemistry", std::string());
  model.r0 = get_opt(m, "r0");
  model.r1 = get_opt(m, "r1");
  model.tau = m.value("tau", 30.0);
  model.initial_covariance = m.value("initial_covariance", 0.01);
  model.process_noise = m.value("process_noise", 1e-7);
  model.measurement_noise = m.value("measurement_noise", 2.5e-5);
  return model;
}

static void module_soc(const json& sc) {
  std::optional<CoulombCountingSOC> cc;
  std::optional<KalmanFilterSOC> kf;
  std::optional<AdaptiveExtendedKalmanFilterSOC> aekf;
  std::optional<SOCEstimator> est;
  auto kalman = [&]() -> KalmanFilterSOC* {
    if (kf) return &*kf;
    if (aekf) return &*aekf;
    if (est) return est->kalman();
    return nullptr;
  };
  auto state = [&]() -> json {
    json o = obj();
    if (CoulombCountingSOC* c = cc ? &*cc : (est ? est->coulomb() : nullptr)) {
      o["nominal_capacity"] = c->nominal_capacity;
      o["current_soc"] = c->current_soc;
      o["coulombic_efficiency"] = c->coulombic_efficiency;
      o["total_charge"] = c->total_charge;
      return o;
    }
    KalmanFilterSOC* k = kalman();
    o["nominal_capacity"] = k->nominal_capacity;
    o["r0"] = k->r0;
    o["r1"] = k->r1;
    o["tau"] = k->tau;
    o["x"] = json::array({k->x[0], k->x[1]});
    o["P"] = json::array({json::array({k->P[0][0], k->P[0][1]}), json::array({k->P[1][0], k->P[1][1]})});
    o["Q"] = json::array({json::array({k->Q[0][0], k->Q[0][1]}), json::array({k->Q[1][0], k->Q[1][1]})});
    o["R"] = k->R;
    o["last_innovation"] = k->last_innovation;
    o["state"] = json::array({json::array({k->state()})});
    if (aekf || (est && est->method == SOCEstimationMethod::AEKF)) {
      // kalman() hands out the base class; the estimator built an AEKF, so the downcast is safe
      const auto* e = static_cast<const AdaptiveExtendedKalmanFilterSOC*>(k);
      o["adaptive_factor"] = e->adaptive_factor;
      o["window_size"] = e->window_size;
      o["innovation_window"] = vec(e->innovation_window);
    }
    return o;
  };
  replay(
      sc,
      [&](const json& s) {
        const std::string t = s.at("type");
        const json a = s.contains("args") ? s.at("args") : obj();
        if (t == "cc") {
          if (a.empty())
            cc.emplace();
          else
            cc.emplace(a.value("nominal_capacity", 50.0), a.value("initial_soc", 100.0), a.value("coulombic_efficiency", 0.98));
        } else if (t == "kf") {
          if (a.empty())
            kf.emplace();
          else
            kf.emplace(a.value("nominal_capacity", 50.0), a.value("initial_soc", 100.0), a.value("initial_covariance", 0.01),
                       a.value("process_noise", 1e-7), a.value("measurement_noise", 2.5e-5), a.value("chemistry", std::string()),
                       get_opt(a, "r0"), get_opt(a, "r1"), a.value("tau", 30.0));
        } else if (t == "aekf") {
          if (a.empty())
            aekf.emplace();
          else
            aekf.emplace(a.value("nominal_capacity", 50.0), a.value("initial_soc", 100.0), a.value("initial_covariance", 0.01),
                         a.value("adaptive_factor", 0.95), a.value("window_size", 20), a.value("process_noise", 1e-7),
                         a.value("measurement_noise", 2.5e-5), a.value("chemistry", std::string()), get_opt(a, "r0"),
                         get_opt(a, "r1"), a.value("tau", 30.0));
        } else if (t == "estimator") {
          const SOCEstimationMethod m = soc_estimation_method_from_name(s.at("method"));
          est.emplace(m, s.value("nominal_capacity", 50.0), s.value("initial_soc", 100.0),
                      soc_model(s.contains("model") ? s.at("model") : obj()));
        } else if (t == "estimator_default") {
          est.emplace();
        } else {
          throw std::logic_error("unknown type " + t);
        }
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "update") {
          if (cc) return cc->update(op.at("current"), op.at("dt"));
          if (kf) return kf->update(op.at("current"), op.at("voltage"), op.at("dt"));
          if (aekf) return aekf->update(op.at("current"), op.at("voltage"), op.at("dt"));
          std::optional<double> v;
          if (op.contains("voltage")) v = op.at("voltage").get<double>();
          return op.contains("dt") ? est->update(op.at("current"), v, op.at("dt")) : est->update(op.at("current"), v);
        }
        if (n == "get_soc") return cc ? cc->get_soc() : (kf ? kf->get_soc() : (aekf ? aekf->get_soc() : est->get_soc()));
        if (n == "reset") {
          if (cc) {
            if (op.contains("initial_soc")) cc->reset(op.at("initial_soc")); else cc->reset();
          } else {
            if (op.contains("initial_soc")) est->reset(op.at("initial_soc")); else est->reset();
          }
          return nullptr;
        }
        if (n == "state") return state();
        if (n == "set_x0") {
          kalman()->x[0] = op.at("value");
          return nullptr;
        }
        if (n == "ocv_from_soc") return kalman()->ocv_from_soc(op.at("x"));
        if (n == "sequence") {
          const auto cur = op.at("currents").get<std::vector<double>>();
          const auto volt = op.at("voltages").get<std::vector<double>>();
          const double dt = op.at("dt");
          std::vector<double> socs, innov, rr;
          for (std::size_t i = 0; i < cur.size(); ++i) {
            if (cc) socs.push_back(cc->update(cur[i], dt));
            else if (kf) socs.push_back(kf->update(cur[i], volt[i], dt));
            else if (aekf) socs.push_back(aekf->update(cur[i], volt[i], dt));
            else socs.push_back(est->update(cur[i], volt[i], dt));
            if (KalmanFilterSOC* k = kalman()) {
              innov.push_back(k->last_innovation);
              rr.push_back(k->R);
            }
          }
          json o = obj();
          o["soc"] = vec(socs);
          if (!innov.empty()) {
            o["innovation"] = vec(innov);
            o["R"] = vec(rr);
          }
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- protection_system
static ProtectionConfig protection_config(const json& c) {
  ProtectionConfig p;
  auto set = [&](double& field, const char* key) {
    if (c.contains(key)) field = c.at(key).get<double>();
  };
  set(p.overvoltage_threshold, "overvoltage_threshold");
  set(p.undervoltage_threshold, "undervoltage_threshold");
  set(p.overvoltage_warning, "overvoltage_warning");
  set(p.undervoltage_warning, "undervoltage_warning");
  set(p.overcurrent_charge_threshold, "overcurrent_charge_threshold");
  set(p.overcurrent_discharge_threshold, "overcurrent_discharge_threshold");
  set(p.short_circuit_threshold, "short_circuit_threshold");
  set(p.short_circuit_time, "short_circuit_time");
  set(p.short_circuit_rise_rate, "short_circuit_rise_rate");
  set(p.overtemperature_threshold, "overtemperature_threshold");
  set(p.undertemperature_threshold, "undertemperature_threshold");
  set(p.overtemperature_warning, "overtemperature_warning");
  set(p.undertemperature_warning, "undertemperature_warning");
  set(p.imbalance_threshold, "imbalance_threshold");
  set(p.overcurrent_threshold, "overcurrent_threshold");
  return p;
}

static std::unique_ptr<BatteryPack> build_pack(const json& spec) {
  const json& groups = spec.at("cells");
  auto p = std::make_unique<BatteryPack>(static_cast<int>(groups.size()), groups.empty() ? 1 : static_cast<int>(groups[0].size()));
  for (std::size_t s = 0; s < groups.size(); ++s)
    for (std::size_t q = 0; q < groups[s].size(); ++q) {
      const json& c = groups[s][q];
      p->update_cell_state(static_cast<int>(s), static_cast<int>(q), c.at("voltage"), c.at("soc"), c.at("temperature"),
                           c.at("current"));
    }
  return p;
}

static void module_protection(const json& sc) {
  std::unique_ptr<ProtectionSystem> ps;
  replay(
      sc, [&](const json& s) { ps = std::make_unique<ProtectionSystem>(protection_config(s.at("config"))); },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "check") {
          std::unique_ptr<BatteryPack> pack;
          if (op.contains("pack") && !op.at("pack").is_null()) pack = build_pack(op.at("pack"));
          const auto v = op.at("cell_voltages").get<std::vector<double>>();
          const auto t = op.at("temperatures").get<std::vector<double>>();
          if (op.contains("dt")) return j_result(ps->check_protections(v, op.at("pack_current"), t, pack.get(), op.at("dt")));
          return j_result(ps->check_protections(v, op.at("pack_current"), t, pack.get()));
        }
        if (n == "state") {
          json o = obj();
          o["active_faults"] = j_fault_values(ps->get_active_faults());
          o["short_circuit_detected"] = ps->short_circuit_detected;
          o["last_current"] = ps->last_current;
          o["fault_history"] = arr();
          check(ps->fault_history.empty(), "fault_history stays empty");
          return o;
        }
        if (n == "clear") {
          ps->clear_faults();
          return nullptr;
        }
        if (n == "priority") return ps->_get_level_priority(protection_level_from_value(op.at("level")));
        if (n == "thresholds") {
          json o = obj();
          o["overvoltage_threshold"] = ps->overvoltage_threshold;
          o["undervoltage_threshold"] = ps->undervoltage_threshold;
          o["overvoltage_warning"] = ps->overvoltage_warning;
          o["undervoltage_warning"] = ps->undervoltage_warning;
          o["overcurrent_charge_threshold"] = ps->overcurrent_charge_threshold;
          o["overcurrent_discharge_threshold"] = ps->overcurrent_discharge_threshold;
          o["short_circuit_threshold"] = ps->short_circuit_threshold;
          o["short_circuit_time"] = ps->short_circuit_time;
          o["short_circuit_rise_rate"] = ps->short_circuit_rise_rate;
          o["overtemperature_threshold"] = ps->overtemperature_threshold;
          o["undertemperature_threshold"] = ps->undertemperature_threshold;
          o["overtemperature_warning"] = ps->overtemperature_warning;
          o["undertemperature_warning"] = ps->undertemperature_warning;
          o["imbalance_threshold"] = ps->imbalance_threshold;
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- battery_balancing
static std::vector<double> socs_of(const BatteryPack& p) {
  std::vector<double> v;
  for (const auto& g : p.cells)
    for (const auto& c : g) v.push_back(c.soc);
  return v;
}

static json j_balance_result(const BalanceResult& r) {
  json o = obj();
  o["method"] = r.method;
  if (r.power_dissipated) o["power_dissipated"] = *r.power_dissipated;
  if (r.energy_transferred) o["energy_transferred"] = *r.energy_transferred;
  o["imbalance_before"] = j_imbalance(r.imbalance_before);
  o["imbalance_after"] = j_imbalance(r.imbalance_after);
  if (r.active_cells) o["active_cells"] = *r.active_cells;
  return o;
}

static void module_balancing(const json& sc) {
  std::optional<PassiveBalancing> passive;
  std::optional<ActiveBalancing> active;
  std::optional<BatteryBalancer> balancer;
  std::unique_ptr<BatteryPack> pack;
  replay(
      sc,
      [&](const json& s) {
        const std::string k = s.at("kind");
        const json a = s.contains("args") ? s.at("args") : obj();
        if (k == "passive") {
          if (a.empty()) passive.emplace();
          else passive.emplace(a.value("balancing_current", 0.1), a.value("balancing_threshold", 0.02), a.value("resistor_value", 10.0));
        } else if (k == "active") {
          if (a.empty()) active.emplace();
          else active.emplace(a.value("balancing_efficiency", 0.85), a.value("balancing_threshold", 0.02), a.value("max_balancing_current", 2.0));
        } else {
          balancer.emplace(balancing_method_from_name(s.at("method")), a.value("balancing_threshold", 0.02));
        }
        if (s.contains("pack")) pack = build_pack(s.at("pack"));
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "calc") {
          json a = arr();
          if (passive) {
            for (const auto& kv : passive->calculate_balancing_action(*pack))
              a.push_back(json::array({json::array({kv.first.first, kv.first.second}), kv.second}));
          } else {
            for (const auto& t : active->calculate_balancing_action(*pack))
              a.push_back(json::array({json::array({t.source.first, t.source.second}),
                                       json::array({t.target.first, t.target.second}), t.current}));
          }
          return a;
        }
        if (n == "apply") {
          json o = obj();
          o["result"] = passive ? passive->apply_balancing(*pack, op.at("dt")) : active->apply_balancing(*pack, op.at("dt"));
          o["socs"] = vec(socs_of(*pack));
          return o;
        }
        if (n == "balance") {
          json o = obj();
          o["result"] = j_balance_result(balancer->balance(*pack, op.at("dt")));
          o["socs"] = vec(socs_of(*pack));
          return o;
        }
        if (n == "needed") return balancer->is_balancing_needed(*pack);
        if (n == "active_cells") {
          json a = arr();
          for (const auto& c : passive->active_cells) a.push_back(json::array({c.first, c.second}));
          return a;
        }
        if (n == "socs") return vec(socs_of(*pack));
        if (n == "set_capacity") {
          pack->nominal_capacity_per_cell = op.at("value");
          return nullptr;
        }
        if (n == "set_soc") {
          pack->cells[op.at("s").get<int>()][op.at("p").get<int>()].soc = op.at("value");
          return nullptr;
        }
        if (n == "attrs") {
          json o = obj();
          if (balancer) {
            o["balancing_threshold"] = balancer->passive ? balancer->passive->balancing_threshold : balancer->active->balancing_threshold;
            if (balancer->passive) {
              o["balancing_current"] = balancer->passive->balancing_current;
              o["resistor_value"] = balancer->passive->resistor_value;
            } else {
              o["balancing_efficiency"] = balancer->active->balancing_efficiency;
              o["max_balancing_current"] = balancer->active->max_balancing_current;
            }
            o["method"] = to_string(balancer->method);
            o["balancer"] = balancer->passive ? "PassiveBalancing" : "ActiveBalancing";
          } else {
            if (passive) {
              o["balancing_threshold"] = passive->balancing_threshold;
              o["balancing_current"] = passive->balancing_current;
              o["resistor_value"] = passive->resistor_value;
            } else {
              o["balancing_threshold"] = active->balancing_threshold;
              o["balancing_efficiency"] = active->balancing_efficiency;
              o["max_balancing_current"] = active->max_balancing_current;
            }
            o["method"] = nullptr;
            o["balancer"] = nullptr;
          }
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- fault_injection
static Fault fault_from(const json& d) {
  std::optional<std::pair<int, int>> pos;
  if (d.contains("cell_position") && !d.at("cell_position").is_null())
    pos = std::make_pair(d.at("cell_position")[0].get<int>(), d.at("cell_position")[1].get<int>());
  return Fault(fault_type_from_value(d.at("type")), pos, d.value("severity", 1.0), d.value("start_time", 0.0),
               get_opt(d, "duration"));
}

static void module_faults(const json& sc) {
  std::unique_ptr<FaultInjector> fi;
  auto faults = [](const std::vector<Fault>& v) {
    json a = arr();
    for (const auto& f : v) a.push_back(j_fault(f));
    return a;
  };
  replay(
      sc, [&](const json&) { fi = std::make_unique<FaultInjector>(); },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "inject") {
          fi->inject_fault(fault_from(op.at("fault")));
          return j_fault(fi->active_faults.back());
        }
        if (n == "remove") {
          std::optional<std::pair<int, int>> pos;
          if (op.contains("cell_position") && !op.at("cell_position").is_null())
            pos = std::make_pair(op.at("cell_position")[0].get<int>(), op.at("cell_position")[1].get<int>());
          fi->remove_fault(fault_type_from_value(op.at("type")), pos);
          return nullptr;
        }
        if (n == "clear") {
          fi->clear_all_faults();
          return nullptr;
        }
        if (n == "apply") {
          const json& st = op.at("state");
          FaultCellState in;
          in.voltage = get_opt(st, "voltage");
          in.current = get_opt(st, "current");
          in.temperature = get_opt(st, "temperature");
          in.internal_resistance = get_opt(st, "internal_resistance");
          in.capacity = get_opt(st, "capacity");
          const FaultCellState r = fi->apply_faults(in, op.at("time"));
          json o = obj();
          if (r.voltage) o["voltage"] = *r.voltage;
          if (r.current) o["current"] = *r.current;
          if (r.temperature) o["temperature"] = *r.temperature;
          if (r.internal_resistance) o["internal_resistance"] = *r.internal_resistance;
          if (r.capacity) o["capacity"] = *r.capacity;
          return o;
        }
        if (n == "active") return faults(fi->get_active_faults());
        if (n == "history") return faults(fi->fault_history);
        if (n == "stats") {
          const FaultStatistics s = fi->get_fault_statistics();
          json o = obj();
          o["total_faults_injected"] = s.total_faults_injected;
          o["active_faults"] = s.active_faults;
          json t = obj();
          for (auto& kv : s.fault_types) t[kv.first] = kv.second;
          o["fault_types"] = t;
          return o;
        }
        if (n == "scenario") return faults(fi->create_fault_scenario(op.at("name")));
        if (n == "params") {
          json o = obj();
          for (auto& kv : fi->fault_parameters) {
            json p = obj();
            for (auto& q : kv.second) p[q.first] = q.second;
            o[to_string(kv.first)] = p;
          }
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- charging_discharging
static ChargingProfile charge_profile(const json& d) {
  ChargingProfile p(charging_mode_from_value(d.at("mode")));
  if (d.contains("cc_current")) p.cc_current = d.at("cc_current");
  if (d.contains("cv_voltage")) p.cv_voltage = d.at("cv_voltage");
  if (d.contains("termination_current")) p.termination_current = d.at("termination_current");
  p.max_time = get_opt(d, "max_time");
  if (d.contains("temperature_limit")) p.temperature_limit = d.at("temperature_limit");
  return p;
}

static DischargingProfile discharge_profile(const json& d) {
  DischargingProfile p(discharging_mode_from_value(d.at("mode")));
  p.current = get_opt(d, "current");
  p.power = get_opt(d, "power");
  p.resistance = get_opt(d, "resistance");
  if (d.contains("min_voltage")) p.min_voltage = d.at("min_voltage");
  p.max_time = get_opt(d, "max_time");
  return p;
}

static void module_cd(const json& sc) {
  std::optional<ChargingController> cc;
  std::optional<DischargingController> dcn;
  std::optional<ChargeDischargeSimulator> sim;
  replay(
      sc,
      [&](const json& s) {
        const std::string k = s.at("kind");
        if (k == "charging") {
          cc.emplace(charge_profile(s.at("profile")));
        } else if (k == "discharging") {
          std::function<double(double)> load;
          if (s.contains("load") && !s.at("load").is_null()) {
            const double a = s.at("load").at("a"), b = s.at("load").at("b");
            load = [a, b](double t) { return a + b * t; };
          }
          dcn.emplace(discharge_profile(s.at("profile")), load);
        } else {
          std::optional<ChargingProfile> c;
          std::optional<DischargingProfile> d;
          if (s.contains("charging")) c = charge_profile(s.at("charging"));
          if (s.contains("discharging")) d = discharge_profile(s.at("discharging"));
          sim.emplace(c, d);
        }
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        const bool nc = op.contains("nominal_capacity");
        if (n == "charge_current")
          return nc ? cc->calculate_current(op.at("voltage"), op.at("soc"), op.at("temperature"), op.at("nominal_capacity"))
                    : cc->calculate_current(op.at("voltage"), op.at("soc"), op.at("temperature"));
        if (n == "discharge_current") {
          if (!op.contains("time") && !nc) return dcn->calculate_current(op.at("voltage"), op.at("soc"));
          return dcn->calculate_current(op.at("voltage"), op.at("soc"), op.value("time", 0.0), op.value("nominal_capacity", 50.0));
        }
        if (n == "state") {
          json o = obj();
          if (cc) {
            o["charging_phase"] = cc->charging_phase;
            o["is_complete"] = cc->is_complete;
            o["done"] = cc->is_charging_complete();
          } else {
            o["is_complete"] = dcn->is_complete;
            o["done"] = dcn->is_discharging_complete();
          }
          return o;
        }
        if (n == "charge_step") {
          const ChargingStep r = nc ? sim->simulate_charging_step(op.at("voltage"), op.at("soc"), op.at("temperature"), op.at("dt"), op.at("nominal_capacity"))
                                    : sim->simulate_charging_step(op.at("voltage"), op.at("soc"), op.at("temperature"), op.at("dt"));
          json o = obj();
          o["current"] = r.current;
          o["energy_added"] = r.energy_added;
          o["is_complete"] = r.is_complete;
          o["phase"] = r.phase;
          return o;
        }
        if (n == "discharge_step") {
          const DischargingStep r = nc ? sim->simulate_discharging_step(op.at("voltage"), op.at("soc"), op.at("time"), op.at("dt"), op.at("nominal_capacity"))
                                       : sim->simulate_discharging_step(op.at("voltage"), op.at("soc"), op.at("time"), op.at("dt"));
          json o = obj();
          o["current"] = r.current;
          o["energy_removed"] = r.energy_removed;
          o["is_complete"] = r.is_complete;
          return o;
        }
        if (n == "profile") {
          const std::string w = op.at("which");
          const bool has = op.contains("c_rate");
          if (w == "standard_charging")
            return j_charge_profile(has ? sim->create_standard_charging_profile(op.at("c_rate")) : sim->create_standard_charging_profile());
          if (w == "fast_charging")
            return j_charge_profile(has ? sim->create_fast_charging_profile(op.at("c_rate")) : sim->create_fast_charging_profile());
          return j_discharge_profile(has ? sim->create_standard_discharging_profile(op.at("c_rate")) : sim->create_standard_discharging_profile());
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- hardware_interface
static PackConfig pack_config(const json& c) {
  PackConfig p;
  p.cells_in_series = c.value("cells_in_series", p.cells_in_series);
  p.cells_in_parallel = c.value("cells_in_parallel", p.cells_in_parallel);
  p.nominal_capacity = c.value("nominal_capacity", p.nominal_capacity);
  p.chemistry = c.value("chemistry", p.chemistry);
  p.initial_soc = c.value("initial_soc", p.initial_soc);
  p.initial_temperature = get_opt(c, "initial_temperature");
  p.ambient_temperature = c.value("ambient_temperature", p.ambient_temperature);
  p.balance_current = c.value("balance_current", p.balance_current);
  p.sensor_noise = c.value("sensor_noise", p.sensor_noise);
  if (c.contains("seed")) p.seed = c.at("seed").get<std::uint64_t>();
  if (c.contains("cell_variation")) {
    p.cell_variation.capacity = c.at("cell_variation").value("capacity", 0.0);
    p.cell_variation.resistance = c.at("cell_variation").value("resistance", 0.0);
    p.cell_variation.soc = c.at("cell_variation").value("soc", 0.0);
  }
  return p;
}

static void module_hw(const json& sc) {
  std::unique_ptr<SimulationHardwareInterface> h;
  replay(
      sc,
      [&](const json& s) {
        PackConfig cfg = pack_config(s.at("config"));
        cfg.sensor_noise = false;  // the dump always sets sensor_noise False and no cell_variation
        h = std::make_unique<SimulationHardwareInterface>(cfg);
        if (s.value("initialize", true)) h->initialize();
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        if (n == "initialize") return h->initialize();
        if (n == "close") {
          h->close();
          return nullptr;
        }
        if (n == "connected") return h->is_connected();
        if (n == "read_v") return h->read_cell_voltage(op.at("id"));
        if (n == "read_all_v") return vec(h->read_all_cell_voltages());
        if (n == "read_i") return h->read_pack_current();
        if (n == "read_t") return h->read_temperature(op.at("id"));
        if (n == "read_all_t") return vec(h->read_all_temperatures());
        if (n == "enable_charge") return h->enable_charge(op.at("value"));
        if (n == "enable_discharge") return h->enable_discharge(op.at("value"));
        if (n == "enable_balance") return h->enable_balance(op.at("id"), op.at("value"));
        if (n == "update") {
          if (op.contains("current")) h->update_simulation(op.at("dt"), op.at("current").get<double>());
          else h->update_simulation(op.at("dt"));
          return nullptr;
        }
        if (n == "set_cell") {
          const json& st = op.at("state");
          CellStateUpdate u;
          u.capacity = get_opt(st, "capacity");
          u.internal_resistance = get_opt(st, "internal_resistance");
          u.r1 = get_opt(st, "r1");
          u.tau = get_opt(st, "tau");
          u.thermal_mass = get_opt(st, "thermal_mass");
          u.h_a = get_opt(st, "h_a");
          u.soc = get_opt(st, "soc");
          u.v_rc = get_opt(st, "v_rc");
          u.temperature = get_opt(st, "temperature");
          u.current = get_opt(st, "current");
          u.soh = get_opt(st, "soh");
          u.voltage = get_opt(st, "voltage");
          u.leak_current = get_opt(st, "leak_current");
          h->set_cell_state(op.at("id"), u);
          return nullptr;
        }
        if (n == "get_cell") {
          const auto c = h->get_cell_state(op.at("id"));
          return c ? j_sim_cell(*c) : obj();
        }
        if (n == "get_all") {
          json a = arr();
          for (const auto& c : h->get_all_cell_states()) a.push_back(j_sim_cell(c));
          return a;
        }
        if (n == "info") {
          const HardwareInfo i = h->get_hardware_info();
          json o = obj();
          o["type"] = i.type;
          o["model"] = i.model;
          o["cells_in_series"] = i.cells_in_series;
          o["cells_in_parallel"] = i.cells_in_parallel;
          o["total_cells"] = i.total_cells;
          o["chemistry"] = i.chemistry;
          o["charge_enabled"] = i.charge_enabled;
          o["discharge_enabled"] = i.discharge_enabled;
          o["connected"] = i.connected;
          return o;
        }
        if (n == "attrs") {
          json o = obj();
          o["total_cells"] = h->total_cells;
          o["cells_in_series"] = h->cells_in_series;
          o["cells_in_parallel"] = h->cells_in_parallel;
          o["chemistry"] = h->chemistry;
          o["ambient_temperature"] = h->ambient_temperature;
          o["balance_current"] = h->balance_current;
          o["charge_enabled"] = h->charge_enabled;
          o["discharge_enabled"] = h->discharge_enabled;
          json b = arr();
          for (int i = 0; i < h->total_cells; ++i) b.push_back(static_cast<bool>(h->balancing_enabled[i]));
          o["balancing_enabled"] = b;
          o["pack_current"] = h->pack_current;
          o["requested_current"] = h->requested_current;
          o["current_time"] = h->current_time;
          o["time_step"] = h->time_step;
          o["connected"] = h->connected;
          o["voltage_noise_std"] = h->voltage_noise_std;
          o["current_noise_std"] = h->current_noise_std;
          o["temperature_noise_std"] = h->temperature_noise_std;
          return o;
        }
        if (n == "set_ambient") {
          h->ambient_temperature = op.at("value");
          return nullptr;
        }
        if (n == "run") {
          json rec = arr();
          const int every = op.value("every", 1);
          for (int k = 0; k < op.at("steps").get<int>(); ++k) {
            if (op.contains("current")) h->update_simulation(op.at("dt"), op.at("current").get<double>());
            else h->update_simulation(op.at("dt"));
            if ((k + 1) % every == 0) {
              json r = obj();
              r["pack_current"] = h->pack_current;
              json cells = arr();
              for (const auto& c : h->cell_states) cells.push_back(json::array({c.soc, c.voltage, c.temperature, c.v_rc, c.current}));
              r["cells"] = cells;
              rec.push_back(r);
            }
          }
          return rec;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- bms_controller
// Hardware that returns what the script says and records every command the BMS gives.
class ScriptedHW : public HardwareInterface {
 public:
  ScriptedHW(int n, bool init_ok) : init_ok(init_ok), voltages(static_cast<std::size_t>(n), 3.7), temps(static_cast<std::size_t>(n), 298.15) {}
  bool initialize() override {
    calls.push_back(json::array({"initialize"}));
    return init_ok;
  }
  void close() override { calls.push_back(json::array({"close"})); }
  bool is_connected() const override { return true; }
  double read_cell_voltage(int i) override { return voltages.at(static_cast<std::size_t>(i)); }
  std::vector<double> read_all_cell_voltages() override { return voltages; }
  double read_pack_current() override { return current; }
  double read_temperature(int i) override { return temps.at(static_cast<std::size_t>(i)); }
  std::vector<double> read_all_temperatures() override { return temps; }
  bool enable_charge(bool e) override {
    calls.push_back(json::array({"enable_charge", e}));
    return true;
  }
  bool enable_discharge(bool e) override {
    calls.push_back(json::array({"enable_discharge", e}));
    return true;
  }
  bool enable_balance(int id, bool e) override {
    calls.push_back(json::array({"enable_balance", id, e}));
    return true;
  }
  HardwareInfo get_hardware_info() const override { return HardwareInfo(); }

  bool init_ok;
  std::vector<double> voltages;
  double current = 0.0;
  std::vector<double> temps;
  json calls = json::array();
};

static BMSConfig bms_config(const json& c) {
  BMSConfig b;
  if (c.contains("protection")) b.protection = protection_config(c.at("protection"));
  if (c.contains("soc_estimation")) b.soc_estimation.method = c.at("soc_estimation").value("method", b.soc_estimation.method);
  if (c.contains("balancing")) {
    b.balancing.enabled = c.at("balancing").value("enabled", b.balancing.enabled);
    b.balancing.method = c.at("balancing").value("method", b.balancing.method);
    b.balancing.threshold = c.at("balancing").value("threshold", b.balancing.threshold);
  }
  b.control_loop_frequency = c.value("control_loop_frequency", b.control_loop_frequency);
  return b;
}

static void module_bms(const json& sc) {
  std::unique_ptr<ScriptedHW> hw;
  std::unique_ptr<BMSController> ctrl;
  json cb_state = arr(), cb_fault = arr();
  auto snapshot = [&]() -> json {
    const BMSStatus* st = ctrl->get_status();
    json o = obj();
    o["state"] = to_string(ctrl->state);
    if (st) {
      json s = obj();
      s["state"] = to_string(st->state);
      s["pack_voltage"] = st->pack_voltage;
      s["pack_current"] = st->pack_current;
      s["pack_soc"] = st->pack_soc;
      s["pack_soh"] = st->pack_soh;
      s["pack_temperature"] = st->pack_temperature;
      s["active_faults"] = j_fault_values(st->active_faults);
      s["balancing_active"] = st->balancing_active;
      s["charge_enabled"] = st->charge_enabled;
      s["discharge_enabled"] = st->discharge_enabled;
      o["status"] = s;
    } else {
      o["status"] = nullptr;
    }
    o["latched"] = j_fault_values(ctrl->latched_faults);
    o["charge_enabled"] = ctrl->charge_enabled;
    o["discharge_enabled"] = ctrl->discharge_enabled;
    o["balancing_active"] = ctrl->balancing_active;
    o["energy_charged"] = ctrl->total_energy_charged;
    o["energy_discharged"] = ctrl->total_energy_discharged;
    json cells = arr(), est = arr(), hist = arr();
    for (const auto& g : ctrl->battery_pack.cells)
      for (const auto& c : g) cells.push_back(json::array({c.voltage, c.soc, c.temperature, c.current}));
    for (auto& e : ctrl->soc_estimators) est.push_back(e.get_soc());
    for (auto& h : ctrl->state_history) hist.push_back(to_string(h.second));
    o["pack_cells"] = cells;
    o["estimators"] = est;
    o["state_history"] = hist;
    o["history_len"] = ctrl->status_history.size();
    if (ctrl->last_protection_result) {
      o["last_level"] = to_string(ctrl->last_protection_result->level);
      o["last_faults"] = j_fault_values(ctrl->last_protection_result->faults);
    } else {
      o["last_level"] = nullptr;
      o["last_faults"] = nullptr;
    }
    o["hw_calls"] = hw->calls;
    o["cb_state"] = cb_state;
    o["cb_fault"] = cb_fault;
    hw->calls = arr();
    cb_state = arr();
    cb_fault = arr();
    return o;
  };
  replay(
      sc,
      [&](const json& s) {
        const PackConfig pc = pack_config(s.at("pack_config"));
        hw = std::make_unique<ScriptedHW>(pc.cells_in_series * pc.cells_in_parallel, s.value("init_ok", true));
        std::optional<BMSConfig> bc;
        if (s.contains("bms_config") && !s.at("bms_config").is_null()) bc = bms_config(s.at("bms_config"));
        ctrl = std::make_unique<BMSController>(*hw, pc, bc);
        ctrl->register_state_change_callback([&](BMSState o, BMSState n) { cb_state.push_back(json::array({to_string(o), to_string(n)})); });
        ctrl->register_fault_callback([&](const std::vector<ProtectionFaultType>& f, ProtectionLevel l) {
          cb_fault.push_back(json::array({j_fault_values(f), to_string(l)}));
        });
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        json o = obj();
        if (n == "initialize") {
          o["result"] = ctrl->initialize();
          o["snap"] = snapshot();
          return o;
        }
        if (n == "update") {
          hw->voltages = op.at("voltages").get<std::vector<double>>();
          hw->current = op.at("current");
          hw->temps = op.at("temperatures").get<std::vector<double>>();
          ctrl->update(op.at("dt"));
          return snapshot();
        }
        if (n == "enable_charging") {
          o["result"] = ctrl->enable_charging(op.at("value"));
          o["snap"] = snapshot();
          return o;
        }
        if (n == "enable_discharging") {
          o["result"] = ctrl->enable_discharging(op.at("value"));
          o["snap"] = snapshot();
          return o;
        }
        if (n == "reset_fault") {
          o["result"] = ctrl->reset_fault();
          o["snap"] = snapshot();
          return o;
        }
        if (n == "close") {
          ctrl->close();
          o["loop"] = ctrl->control_loop_running;
          o["snap"] = snapshot();
          return o;
        }
        if (n == "stats") {
          const BMSStatistics s = ctrl->get_statistics();
          o["cycle_count"] = s.cycle_count;
          o["total_energy_charged_wh"] = s.total_energy_charged_wh;
          o["total_energy_discharged_wh"] = s.total_energy_discharged_wh;
          o["current_state"] = s.current_state;
          o["state_transitions"] = s.state_transitions;
          return o;
        }
        if (n == "loop") {
          ctrl->start_control_loop();
          const bool a = ctrl->control_loop_running;
          ctrl->stop_control_loop();
          return json::array({a, ctrl->control_loop_running});
        }
        if (n == "attrs") {
          o["cells_in_parallel"] = ctrl->cells_in_parallel;
          o["balancing_enabled"] = ctrl->balancing_enabled;
          o["control_loop_frequency"] = ctrl->control_loop_frequency;
          o["estimators"] = ctrl->soc_estimators.size();
          o["balancer_method"] = to_string(ctrl->balancer.method);
          o["balancer_threshold"] = ctrl->balancer.balancing_threshold;
          o["get_status_is_none"] = ctrl->get_status() == nullptr;
          o["estimator_method"] = to_string(ctrl->soc_estimators.front().method);
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- battery_specs
static std::string key_text(double soc) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%g", soc);
  return buf;
}

static void module_specs(const json& sc) {
  replay(
      sc, [](const json&) {},
      [](const json&) -> json {
        const BatterySpecs specs = load_battery_specs();
        json o = obj();
        o["default"] = specs.default_chemistry;
        for (const auto& kv : specs.chemistries) {
          const BatterySpec& s = kv.second;
          json c = obj();
          c["nominal_voltage"] = s.nominal_voltage;
          c["nominal_capacity"] = s.nominal_capacity;
          c["internal_resistance"] = s.internal_resistance;
          c["charge_efficiency"] = s.charge_efficiency;
          c["discharge_efficiency"] = s.discharge_efficiency;
          c["c_rate_max"] = s.c_rate_max;
          json t = obj();
          for (const auto& p : s.ocv_lookup) t[key_text(p.first)] = p.second;
          c["ocv_lookup"] = t;
          o[kv.first] = c;
        }
        return o;
      });
}

// ---------------------------------------------------------------- checks the Python reference cannot give
// NumPy's random sequence cannot be reproduced in C++, so the noise is checked by its statistics: the mean
// and standard deviation of thousands of noisy samples must match the configured sigma.
static void mean_std(const std::vector<double>& v, double& mean, double& sd) {
  mean = 0.0;
  for (double x : v) mean += x;
  mean /= static_cast<double>(v.size());
  double s2 = 0.0;
  for (double x : v) s2 += (x - mean) * (x - mean);
  sd = std::sqrt(s2 / static_cast<double>(v.size()));
}

static void check_noise_statistics() {
  PackConfig cfg;
  cfg.cells_in_series = 1;
  cfg.initial_soc = 60.0;
  cfg.sensor_noise = true;
  cfg.seed = 12345;
  SimulationHardwareInterface hw(cfg);
  hw.initialize();
  const int N = 5000;
  const double true_v = hw.cell_states[0].voltage, true_t = hw.cell_states[0].temperature;
  std::vector<double> v, i, t;
  for (int k = 0; k < N; ++k) {
    v.push_back(hw.read_cell_voltage(0));
    i.push_back(hw.read_pack_current());
    t.push_back(hw.read_temperature(0));
  }
  struct Case {
    const char* name;
    const std::vector<double>* s;
    double truth, sigma;
  } cases[] = {{"voltage", &v, true_v, hw.voltage_noise_std}, {"current", &i, 0.0, hw.current_noise_std},
               {"temperature", &t, true_t, hw.temperature_noise_std}};
  check(hw.voltage_noise_std == 0.002 && hw.current_noise_std == 0.02 && hw.temperature_noise_std == 0.2,
        "default sigmas are 2 mV, 20 mA, 0.2 K");
  for (const Case& c : cases) {
    double m, sd;
    mean_std(*c.s, m, sd);
    // the mean of N samples scatters by sigma / sqrt(N); allow 5 of those. The standard deviation scatters
    // by about 1 / sqrt(2N) = 1 %; allow 5 %.
    check(std::fabs(m - c.truth) < 5.0 * c.sigma / std::sqrt(static_cast<double>(N)),
          std::string(c.name) + " noise mean " + std::to_string(m - c.truth) + " off");
    check(std::fabs(sd / c.sigma - 1.0) < 0.05, std::string(c.name) + " noise std ratio " + std::to_string(sd / c.sigma));
  }
  // the same seed gives the same numbers, another seed other numbers
  SimulationHardwareInterface a(cfg), b(cfg);
  cfg.seed = 99;
  SimulationHardwareInterface c(cfg);
  const double va = a.read_cell_voltage(0), vb = b.read_cell_voltage(0), vc = c.read_cell_voltage(0);
  check(va == vb && va != vc, "seeded noise is reproducible");

  // cell variation: capacity and resistance relative sigma, initial SOC sigma in %
  PackConfig var;
  var.cells_in_series = 4000;
  var.nominal_capacity = 50.0;
  var.initial_soc = 70.0;
  var.sensor_noise = false;
  var.seed = 7;
  var.cell_variation = {0.02, 0.05, 1.5};
  SimulationHardwareInterface hv(var);
  std::vector<double> cap, res, soc;
  for (const auto& s : hv.cell_states) {
    cap.push_back(s.capacity / 50.0);
    res.push_back(s.internal_resistance * s.capacity / 0.06);  // R0 = 0.06 / c * r_scale  ->  r_scale
    soc.push_back(s.soc);
  }
  double m, sd;
  const double n4000 = std::sqrt(4000.0);
  mean_std(cap, m, sd);
  check(std::fabs(m - 1.0) < 5 * 0.02 / n4000&& std::fabs(sd / 0.02 - 1.0) < 0.07, "capacity variation matches its sigma");
  mean_std(res, m, sd);
  check(std::fabs(m - 1.0) < 5 * 0.05 / n4000 && std::fabs(sd / 0.05 - 1.0) < 0.07, "resistance variation matches its sigma");
  mean_std(soc, m, sd);
  check(std::fabs(m - 70.0) < 5 * 1.5 / n4000 && std::fabs(sd / 1.5 - 1.0) < 0.07, "SOC variation matches its sigma");

  // with zero amplitudes the readings are exact (this is the setting of the golden runs)
  PackConfig quiet;
  quiet.cells_in_series = 2;
  quiet.sensor_noise = false;
  SimulationHardwareInterface hq(quiet);
  check(hq.read_cell_voltage(1) == hq.cell_states[1].voltage && hq.read_pack_current() == 0.0 &&
            hq.read_temperature(1) == hq.cell_states[1].temperature,
        "sensor_noise false gives exact readings");
}

static void set_env(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

static void check_data_dir() {
  set_env("GAIA_DATA_DIR", "");
  set_data_dir("");
  const std::string fallback = data_dir();
  check(!fallback.empty() && fallback.size() >= 4 && fallback.substr(fallback.size() - 4) == "data", "default data dir is the repo's data folder: " + fallback);
  check(std::ifstream(data_path("ocv_nmc.csv")).good(), "the default data folder holds ocv_nmc.csv");
  set_env("GAIA_DATA_DIR", "/from/env");
  check(data_dir() == "/from/env", "the environment variable beats the compiled in default");
  set_data_dir("/explicit");
  check(data_dir() == "/explicit" && data_path("x.csv") == "/explicit/x.csv", "set_data_dir beats the environment variable");
  set_data_dir("");
  check(data_dir() == "/from/env", "an empty set_data_dir removes the explicit setting");
  set_env("GAIA_DATA_DIR", "");
  check(data_dir() == fallback, "without both, the default is back");
}

static void check_enum_texts() {
  for (auto m : {SOCEstimationMethod::COULOMB_COUNTING, SOCEstimationMethod::KALMAN_FILTER, SOCEstimationMethod::AEKF})
    check(soc_estimation_method_from_value(to_string(m)) == m, "SOCEstimationMethod text " + to_string(m));
  check(to_string(SOCEstimationMethod::AEKF) == "aekf" && to_string(ChargingMode::CONSTANT_CURRENT_CONSTANT_VOLTAGE) == "cc_cv" &&
            to_string(BMSState::EMERGENCY) == "emergency" && to_string(ProtectionLevel::PRE_ALARM) == "pre_alarm" &&
            to_string(FaultType::INTERNAL_RESISTANCE_INCREASE) == "internal_resistance_increase" &&
            to_string(BalancingMethod::ACTIVE_CAPACITIVE) == "active_capacitive",
        "value strings of the enums");
  for (auto s : {BMSState::IDLE, BMSState::CHARGING, BMSState::DISCHARGING, BMSState::BALANCING, BMSState::FAULT,
                 BMSState::EMERGENCY, BMSState::MAINTENANCE})
    check(bms_state_from_value(to_string(s)) == s, "BMSState text round trip");
  bool threw = false;
  try {
    bms_state_from_value("nope");
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  check(threw, "an unknown enum text throws");
}

int main(int argc, char** argv) {
  const std::string path = argc > 1 ? argv[1] : GAIA_GOLDEN_JSON;
  std::ifstream f(path);
  if (!f) {
    std::fprintf(stderr, "cannot open %s\n", path.c_str());
    return 1;
  }
  json root;
  try {
    root = json::parse(f);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "cannot parse %s: %s\n", path.c_str(), e.what());
    return 1;
  }

  long scenarios = 0;
  std::map<std::string, int> per_module;
  for (const json& sc : root.at("scenarios")) {
    const std::string m = sc.at("module");
    try {
      if (m == "ocv") module_ocv(sc);
      else if (m == "battery_pack") module_pack(sc);
      else if (m == "soc_estimation") module_soc(sc);
      else if (m == "protection_system") module_protection(sc);
      else if (m == "battery_balancing") module_balancing(sc);
      else if (m == "fault_injection") module_faults(sc);
      else if (m == "charging_discharging") module_cd(sc);
      else if (m == "hardware_interface") module_hw(sc);
      else if (m == "bms_controller") module_bms(sc);
      else if (m == "battery_specs") module_specs(sc);
      else fail("unknown module " + m);
    } catch (const std::exception& e) {
      fail(m + "/" + sc.at("name").get<std::string>() + ": exception " + e.what());
    }
    ++scenarios;
    ++per_module[m];
  }
  std::printf("model_golden: %ld scenarios (", scenarios);
  for (const auto& kv : per_module) std::printf("%s %d, ", kv.first.c_str(), kv.second);
  std::printf(")\n");

  check_noise_statistics();
  check_data_dir();
  check_enum_texts();
  return golden::finish("model_golden");
}
