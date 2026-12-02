// Series-parallel battery pack with cell-level monitoring (port of gaia/battery_pack.py).
//
// Not ported: BatteryPack.cell_model (a PyBaMM BatteryModel built in the constructor). Nothing in the
// engine, the BMS or the tests reads it. The model_type argument is kept for call compatibility
// and ignored.
#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gaia {

// State of a single battery cell.
struct CellState {
  double voltage;      // V
  double soc;          // %
  double temperature;  // K
  double current;      // A, positive = discharge
  double soh = 100.0;  // State of Health, %
  double internal_resistance = 0.01;  // ohm
  double capacity = 1.0;              // Ah
};

// Python dict returned by BatteryPack.get_cell_imbalance(): same keys.
struct CellImbalance {
  double max_soc_diff = 0.0;     // % SOC
  double min_soc = 0.0;          // %
  double max_soc = 0.0;          // %
  double avg_soc = 0.0;          // %
  double min_voltage = 0.0;      // V
  double max_voltage = 0.0;      // V
  double voltage_std = 0.0;      // V
  double min_temperature = 0.0;  // K
  double max_temperature = 0.0;  // K
  double temperature_std = 0.0;  // K
};

// Python dict returned by BatteryPack.get_pack_statistics(): same keys.
struct PackStatistics {
  double pack_voltage = 0.0;  // V
  double pack_current = 0.0;  // A
  double pack_soc = 0.0;      // %
  double pack_soh = 0.0;      // %
  double pack_power = 0.0;    // W
  std::string configuration;  // e.g. "12s1p"
  int total_cells = 0;
  CellImbalance imbalance;
  int faulty_cells = 0;       // number of cells from detect_faulty_cells()
};

// Manages a battery pack with series-parallel cell configurations.
class BatteryPack {
 public:
  BatteryPack(int cells_in_series, int cells_in_parallel, const std::string& chemistry = "NMC",
              const std::string& model_type = "SPM", double initial_temperature = 298.15);

  // Out-of-range indices are ignored, like the Python.
  void update_cell_state(int series_idx, int parallel_idx, double voltage, double soc, double temperature,
                         double current, std::optional<double> soh = std::nullopt);

  double get_pack_voltage() const;  // sum over series groups of the mean voltage of the parallel cells, V
  double get_pack_current() const;  // current of cell [0][0] times cells_in_parallel, A
  double get_pack_soc() const;      // mean over all cells, %
  double get_pack_soh() const;      // mean over all cells, %
  CellImbalance get_cell_imbalance() const;
  // (series_idx, parallel_idx) of cells whose voltage is more than voltage_threshold (V) from the pack mean,
  // or hotter than temp_threshold (degrees C).
  std::vector<std::pair<int, int>> detect_faulty_cells(double voltage_threshold = 0.5,
                                                       double temp_threshold = 60.0) const;
  PackStatistics get_pack_statistics() const;

  int cells_in_series;
  int cells_in_parallel;
  int total_cells;
  double nominal_voltage_per_cell = 3.7;    // V
  double nominal_capacity_per_cell = 50.0;  // Ah (typical)
  double pack_voltage;                      // V, nominal
  double pack_capacity;                     // Ah, nominal
  std::vector<std::vector<CellState>> cells;  // cells[series][parallel]
  bool balancing_enabled = false;
  double balancing_threshold = 0.02;  // 2% SOC difference threshold
};

}  // namespace gaia
