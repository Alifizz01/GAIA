#include "gaia/battery_balancing.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <stdexcept>

#include "gaia/numeric.hpp"

namespace gaia {

std::string to_string(BalancingMethod m) {
  switch (m) {
    case BalancingMethod::PASSIVE: return "passive";
    case BalancingMethod::ACTIVE_INDUCTIVE: return "active_inductive";
    case BalancingMethod::ACTIVE_CAPACITIVE: return "active_capacitive";
  }
  return "";
}

BalancingMethod balancing_method_from_value(const std::string& value) {
  for (auto m : {BalancingMethod::PASSIVE, BalancingMethod::ACTIVE_INDUCTIVE, BalancingMethod::ACTIVE_CAPACITIVE})
    if (to_string(m) == value) return m;
  throw std::invalid_argument("'" + value + "' is not a valid BalancingMethod");
}

BalancingMethod balancing_method_from_name(const std::string& name) {
  std::string up = name;
  std::transform(up.begin(), up.end(), up.begin(), [](unsigned char c) { return std::toupper(c); });
  if (up == "PASSIVE") return BalancingMethod::PASSIVE;
  if (up == "ACTIVE_INDUCTIVE") return BalancingMethod::ACTIVE_INDUCTIVE;
  if (up == "ACTIVE_CAPACITIVE") return BalancingMethod::ACTIVE_CAPACITIVE;
  throw std::out_of_range("'" + name + "'");  // Python: KeyError
}

// ---------------------------------------------------------------- passive
PassiveBalancing::PassiveBalancing(double balancing_current_, double balancing_threshold_, double resistor_value_)
    : balancing_current(balancing_current_), balancing_threshold(balancing_threshold_), resistor_value(resistor_value_) {}

std::map<CellPos, double> PassiveBalancing::calculate_balancing_action(const BatteryPack& pack) const {
  std::map<CellPos, double> balancing_actions;

  // Passive balancing can only remove charge, so the target is the lowest cell: bleed every
  // cell more than the threshold above it. (Bleeding relative to the average never acts on a
  // pack with one low cell, because no cell is far enough above the average.)
  bool any = false;
  double lowest = 0.0;
  for (const auto& group : pack.cells)
    for (const auto& cell : group) {
      if (!any || cell.soc < lowest) lowest = cell.soc;
      any = true;
    }
  if (!any) throw std::invalid_argument("min() arg is an empty sequence");
  for (std::size_t s = 0; s < pack.cells.size(); ++s)
    for (std::size_t p = 0; p < pack.cells[s].size(); ++p)
      if (pack.cells[s][p].soc > lowest + balancing_threshold * 100)
        balancing_actions[{static_cast<int>(s), static_cast<int>(p)}] = balancing_current;

  return balancing_actions;
}

double PassiveBalancing::apply_balancing(BatteryPack& pack, double dt) {
  const std::map<CellPos, double> balancing_actions = calculate_balancing_action(pack);
  double total_power = 0.0;
  const double dt_hours = dt / 3600.0;

  for (const auto& [pos, balance_current] : balancing_actions) {
    CellState& cell = pack.cells[pos.first][pos.second];

    // Estimate capacity change (simplified): the nominal voltage is not used, the cell voltage is
    const double power_dissipated = cell.voltage * balance_current;
    total_power += power_dissipated;

    // Update cell SOC (discharging)
    const double capacity_change = balance_current * dt_hours;  // Ah
    const double nominal_capacity = pack.nominal_capacity_per_cell;  // Ah
    const double soc_change = (capacity_change / nominal_capacity) * 100.0;

    cell.soc = std::max(0.0, cell.soc - std::fabs(soc_change));

    active_cells.insert(pos);
  }

  // Remove cells that no longer need balancing
  for (auto it = active_cells.begin(); it != active_cells.end();) {
    if (balancing_actions.find(*it) == balancing_actions.end())
      it = active_cells.erase(it);
    else
      ++it;
  }

  return total_power;
}

// ---------------------------------------------------------------- active
ActiveBalancing::ActiveBalancing(double balancing_efficiency_, double balancing_threshold_,
                                 double max_balancing_current_)
    : balancing_efficiency(balancing_efficiency_),
      balancing_threshold(balancing_threshold_),
      max_balancing_current(max_balancing_current_) {}

std::vector<BalancingTransfer> ActiveBalancing::calculate_balancing_action(const BatteryPack& pack) const {
  std::vector<BalancingTransfer> transfers;

  // Find cells with highest and lowest SOC
  struct Entry {
    CellPos pos;
    double soc;
  };
  std::vector<Entry> all_cells;
  for (std::size_t s = 0; s < pack.cells.size(); ++s)
    for (std::size_t p = 0; p < pack.cells[s].size(); ++p)
      all_cells.push_back({{static_cast<int>(s), static_cast<int>(p)}, pack.cells[s][p].soc});

  if (all_cells.size() < 2) return transfers;

  // Sort by SOC, highest first (ties keep their order, like Python's sort(reverse=True))
  std::stable_sort(all_cells.begin(), all_cells.end(), [](const Entry& a, const Entry& b) { return a.soc > b.soc; });

  // Calculate average SOC
  std::vector<double> socs;
  for (const auto& e : all_cells) socs.push_back(e.soc);
  const double avg_soc = np_mean(socs);

  // Transfer energy from high SOC cells to low SOC cells
  std::vector<Entry> high_cells, low_cells;
  for (const auto& e : all_cells)
    if (e.soc > avg_soc + balancing_threshold * 100) high_cells.push_back(e);
  for (const auto& e : all_cells)
    if (e.soc < avg_soc - balancing_threshold * 100) low_cells.push_back(e);

  // Match high cells with low cells
  for (const auto& high : high_cells) {
    if (low_cells.empty()) break;

    const Entry low = low_cells.front();

    // Calculate required current based on SOC difference
    const double soc_diff = high.soc - low.soc;
    const double balance_current = std::min(max_balancing_current, soc_diff * 0.1);

    if (balance_current > 0.01) {  // minimum threshold
      transfers.push_back({high.pos, low.pos, balance_current});
      low_cells.erase(low_cells.begin());
    }
  }

  return transfers;
}

double ActiveBalancing::apply_balancing(BatteryPack& pack, double dt) {
  const std::vector<BalancingTransfer> transfers = calculate_balancing_action(pack);
  double total_energy = 0.0;
  const double dt_hours = dt / 3600.0;

  for (const auto& t : transfers) {
    CellState& source_cell = pack.cells[t.source.first][t.source.second];
    CellState& target_cell = pack.cells[t.target.first][t.target.second];

    // Calculate energy transfer
    const double energy_transfer = t.current * dt_hours;  // Ah
    const double effective_energy = energy_transfer * balancing_efficiency;

    // simplification: 50 Ah for every cell; the Python marks it "should come from configuration"
    const double nominal_capacity = 50.0;  // Ah

    // Source cell loses energy
    const double soc_change_source = (energy_transfer / nominal_capacity) * 100.0;
    source_cell.soc = std::max(0.0, source_cell.soc - soc_change_source);

    // Target cell gains energy (with efficiency loss)
    const double soc_change_target = (effective_energy / nominal_capacity) * 100.0;
    target_cell.soc = std::min(100.0, target_cell.soc + soc_change_target);

    total_energy += effective_energy;
  }

  return total_energy;
}

// ---------------------------------------------------------------- unified
BatteryBalancer::BatteryBalancer(BalancingMethod method_, double balancing_threshold_)
    : method(method_), balancing_threshold(balancing_threshold_) {
  if (method == BalancingMethod::PASSIVE)
    passive.emplace(0.1, balancing_threshold_);
  else
    active.emplace(0.85, balancing_threshold_);
}

BalanceResult BatteryBalancer::balance(BatteryPack& pack, double dt) {
  BalanceResult r;
  r.imbalance_before = pack.get_cell_imbalance();
  if (method == BalancingMethod::PASSIVE) {
    r.method = "passive";
    r.power_dissipated = passive->apply_balancing(pack, dt);
    r.imbalance_after = pack.get_cell_imbalance();
    r.active_cells = static_cast<int>(passive->active_cells.size());
  } else {
    r.method = "active";
    r.energy_transferred = active->apply_balancing(pack, dt);
    r.imbalance_after = pack.get_cell_imbalance();
  }
  return r;
}

bool BatteryBalancer::is_balancing_needed(const BatteryPack& pack) const {
  return pack.get_cell_imbalance().max_soc_diff > balancing_threshold * 100;
}

}  // namespace gaia
