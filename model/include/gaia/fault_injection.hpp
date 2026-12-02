// Fault injection for testing BMS behaviour (port of gaia/fault_injection.py).
// Like the Python, the engine does not call FaultInjector: a driver applies it to cell states.
// The Python print() in inject_fault is dropped.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gaia {

// Types of faults that can be injected.
enum class FaultType {
  CELL_SHORT,
  CELL_OPEN,
  OVERVOLTAGE,
  UNDERVOLTAGE,
  OVERCURRENT,
  OVERTEMPERATURE,
  INTERNAL_RESISTANCE_INCREASE,
  CAPACITY_DEGRADATION,
  THERMAL_RUNAWAY,
  CONNECTION_FAILURE
};
std::string to_string(FaultType t);  // "cell_short", "cell_open", "overvoltage", ...
FaultType fault_type_from_value(const std::string& value);

// A fault condition.
struct Fault {
  Fault(FaultType fault_type, std::optional<std::pair<int, int>> cell_position = std::nullopt,
        double severity = 1.0, double start_time = 0.0, std::optional<double> duration = std::nullopt,
        std::map<std::string, double> parameters = {})
      : fault_type(fault_type),
        cell_position(cell_position),
        severity(severity),
        start_time(start_time),
        duration(duration),
        parameters(std::move(parameters)) {}

  FaultType fault_type;
  std::optional<std::pair<int, int>> cell_position;  // (series_idx, parallel_idx); not used by apply_faults, as in Python
  double severity;                  // 0.0 to 1.0
  double start_time;                // s, simulation time when the fault starts
  std::optional<double> duration;   // s, unset for permanent faults
  std::map<std::string, double> parameters;  // filled by FaultInjector::inject_fault
};

// The cell state dict the injector modifies. An unset entry is a missing key: the Python falls back
// to the defaults 3.7 V, 0 A, 298.15 K, 0.01 ohm, 1.0 Ah when it reads one.
struct FaultCellState {
  std::optional<double> voltage;              // V
  std::optional<double> current;              // A
  std::optional<double> temperature;          // K
  std::optional<double> internal_resistance;  // ohm
  std::optional<double> capacity;             // Ah
};

struct FaultStatistics {
  int total_faults_injected = 0;
  int active_faults = 0;
  std::map<std::string, int> fault_types;  // fault type value -> count
};

class FaultInjector {
 public:
  FaultInjector();

  void inject_fault(Fault fault);  // sets fault.parameters from fault_parameters
  void remove_fault(FaultType fault_type, std::optional<std::pair<int, int>> cell_position = std::nullopt);
  void clear_all_faults();
  FaultCellState apply_faults(const FaultCellState& cell_state, double current_time) const;
  std::vector<Fault> get_active_faults() const { return active_faults; }
  FaultStatistics get_fault_statistics() const;
  // "single_cell_failure", "thermal_event", "voltage_imbalance", "aging_simulation",
  // "connection_problems"; an unknown name gives an empty list.
  std::vector<Fault> create_fault_scenario(const std::string& scenario_name) const;

  std::vector<Fault> active_faults;
  std::vector<Fault> fault_history;
  // Default fault parameters. These are the calibration knobs of the fault models.
  std::map<FaultType, std::map<std::string, double>> fault_parameters;

 private:
  FaultCellState _apply_single_fault(const FaultCellState& state, const Fault& fault, double current_time) const;
};

}  // namespace gaia
