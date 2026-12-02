#include "gaia/protection_system.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gaia {

std::string to_string(ProtectionLevel l) {
  switch (l) {
    case ProtectionLevel::OK: return "ok";
    case ProtectionLevel::WARNING: return "warning";
    case ProtectionLevel::PRE_ALARM: return "pre_alarm";
    case ProtectionLevel::ALARM: return "alarm";
    case ProtectionLevel::EMERGENCY: return "emergency";
  }
  return "";
}

ProtectionLevel protection_level_from_value(const std::string& value) {
  for (auto l : {ProtectionLevel::OK, ProtectionLevel::WARNING, ProtectionLevel::PRE_ALARM, ProtectionLevel::ALARM,
                 ProtectionLevel::EMERGENCY})
    if (to_string(l) == value) return l;
  throw std::invalid_argument("'" + value + "' is not a valid ProtectionLevel");
}

std::string to_string(ProtectionFaultType f) {
  switch (f) {
    case ProtectionFaultType::OVERVOLTAGE: return "overvoltage";
    case ProtectionFaultType::UNDERVOLTAGE: return "undervoltage";
    case ProtectionFaultType::OVERCURRENT_CHARGE: return "overcurrent_charge";
    case ProtectionFaultType::OVERCURRENT_DISCHARGE: return "overcurrent_discharge";
    case ProtectionFaultType::OVERTEMPERATURE: return "overtemperature";
    case ProtectionFaultType::UNDERTEMPERATURE: return "undertemperature";
    case ProtectionFaultType::CELL_IMBALANCE: return "cell_imbalance";
    case ProtectionFaultType::SHORT_CIRCUIT: return "short_circuit";
    case ProtectionFaultType::OPEN_CIRCUIT: return "open_circuit";
    case ProtectionFaultType::INTERNAL_FAULT: return "internal_fault";
  }
  return "";
}

ProtectionFaultType protection_fault_type_from_value(const std::string& value) {
  for (auto f : {ProtectionFaultType::OVERVOLTAGE, ProtectionFaultType::UNDERVOLTAGE,
                 ProtectionFaultType::OVERCURRENT_CHARGE, ProtectionFaultType::OVERCURRENT_DISCHARGE,
                 ProtectionFaultType::OVERTEMPERATURE, ProtectionFaultType::UNDERTEMPERATURE,
                 ProtectionFaultType::CELL_IMBALANCE, ProtectionFaultType::SHORT_CIRCUIT,
                 ProtectionFaultType::OPEN_CIRCUIT, ProtectionFaultType::INTERNAL_FAULT})
    if (to_string(f) == value) return f;
  throw std::invalid_argument("'" + value + "' is not a valid ProtectionFaultType");
}

ProtectionSystem::ProtectionSystem(const ProtectionConfig& protection_config)
    : config(protection_config),
      overvoltage_threshold(protection_config.overvoltage_threshold),
      undervoltage_threshold(protection_config.undervoltage_threshold),
      overvoltage_warning(protection_config.overvoltage_warning),
      undervoltage_warning(protection_config.undervoltage_warning),
      overcurrent_charge_threshold(protection_config.overcurrent_charge_threshold),
      overcurrent_discharge_threshold(protection_config.overcurrent_discharge_threshold),
      short_circuit_threshold(protection_config.short_circuit_threshold),
      short_circuit_time(protection_config.short_circuit_time),
      short_circuit_rise_rate(protection_config.short_circuit_rise_rate),
      overtemperature_threshold(protection_config.overtemperature_threshold + 273.15),
      undertemperature_threshold(protection_config.undertemperature_threshold + 273.15),
      overtemperature_warning(protection_config.overtemperature_warning + 273.15),
      undertemperature_warning(protection_config.undertemperature_warning + 273.15),
      imbalance_threshold(protection_config.imbalance_threshold) {}

