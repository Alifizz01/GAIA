#include "gaia/simulation_engine.hpp"

#include <algorithm>
#include <cmath>

#include "gaia/numeric.hpp"

namespace gaia {

SimulationEngine::SimulationEngine(HardwareInterface& hardware_interface, const PackConfig& pack_config_,
                                   const std::optional<BMSConfig>& bms_config_,
                                   const std::optional<SimulationConfig>& simulation_config_)
    : hardware(hardware_interface),
      pack_config(pack_config_),
      bms_config(bms_config_),
      simulation_config(simulation_config_ ? *simulation_config_ : SimulationConfig()),
      bms_controller(hardware_interface, pack_config_, bms_config_),
      control_loop_frequency(simulation_config.control_loop_frequency),
      time_step(1.0 / simulation_config.control_loop_frequency),
      sim_hardware_(dynamic_cast<SimulationHardwareInterface*>(&hardware_interface)) {
  // Data logging
  const LoggingConfig& log_config = simulation_config.logging;
  if (log_config.enabled) data_logger.emplace(log_config.log_directory, log_config.log_format);
}

bool SimulationEngine::initialize() {
  if (!bms_controller.initialize()) return false;

  // Register callbacks (the Python also registers a state-change logger: logging is not ported)
  bms_controller.register_fault_callback(
      [this](const std::vector<ProtectionFaultType>& faults, ProtectionLevel level) { _on_fault(faults, level); });
  return true;
}

void SimulationEngine::close() {
  stop_simulation();
  bms_controller.close();
  if (data_logger) data_logger->close();
}

void SimulationEngine::start_simulation() {
  if (simulation_running) return;
  simulation_running = true;
  simulation_paused = false;
  simulation_time = 0.0;
  start_time = wall_clock_seconds();
  control_loop_running = true;  // no thread: the caller steps the engine
}

void SimulationEngine::stop_simulation() {
  control_loop_running = false;
  simulation_running = false;
}

void SimulationEngine::pause_simulation() { simulation_paused = true; }

void SimulationEngine::resume_simulation() { simulation_paused = false; }

void SimulationEngine::set_charging_profile(const ChargingProfile& profile) {
  charging_profile = profile;
  charge_discharge_simulator.emplace(profile, std::nullopt);
}

void SimulationEngine::set_discharging_profile(const DischargingProfile& profile) {
  discharging_profile = profile;
  charge_discharge_simulator.emplace(std::nullopt, profile);
}

void SimulationEngine::set_pack_current(double current) {
  target_pack_current = current;

  // Update BMS controller enables
  if (current < 0) {  // charging
    bms_controller.enable_charging(true);
    bms_controller.enable_discharging(false);
  } else if (current > 0) {  // discharging
    bms_controller.enable_charging(false);
    bms_controller.enable_discharging(true);
  } else {  // no current
    bms_controller.enable_charging(false);
    bms_controller.enable_discharging(false);
  }
}

Sample SimulationEngine::step(double dt) {
  simulation_time += dt;
  _update_pack_current(dt);
  if (sim_hardware_ != nullptr) sim_hardware_->update_simulation(dt, target_pack_current);
  bms_controller.update(dt);
  _acquire_and_log_data(dt);
  _update_status_callbacks(dt);
  return _sample();
}

Sample SimulationEngine::_sample() {
  const BMSStatus* status = bms_controller.get_status();
  Sample s;
  s.time = simulation_time;
  s.requested_current = target_pack_current;
  s.pack_current = status->pack_current * bms_controller.cells_in_parallel;
  s.pack_voltage = status->pack_voltage;
  s.soc_estimated = status->pack_soc;
  s.max_temperature = status->pack_temperature;
  s.state = status->state;
  for (ProtectionFaultType f : status->active_faults)
    if (std::find(s.faults.begin(), s.faults.end(), f) == s.faults.end()) s.faults.push_back(f);
  s.balancing = status->balancing_active;
  if (sim_hardware_ != nullptr) {
    const auto& cells = sim_hardware_->cell_states;
    std::vector<double> socs;
    socs.reserve(cells.size());
    double tmax = cells.front().temperature;
    for (const auto& c : cells) {
      socs.push_back(c.soc);
      tmax = std::max(tmax, c.temperature);
    }
    s.has_truth = true;
    s.soc_true = np_mean(socs);
    s.soc_true_cells = std::move(socs);
    s.temperature_true_max = tmax;
  }
  return s;
}

std::vector<Sample> SimulationEngine::run_for(double duration, double dt) {
  const double count = py_round(duration / dt);
  std::vector<Sample> samples;
  if (count > 0) samples.reserve(static_cast<std::size_t>(count));
  for (long long i = 0; i < static_cast<long long>(count); ++i) samples.push_back(step(dt));
  return samples;
}

// Update pack current based on charge/discharge profiles or target current.
void SimulationEngine::_update_pack_current(double dt) {
  if (charge_discharge_simulator && charging_profile) {
    // Use charging profile to calculate current
    const BMSStatus* bms_status = bms_controller.get_status();
    if (bms_status != nullptr) {
      // Get cell voltage and SOC (average of the cells)
      const std::vector<double> cell_voltages = hardware.read_all_cell_voltages();
      const double avg_voltage = cell_voltages.empty() ? 3.7 : np_mean(cell_voltages);

      // Calculate charging current from profile
      const ChargingStep r = charge_discharge_simulator->simulate_charging_step(
          avg_voltage, bms_status->pack_soc, bms_status->pack_temperature, dt, pack_config.nominal_capacity);
      target_pack_current = r.current;
    }
  } else if (charge_discharge_simulator && discharging_profile) {
    // Use discharging profile to calculate current
    const BMSStatus* bms_status = bms_controller.get_status();
    if (bms_status != nullptr) {
      const std::vector<double> cell_voltages = hardware.read_all_cell_voltages();
      const double avg_voltage = cell_voltages.empty() ? 3.7 : np_mean(cell_voltages);

      // Calculate discharging current from profile
      const DischargingStep r = charge_discharge_simulator->simulate_discharging_step(
          avg_voltage, bms_status->pack_soc, simulation_time, dt, pack_config.nominal_capacity);
      target_pack_current = r.current;
    }
  }
  // The target current is used by the next hardware update; the actual current flow depends on the
  // BMS controller state and protection.
}

// Acquire data and log if enabled.
void SimulationEngine::_acquire_and_log_data(double dt) {
  if (!data_logger) return;

  // Get BMS status
  const BMSStatus* bms_status = bms_controller.get_status();
  if (bms_status == nullptr) return;

  // Prepare data for logging
  LogData log_data;
  log_data.time = simulation_time;
  log_data.voltage = bms_status->pack_voltage;
  log_data.current = bms_status->pack_current;
  log_data.soc = bms_status->pack_soc;
  log_data.soh = bms_status->pack_soh;
  log_data.temperature = bms_status->pack_temperature;
  log_data.power = bms_status->pack_voltage * bms_status->pack_current;
  log_data.energy = 0.0;  // the Python never fills it in

  // Log data (at configured interval)
  const double log_interval = simulation_config.logging.log_interval;
  if (static_cast<long long>(simulation_time / log_interval) != static_cast<long long>((simulation_time - dt) / log_interval))
    data_logger->log(log_data);
}

// Update status callbacks at specified frequency (wall clock, as in the Python).
void SimulationEngine::_update_status_callbacks(double /*dt*/) {
  const double current_time = wall_clock_seconds();
  if (current_time - last_status_update >= status_update_interval) {
    const BMSStatus* bms_status = bms_controller.get_status();
    if (bms_status != nullptr) {
      const BMSStatus copy = *bms_status;
      for (std::size_t i = 0; i < status_callbacks.size(); ++i) status_callbacks[i](copy);
    }
    last_status_update = current_time;
  }
}

// The Python logs a fault when the set of active faults changes (logging is not ported);
// callbacks see every report.
void SimulationEngine::_on_fault(const std::vector<ProtectionFaultType>& faults, ProtectionLevel level) {
  for (std::size_t i = 0; i < fault_callbacks.size(); ++i) fault_callbacks[i](faults, level);
}

EngineStatus SimulationEngine::get_status() {
  EngineStatus st;
  st.simulation_time = simulation_time;
  st.simulation_running = simulation_running;
  st.simulation_paused = simulation_paused;
  if (const BMSStatus* s = bms_controller.get_status()) st.bms_status = *s;
  st.hardware_info = hardware.get_hardware_info();
  st.statistics = bms_controller.get_statistics();
  return st;
}

}  // namespace gaia
