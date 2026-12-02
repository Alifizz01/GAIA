#include "gaia/charging_discharging_simulation.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "gaia/numeric.hpp"

namespace gaia {

std::string to_string(ChargingMode m) {
  switch (m) {
    case ChargingMode::CONSTANT_CURRENT: return "constant_current";
    case ChargingMode::CONSTANT_VOLTAGE: return "constant_voltage";
    case ChargingMode::CONSTANT_CURRENT_CONSTANT_VOLTAGE: return "cc_cv";
    case ChargingMode::PULSE_CHARGING: return "pulse_charging";
    case ChargingMode::FAST_CHARGING: return "fast_charging";
    case ChargingMode::TRICKLE_CHARGING: return "trickle_charging";
  }
  return "";
}

ChargingMode charging_mode_from_value(const std::string& value) {
  for (auto m : {ChargingMode::CONSTANT_CURRENT, ChargingMode::CONSTANT_VOLTAGE,
                 ChargingMode::CONSTANT_CURRENT_CONSTANT_VOLTAGE, ChargingMode::PULSE_CHARGING,
                 ChargingMode::FAST_CHARGING, ChargingMode::TRICKLE_CHARGING})
    if (to_string(m) == value) return m;
  throw std::invalid_argument("'" + value + "' is not a valid ChargingMode");
}

std::string to_string(DischargingMode m) {
  switch (m) {
    case DischargingMode::CONSTANT_CURRENT: return "constant_current";
    case DischargingMode::CONSTANT_POWER: return "constant_power";
    case DischargingMode::CONSTANT_RESISTANCE: return "constant_resistance";
    case DischargingMode::PULSE_DISCHARGING: return "pulse_discharging";
    case DischargingMode::LOAD_PROFILE: return "load_profile";
  }
  return "";
}

DischargingMode discharging_mode_from_value(const std::string& value) {
  for (auto m : {DischargingMode::CONSTANT_CURRENT, DischargingMode::CONSTANT_POWER,
                 DischargingMode::CONSTANT_RESISTANCE, DischargingMode::PULSE_DISCHARGING,
                 DischargingMode::LOAD_PROFILE})
    if (to_string(m) == value) return m;
  throw std::invalid_argument("'" + value + "' is not a valid DischargingMode");
}

// ---------------------------------------------------------------- charging
ChargingController::ChargingController(const ChargingProfile& profile_) : profile(profile_) {}

double ChargingController::calculate_current(double voltage, double soc, double temperature,
                                             double nominal_capacity) {
  if (is_complete) return 0.0;

  // Temperature check
  const double temp_celsius = temperature > 100 ? temperature - 273.15 : temperature;
  if (temp_celsius > profile.temperature_limit) return 0.0;  // stop charging if too hot

  // Convert C-rate to current if needed
  // simplification: a value below 10 is read as a C-rate, so a real 5 A limit cannot be expressed
  const double cc_current = profile.cc_current < 10 ? profile.cc_current * nominal_capacity : profile.cc_current;

  const double termination_current = profile.termination_current < 1.0
                                         ? profile.termination_current * nominal_capacity
                                         : profile.termination_current;

  switch (profile.mode) {
    case ChargingMode::CONSTANT_CURRENT:
      return -cc_current;  // negative for charging

    case ChargingMode::CONSTANT_VOLTAGE:
      // Constant voltage charging (voltage-limited)
      return voltage < profile.cv_voltage ? -cc_current : 0.0;

    case ChargingMode::CONSTANT_CURRENT_CONSTANT_VOLTAGE:
      // CC-CV charging protocol
      if (charging_phase == "cc") {
        if (voltage < profile.cv_voltage) return -cc_current;
        charging_phase = "cv";
        return -cc_current;  // transition to CV
      } else {               // CV phase
        if (voltage >= profile.cv_voltage) {
          // Voltage reached, maintain constant voltage. Current will naturally decrease.
          // (Python bug kept: voltage >= cv_voltage makes the second argument of min() zero or negative,
          // so the current comes out zero or positive.)
          const double current = -std::min(cc_current, (profile.cv_voltage - voltage) * 100);
          // Check termination condition
          if (std::fabs(current) < termination_current) {
            is_complete = true;
            return 0.0;
          }
          return current;
        }
        // Voltage dropped, switch back to CC
        charging_phase = "cc";
        return -cc_current;
      }

    case ChargingMode::FAST_CHARGING: {
      // Fast charging with higher current
      const double fast_current = cc_current * 2.0;  // 2C rate
      return voltage < profile.cv_voltage ? -fast_current : -cc_current;  // reduce to normal current
    }

    case ChargingMode::TRICKLE_CHARGING: {
      // Trickle charging with low current
      const double trickle_current = cc_current * 0.1;  // 0.1C rate
      return soc < 100.0 ? -trickle_current : 0.0;
    }

    case ChargingMode::PULSE_CHARGING:
      break;
  }
  return 0.0;
}

// ---------------------------------------------------------------- discharging
DischargingController::DischargingController(const DischargingProfile& profile_,
                                             std::function<double(double)> load_profile_)
    : profile(profile_), load_profile(std::move(load_profile_)) {}

double DischargingController::calculate_current(double voltage, double soc, double time, double nominal_capacity) {
  if (is_complete) return 0.0;

  // Voltage cutoff check
  if (voltage < profile.min_voltage) {
    is_complete = true;
    return 0.0;
  }

  // SOC check
  if (soc <= 0.0) {
    is_complete = true;
    return 0.0;
  }

  switch (profile.mode) {
    case DischargingMode::CONSTANT_CURRENT: {
      if (!profile.current) throw std::invalid_argument("Current must be specified for constant current mode");
      double current = *profile.current;
      if (current < 10) current = current * nominal_capacity;  // a value below 10 is read as a C-rate
      return current;
    }

    case DischargingMode::CONSTANT_POWER:
      if (!profile.power) throw std::invalid_argument("Power must be specified for constant power mode");
      // P = V * I, so I = P / V
      return voltage > 0 ? *profile.power / voltage : 0.0;

    case DischargingMode::CONSTANT_RESISTANCE:
      if (!profile.resistance) throw std::invalid_argument("Resistance must be specified for constant resistance mode");
      // I = V / R
      return *profile.resistance > 0 ? voltage / *profile.resistance : 0.0;

    case DischargingMode::LOAD_PROFILE:
      if (load_profile) return load_profile(time);
      return nominal_capacity;  // default: 1C discharge

    case DischargingMode::PULSE_DISCHARGING: {
      // Pulse discharging pattern
      const double pulse_freq = 1.0;  // Hz
      const double duty_cycle = 0.5;
      const double period = 1.0 / pulse_freq;
      const double phase = py_mod(time, period) / period;

      // Python "current or nominal_capacity": a current of 0 also falls back to the nominal capacity
      double base_current = (profile.current && *profile.current != 0.0) ? *profile.current : nominal_capacity;
      if (base_current < 10) base_current = base_current * nominal_capacity;

      return phase < duty_cycle ? base_current : 0.0;
    }
  }
  return 0.0;
}

// ---------------------------------------------------------------- simulator
ChargeDischargeSimulator::ChargeDischargeSimulator(std::optional<ChargingProfile> charging_profile,
                                                   std::optional<DischargingProfile> discharging_profile) {
  if (charging_profile) charging_controller.emplace(*charging_profile);
  if (discharging_profile) discharging_controller.emplace(*discharging_profile);
}

ChargingStep ChargeDischargeSimulator::simulate_charging_step(double voltage, double soc, double temperature,
                                                              double dt, double nominal_capacity) {
  if (!charging_controller) throw std::invalid_argument("Charging profile not set");

  const double current = charging_controller->calculate_current(voltage, soc, temperature, nominal_capacity);

  ChargingStep r;
  r.current = current;
  r.energy_added = std::fabs(current) * voltage * dt / 3600.0;  // Wh
  r.is_complete = charging_controller->is_charging_complete();
  r.phase = charging_controller->charging_phase;
  return r;
}

DischargingStep ChargeDischargeSimulator::simulate_discharging_step(double voltage, double soc, double time,
                                                                    double dt, double nominal_capacity) {
  if (!discharging_controller) throw std::invalid_argument("Discharging profile not set");

  const double current = discharging_controller->calculate_current(voltage, soc, time, nominal_capacity);

  DischargingStep r;
  r.current = current;
  r.energy_removed = current * voltage * dt / 3600.0;  // Wh
  r.is_complete = discharging_controller->is_discharging_complete();
  return r;
}

ChargingProfile ChargeDischargeSimulator::create_standard_charging_profile(double c_rate) const {
  return ChargingProfile(ChargingMode::CONSTANT_CURRENT_CONSTANT_VOLTAGE, c_rate, 4.2, 0.05);
}

ChargingProfile ChargeDischargeSimulator::create_fast_charging_profile(double c_rate) const {
  return ChargingProfile(ChargingMode::FAST_CHARGING, c_rate, 4.2, 0.1, std::nullopt, 45.0);
}

DischargingProfile ChargeDischargeSimulator::create_standard_discharging_profile(double c_rate) const {
  return DischargingProfile(DischargingMode::CONSTANT_CURRENT, c_rate, std::nullopt, std::nullopt, 2.5);
}

}  // namespace gaia
