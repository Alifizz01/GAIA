#include "gaia/bms_controller.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>

#include "gaia/numeric.hpp"

namespace gaia {

double wall_clock_seconds() {
  using namespace std::chrono;
  return duration<double>(system_clock::now().time_since_epoch()).count();
}

std::string to_string(BMSState s) {
  switch (s) {
    case BMSState::IDLE: return "idle";
    case BMSState::CHARGING: return "charging";
    case BMSState::DISCHARGING: return "discharging";
    case BMSState::BALANCING: return "balancing";
    case BMSState::FAULT: return "fault";
    case BMSState::EMERGENCY: return "emergency";
    case BMSState::MAINTENANCE: return "maintenance";
  }
  return "";
}

BMSState bms_state_from_value(const std::string& value) {
  for (auto s : {BMSState::IDLE, BMSState::CHARGING, BMSState::DISCHARGING, BMSState::BALANCING, BMSState::FAULT,
                 BMSState::EMERGENCY, BMSState::MAINTENANCE})
    if (to_string(s) == value) return s;
  throw std::invalid_argument("'" + value + "' is not a valid BMSState");
}

static SOCEstimationMethod method_of(const BMSConfig& cfg) {
  return soc_estimation_method_from_name(cfg.soc_estimation.method);
}

BMSController::BMSController(HardwareInterface& hardware_interface, const PackConfig& pack_config_,
                             const std::optional<BMSConfig>& bms_config_)
    : hardware(hardware_interface),
      pack_config(pack_config_),
      bms_config(bms_config_ ? *bms_config_ : BMSConfig()),
      protection_system(bms_config.protection),
      battery_pack(pack_config_.cells_in_series, pack_config_.cells_in_parallel, pack_config_.chemistry),
      cells_in_parallel(pack_config_.cells_in_parallel),
      balancer(balancing_method_from_name(bms_config.balancing.method), bms_config.balancing.threshold),
      balancing_enabled(bms_config.balancing.enabled),
      start_time(wall_clock_seconds()),
      control_loop_frequency(bms_config.control_loop_frequency) {
  // SOC estimation: one estimator per cell, fed with the current that cell actually carries
  // and that cell's own voltage.
  const SOCEstimationMethod soc_method = method_of(bms_config);
  const double cell_capacity = pack_config.nominal_capacity;
  SOCModel model;
  if (soc_method != SOCEstimationMethod::COULOMB_COUNTING) model.chemistry = pack_config.chemistry;
  for (int i = 0; i < battery_pack.total_cells; ++i)
    soc_estimators.emplace_back(soc_method, cell_capacity, pack_config.initial_soc, model);
}

bool BMSController::initialize() {
  if (!hardware.initialize()) return false;
  state = BMSState::IDLE;
  charge_enabled = false;
  discharge_enabled = false;
  return true;
}

void BMSController::close() {
  stop_control_loop();
  hardware.close();
  state = BMSState::IDLE;
}

void BMSController::update(double dt) {
  // Read hardware state
  const std::vector<double> cell_voltages = hardware.read_all_cell_voltages();
  const double pack_current = hardware.read_pack_current();
  const std::vector<double> temperatures = hardware.read_all_temperatures();

  // Update battery pack states (temperatures stay in Kelvin end to end)
  const double cell_current = pack_current / cells_in_parallel;
  const std::size_t n = std::min(cell_voltages.size(), temperatures.size());
  for (std::size_t i = 0; i < n; ++i) {
    const int series_idx = static_cast<int>(i) / cells_in_parallel;
    const int parallel_idx = static_cast<int>(i) % cells_in_parallel;
    const double soc = soc_estimators.at(i).update(cell_current, cell_voltages[i], dt);
    battery_pack.update_cell_state(series_idx, parallel_idx, cell_voltages[i], soc, temperatures[i], cell_current);
  }

  // Energy throughput
  const double energy_wh = py_sum(cell_voltages) / cells_in_parallel * pack_current * dt / 3600.0;
  if (energy_wh > 0)
    total_energy_discharged += energy_wh;
  else
    total_energy_charged -= energy_wh;

  // Protection checks
  ProtectionResult protection_result =
      protection_system.check_protections(cell_voltages, pack_current, temperatures, &battery_pack, dt);

  // Faults latch: once tripped, the contactors stay open until reset_fault() is called with the
  // condition gone. Auto-clearing would reclose onto the same fault every time the current stopped.
  if (protection_result.has_fault) _handle_protection_fault(protection_result);
  last_protection_result = protection_result;

  // State machine logic
  _update_state_machine(pack_current, dt);

  // Balancing control
  if (balancing_enabled && state != BMSState::FAULT && state != BMSState::EMERGENCY) _update_balancing(dt);

  // Update control outputs
  _update_control_outputs();

  // Update status
  _update_status(protection_result);

  last_update_time = wall_clock_seconds();
}

void BMSController::_update_state_machine(double pack_current, double /*dt*/) {
  if (state == BMSState::EMERGENCY) return;  // emergency state: no operations allowed
  if (state == BMSState::FAULT) return;      // fault state: wait for manual reset or fault clearance

  // State transitions based on current
  if (std::fabs(pack_current) < 0.1) {  // less than 100 mA
    if (state != BMSState::IDLE && state != BMSState::BALANCING) _transition_state(BMSState::IDLE);
  } else if (pack_current < 0) {  // charging (negative current)
    if (state != BMSState::CHARGING) {
      if (charge_enabled)
        _transition_state(BMSState::CHARGING);
      else
        _transition_state(BMSState::IDLE);  // charging requested but not enabled
    }
  } else if (pack_current > 0) {  // discharging (positive current)
    if (state != BMSState::DISCHARGING) {
      if (discharge_enabled)
        _transition_state(BMSState::DISCHARGING);
      else
        _transition_state(BMSState::IDLE);  // discharging requested but not enabled
    }
  }
}

void BMSController::_handle_protection_fault(const ProtectionResult& protection_result) {
  if (protection_result.level == ProtectionLevel::EMERGENCY || protection_result.level == ProtectionLevel::ALARM) {
    latched_faults.clear();  // list(dict.fromkeys(faults)): unique, in first-seen order
    for (ProtectionFaultType f : protection_result.faults)
      if (std::find(latched_faults.begin(), latched_faults.end(), f) == latched_faults.end()) latched_faults.push_back(f);
  }
  if (protection_result.level == ProtectionLevel::EMERGENCY) {
    _transition_state(BMSState::EMERGENCY);
    // Immediate shutdown
    hardware.enable_charge(false);
    hardware.enable_discharge(false);
    // Notify callbacks (by index: a callback may register another)
    for (std::size_t i = 0; i < fault_callbacks.size(); ++i)
      fault_callbacks[i](protection_result.faults, ProtectionLevel::EMERGENCY);
  } else if (protection_result.level == ProtectionLevel::ALARM) {
    _transition_state(BMSState::FAULT);
    // Disable operations
    hardware.enable_charge(false);
    hardware.enable_discharge(false);
    for (std::size_t i = 0; i < fault_callbacks.size(); ++i)
      fault_callbacks[i](protection_result.faults, ProtectionLevel::ALARM);
  } else if (protection_result.level == ProtectionLevel::PRE_ALARM) {
    // Reduce power but continue operation (power limiting is not implemented)
    for (std::size_t i = 0; i < fault_callbacks.size(); ++i)
      fault_callbacks[i](protection_result.faults, ProtectionLevel::PRE_ALARM);
  } else if (protection_result.level == ProtectionLevel::WARNING) {
    for (std::size_t i = 0; i < fault_callbacks.size(); ++i)
      fault_callbacks[i](protection_result.faults, ProtectionLevel::WARNING);
  }
}

// Passive balancing: bleed every cell whose estimated SOC is more than the threshold above the
// lowest cell. The hardware does the bleeding; the controller only decides which resistors to switch on.
void BMSController::_update_balancing(double /*dt*/) {
  std::vector<double> socs;
  for (const auto& group : battery_pack.cells)
    for (const auto& cell : group) socs.push_back(cell.soc);
  const double lowest = *std::min_element(socs.begin(), socs.end());
  const double limit = balancer.balancing_threshold * 100;
  bool any = false;
  for (std::size_t cell_id = 0; cell_id < socs.size(); ++cell_id) {
    const bool bleed = socs[cell_id] > lowest + limit;
    hardware.enable_balance(static_cast<int>(cell_id), bleed);
    any = any || bleed;
  }
  balancing_active = any;
}

void BMSController::_update_control_outputs() {
  // Contactors close on permission when no fault is latched. Waiting for the CHARGING/DISCHARGING
  // state first would deadlock: no current can flow to reach that state while the contactor is open.
  const bool healthy = state != BMSState::FAULT && state != BMSState::EMERGENCY;
  hardware.enable_charge(healthy && charge_enabled);
  hardware.enable_discharge(healthy && discharge_enabled);
}

void BMSController::_update_status(const ProtectionResult& protection_result) {
  const PackStatistics pack_stats = battery_pack.get_pack_statistics();

  BMSStatus status;
  status.state = state;
  status.pack_voltage = pack_stats.pack_voltage;
  status.pack_current = pack_stats.pack_current;
  status.pack_soc = pack_stats.pack_soc;
  status.pack_soh = pack_stats.pack_soh;
  status.pack_temperature = pack_stats.imbalance.max_temperature;
  status.active_faults = (state == BMSState::FAULT || state == BMSState::EMERGENCY) ? latched_faults
                                                                                  : protection_result.faults;
  status.balancing_active = balancing_active;
  status.charge_enabled = charge_enabled;
  status.discharge_enabled = discharge_enabled;
  status.timestamp = wall_clock_seconds();
  current_status = status;

  // Store in history (keep last 1000 entries)
  status_history.push_back(std::move(status));
  if (status_history.size() > 1000) status_history.pop_front();
}

void BMSController::_transition_state(BMSState new_state) {
  if (state != new_state) {
    const BMSState old_state = state;
    state = new_state;
    state_history.emplace_back(wall_clock_seconds(), new_state);

    // Notify callbacks
    for (std::size_t i = 0; i < state_change_callbacks.size(); ++i) state_change_callbacks[i](old_state, new_state);
  }
}

bool BMSController::enable_charging(bool enable) {
  if (state == BMSState::FAULT || state == BMSState::EMERGENCY) return false;
  charge_enabled = enable;
  return true;
}

bool BMSController::enable_discharging(bool enable) {
  if (state == BMSState::FAULT || state == BMSState::EMERGENCY) return false;
  discharge_enabled = enable;
  return true;
}

bool BMSController::reset_fault() {
  if (state == BMSState::FAULT || state == BMSState::EMERGENCY) {
    if (last_protection_result &&
        (last_protection_result->level == ProtectionLevel::ALARM ||
         last_protection_result->level == ProtectionLevel::EMERGENCY))
      return false;  // still unsafe, stay latched
    latched_faults.clear();
    _transition_state(BMSState::IDLE);
    return true;
  }
  return false;
}

BMSStatistics BMSController::get_statistics() const {
  const double runtime = wall_clock_seconds() - start_time;
  BMSStatistics st;
  st.runtime_seconds = runtime;
  st.runtime_hours = runtime / 3600.0;
  st.cycle_count = cycle_count;
  st.total_energy_charged_wh = total_energy_charged;
  st.total_energy_discharged_wh = total_energy_discharged;
  st.current_state = to_string(state);
  st.state_transitions = static_cast<int>(state_history.size());
  return st;
}

void BMSController::start_control_loop() {
  if (control_loop_running) return;
  control_loop_running = true;  // the caller owns timing: nothing runs in the background
}

void BMSController::stop_control_loop() { control_loop_running = false; }

}  // namespace gaia
