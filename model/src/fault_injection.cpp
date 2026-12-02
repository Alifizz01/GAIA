#include "gaia/fault_injection.hpp"

#include <algorithm>
#include <stdexcept>

namespace gaia {

static const FaultType kAllFaultTypes[] = {
    FaultType::CELL_SHORT,       FaultType::CELL_OPEN,
    FaultType::OVERVOLTAGE,      FaultType::UNDERVOLTAGE,
    FaultType::OVERCURRENT,      FaultType::OVERTEMPERATURE,
    FaultType::INTERNAL_RESISTANCE_INCREASE, FaultType::CAPACITY_DEGRADATION,
    FaultType::THERMAL_RUNAWAY,  FaultType::CONNECTION_FAILURE};

std::string to_string(FaultType t) {
  switch (t) {
    case FaultType::CELL_SHORT: return "cell_short";
    case FaultType::CELL_OPEN: return "cell_open";
    case FaultType::OVERVOLTAGE: return "overvoltage";
    case FaultType::UNDERVOLTAGE: return "undervoltage";
    case FaultType::OVERCURRENT: return "overcurrent";
    case FaultType::OVERTEMPERATURE: return "overtemperature";
    case FaultType::INTERNAL_RESISTANCE_INCREASE: return "internal_resistance_increase";
    case FaultType::CAPACITY_DEGRADATION: return "capacity_degradation";
    case FaultType::THERMAL_RUNAWAY: return "thermal_runaway";
    case FaultType::CONNECTION_FAILURE: return "connection_failure";
  }
  return "";
}

FaultType fault_type_from_value(const std::string& value) {
  for (FaultType t : kAllFaultTypes)
    if (to_string(t) == value) return t;
  throw std::invalid_argument("'" + value + "' is not a valid FaultType");
}

// dict.get(key, default)
static double get(const std::map<std::string, double>& m, const char* key, double fallback) {
  auto it = m.find(key);
  return it == m.end() ? fallback : it->second;
}

FaultInjector::FaultInjector() {
  fault_parameters = {
      {FaultType::CELL_SHORT, {{"resistance", 0.01}, {"voltage_drop", 0.5}}},  // ohm, V
      {FaultType::CELL_OPEN, {{"resistance", 1e6}}},                           // very high resistance
      {FaultType::OVERVOLTAGE, {{"threshold", 4.3}, {"voltage_increase", 0.1}}},    // V
      {FaultType::UNDERVOLTAGE, {{"threshold", 2.5}, {"voltage_decrease", 0.1}}},   // V
      {FaultType::OVERCURRENT, {{"threshold", 100.0}, {"current_multiplier", 1.5}}},  // A
      {FaultType::OVERTEMPERATURE, {{"threshold", 60.0}, {"temperature_increase", 10.0}}},  // degrees C
      {FaultType::INTERNAL_RESISTANCE_INCREASE, {{"resistance_multiplier", 5.0}}},
      {FaultType::CAPACITY_DEGRADATION, {{"capacity_reduction", 0.2}}},  // 20 %
      {FaultType::THERMAL_RUNAWAY, {{"temperature_rate", 5.0}, {"critical_temperature", 80.0}}},  // degrees C/s, degrees C
      {FaultType::CONNECTION_FAILURE, {{"resistance", 1e3}}},  // high resistance connection
  };
}

void FaultInjector::inject_fault(Fault fault) {
  auto it = fault_parameters.find(fault.fault_type);
  fault.parameters = it == fault_parameters.end() ? std::map<std::string, double>() : it->second;
  active_faults.push_back(fault);
  fault_history.push_back(fault);
}

void FaultInjector::remove_fault(FaultType fault_type, std::optional<std::pair<int, int>> cell_position) {
  active_faults.erase(std::remove_if(active_faults.begin(), active_faults.end(),
                                     [&](const Fault& f) {
                                       return f.fault_type == fault_type &&
                                              (!cell_position || f.cell_position == cell_position);
                                     }),
                      active_faults.end());
}

void FaultInjector::clear_all_faults() { active_faults.clear(); }

FaultCellState FaultInjector::apply_faults(const FaultCellState& cell_state, double current_time) const {
  FaultCellState modified_state = cell_state;
  // faults that are active at the current time
  for (const Fault& f : active_faults) {
    if (f.start_time <= current_time && (!f.duration || current_time <= f.start_time + *f.duration))
      modified_state = _apply_single_fault(modified_state, f, current_time);
  }
  return modified_state;
}

FaultCellState FaultInjector::_apply_single_fault(const FaultCellState& state, const Fault& fault,
                                                  double current_time) const {
  const auto& params = fault.parameters;
  const double severity = fault.severity;
  FaultCellState s = state;

  switch (fault.fault_type) {
    case FaultType::CELL_SHORT: {
      // Reduce voltage due to internal short
      const double voltage_drop = get(params, "voltage_drop", 0.5) * severity;
      s.voltage = std::max(0.0, s.voltage.value_or(3.7) - voltage_drop);
      s.internal_resistance = get(params, "resistance", 0.01);
      break;
    }
    case FaultType::CELL_OPEN:
      // Open circuit: no current flow
      s.current = 0.0;
      s.internal_resistance = get(params, "resistance", 1e6);
      break;
    case FaultType::OVERVOLTAGE: {
      // Increase voltage beyond normal limits
      const double voltage_increase = get(params, "voltage_increase", 0.1) * severity;
      s.voltage = s.voltage.value_or(3.7) + voltage_increase;
      break;
    }
    case FaultType::UNDERVOLTAGE: {
      // Decrease voltage below normal limits
      const double voltage_decrease = get(params, "voltage_decrease", 0.1) * severity;
      s.voltage = std::max(0.0, s.voltage.value_or(3.7) - voltage_decrease);
      break;
    }
    case FaultType::OVERCURRENT: {
      // Increase current beyond safe limits
      const double current_multiplier = 1.0 + (get(params, "current_multiplier", 1.5) - 1.0) * severity;
      s.current = s.current.value_or(0.0) * current_multiplier;
      break;
    }
    case FaultType::OVERTEMPERATURE: {
      // Increase temperature
      const double temp_increase = get(params, "temperature_increase", 10.0) * severity;
      s.temperature = s.temperature.value_or(298.15) + temp_increase;
      break;
    }
    case FaultType::INTERNAL_RESISTANCE_INCREASE: {
      // Increase internal resistance
      const double resistance_multiplier = 1.0 + (get(params, "resistance_multiplier", 5.0) - 1.0) * severity;
      s.internal_resistance = s.internal_resistance.value_or(0.01) * resistance_multiplier;
      break;
    }
    case FaultType::CAPACITY_DEGRADATION: {
      // Reduce capacity
      const double capacity_reduction = get(params, "capacity_reduction", 0.2) * severity;
      s.capacity = s.capacity.value_or(1.0) * (1.0 - capacity_reduction);
      break;
    }
    case FaultType::THERMAL_RUNAWAY: {
      // The Python comment says "exponential"; the temperature rise is linear in time
      const double elapsed_time = current_time - fault.start_time;
      const double temp_rate = get(params, "temperature_rate", 5.0) * severity;
      const double temp_increase = temp_rate * elapsed_time;
      s.temperature = s.temperature.value_or(298.15) + temp_increase;

      // Critical temperature check
      if (*s.temperature > get(params, "critical_temperature", 80.0) + 273.15) {
        // Catastrophic failure: the cell is destroyed
        s.voltage = 0.0;
        s.current = 0.0;
        s.capacity = 0.0;
      }
      break;
    }
    case FaultType::CONNECTION_FAILURE:
      // High resistance connection
      s.internal_resistance = get(params, "resistance", 1e3) * severity;
      break;
  }
  return s;
}

FaultStatistics FaultInjector::get_fault_statistics() const {
  FaultStatistics st;
  st.total_faults_injected = static_cast<int>(fault_history.size());
  st.active_faults = static_cast<int>(active_faults.size());
  for (const Fault& f : fault_history) st.fault_types[to_string(f.fault_type)] += 1;
  return st;
}

std::vector<Fault> FaultInjector::create_fault_scenario(const std::string& scenario_name) const {
  using P = std::pair<int, int>;
  if (scenario_name == "single_cell_failure") return {Fault(FaultType::CELL_SHORT, P{0, 0}, 0.5)};
  if (scenario_name == "thermal_event")
    return {Fault(FaultType::OVERTEMPERATURE, std::nullopt, 0.7),
            Fault(FaultType::THERMAL_RUNAWAY, std::nullopt, 0.5, 10.0)};
  if (scenario_name == "voltage_imbalance")
    return {Fault(FaultType::OVERVOLTAGE, P{0, 0}, 0.3), Fault(FaultType::UNDERVOLTAGE, P{1, 0}, 0.3)};
  if (scenario_name == "aging_simulation")
    return {Fault(FaultType::CAPACITY_DEGRADATION, std::nullopt, 0.2),
            Fault(FaultType::INTERNAL_RESISTANCE_INCREASE, std::nullopt, 0.3)};
  if (scenario_name == "connection_problems")
    return {Fault(FaultType::CONNECTION_FAILURE, P{0, 0}, 0.4), Fault(FaultType::CONNECTION_FAILURE, P{1, 0}, 0.4)};
  return {};
}

}  // namespace gaia
