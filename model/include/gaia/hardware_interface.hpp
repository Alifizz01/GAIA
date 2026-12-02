// Hardware abstraction layer (port of gaia/hardware_interface.py): HardwareInterface is the abstract
// contract, SimulationHardwareInterface is the simulated pack. RealHardwareInterface (a placeholder full of
// TODO in the Python) is not ported.
#pragma once

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "gaia/ocv.hpp"

namespace gaia {

// The pack_config dict. Defaults are the values the Python reads with pack_config.get(key, default).
// Not ported: the second constructor argument battery_model_config, a dict that was merged under
// pack_config; nothing in the package or its tests passes it.
struct CellVariation {  // relative standard deviation of capacity and resistance, SOC in % standard deviation
  double capacity = 0.0;
  double resistance = 0.0;
  double soc = 0.0;
};

struct PackConfig {
  int cells_in_series = 1;
  int cells_in_parallel = 1;
  double nominal_capacity = 50.0;  // Ah per cell
  std::string chemistry = "NMC";
  double initial_soc = 100.0;      // %
  std::optional<double> initial_temperature;  // K, default: ambient_temperature
  double ambient_temperature = 298.15;        // K
  CellVariation cell_variation;
  double balance_current = 0.1;    // A per bleeding cell, calibration knob
  bool sensor_noise = true;        // false for deterministic runs
  std::optional<std::uint64_t> seed;  // unset: seeded from std::random_device
};

// Python dict returned by get_hardware_info() of the simulated pack: same keys.
struct HardwareInfo {
  std::string type;   // "simulation"
  std::string model;
  int cells_in_series = 0;
  int cells_in_parallel = 0;
  int total_cells = 0;
  std::string chemistry;
  bool charge_enabled = false;
  bool discharge_enabled = false;
  bool connected = false;
};

// Abstract base class for hardware interfaces: the only virtual interface of the library.
class HardwareInterface {
 public:
  virtual ~HardwareInterface() = default;

  virtual bool initialize() = 0;
  virtual void close() = 0;
  virtual bool is_connected() const = 0;
  virtual double read_cell_voltage(int cell_id) = 0;                // V
  virtual std::vector<double> read_all_cell_voltages() = 0;         // V
  virtual double read_pack_current() = 0;                           // A, positive = discharge
  virtual double read_temperature(int sensor_id) = 0;               // K
  virtual std::vector<double> read_all_temperatures() = 0;          // K
  virtual bool enable_charge(bool enable) = 0;
  virtual bool enable_discharge(bool enable) = 0;
  virtual bool enable_balance(int cell_id, bool enable) = 0;
  virtual HardwareInfo get_hardware_info() const = 0;
};

// The cell dict of the simulation: one field per key.
struct SimCellState {
  double capacity = 0.0;             // Ah
  double internal_resistance = 0.0;  // R0, ohm
  double r1 = 0.0;                   // polarisation resistance, ohm
  double tau = 30.0;                 // R1*C1, s
  double thermal_mass = 0.0;         // J/K
  double h_a = 0.0;                  // W/K to ambient
  double soc = 0.0;                  // %, true state of charge
  double v_rc = 0.0;                 // V
  double temperature = 0.0;          // K
  double current = 0.0;              // A through the cell, positive = discharge
  double soh = 100.0;                // %
  double voltage = 0.0;              // V, noise free terminal voltage
  double leak_current = 0.0;         // A, internal short (a key the Python adds on demand)
};

// A partial update of a cell state: the dict passed to set_cell_state. Unset entries stay as they are.
struct CellStateUpdate {
  std::optional<double> capacity;
  std::optional<double> internal_resistance;
  std::optional<double> r1;
  std::optional<double> tau;
  std::optional<double> thermal_mass;
  std::optional<double> h_a;
  std::optional<double> soc;
  std::optional<double> v_rc;
  std::optional<double> temperature;
  std::optional<double> current;
  std::optional<double> soh;
  std::optional<double> voltage;
  std::optional<double> leak_current;
};

// Simulated battery pack behind the hardware interface.
//
// Every cell is an equivalent-circuit model with a lumped thermal mass:
//
//     V    = OCV(SOC) - I*R0 - V_rc          OCV table from data_dir()/ocv_<chemistry>.csv
//     V_rc : dV_rc/dt = (I*R1 - V_rc) / (R1*C1)
//     C_th * dT/dt = I^2*R0 + V_rc^2/R1 - hA*(T - T_ambient)
//
// Current only flows when the BMS has closed the matching contactor (discharge_enabled for I > 0,
// charge_enabled for I < 0), so protection actions have a physical effect. Balancing bleeds a fixed
// current through each enabled cell's resistor. Sizes scale with capacity, so a 5 Ah and a 50 Ah cell
// behave alike at the same C-rate.
//
// Random numbers: the Python uses numpy.random.default_rng(seed). C++ cannot reproduce NumPy's
// sequence, so this class uses std::mt19937_64 with the same seed and std::normal_distribution. The golden
// tests therefore run with every noise amplitude at zero (sensor_noise = false and no cell_variation),
// where the two agree; a separate check compares mean and standard deviation of noisy samples with the sigma.
class SimulationHardwareInterface : public HardwareInterface {
 public:
  explicit SimulationHardwareInterface(const PackConfig& pack_config);