ProtectionResult ProtectionSystem::check_protections(const std::vector<double>& cell_voltages, double pack_current,
                                                     const std::vector<double>& temperatures,
                                                     const BatteryPack* pack, double dt) {
  std::vector<ProtectionFaultType> faults;
  ProtectionLevel max_level = ProtectionLevel::OK;
  ProtectionDetails details;

  auto merge = [&](const ProtectionResult& r) {
    faults.insert(faults.end(), r.faults.begin(), r.faults.end());
    if (_get_level_priority(r.level) > _get_level_priority(max_level)) max_level = r.level;
  };

  // voltage protections
  ProtectionResult voltage_result = _check_voltage_protections(cell_voltages);
  if (voltage_result.has_fault) {
    merge(voltage_result);
    details.voltage = voltage_result.details.voltage;
  }

  // current protections
  ProtectionResult current_result = _check_current_protections(pack_current, dt);
  if (current_result.has_fault) {
    merge(current_result);
    details.current = current_result.details.current;
  }

  // temperature protections
  ProtectionResult temp_result = _check_temperature_protections(temperatures);
  if (temp_result.has_fault) {
    merge(temp_result);
    details.temperature = temp_result.details.temperature;
  }

  // imbalance
  if (pack != nullptr) {
    ProtectionResult imbalance_result = _check_imbalance(*pack);
    if (imbalance_result.has_fault) {
      merge(imbalance_result);
      details.imbalance = imbalance_result.details.imbalance;
    }
  }

  active_faults = faults;

  ProtectionResult result;
  result.has_fault = !faults.empty();
  result.level = max_level;
  result.faults = std::move(faults);
  result.details = std::move(details);
  return result;
}

ProtectionResult ProtectionSystem::_check_voltage_protections(const std::vector<double>& cell_voltages) const {
  ProtectionResult r;
  ProtectionLevel max_level = ProtectionLevel::OK;
  VoltageDetails d;
  if (!cell_voltages.empty()) {
    d.max_voltage = *std::max_element(cell_voltages.begin(), cell_voltages.end());
    d.min_voltage = *std::min_element(cell_voltages.begin(), cell_voltages.end());
  }

  for (std::size_t k = 0; k < cell_voltages.size(); ++k) {
    const int i = static_cast<int>(k);
    const double voltage = cell_voltages[k];
    if (voltage > overvoltage_threshold) {
      r.faults.push_back(ProtectionFaultType::OVERVOLTAGE);
      d.fault_cells.push_back({i, "overvoltage", voltage});
      max_level = ProtectionLevel::EMERGENCY;
    } else if (voltage > overvoltage_warning) {
      if (max_level == ProtectionLevel::OK) max_level = ProtectionLevel::WARNING;
      d.fault_cells.push_back({i, "overvoltage_warning", voltage});
    } else if (voltage < undervoltage_threshold) {
      r.faults.push_back(ProtectionFaultType::UNDERVOLTAGE);
      d.fault_cells.push_back({i, "undervoltage", voltage});
      if (max_level != ProtectionLevel::EMERGENCY) max_level = ProtectionLevel::ALARM;
    } else if (voltage < undervoltage_warning) {
      if (max_level == ProtectionLevel::OK) max_level = ProtectionLevel::WARNING;
      d.fault_cells.push_back({i, "undervoltage_warning", voltage});
    }
  }
  r.has_fault = !r.faults.empty();
  r.level = max_level;
  r.details.voltage = d;
  return r;
}

ProtectionResult ProtectionSystem::_check_current_protections(double pack_current, double dt) {
  ProtectionResult r;
  ProtectionLevel level = ProtectionLevel::OK;
  CurrentDetails d;
  d.current = pack_current;

  // Short circuit detection (rapid current rise). A load step is not a short circuit: use the
  // real time step, and require both a steep rise and a current above the overcurrent limit.
  const double current_rise_rate = std::fabs(pack_current - last_current) / std::max(dt, 1e-6);  // A/s

  if (std::fabs(pack_current) > short_circuit_threshold) {
    r.faults.push_back(ProtectionFaultType::SHORT_CIRCUIT);
    level = ProtectionLevel::EMERGENCY;
    d.short_circuit = true;
    short_circuit_detected = true;
  } else if (current_rise_rate > short_circuit_rise_rate &&
             std::fabs(pack_current) > overcurrent_discharge_threshold) {
    r.faults.push_back(ProtectionFaultType::SHORT_CIRCUIT);
    level = ProtectionLevel::EMERGENCY;
    d.short_circuit = true;
    d.rise_rate = current_rise_rate;
    short_circuit_detected = true;
  } else if (pack_current < overcurrent_charge_threshold) {  // charging overcurrent (negative)
    r.faults.push_back(ProtectionFaultType::OVERCURRENT_CHARGE);
    level = ProtectionLevel::ALARM;
    d.overcurrent_type = "charge";
  } else if (pack_current > overcurrent_discharge_threshold) {  // discharging overcurrent (positive)
    r.faults.push_back(ProtectionFaultType::OVERCURRENT_DISCHARGE);
    level = ProtectionLevel::ALARM;
    d.overcurrent_type = "discharge";
  }

  last_current = pack_current;

  r.has_fault = !r.faults.empty();
  r.level = level;
  r.details.current = d;
  return r;
}

