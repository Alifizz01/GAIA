// Charge and discharge protocols: CC, CV, CC-CV, fast, trickle, constant power / resistance, pulse,
// load profile (port of gaia/charging_discharging_simulation.py).
#pragma once

#include <functional>
#include <optional>
#include <string>

namespace gaia {

enum class ChargingMode {
  CONSTANT_CURRENT,
  CONSTANT_VOLTAGE,
  CONSTANT_CURRENT_CONSTANT_VOLTAGE,
  PULSE_CHARGING,
  FAST_CHARGING,
  TRICKLE_CHARGING
};
std::string to_string(ChargingMode m);  // "constant_current", "constant_voltage", "cc_cv", "pulse_charging", ...
ChargingMode charging_mode_from_value(const std::string& value);

enum class DischargingMode { CONSTANT_CURRENT, CONSTANT_POWER, CONSTANT_RESISTANCE, PULSE_DISCHARGING, LOAD_PROFILE };
std::string to_string(DischargingMode m);  // "constant_current", "constant_power", "constant_resistance", ...
DischargingMode discharging_mode_from_value(const std::string& value);

// Defines a charging profile.
struct ChargingProfile {
  ChargingProfile(ChargingMode mode, double cc_current = 1.0, double cv_voltage = 4.2,
                  double termination_current = 0.05, std::optional<double> max_time = std::nullopt,
                  double temperature_limit = 45.0)
      : mode(mode),
        cc_current(cc_current),
        cv_voltage(cv_voltage),
        termination_current(termination_current),
        max_time(max_time),
        temperature_limit(temperature_limit) {}

  ChargingMode mode;
  double cc_current;           // C-rate if below 10, otherwise A
  double cv_voltage;           // V
  double termination_current;  // C-rate if below 1.0, otherwise A
  std::optional<double> max_time;  // s (not used by the controller, as in Python)
  double temperature_limit;    // degrees C
};

// Defines a discharging profile.
struct DischargingProfile {
  DischargingProfile(DischargingMode mode, std::optional<double> current = std::nullopt,
                     std::optional<double> power = std::nullopt, std::optional<double> resistance = std::nullopt,
                     double min_voltage = 2.5, std::optional<double> max_time = std::nullopt)
      : mode(mode),
        current(current),
        power(power),
        resistance(resistance),
        min_voltage(min_voltage),
        max_time(max_time) {}

  DischargingMode mode;
  std::optional<double> current;     // C-rate if below 10, otherwise A
  std::optional<double> power;       // W
  std::optional<double> resistance;  // ohm
  double min_voltage;                // V
  std::optional<double> max_time;    // s (not used by the controller, as in Python)
};

// Controller for battery charging operations.
class ChargingController {
 public:
  explicit ChargingController(const ChargingProfile& profile);

  // voltage in V, soc in %, temperature in K (or degrees C if 100 or below).
  // Returns the charging current in A, negative for charging.
  double calculate_current(double voltage, double soc, double temperature, double nominal_capacity = 50.0);
  bool is_charging_complete() const { return is_complete; }

  ChargingProfile profile;
  std::string charging_phase = "cc";  // "cc" or "cv"
  bool is_complete = false;
};

// Controller for battery discharging operations. load_profile is f(t) in A at time t in s.
class DischargingController {
 public:
  explicit DischargingController(const DischargingProfile& profile,
                                 std::function<double(double)> load_profile = nullptr);

  // voltage in V, soc in %, time in s. Returns the discharging current in A, positive for discharging.
  // Throws std::invalid_argument (Python: ValueError) if the profile lacks the value its mode needs.
  double calculate_current(double voltage, double soc, double time = 0.0, double nominal_capacity = 50.0);
  bool is_discharging_complete() const { return is_complete; }

  DischargingProfile profile;
  std::function<double(double)> load_profile;
  bool is_complete = false;
};

// Python dicts returned by ChargeDischargeSimulator.
struct ChargingStep {
  double current = 0.0;       // A
  double energy_added = 0.0;  // Wh
  bool is_complete = false;
  std::string phase;          // "cc" or "cv"
};
struct DischargingStep {
  double current = 0.0;         // A
  double energy_removed = 0.0;  // Wh
  bool is_complete = false;
};

// High-level simulator for charging and discharging operations.
class ChargeDischargeSimulator {
 public:
  ChargeDischargeSimulator(std::optional<ChargingProfile> charging_profile = std::nullopt,
                           std::optional<DischargingProfile> discharging_profile = std::nullopt);

  // std::invalid_argument (Python: ValueError) if the matching profile was not set.
  ChargingStep simulate_charging_step(double voltage, double soc, double temperature, double dt,
                                      double nominal_capacity = 50.0);
  DischargingStep simulate_discharging_step(double voltage, double soc, double time, double dt,
                                            double nominal_capacity = 50.0);

  ChargingProfile create_standard_charging_profile(double c_rate = 1.0) const;
  ChargingProfile create_fast_charging_profile(double c_rate = 2.0) const;
  DischargingProfile create_standard_discharging_profile(double c_rate = 1.0) const;

  std::optional<ChargingController> charging_controller;
  std::optional<DischargingController> discharging_controller;
};

}  // namespace gaia