  bool initialize() override;
  void close() override;
  bool is_connected() const override { return connected; }
  // Throws std::invalid_argument (Python: ValueError) for an unknown cell id.
  double read_cell_voltage(int cell_id) override;
  std::vector<double> read_all_cell_voltages() override;
  double read_pack_current() override;
  // One sensor per cell; an unknown id returns the pack average.
  double read_temperature(int sensor_id) override;
  std::vector<double> read_all_temperatures() override;
  bool enable_charge(bool enable) override;
  bool enable_discharge(bool enable) override;
  bool enable_balance(int cell_id, bool enable) override;  // false for an unknown cell id
  HardwareInfo get_hardware_info() const override;

  // Advance the pack by dt seconds with the requested pack current (A, positive = discharge).
  // The contactors decide what actually flows. Does nothing before initialize().
  void update_simulation(double dt, std::optional<double> pack_current = std::nullopt);
  // Override cell state directly (fault injection: temperature, soc, internal_resistance, capacity, ...).
  // Unknown ids are ignored.
  void set_cell_state(int cell_id, const CellStateUpdate& state);
  std::optional<SimCellState> get_cell_state(int cell_id) const;  // unset for an unknown id
  std::vector<SimCellState> get_all_cell_states() const { return cell_states; }

  PackConfig pack_config;
  int cells_in_series;
  int cells_in_parallel;
  int total_cells;
  std::string chemistry;
  const OCVCurve* ocv_curve;
  double ambient_temperature;  // K
  double balance_current;      // A per bleeding cell

  bool charge_enabled = false;
  bool discharge_enabled = false;
  std::vector<bool> balancing_enabled;  // per cell

  // Sensor noise (sensor_noise = false for deterministic runs). Public so a caller can tune the amplitudes.
  double voltage_noise_std;      // V
  double current_noise_std;      // A
  double temperature_noise_std;  // K

  std::vector<SimCellState> cell_states;
  double current_time = 0.0;  // s
  double time_step = 0.1;     // s
  bool connected = false;
  double pack_current = 0.0;       // A, what actually flows
  double requested_current = 0.0;  // A, what the caller asked for

 private:
  double _ocv(double soc) const;
  // numpy rng.normal(0, sigma): zero when sigma is zero (std::normal_distribution needs sigma > 0)
  double noise(double sigma);

  std::mt19937_64 rng_;
  std::normal_distribution<double> unit_normal_{0.0, 1.0};
};

}  // namespace gaia
