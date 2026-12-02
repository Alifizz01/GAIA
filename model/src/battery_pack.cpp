#include "gaia/battery_pack.hpp"

#include <algorithm>
#include <cmath>

#include "gaia/numeric.hpp"

namespace gaia {

BatteryPack::BatteryPack(int cells_in_series_, int cells_in_parallel_, const std::string& /*chemistry*/,
                         const std::string& /*model_type*/, double initial_temperature)
    : cells_in_series(cells_in_series_),
      cells_in_parallel(cells_in_parallel_),
      total_cells(cells_in_series_ * cells_in_parallel_) {
  pack_voltage = nominal_voltage_per_cell * cells_in_series;
  pack_capacity = nominal_capacity_per_cell * cells_in_parallel;
  // initialize all cells with default states
  for (int s = 0; s < cells_in_series; ++s)
    cells.emplace_back(static_cast<std::size_t>(std::max(cells_in_parallel, 0)),
                       CellState{nominal_voltage_per_cell, 100.0, initial_temperature, 0.0});
}

void BatteryPack::update_cell_state(int series_idx, int parallel_idx, double voltage, double soc,
                                    double temperature, double current, std::optional<double> soh) {
  if (0 <= series_idx && series_idx < cells_in_series && 0 <= parallel_idx && parallel_idx < cells_in_parallel) {
    CellState& cell = cells[series_idx][parallel_idx];
    cell.voltage = voltage;
    cell.soc = soc;
    cell.temperature = temperature;
    cell.current = current;
    if (soh) cell.soh = *soh;
  }
}

double BatteryPack::get_pack_voltage() const {
  double total = 0.0;
  std::vector<double> volts;
  for (const auto& group : cells) {
    // average voltage of the parallel cells, then sum over the series
    volts.clear();
    for (const auto& cell : group) volts.push_back(cell.voltage);
    total += np_mean(volts);
  }
  return total;
}

double BatteryPack::get_pack_current() const {
  if (cells_in_series > 0 && !cells[0].empty()) return cells[0][0].current * cells_in_parallel;
  return 0.0;
}

double BatteryPack::get_pack_soc() const {
  double total = 0.0;
  int count = 0;
  for (const auto& group : cells)
    for (const auto& cell : group) {
      total += cell.soc;
      ++count;
    }
  return count > 0 ? total / count : 0.0;
}

double BatteryPack::get_pack_soh() const {
  double total = 0.0;
  int count = 0;
  for (const auto& group : cells)
    for (const auto& cell : group) {
      total += cell.soh;
      ++count;
    }
  return count > 0 ? total / count : 100.0;
}

CellImbalance BatteryPack::get_cell_imbalance() const {
  std::vector<double> socs, volts, temps;
  for (const auto& group : cells)
    for (const auto& cell : group) {
      socs.push_back(cell.soc);
      volts.push_back(cell.voltage);
      temps.push_back(cell.temperature);
    }
  CellImbalance r;
  if (socs.empty()) return r;
  const auto [smin, smax] = std::minmax_element(socs.begin(), socs.end());
  const auto [vmin, vmax] = std::minmax_element(volts.begin(), volts.end());
  const auto [tmin, tmax] = std::minmax_element(temps.begin(), temps.end());
  r.max_soc_diff = *smax - *smin;
  r.min_soc = *smin;
  r.max_soc = *smax;
  r.avg_soc = np_mean(socs);
  r.min_voltage = *vmin;
  r.max_voltage = *vmax;
  r.voltage_std = np_std(volts);
  r.min_temperature = *tmin;
  r.max_temperature = *tmax;
  r.temperature_std = np_std(temps);
  return r;
}

std::vector<std::pair<int, int>> BatteryPack::detect_faulty_cells(double voltage_threshold,
                                                                  double temp_threshold) const {
  std::vector<std::pair<int, int>> faulty;
  std::vector<double> volts;
  for (const auto& group : cells)
    for (const auto& cell : group) volts.push_back(cell.voltage);
  const double avg_voltage = np_mean(volts);

  for (std::size_t s = 0; s < cells.size(); ++s)
    for (std::size_t p = 0; p < cells[s].size(); ++p) {
      const CellState& cell = cells[s][p];
      // over/under voltage
      if (std::fabs(cell.voltage - avg_voltage) > voltage_threshold)
        faulty.emplace_back(static_cast<int>(s), static_cast<int>(p));
      // overtemperature (threshold converted to Kelvin)
      else if (cell.temperature > temp_threshold + 273.15)
        faulty.emplace_back(static_cast<int>(s), static_cast<int>(p));
    }
  return faulty;
}

PackStatistics BatteryPack::get_pack_statistics() const {
  PackStatistics st;
  st.imbalance = get_cell_imbalance();
  st.pack_voltage = get_pack_voltage();
  st.pack_current = get_pack_current();
  st.pack_soc = get_pack_soc();
  st.pack_soh = get_pack_soh();
  st.pack_power = get_pack_voltage() * get_pack_current();
  st.configuration = std::to_string(cells_in_series) + "s" + std::to_string(cells_in_parallel) + "p";
  st.total_cells = total_cells;
  st.faulty_cells = static_cast<int>(detect_faulty_cells().size());
  return st;
}

}  // namespace gaia
