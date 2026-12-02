#include "gaia/hardware_interface.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "gaia/numeric.hpp"

namespace gaia {

SimulationHardwareInterface::SimulationHardwareInterface(const PackConfig& cfg)
    : pack_config(cfg),
      cells_in_series(cfg.cells_in_series),
      cells_in_parallel(cfg.cells_in_parallel),
      total_cells(cfg.cells_in_series * cfg.cells_in_parallel),
      chemistry(cfg.chemistry),
      ocv_curve(&gaia::ocv_curve(cfg.chemistry)),
      ambient_temperature(cfg.ambient_temperature),
      balance_current(cfg.balance_current),  // A per bleeding cell
      rng_(cfg.seed ? *cfg.seed : std::random_device{}()) {
  // Control states
  balancing_enabled.assign(static_cast<std::size_t>(std::max(total_cells, 0)), false);

  // Sensor noise (set sensor_noise = false for deterministic runs)
  const bool noisy = cfg.sensor_noise;
  voltage_noise_std = noisy ? 0.002 : 0.0;     // V
  current_noise_std = noisy ? 0.02 : 0.0;      // A
  temperature_noise_std = noisy ? 0.2 : 0.0;   // K

  const double cap = cfg.nominal_capacity;
  const CellVariation& var = cfg.cell_variation;
  const double soc0 = cfg.initial_soc;
  const double t0 = cfg.initial_temperature ? *cfg.initial_temperature : ambient_temperature;
  for (int k = 0; k < total_cells; ++k) {
    const double c = cap * (1 + noise(var.capacity));
    const double r_scale = 1 + noise(var.resistance);
    SimCellState state;
    state.capacity = c;                              // Ah
    state.internal_resistance = 0.06 / c * r_scale;  // R0 [ohm], ~1.2 mOhm for 50 Ah
    state.r1 = 0.03 / c * r_scale;                   // polarisation resistance [ohm]
    state.tau = 30.0;                                // R1*C1 [s]
    state.thermal_mass = 18.0 * c;                   // J/K
    state.h_a = 0.006 * c;                           // W/K to ambient
    state.soc = np_clip(soc0 + noise(var.soc), 0, 100);
    state.v_rc = 0.0;
    state.temperature = t0;
    state.current = 0.0;
    state.soh = 100.0;
    state.voltage = ocv_curve->ocv(state.soc);
    cell_states.push_back(state);
  }
}

double SimulationHardwareInterface::noise(double sigma) { return sigma == 0.0 ? 0.0 : sigma * unit_normal_(rng_); }

bool SimulationHardwareInterface::initialize() {
  connected = true;
  current_time = 0.0;
  return true;
}

void SimulationHardwareInterface::close() {
  connected = false;
  charge_enabled = false;
  discharge_enabled = false;
}

double SimulationHardwareInterface::read_cell_voltage(int cell_id) {
  if (!(0 <= cell_id && cell_id < total_cells)) throw std::invalid_argument("Invalid cell_id: " + std::to_string(cell_id));
  return cell_states[cell_id].voltage + noise(voltage_noise_std);
}

std::vector<double> SimulationHardwareInterface::read_all_cell_voltages() {
  std::vector<double> out;
  out.reserve(static_cast<std::size_t>(total_cells));
  for (int i = 0; i < total_cells; ++i) out.push_back(read_cell_voltage(i));
  return out;
}

double SimulationHardwareInterface::read_pack_current() { return pack_current + noise(current_noise_std); }

double SimulationHardwareInterface::read_temperature(int sensor_id) {
  if (!(0 <= sensor_id && sensor_id < total_cells)) {
    std::vector<double> temps;
    for (const auto& s : cell_states) temps.push_back(s.temperature);
    return np_mean(temps);
  }
  return cell_states[sensor_id].temperature + noise(temperature_noise_std);
}

std::vector<double> SimulationHardwareInterface::read_all_temperatures() {
  std::vector<double> out;
  out.reserve(static_cast<std::size_t>(total_cells));
  for (int i = 0; i < total_cells; ++i) out.push_back(read_temperature(i));
  return out;
}

bool SimulationHardwareInterface::enable_charge(bool enable) {
  charge_enabled = enable;
  return true;
}

bool SimulationHardwareInterface::enable_discharge(bool enable) {
  discharge_enabled = enable;
  return true;
}

bool SimulationHardwareInterface::enable_balance(int cell_id, bool enable) {
  if (!(0 <= cell_id && cell_id < total_cells)) return false;
  balancing_enabled[cell_id] = enable;
  return true;
}

void SimulationHardwareInterface::update_simulation(double dt, std::optional<double> requested) {
  if (!connected) return;
  current_time += dt;
  if (requested) requested_current = *requested;
  double i = requested_current;
  if ((i > 0 && !discharge_enabled) || (i < 0 && !charge_enabled)) i = 0.0;
  pack_current = i;

  // simplification: parallel cells share current equally (no circulating current between
  // mismatched cells); model branches if that matters.
  const double branch = i / cells_in_parallel;
  for (int cid = 0; cid < total_cells; ++cid) {
    SimCellState& s = cell_states[cid];
    // leak_current models an internal short: charge that drains inside the cell
    const double ic = branch + (balancing_enabled[cid] ? balance_current : 0.0) + s.leak_current;
    s.current = ic;
    s.soc = np_clip(s.soc - ic * dt / 3600.0 / s.capacity * 100.0, -5.0, 105.0);
    const double r1 = s.r1;
    const double decay = std::exp(-dt / s.tau);
    s.v_rc = ic * r1 + (s.v_rc - ic * r1) * decay;
    s.voltage = _ocv(s.soc) - ic * s.internal_resistance - s.v_rc;
    const double heat = ic * ic * s.internal_resistance + s.v_rc * s.v_rc / r1;
    s.temperature += (heat - s.h_a * (s.temperature - ambient_temperature)) / s.thermal_mass * dt;
  }
}

// OCV, extended past the table: beyond empty the voltage collapses (1 V per % SOC), beyond full it
// climbs (0.05 V per %), so an over-discharge or over-charge reaches the protection thresholds the way
// a real cell does instead of sitting at the table's end value.
double SimulationHardwareInterface::_ocv(double soc) const {
  if (soc < 0.0) return ocv_curve->v_min() + 1.0 * soc;
  if (soc > 100.0) return ocv_curve->v_max() + 0.05 * (soc - 100.0);
  return ocv_curve->ocv(soc);
}

void SimulationHardwareInterface::set_cell_state(int cell_id, const CellStateUpdate& u) {
  if (!(0 <= cell_id && cell_id < total_cells)) return;
  SimCellState& s = cell_states[cell_id];
  if (u.capacity) s.capacity = *u.capacity;
  if (u.internal_resistance) s.internal_resistance = *u.internal_resistance;
  if (u.r1) s.r1 = *u.r1;
  if (u.tau) s.tau = *u.tau;
  if (u.thermal_mass) s.thermal_mass = *u.thermal_mass;
  if (u.h_a) s.h_a = *u.h_a;
  if (u.soc) s.soc = *u.soc;
  if (u.v_rc) s.v_rc = *u.v_rc;
  if (u.temperature) s.temperature = *u.temperature;
  if (u.current) s.current = *u.current;
  if (u.soh) s.soh = *u.soh;
  if (u.voltage) s.voltage = *u.voltage;
  if (u.leak_current) s.leak_current = *u.leak_current;
}

std::optional<SimCellState> SimulationHardwareInterface::get_cell_state(int cell_id) const {
  if (0 <= cell_id && cell_id < total_cells) return cell_states[cell_id];
  return std::nullopt;
}

HardwareInfo SimulationHardwareInterface::get_hardware_info() const {
  HardwareInfo info;
  info.type = "simulation";
  info.model = "equivalent circuit (OCV + R0 + RC) with lumped thermal mass";
  info.cells_in_series = cells_in_series;
  info.cells_in_parallel = cells_in_parallel;
  info.total_cells = total_cells;
  info.chemistry = chemistry;
  info.charge_enabled = charge_enabled;
  info.discharge_enabled = discharge_enabled;
  info.connected = connected;
  return info;
}

}  // namespace gaia
