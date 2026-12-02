// PackSession: the pack functions of gaia/api.py (info, pack_reset, pack_command, pack_step, pack_state,
// pack_fault, pack_reset_fault, the event list, _thin) as one typed class. One struct goes in and one
// struct comes out per call; this is what the desktop app calls from its timer.
// Not ported: cell_simulate and soc_benchmark (they need PyBaMM).
//
// Conventions as in the Python: current in A (positive = discharge, negative = charge, 0 = rest),
// time in s of simulated time, SOC in %, voltage in V, cell temperature in the state in degrees C,
// ambient in the request in K.
#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gaia/simulation_engine.hpp"

namespace gaia {

// The fault kinds of pack_fault (Python: the keys of FAULTS).
enum class PackFaultKind {
  OVERHEAT,  // "overheat": the cell heats to 65 C
  SHORT,     // "short": internal short, the cell drains at C/5 on its own
  FADE,      // "fade": capacity fades to 70 %
  HEAL       // "heal": remove the fault and cool the cell
};
std::string to_string(PackFaultKind kind);  // "overheat", "short", "fade", "heal"
std::string fault_description(PackFaultKind kind);  // the text of FAULTS in the Python
// std::invalid_argument "unknown fault 'x': ['overheat', 'short', 'fade', 'heal']" (Python: ValueError)
PackFaultKind pack_fault_kind_from_value(const std::string& value);

// info(): version, chemistries, models, fault names.
struct PackInfo {
  std::string version;
  std::vector<std::string> chemistries;  // "NMC", "LFP", "NCA"
  std::vector<std::string> models;       // "SPM", "SPMe", "DFN" (cell lab models, listed as in the Python)
  std::vector<std::string> faults;       // "overheat", "short", "fade", "heal"
};

// pack_reset(body): every entry unset keeps the default pack of the Python (DEFAULT_PACK):
// 12 cells in series, 1 in parallel, 50 Ah, "NMC", 80 % SOC, 298.15 K ambient,
// cell_variation {capacity 0.02, soc 1.5, resistance 0.05}, seed 3, sensor noise on.
// cells_in_series is clipped to 1..24.
struct PackResetRequest {
  std::optional<int> cells_in_series;
  std::optional<int> cells_in_parallel;
  std::optional<double> nominal_capacity;     // Ah per cell
  std::optional<std::string> chemistry;       // "NMC", "LFP", "NCA"
  std::optional<double> initial_soc;          // %
  std::optional<double> initial_temperature;  // K
  std::optional<double> ambient_temperature;  // K
  std::optional<CellVariation> cell_variation;  // replaces the whole default variation
  std::optional<double> balance_current;      // A per bleeding cell
  std::optional<bool> sensor_noise;
  std::optional<std::uint64_t> seed;
};

// pack_command(body): current defaults to 0 (rest) when the Python body has no "current".
struct PackCommandRequest {
  double current = 0.0;                // A
  std::optional<double> ambient;       // K
};

// pack_step(body): seconds is clipped to 0.1..600 and run in 1 s steps (dt = seconds / round(seconds)).
struct PackStepRequest {
  double seconds = 1.0;
};

// pack_fault(body): cell is the 0-based cell index.
struct PackFaultRequest {
  int cell = 0;
  PackFaultKind kind = PackFaultKind::OVERHEAT;
};

// One entry of the state's "cells".
struct PackCell {
  int id = 0;                // 0-based
  double soc = 0.0;          // %, true state of charge
  double soc_est = 0.0;      // %, the BMS estimate
  double voltage = 0.0;      // V, true terminal voltage (no sensor noise)
  double temperature = 0.0;  // degrees C
  bool bleeding = false;     // balancing resistor switched on
  bool leak = false;         // internal short injected
  double capacity = 0.0;     // Ah
};

// The state's "history": each series thinned to at most 600 points (see _thin).
struct PackHistory {
  std::vector<double> time;
  std::vector<double> pack_current;
  std::vector<double> pack_voltage;
  std::vector<double> soc_estimated;
  std::vector<double> soc_true;
  std::vector<double> temperature_true_max;  // K
};

// One entry of the event list.
struct PackEvent {
  double t = 0.0;    // s, simulation time rounded to 0.1 s
  std::string text;  // "state idle -> discharging", "TRIP: overtemperature", "inject short on cell 3", ...
};

struct PackState {
  double time = 0.0;                // s
  PackConfig config;                // the pack as reset (Python: all keys except cell_variation; here the full struct)
  BMSState state = BMSState::IDLE;  // text via to_string(state)
  double requested_current = 0.0;   // A
  double pack_current = 0.0;        // A, what actually flows
  double pack_voltage = 0.0;        // V, sum of the true cell voltages / cells_in_parallel
  double soc_estimated = 0.0;       // %, BMS estimate
  double soc_true = 0.0;            // %
  bool charge_contactor = false;
  bool discharge_contactor = false;
  double ambient_c = 0.0;           // degrees C
  std::vector<ProtectionFaultType> faults;   // active now, unique
  std::vector<ProtectionFaultType> latched;  // the faults that tripped the BMS, until reset
  double energy_out_wh = 0.0;
  double energy_in_wh = 0.0;
  std::vector<PackCell> cells;
  PackHistory history;
  std::vector<PackEvent> events;  // the last 12
};

// pack_reset_fault(): the state plus the answer.
struct PackResetFaultResult {
  PackState state;
  bool reset_accepted = false;
};

// numpy-style thinning: every ceil(len / n)-th element, so at most n remain.
std::vector<double> _thin(const std::vector<double>& arr, int n = 600);

class PackSession {
 public:
  PackSession() = default;
  PackSession(const PackSession&) = delete;  // the engine callbacks point at it
  PackSession& operator=(const PackSession&) = delete;

  static PackInfo info();

  // Build a new pack and step it once by 0.1 s. Replaces the pack, its history and its events.
  PackState pack_reset(const PackResetRequest& body = PackResetRequest());
  // Set the requested current (and the ambient temperature if given).
  PackState pack_command(const PackCommandRequest& body);
  // Advance by body.seconds of simulated time.
  PackState pack_step(const PackStepRequest& body);
  PackState pack_state();
  // Inject a fault. std::out_of_range if the cell index does not exist. A negative index counts from the end
  // for reading the cell but changes nothing (a Python quirk, kept); the event is still added.
  PackState pack_fault(const PackFaultRequest& body);
  PackResetFaultResult pack_reset_fault();

  // Direct access to the running pack (builds the default pack first, like every pack_* call).
  SimulationEngine& engine();
  SimulationHardwareInterface& hardware();
  // The last 40 events (pack_state() returns the last 12 of them).
  const std::vector<PackEvent>& events() const { return events_; }
  // Number of 1 s steps kept for the history (at most 4000). Not in the Python; the tests use it.
  std::size_t history_size() const { return history_.size(); }

 private:
  struct HistoryPoint {
    double time, pack_current, pack_voltage, soc_estimated, soc_true, temperature_true_max;
  };
  void _pack();  // build the default pack if there is none
  void _event(const std::string& text);

  // order matters: the engine points at the hardware
  std::unique_ptr<SimulationHardwareInterface> hardware_;
  std::unique_ptr<SimulationEngine> engine_;
  PackConfig config_;
  std::deque<HistoryPoint> history_;
  std::vector<PackEvent> events_;
};

}  // namespace gaia