ProtectionResult ProtectionSystem::_check_temperature_protections(const std::vector<double>& temperatures) const {
  ProtectionResult r;
  ProtectionLevel max_level = ProtectionLevel::OK;
  TemperatureDetails d;
  d.max_temperature = temperatures.empty() ? 298.15 : *std::max_element(temperatures.begin(), temperatures.end());
  d.min_temperature = temperatures.empty() ? 298.15 : *std::min_element(temperatures.begin(), temperatures.end());

  for (std::size_t k = 0; k < temperatures.size(); ++k) {
    const int i = static_cast<int>(k);
    const double temp = temperatures[k];
    if (temp > overtemperature_threshold) {
      r.faults.push_back(ProtectionFaultType::OVERTEMPERATURE);
      d.fault_sensors.push_back({i, "overtemperature", temp});
      max_level = ProtectionLevel::EMERGENCY;
    } else if (temp > overtemperature_warning) {
      if (max_level == ProtectionLevel::OK || max_level == ProtectionLevel::WARNING) max_level = ProtectionLevel::PRE_ALARM;
      d.fault_sensors.push_back({i, "overtemperature_warning", temp});
    } else if (temp < undertemperature_threshold) {
      r.faults.push_back(ProtectionFaultType::UNDERTEMPERATURE);
      d.fault_sensors.push_back({i, "undertemperature", temp});
      if (max_level != ProtectionLevel::EMERGENCY) max_level = ProtectionLevel::ALARM;
    } else if (temp < undertemperature_warning) {
      if (max_level == ProtectionLevel::OK) max_level = ProtectionLevel::WARNING;
      d.fault_sensors.push_back({i, "undertemperature_warning", temp});
    }
  }
  r.has_fault = !r.faults.empty();
  r.level = max_level;
  r.details.temperature = d;
  return r;
}

ProtectionResult ProtectionSystem::_check_imbalance(const BatteryPack& pack) const {
  ProtectionResult r;
  const CellImbalance imbalance = pack.get_cell_imbalance();
  ImbalanceDetails d;
  d.voltage_diff = imbalance.max_voltage - imbalance.min_voltage;
  d.soc_diff = imbalance.max_soc - imbalance.min_soc;
  d.imbalance = imbalance;
  ProtectionLevel level = ProtectionLevel::OK;

  if (d.voltage_diff > imbalance_threshold) {
    r.faults.push_back(ProtectionFaultType::CELL_IMBALANCE);
    level = ProtectionLevel::PRE_ALARM;
    d.fault = "voltage_imbalance";
  } else if (d.soc_diff > 10.0) {  // 10% SOC difference
    if (level == ProtectionLevel::OK) level = ProtectionLevel::WARNING;
    d.fault = "soc_imbalance";
  }
  r.has_fault = !r.faults.empty();
  r.level = level;
  r.details.imbalance = d;
  return r;
}

int ProtectionSystem::_get_level_priority(ProtectionLevel level) const {
  switch (level) {
    case ProtectionLevel::OK: return 0;
    case ProtectionLevel::WARNING: return 1;
    case ProtectionLevel::PRE_ALARM: return 2;
    case ProtectionLevel::ALARM: return 3;
    case ProtectionLevel::EMERGENCY: return 4;
  }
  return 0;
}

void ProtectionSystem::clear_faults() {
  active_faults.clear();
  short_circuit_detected = false;
}

}  // namespace gaia
