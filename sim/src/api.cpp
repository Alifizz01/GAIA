#include "gaia/api.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "gaia/numeric.hpp"

#ifndef GAIA_VERSION
#define GAIA_VERSION "3.0.0"
#endif

namespace gaia {

// ---------------------------------------------------------------- fault kinds
std::string to_string(PackFaultKind kind) {
  switch (kind) {
    case PackFaultKind::OVERHEAT: return "overheat";
    case PackFaultKind::SHORT: return "short";
    case PackFaultKind::FADE: return "fade";
    case PackFaultKind::HEAL: return "heal";
  }
  return "";
}

std::string fault_description(PackFaultKind kind) {
  switch (kind) {
    case PackFaultKind::OVERHEAT: return "cell heats to 65 C (cooling fault next to it)";
    case PackFaultKind::SHORT: return "internal short: the cell drains at C/5 on its own";
    case PackFaultKind::FADE: return "capacity fades to 70 % (an aged cell)";
    case PackFaultKind::HEAL: return "remove the fault and cool the cell";
  }
  return "";
}

PackFaultKind pack_fault_kind_from_value(const std::string& value) {
  for (auto k : {PackFaultKind::OVERHEAT, PackFaultKind::SHORT, PackFaultKind::FADE, PackFaultKind::HEAL})
    if (to_string(k) == value) return k;
  throw std::invalid_argument("unknown fault '" + value + "': ['overheat', 'short', 'fade', 'heal']");
}

// ---------------------------------------------------------------- helpers
std::vector<double> _thin(const std::vector<double>& arr, int n) {
  const int step = std::max(1, static_cast<int>(std::ceil(static_cast<double>(arr.size()) / n)));
  std::vector<double> out;
  for (std::size_t i = 0; i < arr.size(); i += static_cast<std::size_t>(step)) out.push_back(arr[i]);
  return out;
}

PackInfo PackSession::info() {
  PackInfo i;
  i.version = GAIA_VERSION;
  for (const auto& c : CHEMISTRIES) i.chemistries.push_back(c);
  i.models = {"SPM", "SPMe", "DFN"};
  for (auto k : {PackFaultKind::OVERHEAT, PackFaultKind::SHORT, PackFaultKind::FADE, PackFaultKind::HEAL})
    i.faults.push_back(to_string(k));
  return i;
}

// ---------------------------------------------------------------- live pack
static PackConfig default_pack() {  // DEFAULT_PACK of the Python
  PackConfig c;
  c.cells_in_series = 12;
  c.cells_in_parallel = 1;
  c.nominal_capacity = 50.0;
  c.chemistry = "NMC";
  c.initial_soc = 80.0;
  c.ambient_temperature = 298.15;
  c.cell_variation = CellVariation{0.02, 0.05, 1.5};  // capacity, resistance, soc (% std)
  c.seed = 3;
  return c;
}

void PackSession::_pack() {
  if (!engine_) pack_reset();
}

SimulationEngine& PackSession::engine() {
  _pack();
  return *engine_;
}

SimulationHardwareInterface& PackSession::hardware() {
  _pack();
  return *hardware_;
}

void PackSession::_event(const std::string& text) {
  if (!engine_) return;
  const double t = engine_->simulation_time;
  if (events_.empty() || events_.back().text != text) {
    events_.push_back({py_round1(t), text});
    if (events_.size() > 40) events_.erase(events_.begin(), events_.end() - 40);
  }
}

PackState PackSession::pack_reset(const PackResetRequest& body) {
  PackConfig cfg = default_pack();
  if (body.cells_in_series) cfg.cells_in_series = *body.cells_in_series;
  if (body.cells_in_parallel) cfg.cells_in_parallel = *body.cells_in_parallel;
  if (body.nominal_capacity) cfg.nominal_capacity = *body.nominal_capacity;
  if (body.chemistry) cfg.chemistry = *body.chemistry;
  if (body.initial_soc) cfg.initial_soc = *body.initial_soc;
  if (body.initial_temperature) cfg.initial_temperature = *body.initial_temperature;
  if (body.ambient_temperature) cfg.ambient_temperature = *body.ambient_temperature;
  if (body.cell_variation) cfg.cell_variation = *body.cell_variation;
  if (body.balance_current) cfg.balance_current = *body.balance_current;
  if (body.sensor_noise) cfg.sensor_noise = *body.sensor_noise;
  if (body.seed) cfg.seed = *body.seed;
  cfg.cells_in_series = static_cast<int>(np_clip(cfg.cells_in_series, 1, 24));

  // Build the new pack first: if that throws (unknown chemistry), the old pack stays.
  SimulationConfig sim_cfg;
  sim_cfg.logging.enabled = false;
  auto hw = std::make_unique<SimulationHardwareInterface>(cfg);
  auto eng = std::make_unique<SimulationEngine>(*hw, cfg, std::nullopt, sim_cfg);
  eng->initialize();
  engine_.reset();  // the old engine points at the old hardware
  hardware_ = std::move(hw);
  engine_ = std::move(eng);
  config_ = cfg;
  history_.clear();
  events_.clear();

  engine_->bms_controller.register_state_change_callback(
      [this](BMSState old_state, BMSState new_state) { _event("state " + to_string(old_state) + " -> " + to_string(new_state)); });
  engine_->register_fault_callback([](const std::vector<ProtectionFaultType>&, ProtectionLevel) {});
  engine_->step(0.1);
  return pack_state();
}

PackState PackSession::pack_command(const PackCommandRequest& body) {
  _pack();
  engine_->set_pack_current(body.current);
  if (body.ambient) hardware_->ambient_temperature = *body.ambient;
  return pack_state();
}

PackState PackSession::pack_step(const PackStepRequest& body) {
  _pack();
  const double seconds = np_clip(body.seconds, 0.1, 600.0);
  const int steps = std::max(1, static_cast<int>(py_round(seconds)));
  const double dt = seconds / steps;
  const std::vector<ProtectionFaultType> faults_before = engine_->bms_controller.latched_faults;
  for (int i = 0; i < steps; ++i) {
    const Sample s = engine_->step(dt);
    history_.push_back({s.time, s.pack_current, s.pack_voltage, s.soc_estimated, s.soc_true, s.temperature_true_max});
  }
  while (history_.size() > 4000) history_.pop_front();
  std::vector<std::string> added;
  for (ProtectionFaultType f : engine_->bms_controller.latched_faults)
    if (std::find(faults_before.begin(), faults_before.end(), f) == faults_before.end()) added.push_back(to_string(f));
  if (!added.empty()) {
    std::sort(added.begin(), added.end());
    std::string text = "TRIP: ";
    for (std::size_t i = 0; i < added.size(); ++i) text += (i ? ", " : "") + added[i];
    _event(text);
  }
  return pack_state();
}

PackState PackSession::pack_state() {
  _pack();
  BMSController& ctrl = engine_->bms_controller;
  SimulationHardwareInterface& hw = *hardware_;
  const BMSStatus* status = ctrl.get_status();

  PackState st;
  std::vector<double> est;
  for (const auto& group : ctrl.battery_pack.cells)
    for (const auto& c : group) est.push_back(c.soc);
  std::vector<double> volts, socs;
  for (std::size_t i = 0; i < hw.cell_states.size(); ++i) {
    const SimCellState& c = hw.cell_states[i];
    PackCell cell;
    cell.id = static_cast<int>(i);
    cell.soc = c.soc;
    cell.soc_est = est.at(i);
    cell.voltage = c.voltage;
    cell.temperature = c.temperature - 273.15;
    cell.bleeding = hw.balancing_enabled[i];
    cell.leak = c.leak_current > 0;
    cell.capacity = c.capacity;
    st.cells.push_back(cell);
    volts.push_back(c.voltage);
    socs.push_back(c.soc);
  }

  st.time = engine_->simulation_time;
  st.config = config_;
  st.state = ctrl.state;
  st.requested_current = engine_->target_pack_current;
  st.pack_current = hw.pack_current;
  st.pack_voltage = py_sum(volts) / hw.cells_in_parallel;
  st.soc_estimated = status->pack_soc;
  st.soc_true = np_mean(socs);
  st.charge_contactor = hw.charge_enabled;
  st.discharge_contactor = hw.discharge_enabled;
  st.ambient_c = hw.ambient_temperature - 273.15;
  for (ProtectionFaultType f : status->active_faults)
    if (std::find(st.faults.begin(), st.faults.end(), f) == st.faults.end()) st.faults.push_back(f);
  st.latched = ctrl.latched_faults;
  st.energy_out_wh = ctrl.total_energy_discharged;
  st.energy_in_wh = ctrl.total_energy_charged;

  std::vector<double> t, i, v, se, stu, tm;
  for (const auto& h : history_) {
    t.push_back(h.time);
    i.push_back(h.pack_current);
    v.push_back(h.pack_voltage);
    se.push_back(h.soc_estimated);
    stu.push_back(h.soc_true);
    tm.push_back(h.temperature_true_max);
  }
  st.history.time = _thin(t);
  st.history.pack_current = _thin(i);
  st.history.pack_voltage = _thin(v);
  st.history.soc_estimated = _thin(se);
  st.history.soc_true = _thin(stu);
  st.history.temperature_true_max = _thin(tm);

  const std::size_t from = events_.size() > 12 ? events_.size() - 12 : 0;
  st.events.assign(events_.begin() + static_cast<std::ptrdiff_t>(from), events_.end());
  return st;
}

PackState PackSession::pack_fault(const PackFaultRequest& body) {
  _pack();
  SimulationHardwareInterface& hw = *hardware_;
  const int cid = body.cell;
  const int n = static_cast<int>(hw.cell_states.size());
  // Python list indexing: a negative index counts from the end. set_cell_state() below ignores a negative id,
  // so the Python then changes nothing but still logs the event (a quirk, ported as it is).
  const int idx = cid < 0 ? cid + n : cid;
  if (idx < 0 || idx >= n) throw std::out_of_range("list index out of range");
  const SimCellState& cell = hw.cell_states[idx];
  CellStateUpdate u;
  switch (body.kind) {
    case PackFaultKind::OVERHEAT:
      u.temperature = 273.15 + 65.0;
      break;
    case PackFaultKind::SHORT:
      u.leak_current = cell.capacity / 5;
      break;
    case PackFaultKind::FADE:
      u.capacity = cell.capacity * 0.7;
      break;
    case PackFaultKind::HEAL:
      u.leak_current = 0.0;
      u.temperature = hw.ambient_temperature;
      break;
  }
  hw.set_cell_state(cid, u);
  _event("inject " + to_string(body.kind) + " on cell " + std::to_string(cid + 1));
  return pack_state();
}

PackResetFaultResult PackSession::pack_reset_fault() {
  _pack();
  const bool ok = engine_->bms_controller.reset_fault();
  _event(ok ? "fault reset accepted" : "fault reset refused: condition still present");
  PackResetFaultResult r;
  r.state = pack_state();
  r.reset_accepted = ok;
  return r;
}

}  // namespace gaia
