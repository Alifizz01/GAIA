// Safety functions of the BMS: over/under voltage, over-current, short circuit, temperature, imbalance
// (port of gaia/protection_system.py).
#pragma once

#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "gaia/battery_pack.hpp"

namespace gaia {

// Protection alarm levels.
enum class ProtectionLevel { OK, WARNING, PRE_ALARM, ALARM, EMERGENCY };
std::string to_string(ProtectionLevel l);  // "ok", "warning", "pre_alarm", "alarm", "emergency"
ProtectionLevel protection_level_from_value(const std::string& value);

// Types of faults detected by the protection system.
enum class ProtectionFaultType {
  OVERVOLTAGE,
  UNDERVOLTAGE,
  OVERCURRENT_CHARGE,
  OVERCURRENT_DISCHARGE,
  OVERTEMPERATURE,
  UNDERTEMPERATURE,
  CELL_IMBALANCE,
  SHORT_CIRCUIT,
  OPEN_CIRCUIT,
  INTERNAL_FAULT
};
std::string to_string(ProtectionFaultType f);  // "overvoltage", "undervoltage", "overcurrent_charge", ...
ProtectionFaultType protection_fault_type_from_value(const std::string& value);

// The keys the Python reads with protection_config.get(key, default). Defaults are the Python defaults.
// These are the BMS's calibration knobs. Temperatures are in degrees C here and converted to K inside.
struct ProtectionConfig {
  double overvoltage_threshold = 4.25;   // V
  double undervoltage_threshold = 2.5;   // V
  double overvoltage_warning = 4.15;     // V
  double undervoltage_warning = 3.0;     // V
  double overcurrent_charge_threshold = -50.0;     // A (negative)
  double overcurrent_discharge_threshold = 100.0;  // A
  double short_circuit_threshold = 500.0;          // A
  double short_circuit_time = 0.001;               // s (read by the Python, used by nothing)
  double short_circuit_rise_rate = 10000.0;        // A/s
  double overtemperature_threshold = 60.0;   // degrees C
  double undertemperature_threshold = -20.0; // degrees C
  double overtemperature_warning = 45.0;     // degrees C
  double undertemperature_warning = 0.0;     // degrees C
  double imbalance_threshold = 0.2;          // V
  // Key of the default BMS config in the Python ("overcurrent_threshold": 100.0 A). Nothing reads it.
  double overcurrent_threshold = 100.0;
};

// ---- the "details" dict of ProtectionResult: a key exists only when the Python sets it

struct VoltageFaultCell {
  int cell = 0;
  std::string fault;  // "overvoltage", "overvoltage_warning", "undervoltage", "undervoltage_warning"
  double voltage = 0.0;  // V
};
struct VoltageDetails {
  double max_voltage = 0.0;  // V
  double min_voltage = 0.0;  // V
  std::vector<VoltageFaultCell> fault_cells;
};

struct CurrentDetails {
  double current = 0.0;                        // A
  bool short_circuit = false;                  // key "short_circuit" present only when true
  std::optional<double> rise_rate;             // A/s, key "rise_rate"
  std::optional<std::string> overcurrent_type; // "charge" or "discharge"
};

struct TemperatureFaultSensor {
  int sensor = 0;
  std::string fault;  // "overtemperature", "overtemperature_warning", "undertemperature", "undertemperature_warning"
  double temperature = 0.0;  // K
};
struct TemperatureDetails {
  double max_temperature = 0.0;  // K
  double min_temperature = 0.0;  // K
  std::vector<TemperatureFaultSensor> fault_sensors;
};

struct ImbalanceDetails {
  double voltage_diff = 0.0;  // V
  double soc_diff = 0.0;      // %
  CellImbalance imbalance;
  std::optional<std::string> fault;  // "voltage_imbalance" or "soc_imbalance"
};

struct ProtectionDetails {
  std::optional<VoltageDetails> voltage;
  std::optional<CurrentDetails> current;
  std::optional<TemperatureDetails> temperature;
  std::optional<ImbalanceDetails> imbalance;
};

// Result of a protection system check.
struct ProtectionResult {
  bool has_fault = false;
  ProtectionLevel level = ProtectionLevel::OK;
  std::vector<ProtectionFaultType> faults;
  ProtectionDetails details;
};

// The _check_* methods return a ProtectionResult whose details hold only their own entry.
class ProtectionSystem {
 public:
  explicit ProtectionSystem(const ProtectionConfig& protection_config = ProtectionConfig());

  // cell_voltages in V, pack_current in A (positive = discharge), temperatures in K, dt in s.
  // pack (optional) switches on the imbalance check.
  ProtectionResult check_protections(const std::vector<double>& cell_voltages, double pack_current,
                                     const std::vector<double>& temperatures, const BatteryPack* pack = nullptr,
                                     double dt = 0.1);

  ProtectionResult _check_voltage_protections(const std::vector<double>& cell_voltages) const;
  ProtectionResult _check_current_protections(double pack_current, double dt = 0.1);
  ProtectionResult _check_temperature_protections(const std::vector<double>& temperatures) const;
  ProtectionResult _check_imbalance(const BatteryPack& pack) const;
  int _get_level_priority(ProtectionLevel level) const;  // higher = more severe

  std::vector<ProtectionFaultType> get_active_faults() const { return active_faults; }
  void clear_faults();

  ProtectionConfig config;
  double overvoltage_threshold;
  double undervoltage_threshold;
  double overvoltage_warning;
  double undervoltage_warning;
  double overcurrent_charge_threshold;
  double overcurrent_discharge_threshold;
  double short_circuit_threshold;
  double short_circuit_time;
  double short_circuit_rise_rate;
  double overtemperature_threshold;   // K
  double undertemperature_threshold;  // K
  double overtemperature_warning;     // K
  double undertemperature_warning;    // K
  double imbalance_threshold;

  // (timestamp, fault_type, level): the Python never appends to it
  std::vector<std::tuple<double, ProtectionFaultType, ProtectionLevel>> fault_history;
  std::vector<ProtectionFaultType> active_faults;

  double last_current = 0.0;
  double current_rise_time = 0.0;
  bool short_circuit_detected = false;
};

}  // namespace gaia
