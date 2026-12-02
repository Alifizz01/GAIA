// Passive and active cell balancing (port of gaia/battery_balancing.py).
#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "gaia/battery_pack.hpp"

namespace gaia {

enum class BalancingMethod { PASSIVE, ACTIVE_INDUCTIVE, ACTIVE_CAPACITIVE };
std::string to_string(BalancingMethod m);  // "passive", "active_inductive", "active_capacitive"
BalancingMethod balancing_method_from_value(const std::string& value);
BalancingMethod balancing_method_from_name(const std::string& name);  // Python BalancingMethod["PASSIVE"]; std::out_of_range if unknown

using CellPos = std::pair<int, int>;  // (series_idx, parallel_idx)

// Passive (dissipative) balancing: bleeds cells above the lowest cell through resistors.
class PassiveBalancing {
 public:
  PassiveBalancing(double balancing_current = 0.1, double balancing_threshold = 0.02, double resistor_value = 10.0);

  // cell -> balancing current (A), in series-major order
  std::map<CellPos, double> calculate_balancing_action(const BatteryPack& pack) const;
  // Returns the total power dissipated (W).
  double apply_balancing(BatteryPack& pack, double dt);

  double balancing_current;    // A, calibration knob
  double balancing_threshold;  // fraction: 0.02 means 2 % SOC
  double resistor_value;       // ohm
  std::set<CellPos> active_cells;  // cells currently being balanced
};

struct BalancingTransfer {
  CellPos source;
  CellPos target;
  double current = 0.0;  // A
};

// Active balancing: energy moves from high cells to low cells.
class ActiveBalancing {
 public:
  ActiveBalancing(double balancing_efficiency = 0.85, double balancing_threshold = 0.02,
                  double max_balancing_current = 2.0);

  std::vector<BalancingTransfer> calculate_balancing_action(const BatteryPack& pack) const;
  // Returns the total energy transferred (Ah, after the efficiency loss).
  double apply_balancing(BatteryPack& pack, double dt);

  double balancing_efficiency;    // 0..1, calibration knob
  double balancing_threshold;     // fraction
  double max_balancing_current;   // A, calibration knob
  std::map<CellPos, double> active_transfers;  // the Python never fills it
};

// Python dict returned by BatteryBalancer.balance(). Passive fills method, power_dissipated, active_cells;
// active fills method and energy_transferred; the unused entries stay unset, as the key is absent in Python.
struct BalanceResult {
  std::string method;  // "passive" or "active"
  std::optional<double> power_dissipated;    // W
  std::optional<double> energy_transferred;  // Ah
  CellImbalance imbalance_before;
  CellImbalance imbalance_after;
  std::optional<int> active_cells;
};

// Unified balancing interface.
class BatteryBalancer {
 public:
  BatteryBalancer(BalancingMethod method = BalancingMethod::PASSIVE, double balancing_threshold = 0.02);

  BalanceResult balance(BatteryPack& pack, double dt);
  bool is_balancing_needed(const BatteryPack& pack) const;

  BalancingMethod method;
  double balancing_threshold;
  // Python: balancer. Exactly one of the two is set (ACTIVE_INDUCTIVE and ACTIVE_CAPACITIVE both use ActiveBalancing).
  std::optional<PassiveBalancing> passive;
  std::optional<ActiveBalancing> active;
};

}  // namespace gaia
