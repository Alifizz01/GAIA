// The simulation engine (port of gaia/simulation_engine.py): steps the simulated pack and the BMS in
// simulated time. The caller owns timing: call step(dt) or run_for(). Not ported: the wall-clock thread
// loop (start_simulation spawning _control_loop). start/stop/pause/resume only set the flags that
// get_status() reports; step() does not look at them, as in the Python.
#pragma once

#include <functional>
#include <optional>
#include <vector>

#include "gaia/bms_controller.hpp"
#include "gaia/charging_discharging_simulation.hpp"
#include "gaia/data_logger.hpp"
#include "gaia/hardware_interface.hpp"

namespace gaia {

// The simulation_config dict. Defaults are the Python defaults (_get_default_simulation_config).
struct LoggingConfig {
  bool enabled = true;  // the Python default: a DataLogger is created in log_directory
  std::string log_directory = "logs";
  std::string log_format = "csv";
  double log_interval = 1.0;  // s
};
struct SimulationConfig {
  double control_loop_frequency = 10.0;  // Hz
  double simulation_duration = 3600.0;   // s (read by nothing)
  LoggingConfig logging;
};

// The sample dict returned by step(): same keys. The last three exist only when the hardware is the
// simulated pack (has_truth); the Python adds them under that condition.
struct Sample {
  double time = 0.0;               // s, simulation time
  double requested_current = 0.0;  // A
  double pack_current = 0.0;       // A, measured
  double pack_voltage = 0.0;       // V
  double soc_estimated = 0.0;      // %, mean of the BMS estimates
  double max_temperature = 0.0;    // K, hottest cell as the BMS sees it
  BMSState state = BMSState::IDLE;
  std::vector<ProtectionFaultType> faults;  // unique, in first-seen order
  bool balancing = false;
  bool has_truth = false;
  double soc_true = 0.0;               // %, mean of the true cell SOCs
  std::vector<double> soc_true_cells;  // %
  double temperature_true_max = 0.0;   // K
};

// The dict returned by get_status().
struct EngineStatus {
  double simulation_time = 0.0;
  bool simulation_running = false;
  bool simulation_paused = false;
  std::optional<BMSStatus> bms_status;  // unset before the first step
  HardwareInfo hardware_info;
  BMSStatistics statistics;
};

class SimulationEngine {
 public:
  using StatusCallback = std::function<void(const BMSStatus&)>;
  using FaultCallback = BMSController::FaultCallback;

  // The hardware object must outlive the engine.
  SimulationEngine(HardwareInterface& hardware_interface, const PackConfig& pack_config,
                   const std::optional<BMSConfig>& bms_config = std::nullopt,
                   const std::optional<SimulationConfig>& simulation_config = std::nullopt);
  SimulationEngine(const SimulationEngine&) = delete;  // the controller callbacks point at it
  SimulationEngine& operator=(const SimulationEngine&) = delete;

  bool initialize();
  void close();
  void start_simulation();
  void stop_simulation();
  void pause_simulation();
  void resume_simulation();

  void set_charging_profile(const ChargingProfile& profile);
  void set_discharging_profile(const DischargingProfile& profile);
  // Target pack current in A (positive = discharge, negative = charge); sets the BMS permissions.
  void set_pack_current(double current);

  // Advance the whole system by dt seconds of simulated time: profile -> hardware (physics) -> BMS
  // controller -> logging. Returns one sample.
  Sample step(double dt);
  // Run `duration` seconds of simulated time, one sample per step. The step count is round(duration / dt),
  // rounded half to even like Python's round().
  std::vector<Sample> run_for(double duration, double dt = 1.0);

  EngineStatus get_status();
  void register_status_callback(StatusCallback callback) { status_callbacks.push_back(std::move(callback)); }
  void register_fault_callback(FaultCallback callback) { fault_callbacks.push_back(std::move(callback)); }

  HardwareInterface& hardware;
  PackConfig pack_config;
  std::optional<BMSConfig> bms_config;
  SimulationConfig simulation_config;
  BMSController bms_controller;
  std::optional<DataLogger> data_logger;
  std::optional<ChargeDischargeSimulator> charge_discharge_simulator;

  bool control_loop_running = false;
  double control_loop_frequency;  // Hz
  double time_step;               // s, 1 / control_loop_frequency

  double simulation_time = 0.0;
  bool simulation_running = false;
  bool simulation_paused = false;
  std::optional<double> start_time;  // wall clock, set by start_simulation()

  double target_pack_current = 0.0;  // A
  std::optional<ChargingProfile> charging_profile;
  std::optional<DischargingProfile> discharging_profile;

  std::vector<StatusCallback> status_callbacks;
  std::vector<FaultCallback> fault_callbacks;

  double last_status_update = 0.0;
  double status_update_interval = 0.1;  // s of wall clock: 10 Hz status updates

 private:
  Sample _sample();
  void _update_pack_current(double dt);
  void _acquire_and_log_data(double dt);
  void _update_status_callbacks(double dt);
  void _on_fault(const std::vector<ProtectionFaultType>& faults, ProtectionLevel level);

  SimulationHardwareInterface* sim_hardware_;  // non-null when the hardware is the simulated pack
};

}  // namespace gaia
