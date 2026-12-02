// Test of the sim layer.
//  1. Golden replay: every scenario of tests/golden/sim.json (written by tests/golden/dump_sim.py from the
//     Python package) goes through SimulationEngine, DataLogger and PackSession. Every number is compared with
//     relative tolerance 1e-6 (absolute 1e-9 near zero), strings and booleans exactly. An engine run records
//     every field of the sample at every step for the first 300 steps of the scenario and at every 10th step
//     after that (and at the last step of each run); this test steps the same way and compares at those steps.
//  2. The nine rows of the README table "BMS behaviour, verified" (tests/test_bms_engine.py) as plain
//     assertions with the same thresholds.
//  3. Checks the Python reference cannot give: sensor noise against its sigma, the PackSession defaults.
//  4. The wall time of one engine step of a 12 cell pack.
//
// usage: test_sim [golden.json]      (the path compiled in by CMake is the default)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "gaia/api.hpp"
#include "gaia/data_logger.hpp"
#include "gaia/fault_injection.hpp"
#include "gaia/simulation_engine.hpp"

#ifndef GAIA_GOLDEN_JSON
#error "GAIA_GOLDEN_JSON must be defined by CMake"
#endif

using json = nlohmann::json;
using namespace gaia;
namespace fs = std::filesystem;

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

