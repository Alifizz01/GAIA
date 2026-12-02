// Central BMS controller: state machine, per-cell SOC estimation, protection, balancing, contactors
// (port of gaia/bms_controller.py).
#pragma once

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gaia/battery_balancing.hpp"
#include "gaia/battery_pack.hpp"
#include "gaia/hardware_interface.hpp"
#include "gaia/protection_system.hpp"
#include "gaia/soc_estimation.hpp"

namespace gaia {

// BMS system states.
enum class BMSState { IDLE, CHARGING, DISCHARGING, BALANCING, FAULT, EMERGENCY, MAINTENANCE };
std::string to_string(BMSState s);  // "idle", "charging", "discharging", "balancing", "fault", "emergency", "maintenance"
BMSState bms_state_from_value(const std::string& value);

// BMS system status information.
struct BMSStatus {
  BMSState state = BMSState::IDLE;
  double pack_voltage = 0.0;      // V
  double pack_current = 0.0;      // A, mean cell current times cells_in_parallel of the first cell
  double pack_soc = 0.0;          // %, mean of the estimated cell SOCs
  double pack_soh = 0.0;          // %
  double pack_temperature = 0.0;  // K, hottest cell
  std::vector<ProtectionFaultType> active_faults;  // the latched faults in FAULT / EMERGENCY, else the live ones
  bool balancing_active = false;
  bool charge_enabled = false;
  bool discharge_enabled = false;
  double timestamp = 0.0;  // s since the Unix epoch (wall clock)
};

// The bms_config dict. Defaults are the Python defaults (_get_default_bms_config).
struct SOCEstimationConfig {
  std::string method = "aekf";  // "coulomb_counting", "kalman_filter" or "aekf" (case does not matter)
};
struct BalancingConfig {
  bool enabled = true;
  std::string method = "passive";  // "passive", "active_inductive" or "active_capacitive"
  double threshold = 0.02;         // fraction: 0.02 means 2 % SOC
};
struct BMSConfig {
  ProtectionConfig protection;
  SOCEstimationConfig soc_estimation;
  BalancingConfig balancing;
  double control_loop_frequency = 10.0;  // Hz
};

// Python dict returned by get_statistics(): same keys.
struct BMSStatistics {
  double runtime_seconds = 0.0;
  double runtime_hours = 0.0;
  int cycle_count = 0;
  double total_energy_charged_wh = 0.0;
  double total_energy_discharged_wh = 0.0;
  std::string current_state;
  int state_transitions = 0;
};

// The controller runs a control loop that: reads hardware state, performs protection checks,
// estimates SOC/SOH, controls balancing, manages system state, writes control commands.
// The caller owns timing: call update(dt). The hardware object must outlive the controller.
class BMSController {
 public:
  using StateChangeCallback = std::function<void(BMSState old_state, BMSState new_state)>;
  using FaultCallback = std::function<void(const std::vector<ProtectionFaultType>& faults, ProtectionLevel level)>;

  BMSController(HardwareInterface& hardware_interface, const PackConfig& pack_config,
                const std::optional<BMSConfig>& bms_config = std::nullopt);
  BMSController(const BMSController&) = delete;  // the callbacks and the hardware reference point at it
  BMSController& operator=(const BMSController&) = delete;

  bool initialize();
  void close();
  void update(double dt);  // dt in s

  bool enable_charging(bool enable);     // false while FAULT or EMERGENCY
  bool enable_discharging(bool enable);  // false while FAULT or EMERGENCY
  // Manual reset: refused (false) while the last protection result is still ALARM or EMERGENCY.
  bool reset_fault();

  // nullptr until the first update() (Python: None)
  const BMSStatus* get_status() const { return current_status ? &*current_status : nullptr; }
  BMSStatistics get_statistics() const;
  void register_state_change_callback(StateChangeCallback callback) { state_change_callbacks.push_back(std::move(callback)); }
  void register_fault_callback(FaultCallback callback) { fault_callbacks.push_back(std::move(callback)); }
  void start_control_loop();  // only sets the flag, as in the Python
  void stop_control_loop();
  SOCEstimator& soc_estimator() { return soc_estimators.front(); }  // Python: the first cell's estimator

  HardwareInterface& hardware;
  PackConfig pack_config;
  BMSConfig bms_config;

  ProtectionSystem protection_system;
  BatteryPack battery_pack;  // the BMS's view of the pack: voltages read, SOC estimated
  int cells_in_parallel;
  std::vector<SOCEstimator> soc_estimators;  // one per cell
  BatteryBalancer balancer;

  BMSState state = BMSState::IDLE;
  std::vector<std::pair<double, BMSState>> state_history;  // (timestamp, state)

  bool charge_enabled = false;
  bool discharge_enabled = false;
  bool balancing_enabled;

  bool balancing_active = false;
  std::optional<ProtectionResult> last_protection_result;
  std::optional<BMSStatus> current_status;
  std::deque<BMSStatus> status_history;  // the last 1000

  std::vector<StateChangeCallback> state_change_callbacks;
  std::vector<FaultCallback> fault_callbacks;

  // Faults that caused the current FAULT/EMERGENCY state
  std::vector<ProtectionFaultType> latched_faults;

  int cycle_count = 0;
  double total_energy_charged = 0.0;     // Wh
  double total_energy_discharged = 0.0;  // Wh
  double start_time;                     // s since the Unix epoch

  bool control_loop_running = false;
  double control_loop_frequency;  // Hz
  double last_update_time = 0.0;

 private:
  void _update_state_machine(double pack_current, double dt);
  void _handle_protection_fault(const ProtectionResult& protection_result);
  void _update_balancing(double dt);
  void _update_control_outputs();
  void _update_status(const ProtectionResult& protection_result);
  void _transition_state(BMSState new_state);
};

// Wall clock in seconds since the Unix epoch (Python: time.time()).
double wall_clock_seconds();

}  // namespace gaia