static void replay(const json& sc, const std::function<void(const json&)>& setup,
                   const std::function<json(const json&)>& run) {
  const std::string id = sc.at("module").get<std::string>() + "/" + sc.at("name").get<std::string>();
  if (sc.contains("error")) {
    try {
      setup(sc.at("setup"));
      fail(id + ": setup should have thrown " + sc.at("error").get<std::string>());
    } catch (const std::exception& e) {
      ++golden::stats().exact;
      if (!golden::error_matches(sc.at("error"), e)) fail(id + ": setup threw '" + e.what() + "'");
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

// ---------------------------------------------------------------- json helpers (the keys of the Python dicts)
static json obj() { return json::object(); }
static json arr() { return json::array(); }

static json vec(const std::vector<double>& v) {
  json a = arr();
  for (double x : v) a.push_back(x);
  return a;
}

static std::optional<double> get_opt(const json& j, const char* key) {
  if (!j.contains(key) || j.at(key).is_null()) return std::nullopt;
  return j.at(key).get<double>();
}

static json j_faults(const std::vector<ProtectionFaultType>& f) {
  json a = arr();
  for (auto x : f) a.push_back(to_string(x));
  return a;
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

static json j_sample(const Sample& s) {
  json o = obj();
  o["time"] = s.time;
  o["requested_current"] = s.requested_current;
  o["pack_current"] = s.pack_current;
  o["pack_voltage"] = s.pack_voltage;
  o["soc_estimated"] = s.soc_estimated;
  o["max_temperature"] = s.max_temperature;
  o["state"] = to_string(s.state);
  o["faults"] = j_faults(s.faults);
  o["balancing"] = s.balancing;
  if (s.has_truth) {
    o["soc_true"] = s.soc_true;
    o["soc_true_cells"] = vec(s.soc_true_cells);
    o["temperature_true_max"] = s.temperature_true_max;
  }
  return o;
}

static json j_hwinfo(const HardwareInfo& i) {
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

// ---------------------------------------------------------------- config from json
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
  return p;
}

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
  set(p.short_circuit_rise_rate, "short_circuit_rise_rate");
  set(p.overtemperature_threshold, "overtemperature_threshold");
  set(p.imbalance_threshold, "imbalance_threshold");
  return p;
}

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

static CellStateUpdate cell_update(const json& st) {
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
  return u;
}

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

static fs::path g_tmp;  // scratch folder of this run, removed at the end

// ---------------------------------------------------------------- engine
struct Eng {
  std::unique_ptr<SimulationHardwareInterface> hw;
  std::unique_ptr<SimulationEngine> e;
  json cb_state = arr(), cb_fault = arr();
  int status_calls = 0;
  long count = 0;  // steps taken so far in this scenario by the recording ops
};

static bool recorded(long kg, int k, int n) { return kg < 300 || (kg + 1) % 10 == 0 || k == n - 1; }
static bool snap_at(long kg, int k, int n) { return (kg + 1) % (kg < 300 ? 10 : 50) == 0 || k == n - 1; }

static json extras(Eng& c) {
  json o = obj();
  o["charge_contactor"] = c.hw->charge_enabled;
  o["discharge_contactor"] = c.hw->discharge_enabled;
  o["energy_in"] = c.e->bms_controller.total_energy_charged;
  o["energy_out"] = c.e->bms_controller.total_energy_discharged;
  o["latched"] = j_faults(c.e->bms_controller.latched_faults);
  return o;
}

static json cells_snapshot(Eng& c, int k) {
  json o = obj();
  o["k"] = k;
  json est = arr(), cells = arr();
  for (const auto& g : c.e->bms_controller.battery_pack.cells)
    for (const auto& x : g) est.push_back(x.soc);
  for (const auto& x : c.hw->cell_states) cells.push_back(j_sim_cell(x));
  o["est"] = est;
  o["cells"] = cells;
  return o;
}

static json run_steps(Eng& c, int n, double dt, const std::function<void(int)>& before) {
  json records = arr(), snaps = arr();
  for (int k = 0; k < n; ++k) {
    if (before) before(k);
    const Sample s = c.e->step(dt);
    const long kg = c.count + k;
    if (recorded(kg, k, n)) {
      json r = obj();
      r["k"] = k;
      r["sample"] = j_sample(s);
      r["extras"] = extras(c);
      records.push_back(r);
    }
    if (snap_at(kg, k, n)) snaps.push_back(cells_snapshot(c, k));
  }
  c.count += n;
  json o = obj();
  o["records"] = records;
  o["cells_every"] = snaps;
  return o;
}

static json j_status(Eng& c) {
  const EngineStatus st = c.e->get_status();
  json o = obj();
  o["simulation_time"] = st.simulation_time;
  o["simulation_running"] = st.simulation_running;
  o["simulation_paused"] = st.simulation_paused;
  if (st.bms_status) {
    const BMSStatus& b = *st.bms_status;
    json s = obj();
    s["state"] = to_string(b.state);
    s["pack_voltage"] = b.pack_voltage;
    s["pack_current"] = b.pack_current;
    s["pack_soc"] = b.pack_soc;
    s["pack_soh"] = b.pack_soh;
    s["pack_temperature"] = b.pack_temperature;
    s["active_faults"] = j_faults(b.active_faults);
    s["balancing_active"] = b.balancing_active;
    s["charge_enabled"] = b.charge_enabled;
    s["discharge_enabled"] = b.discharge_enabled;
    o["bms_status"] = s;
  } else {
    o["bms_status"] = nullptr;
  }
  o["hardware_info"] = j_hwinfo(st.hardware_info);
  json stt = obj();
  stt["cycle_count"] = st.statistics.cycle_count;
  stt["total_energy_charged_wh"] = st.statistics.total_energy_charged_wh;
  stt["total_energy_discharged_wh"] = st.statistics.total_energy_discharged_wh;
  stt["current_state"] = st.statistics.current_state;
  stt["state_transitions"] = st.statistics.state_transitions;
  o["statistics"] = stt;
  return o;
}

static Fault fault_from(const json& d) {
  return Fault(fault_type_from_value(d.at("type")), std::nullopt, d.value("severity", 1.0), d.value("start_time", 0.0),
               get_opt(d, "duration"));
}

static void module_engine(const json& sc) {
  std::unique_ptr<Eng> c;
  replay(
      sc,
      [&](const json& s) {
        c = std::make_unique<Eng>();
        PackConfig pc = pack_config(s.at("pack"));
        pc.sensor_noise = false;  // dump_sim.py: sensor_noise False, no cell_variation
        pc.seed = 1;
        c->hw = std::make_unique<SimulationHardwareInterface>(pc);
        std::optional<BMSConfig> bc;
        if (s.contains("bms_config") && !s.at("bms_config").is_null()) bc = bms_config(s.at("bms_config"));
        SimulationConfig sc_cfg;
        sc_cfg.logging.enabled = false;
        if (s.contains("simulation_config")) {
          const json& j = s.at("simulation_config");
          sc_cfg.control_loop_frequency = j.value("control_loop_frequency", sc_cfg.control_loop_frequency);
          if (j.contains("logging")) {
            const json& l = j.at("logging");
            sc_cfg.logging.enabled = l.value("enabled", false);
            sc_cfg.logging.log_format = l.value("log_format", sc_cfg.logging.log_format);
            sc_cfg.logging.log_interval = l.value("log_interval", sc_cfg.logging.log_interval);
            sc_cfg.logging.log_directory = (g_tmp / s.value("name_tag", "engine")).string();
          }
        }
        c->e = std::make_unique<SimulationEngine>(*c->hw, pc, bc, sc_cfg);
        Eng* p = c.get();
        c->e->bms_controller.register_state_change_callback(
            [p](BMSState o, BMSState n) { p->cb_state.push_back(json::array({to_string(o), to_string(n)})); });
        c->e->register_fault_callback([p](const std::vector<ProtectionFaultType>& f, ProtectionLevel l) {
          p->cb_fault.push_back(json::array({j_faults(f), to_string(l)}));
        });
        c->e->register_status_callback([p](const BMSStatus&) { ++p->status_calls; });
        check(c->e->initialize(), "engine initialize");
      },
      [&](const json& op) -> json {
        SimulationEngine& e = *c->e;
        const std::string n = op.at("op");
        if (n == "set_current") {
          e.set_pack_current(op.at("value"));
          return nullptr;
        }
        if (n == "set_target") {
          e.target_pack_current = op.at("value");
          return nullptr;
        }
        if (n == "steps") return run_steps(*c, op.at("n"), op.at("dt"), nullptr);
        if (n == "run_for") {
          const std::vector<Sample> s = op.contains("dt") ? e.run_for(op.at("duration"), op.at("dt")) : e.run_for(op.at("duration"));
          json o = obj(), a = arr();
          for (const auto& x : s) a.push_back(j_sample(x));
          o["count"] = s.size();
          o["samples"] = a;
          return o;
        }
        if (n == "set_cell") {
          c->hw->set_cell_state(op.at("id"), cell_update(op.at("state")));
          return nullptr;
        }
        if (n == "reset_fault") {
          json o = obj();
          o["result"] = e.bms_controller.reset_fault();
          o["extras"] = extras(*c);
          o["state"] = to_string(e.bms_controller.state);
          return o;
        }
        if (n == "set_ambient") {
          c->hw->ambient_temperature = op.at("value");
          return nullptr;
        }
        if (n == "fault_steps") {
          FaultInjector inj;
          for (const json& f : op.at("faults")) inj.inject_fault(fault_from(f));
          const int cid = op.at("cell");
          const SimCellState c0 = *c->hw->get_cell_state(cid);
          FaultCellState base;
          base.voltage = c0.voltage;
          base.current = c0.current;
          base.temperature = c0.temperature;
          base.internal_resistance = c0.internal_resistance;
          base.capacity = c0.capacity;
          return run_steps(*c, op.at("n"), op.at("dt"), [&](int) {
            const FaultCellState m = inj.apply_faults(base, e.simulation_time);
            CellStateUpdate u;
            u.voltage = m.voltage;
            u.current = m.current;
            u.temperature = m.temperature;
            u.internal_resistance = m.internal_resistance;
            u.capacity = m.capacity;
            c->hw->set_cell_state(cid, u);
          });
        }
        if (n == "charging_profile") {
          e.set_charging_profile(charge_profile(op.at("profile")));
          return nullptr;
        }
        if (n == "discharging_profile") {
          e.set_discharging_profile(discharge_profile(op.at("profile")));
          return nullptr;
        }
        if (n == "status") return j_status(*c);
        if (n == "flags") {
          const std::string a = op.at("action");
          if (a == "start") e.start_simulation();
          else if (a == "stop") e.stop_simulation();
          else if (a == "pause") e.pause_simulation();
          else e.resume_simulation();
          json o = obj();
          o["running"] = e.simulation_running;
          o["paused"] = e.simulation_paused;
          o["time"] = e.simulation_time;
          o["loop"] = e.control_loop_running;
          o["start_time_set"] = e.start_time.has_value();
          return o;
        }
        if (n == "callbacks") {
          json o = obj();
          o["state"] = c->cb_state;
          o["fault"] = c->cb_fault;
          o["status_called"] = c->status_calls > 0;
          c->cb_state = arr();
          c->cb_fault = arr();
          c->status_calls = 0;
          return o;
        }
        if (n == "close") {
          e.close();
          return j_status(*c);
        }
        if (n == "attrs") {
          json o = obj();
          o["control_loop_frequency"] = e.control_loop_frequency;
          o["time_step"] = e.time_step;
          o["simulation_time"] = e.simulation_time;
          o["target_pack_current"] = e.target_pack_current;
          o["status_update_interval"] = e.status_update_interval;
          o["has_logger"] = e.data_logger.has_value();
          o["has_simulator"] = e.charge_discharge_simulator.has_value();
          return o;
        }
        if (n == "log_rows") {
          json a = arr();
          for (const LogEntry& r : e.data_logger->get_log_data()) {
            json o = obj();
            o["time"] = r.time;
            o["voltage"] = r.voltage;
            o["current"] = r.current;
            o["soc"] = r.soc;
            o["soh"] = r.soh;
            o["temperature"] = r.temperature;
            o["power"] = r.power;
            o["energy"] = r.energy;
            a.push_back(o);
          }
          if (e.data_logger->log_format == "csv") {  // the file holds the same rows, one line each plus the header
            std::ifstream f(e.data_logger->log_filename);
            std::string line;
            long lines = 0;
            while (std::getline(f, line)) ++lines;
            check(lines == static_cast<long>(a.size()) + 1, "csv log file has a header and one line per row");
          }
          return a;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- data_logger
static json read_csv(const std::string& path, bool strip) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("cannot open " + path);
  std::string line;
  json header = arr(), rows = arr();
  bool first = true;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::stringstream ss(line);
    std::string cell;
    json r = arr();
    bool skip = strip;
    while (std::getline(ss, cell, ',')) {
      if (skip) {
        skip = false;
        continue;
      }
      if (first) r.push_back(cell); else r.push_back(std::strtod(cell.c_str(), nullptr));
    }
    if (first) header = r; else rows.push_back(r);
    first = false;
  }
  json o = obj();
  o["header"] = header;
  o["rows"] = rows;
  return o;
}

static json j_log_rows(const std::vector<LogEntry>& v, bool strip) {
  json a = arr();
  for (const LogEntry& r : v) {
    json o = obj();
    if (!strip) o["timestamp"] = r.timestamp;
    o["time"] = r.time;
    o["voltage"] = r.voltage;
    o["current"] = r.current;
    o["soc"] = r.soc;
    o["soh"] = r.soh;
    o["temperature"] = r.temperature;
    o["power"] = r.power;
    o["energy"] = r.energy;
    a.push_back(o);
  }
  return a;
}

static LogData log_data(const json& d) {
  LogData l;
  l.time = d.value("time", l.time);
  l.voltage = d.value("voltage", l.voltage);
  l.current = d.value("current", l.current);
  l.soc = d.value("soc", l.soc);
  l.soh = d.value("soh", l.soh);
  l.temperature = d.value("temperature", l.temperature);
  l.power = d.value("power", l.power);
  l.energy = d.value("energy", l.energy);
  return l;
}

static json read_json_file(const std::string& path) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open " + path);
  return json::parse(f);
}

static json strip_ts(json a, bool strip) {  // wall-clock timestamps differ from run to run
  if (strip)
    for (auto& r : a) r.erase("timestamp");
  return a;
}

static void module_logger(const json& sc) {
  std::unique_ptr<DataLogger> lg;
  std::string dir;
  replay(
      sc,
      [&](const json& s) {
        dir = (g_tmp / s.at("tag").get<std::string>()).string();
        lg = std::make_unique<DataLogger>(dir, s.at("format").get<std::string>());
      },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        const bool strip = op.value("strip", false);
        if (n == "log") {
          if (op.contains("timestamp")) lg->log(log_data(op.at("data")), op.at("timestamp").get<double>());
          else lg->log(log_data(op.at("data")));
          return nullptr;
        }
        if (n == "log_batch") {
          std::vector<LogData> v;
          for (const json& d : op.at("data")) v.push_back(log_data(d));
          lg->log_batch(v);
          return nullptr;
        }
        if (n == "log_pack_data") {
          const int series = op.at("series");
          BatteryPack p(series, 1);
          for (int i = 0; i < series; ++i) p.update_cell_state(i, 0, 3.6 + 0.01 * i, 50 + i, 300.0 + i, 5.0);
          lg->log_pack_data(p.get_pack_statistics(), op.at("time"));
          return nullptr;
        }
        if (n == "get") return j_log_rows(lg->get_log_data(), strip);
        if (n == "clear") {
          lg->clear();
          return nullptr;
        }
        if (n == "close") {
          lg->close();
          return nullptr;
        }
        if (n == "file_csv") return read_csv(lg->log_filename, strip);
        if (n == "file_json") {
          json a = read_json_file(lg->log_filename);
          return strip_ts(a, strip);
        }
        if (n == "export_csv") {
          const std::string path = (fs::path(dir) / "export.csv").string();
          lg->export_to_csv(path);
          return read_csv(path, strip);
        }
        if (n == "export_json") {
          const std::string path = (fs::path(dir) / "export.json").string();
          lg->export_to_json(path);
          return strip_ts(read_json_file(path), strip);
        }
        if (n == "export_default_csv" || n == "export_default_json") {
          const bool csv = n == "export_default_csv";
          if (csv) lg->export_to_csv(); else lg->export_to_json();
          std::string path = lg->log_filename;
          const std::string from = "." + lg->log_format, to = csv ? ".csv" : ".json";
          for (std::size_t pos = path.find(from); pos != std::string::npos; pos = path.find(from, pos + to.size()))
            path.replace(pos, from.size(), to);
          json o = obj();
          o["same_file"] = path == lg->log_filename;
          o["data"] = csv ? read_csv(path, strip) : strip_ts(read_json_file(path), strip);
          return o;
        }
        if (n == "attrs") {
          json o = obj();
          o["log_format"] = lg->log_format;
          json f = arr();
          for (const auto& x : lg->fieldnames) f.push_back(x);
          o["fieldnames"] = f;
          o["ext"] = fs::path(lg->log_filename).extension().string();
          o["prefix_ok"] = fs::path(lg->log_filename).filename().string().rfind("bms_simulation_", 0) == 0;
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- PackSession
static json j_config(const PackConfig& c, const json& expected) {
  json o = obj();
  if (!expected.is_object()) return o;
  for (auto it = expected.begin(); it != expected.end(); ++it) {
    const std::string& k = it.key();
    if (k == "cells_in_series") o[k] = c.cells_in_series;
    else if (k == "cells_in_parallel") o[k] = c.cells_in_parallel;
    else if (k == "nominal_capacity") o[k] = c.nominal_capacity;
    else if (k == "chemistry") o[k] = c.chemistry;
    else if (k == "initial_soc") o[k] = c.initial_soc;
    else if (k == "initial_temperature") o[k] = c.initial_temperature ? json(*c.initial_temperature) : json(nullptr);
    else if (k == "ambient_temperature") o[k] = c.ambient_temperature;
    else if (k == "balance_current") o[k] = c.balance_current;
    else if (k == "sensor_noise") o[k] = c.sensor_noise;
    else if (k == "seed") o[k] = c.seed ? json(*c.seed) : json(nullptr);
    else fail("pack_session: unknown config key " + k);
  }
  return o;
}

static json j_state(const PackState& s, const json& expected_config) {
  json o = obj();
  o["time"] = s.time;
  o["config"] = j_config(s.config, expected_config);
  o["state"] = to_string(s.state);
  o["requested_current"] = s.requested_current;
  o["pack_current"] = s.pack_current;
  o["pack_voltage"] = s.pack_voltage;
  o["soc_estimated"] = s.soc_estimated;
  o["soc_true"] = s.soc_true;
  o["charge_contactor"] = s.charge_contactor;
  o["discharge_contactor"] = s.discharge_contactor;
  o["ambient_c"] = s.ambient_c;
  o["faults"] = j_faults(s.faults);
  o["latched"] = j_faults(s.latched);
  o["energy_out_wh"] = s.energy_out_wh;
  o["energy_in_wh"] = s.energy_in_wh;
  json cells = arr();
  for (const PackCell& c : s.cells) {
    json x = obj();
    x["id"] = c.id;
    x["soc"] = c.soc;
    x["soc_est"] = c.soc_est;
    x["voltage"] = c.voltage;
    x["temperature"] = c.temperature;
    x["bleeding"] = c.bleeding;
    x["leak"] = c.leak;
    x["capacity"] = c.capacity;
    cells.push_back(x);
  }
  o["cells"] = cells;
  json h = obj();
  if (!s.history.time.empty()) {  // the Python dict has no keys until the first step
    h["time"] = vec(s.history.time);
    h["pack_current"] = vec(s.history.pack_current);
    h["pack_voltage"] = vec(s.history.pack_voltage);
    h["soc_estimated"] = vec(s.history.soc_estimated);
    h["soc_true"] = vec(s.history.soc_true);
    h["temperature_true_max"] = vec(s.history.temperature_true_max);
  }
  o["history"] = h;
  json ev = arr();
  for (const PackEvent& e : s.events) {
    json x = obj();
    x["t"] = e.t;
    x["text"] = e.text;
    ev.push_back(x);
  }
  o["events"] = ev;
  return o;
}

static json j_events(const std::vector<PackEvent>& v) {
  json ev = arr();
  for (const PackEvent& e : v) {
    json x = obj();
    x["t"] = e.t;
    x["text"] = e.text;
    ev.push_back(x);
  }
  return ev;
}

static json finish_state(json full, const json& op) {
  if (op.contains("keep")) {
    json k = obj();
    for (const json& key : op.at("keep")) k[key.get<std::string>()] = full.at(key.get<std::string>());
    return k;
  }
  if (!op.value("history", false)) full.erase("history");  // dump_sim.py compares the history only where asked
  return full;
}

static PackResetRequest reset_request(const json& b) {
  PackResetRequest r;
  r.sensor_noise = false;  // dump_sim.py merges {"sensor_noise": False, "cell_variation": {}} into every reset
  r.cell_variation = CellVariation{};
  if (b.contains("cells_in_series")) r.cells_in_series = b.at("cells_in_series").get<int>();
  if (b.contains("cells_in_parallel")) r.cells_in_parallel = b.at("cells_in_parallel").get<int>();
  if (b.contains("nominal_capacity")) r.nominal_capacity = b.at("nominal_capacity").get<double>();
  if (b.contains("chemistry")) r.chemistry = b.at("chemistry").get<std::string>();
  if (b.contains("initial_soc")) r.initial_soc = b.at("initial_soc").get<double>();
  if (b.contains("initial_temperature")) r.initial_temperature = b.at("initial_temperature").get<double>();
  if (b.contains("ambient_temperature")) r.ambient_temperature = b.at("ambient_temperature").get<double>();
  if (b.contains("balance_current")) r.balance_current = b.at("balance_current").get<double>();
  if (b.contains("seed")) r.seed = b.at("seed").get<std::uint64_t>();
  return r;
}

static void module_session(const json& sc) {
  std::unique_ptr<PackSession> ps;
  replay(
      sc, [&](const json&) { ps = std::make_unique<PackSession>(); },
      [&](const json& op) -> json {
        const std::string n = op.at("op");
        const json body = op.contains("body") ? op.at("body") : obj();
        const json exp_cfg = (op.contains("out") && op.at("out").is_object() && op.at("out").contains("config")) ? op.at("out").at("config") : obj();
        if (n == "info") {
          const PackInfo i = PackSession::info();
          check(!i.version.empty(), "info has a version");
          json o = obj();
          o["chemistries"] = i.chemistries;
          o["models"] = i.models;
          o["faults"] = i.faults;
          return o;
        }
        if (n == "events") return j_events(ps->events());
        if (n == "history_len") return ps->history_size();
        if (n == "reset") return finish_state(j_state(ps->pack_reset(reset_request(body)), exp_cfg), op);
        if (n == "command") {
          PackCommandRequest r;
          r.current = body.value("current", 0.0);
          r.ambient = get_opt(body, "ambient");
          return finish_state(j_state(ps->pack_command(r), exp_cfg), op);
        }
        if (n == "step") {
          PackStepRequest r;
          r.seconds = body.value("seconds", 1.0);
          return finish_state(j_state(ps->pack_step(r), exp_cfg), op);
        }
        if (n == "state") return finish_state(j_state(ps->pack_state(), exp_cfg), op);
        if (n == "fault") {
          PackFaultRequest r;
          r.cell = body.at("cell");
          r.kind = pack_fault_kind_from_value(body.at("kind"));
          return finish_state(j_state(ps->pack_fault(r), exp_cfg), op);
        }
        if (n == "reset_fault") {
          const PackResetFaultResult r = ps->pack_reset_fault();
          json o = finish_state(j_state(r.state, exp_cfg), op);
          o["reset_accepted"] = r.reset_accepted;
          return o;
        }
        throw std::logic_error("unknown op " + n);
      });
}

// ---------------------------------------------------------------- behaviour: tests/test_bms_engine.py as assertions
struct Rig {
  std::unique_ptr<SimulationHardwareInterface> hw;
  std::unique_ptr<SimulationEngine> e;
  SimulationEngine* operator->() { return e.get(); }
};

// Python engine(**over): 8 cells in series, 50 Ah, NMC, sensor_noise False, seed 1
static Rig engine(const std::function<void(PackConfig&)>& over = nullptr, const std::optional<BMSConfig>& bms = std::nullopt) {
  PackConfig p;
  p.cells_in_series = 8;
  p.cells_in_parallel = 1;
  p.nominal_capacity = 50.0;
  p.chemistry = "NMC";
  p.sensor_noise = false;
  p.seed = 1;
  if (over) over(p);
  SimulationConfig sim;
  sim.logging.enabled = false;
  Rig r;
  r.hw = std::make_unique<SimulationHardwareInterface>(p);
  r.e = std::make_unique<SimulationEngine>(*r.hw, p, bms, sim);
  check(r.e->initialize(), "engine initialize");
  return r;
}

static bool has(const Sample& s, ProtectionFaultType f) { return std::find(s.faults.begin(), s.faults.end(), f) != s.faults.end(); }

static void behaviour() {
  // 1. 30 min at 1C: SOC drops exactly 50 %; the estimate stays within 1 %; energy counted
  {
    Rig e = engine();
    e->set_pack_current(50.0);
    const Sample s = e->run_for(1800).back();
    check(std::fabs(s.soc_true - 50.0) <= 0.2, "half an hour at 1C: true SOC " + std::to_string(s.soc_true));
    check(std::fabs(s.soc_estimated - s.soc_true) <= 1.0, "half an hour at 1C: estimate within 1 %");
    check(s.temperature_true_max - 273.15 < 45, "half an hour at 1C: Kelvin end to end, below 45 C");
    const double wh = e->bms_controller.total_energy_discharged;
    check(8 * 3.6 * 25 < wh && wh < 8 * 4.2 * 25, "half an hour at 1C: energy counted, " + std::to_string(wh) + " Wh");
  }
  // 2. discharge requested without permission: no current flows
  {
    Rig e = engine();
    e->set_pack_current(0.0);
    e->target_pack_current = 50.0;  // requested, but discharge never permitted
    bool all_zero = true;
    for (const Sample& s : e->run_for(5)) all_zero = all_zero && s.pack_current == 0.0;
    check(all_zero, "no current flows without permission");
  }
  // 3. 150 A discharge / 80 A charge: over-current alarm, contactor opens, state latches to FAULT
  for (auto [current, fault] : {std::pair{150.0, ProtectionFaultType::OVERCURRENT_DISCHARGE},
                                std::pair{-80.0, ProtectionFaultType::OVERCURRENT_CHARGE}}) {
    Rig e = engine([](PackConfig& p) { p.initial_soc = 50.0; });
    e->set_pack_current(current);
    const Sample s = e->run_for(3, 0.1).back();
    check(has(s, fault), "over-current alarm: " + to_string(fault));
    check(s.pack_current == 0.0, "over-current: contactor open");
    check(s.state == BMSState::FAULT, "over-current: state latches to fault");
  }
  // 4. 0 -> 95 A load step is not a short circuit
  {
    Rig e = engine();
    e->set_pack_current(95.0);
    const Sample s = e->run_for(2, 0.01).back();
    check(s.faults.empty() && std::fabs(s.pack_current - 95.0) <= 95.0 * 1e-6, "load step is not a short circuit");
  }
  // 5. one cell at 65 C: emergency stop; reset refused while hot, accepted after it cools
  {
    Rig e = engine();
    e->set_pack_current(25.0);
    e->run_for(5);
    CellStateUpdate hot;
    hot.temperature = 273.15 + 65;
    e.hw->set_cell_state(3, hot);
    const Sample s = e->run_for(2).back();
    check(has(s, ProtectionFaultType::OVERTEMPERATURE) && s.pack_current == 0.0, "overtemperature trips the contactor");
    check(e->bms_controller.reset_fault() == false, "reset refused while still hot");
    CellStateUpdate cool;
    cool.temperature = 273.15 + 30;
    e.hw->set_cell_state(3, cool);
    e->run_for(2);
    check(e->bms_controller.reset_fault() == true, "reset accepted after it cools");
    e->set_pack_current(25.0);
    check(std::fabs(e->run_for(2).back().pack_current - 25.0) <= 25.0 * 1e-6, "current flows again after the reset");
  }
  // 6a. discharging past empty: under-voltage trip
  {
    Rig e = engine([](PackConfig& p) { p.initial_soc = 3.0; });
    e->set_pack_current(50.0);
    const std::vector<Sample> samples = e->run_for(600);
    const auto trip = std::find_if(samples.begin(), samples.end(), [](const Sample& s) { return !s.faults.empty(); });
    check(trip != samples.end() && has(*trip, ProtectionFaultType::UNDERVOLTAGE), "past empty: under-voltage trip");
    check(samples.back().pack_current == 0.0, "past empty: contactor open");
  }
  // 6b. charging past full: over-voltage trip
  {
    Rig e = engine([](PackConfig& p) { p.initial_soc = 99.0; });
    e->set_pack_current(-25.0);
    const std::vector<Sample> samples = e->run_for(900);
    check(std::any_of(samples.begin(), samples.end(), [](const Sample& s) { return has(s, ProtectionFaultType::OVERVOLTAGE); }),
          "past full: over-voltage trip");
    check(samples.back().pack_current == 0.0, "past full: contactor open");
  }
  // 7. 3 % SOC spread at rest: passive balancing bleeds the high cells towards the lowest.
  // The Python draws the spread from numpy's generator; here it comes from std::mt19937_64, so the cells differ.
  {
    Rig e = engine([](PackConfig& p) {
      p.cell_variation.soc = 3.0;
      p.initial_soc = 70.0;
    });
    e->set_pack_current(0.0);
    const std::vector<Sample> samples = e->run_for(6 * 3600, 10.0);
    auto spread = [](const Sample& s) {
      return *std::max_element(s.soc_true_cells.begin(), s.soc_true_cells.end()) -
             *std::min_element(s.soc_true_cells.begin(), s.soc_true_cells.end());
    };
    check(samples.front().balancing, "balancing starts at once");
    check(spread(samples.back()) < spread(samples.front()) - 0.5,
          "balancing: spread " + std::to_string(spread(samples.front())) + " -> " + std::to_string(spread(samples.back())));
  }
  // 8. internal short on one cell: that cell drains on its own
  {
    Rig e = engine([](PackConfig& p) { p.initial_soc = 60.0; });
    CellStateUpdate leak;
    leak.leak_current = 10.0;
    e.hw->set_cell_state(2, leak);
    e->set_pack_current(0.0);
    const Sample s = e->run_for(1800).back();
    double others_min = 1e9;
    for (std::size_t i = 0; i < s.soc_true_cells.size(); ++i)
      if (i != 2) others_min = std::min(others_min, s.soc_true_cells[i]);
    check(s.soc_true_cells[2] < others_min - 5, "internal short drains one cell");
  }
  // 9. SOC estimate starts 20 % wrong: AEKF converges within 2 %, Coulomb counting stays wrong. Sensor noise is ON here, as in the Python.
  {
    double err_cc = 0, err_aekf = 0;
    for (const char* method : {"COULOMB_COUNTING", "AEKF"}) {
      BMSConfig bc;
      bc.soc_estimation.method = method;
      Rig e = engine(
          [](PackConfig& p) {
            p.cells_in_series = 4;
            p.sensor_noise = true;
            p.seed = 2;
          },
          bc);
      for (auto& est : e->bms_controller.soc_estimators) {
        if (std::string(method) == "AEKF") est.kalman()->x[0] = 0.80;
        else est.reset(80.0);
      }
      e->set_pack_current(25.0);
      const Sample s = e->run_for(1200).back();
      (std::string(method) == "AEKF" ? err_aekf : err_cc) = std::fabs(s.soc_estimated - s.soc_true);
    }
    check(err_cc > 15, "Coulomb counting stays wrong: " + std::to_string(err_cc));
    check(err_aekf < 2, "AEKF converges: " + std::to_string(err_aekf));
  }
  // passive balancer targets the lowest cell (regression of the Python test)
  {
    BatteryPack pack(8, 1, "NMC");
    pack.update_cell_state(3, 0, 3.7, 92.0, 298.15, 0.0);
    const BalanceResult r = BatteryBalancer(BalancingMethod::PASSIVE, 0.02).balance(pack, 1.0);
    check(r.active_cells && *r.active_cells == 7, "passive balancer targets the lowest cell");
  }
}

// ---------------------------------------------------------------- extras the Python reference cannot give
static void extras_checks() {
  // sensor noise through the engine: the SOC filters see noisy voltage and still follow the truth
  // (the noise sigma itself is checked in test_model)
  {
    PackSession ps;
    const PackState s = ps.pack_state();  // builds the default pack, like every pack_* call
    check(s.cells.size() == 12 && s.config.cells_in_series == 12 && s.config.seed == 3 && s.config.nominal_capacity == 50.0 &&
              s.config.chemistry == "NMC" && s.config.initial_soc == 80.0,
          "the default pack of the Python: 12 cells, 50 Ah, NMC, 80 %, seed 3");
    check(s.state == BMSState::IDLE && s.events.empty() && s.history.time.empty(), "the default pack starts idle without events");
    double lo = 1e9, hi = -1e9;
    for (const auto& c : s.cells) {
      lo = std::min(lo, c.capacity);
      hi = std::max(hi, c.capacity);
    }
    check(hi - lo > 0.1, "the default pack has cell variation");
    PackCommandRequest cmd;
    cmd.current = 50.0;
    ps.pack_command(cmd);
    PackStepRequest step;
    step.seconds = 120.0;
    const PackState t = ps.pack_step(step);
    check(t.state == BMSState::DISCHARGING && t.pack_current > 49, "the README demo discharges at 50 A");
    check(PackSession::info().chemistries.size() == 3 && PackSession::info().faults.size() == 4, "info lists chemistries and faults");
  }
  // an unknown fault text throws, the way the Python raises ValueError
  {
    bool threw = false;
    try {
      pack_fault_kind_from_value("explode");
    } catch (const std::invalid_argument& e) {
      threw = std::string(e.what()).find("unknown fault") != std::string::npos;
    }
    check(threw, "unknown fault kind");
  }
  // a failed reset leaves the old pack alone (unknown chemistry)
  {
    PackSession ps;
    ps.pack_reset(PackResetRequest());
    PackResetRequest bad;
    bad.chemistry = "XYZ";
    bool threw = false;
    try {
      ps.pack_reset(bad);
    } catch (const std::runtime_error&) {
      threw = true;
    }
    check(threw && ps.pack_state().cells.size() == 12, "a failed pack_reset keeps the old pack");
  }
  // sensor noise on the engine's own reading path: noisy cell voltages scatter around the true value
  {
    PackConfig p;
    p.cells_in_series = 1;
    p.seed = 5;
    SimulationHardwareInterface hw(p);
    hw.initialize();
    double mean = 0, sq = 0;
    const int N = 4000;
    const double truth = hw.cell_states[0].voltage;
    for (int i = 0; i < N; ++i) {
      const double d = hw.read_cell_voltage(0) - truth;
      mean += d;
      sq += d * d;
    }
    mean /= N;
    const double sd = std::sqrt(sq / N - mean * mean);
    check(std::fabs(mean) < 5 * 0.002 / std::sqrt(static_cast<double>(N)) && std::fabs(sd / 0.002 - 1.0) < 0.05,
          "voltage noise matches sigma = 2 mV: mean " + std::to_string(mean) + " std " + std::to_string(sd));
  }
}

// ---------------------------------------------------------------- timing
static void timing() {
  using clock = std::chrono::steady_clock;
  for (double dt : {1.0, 0.1}) {
    PackConfig p;
    p.cells_in_series = 12;
    p.cells_in_parallel = 1;
    p.nominal_capacity = 50.0;
    p.chemistry = "NMC";
    p.initial_soc = 80.0;
    p.sensor_noise = true;
    p.seed = 3;
    p.cell_variation = {0.02, 0.05, 1.5};
    SimulationConfig sim;
    sim.logging.enabled = false;
    SimulationHardwareInterface hw(p);
    SimulationEngine e(hw, p, std::nullopt, sim);
    e.initialize();
    e.set_pack_current(20.0);
    for (int i = 0; i < 200; ++i) e.step(dt);  // warm up
    const int N = 20000;
    double sink = 0;
    const auto t0 = clock::now();
    for (int i = 0; i < N; ++i) sink += e.step(dt).pack_voltage;
    const double us = std::chrono::duration<double, std::micro>(clock::now() - t0).count() / N;
    std::printf("timing: one engine step of a 12 cell NMC pack (dt = %.1f s, sensor noise on, no logging): mean %.2f us over %d steps (%.0f simulated s per wall ms; checksum %.1f)\n",
                dt, us, N, dt * 1000.0 / us, sink);
    check(us < 5000.0, "an engine step takes far less than the 20 ms timer tick");
  }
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
  g_tmp = fs::temp_directory_path() / ("gaia_sim_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(g_tmp);

  std::map<std::string, int> per_module;
  for (const json& sc : root.at("scenarios")) {
    const std::string m = sc.at("module");
    try {
      if (m == "engine") module_engine(sc);
      else if (m == "data_logger") module_logger(sc);
      else if (m == "pack_session") module_session(sc);
      else fail("unknown module " + m);
    } catch (const std::exception& e) {
      fail(m + "/" + sc.at("name").get<std::string>() + ": exception " + e.what());
    }
    ++per_module[m];
  }
  std::printf("sim_golden: scenarios");
  for (const auto& kv : per_module) std::printf(" %s %d", kv.first.c_str(), kv.second);
  std::printf("\n");

  behaviour();
  extras_checks();
  timing();
  std::error_code ec;
  fs::remove_all(g_tmp, ec);
  return golden::finish("sim_golden");
}
