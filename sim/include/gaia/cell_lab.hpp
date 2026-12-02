// The cell lab: one equivalent-circuit cell (gaia/ecm_cell.hpp) driven at a constant C-rate, with the recorded
// PyBaMM trace to compare against. Replaces cell_simulate of gaia/api.py. Plain data in, plain data out:
// the app draws the plots itself.
//
// Conventions: current in A (positive = discharge, negative = charge), voltage in V, SOC in %, temperature in K,
// time in s. Everything is isothermal at the ambient temperature unless `thermal` is set.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "gaia/ecm_cell.hpp"
#include "gaia/reference_data.hpp"

namespace gaia {

enum class CellMode { Discharge, Charge };
std::string to_string(CellMode mode);  // "discharge", "charge"

struct CellRequest {
  std::string chemistry = "NMC";         // "NMC", "LFP", "NCA" (any letter case)
  CellMode mode = CellMode::Discharge;
  double c_rate = 1.0;                   // > 0, any value (multiple of capacity_ah); the sign comes from `mode`
  std::optional<double> start_soc_pct;   // %, none = 100 for a discharge and 0 for a charge
  bool thermal = false;                  // lumped thermal model; std::invalid_argument for a chemistry without one (LFP)
  std::optional<double> ambient_k;       // K, none = T_amb of the parameter file (298.15). With thermal off it only sets
                                         // the constant reported temperature: no resistance depends on temperature.
  double dt_s = 1.0;                     // s, time step. Constant current makes the cell exact for any step.
  std::optional<double> max_time_s;      // s, none = twice the nominal time 3600 / c_rate
  bool use_cutoffs = true;               // false: ignore the voltage cut-offs and the SOC limits, run to max_time_s (knob)
  // The cell itself never clamps its SOC, but a run must end when the cell is empty or full. This matters because the
  // fitted cell does not collapse at the end like the PyBaMM cell: for NMC and NCA it can stay above the lower cut-off
  // at 0 % SOC, and for NCA it stays below the upper cut-off at 100 %. Calibration knobs, used when use_cutoffs is true.
  double soc_floor_pct = 0.0;            // %, a discharge stops when the SOC is at or below this
  double soc_ceiling_pct = 100.0;        // %, a charge stops when the SOC is at or above this
  // Optional override of the fitted parameters (calibration knob): when set, used instead of load_ecm_params().
  // chemistry, mode and the other fields of the request still apply.
  std::optional<EcmParams> params;
};

enum class StopReason {
  LowerCutoff,  // discharge reached v_min of the parameter file
  UpperCutoff,  // charge reached v_max of the parameter file
  SocLimit,     // the SOC reached soc_floor_pct (discharge) or soc_ceiling_pct (charge) before any voltage cut-off
  MaxTime       // max_time_s reached (or use_cutoffs = false)
};
std::string to_string(StopReason reason);  // "lower cut-off", "upper cut-off", "SOC limit", "maximum time"

struct CellRun {
  CellRequest request;                // as given
  std::string chemistry;              // upper case
  double nominal_capacity_ah = 0.0;   // Ah
  double v_min = 0.0, v_max = 0.0;    // V, the cut-offs of the parameter file
  std::vector<double> t_s;            // s, first sample 0
  std::vector<double> current_a;      // A (negative for a charge)
  std::vector<double> voltage_v;      // V
  std::vector<double> soc_pct;        // %, not clamped
  std::vector<double> temperature_k;  // K
  std::vector<double> capacity_ah;    // Ah moved so far (absolute value: delivered in a discharge, accepted in a charge)
  std::vector<double> energy_wh;      // Wh moved so far (absolute value, voltage times charge, trapezoid per step)
  StopReason stop_reason = StopReason::MaxTime;
  std::string stop_text;              // one sentence, e.g. "stopped at the lower cut-off 2.5 V after 3552.3 s"; for SocLimit it
                                      // also says which cut-off voltage was not reached and the voltage at the stop
};

// Throws std::invalid_argument for c_rate <= 0, dt_s <= 0, max_time_s <= 0, non-finite numbers, an unknown chemistry,
// thermal on a chemistry without thermal parameters, or a run of more than 5 million samples.
CellRun run_cell(const CellRequest& request);

// The recorded PyBaMM trace (SPMe) with the same chemistry, signed C-rate and thermal option, started like the
// request (ambient = the recordings' 298.15 K; start SOC 100 % for a discharge, within 0.5 points of the recorded
// first SOC for a charge). Nothing (not an error) when no recording matches, e.g. for 0.7C.
std::optional<ReferenceTrace> reference_for(const CellRequest& request);

// Voltage error of a run against a recorded trace, in mV, over the reference time grid (the run is interpolated
// linearly onto it; reference points after the end of the run are left out and counted). The SOC bands use the
// reference SOC, as reference/fit_ecm.py does.
struct CellComparison {
  int points_10_100 = 0;           // reference points with 10 <= SOC <= 100 % that were compared
  int points_full = 0;             // all compared reference points
  int points_beyond_run = 0;       // reference points after the last time of the run (not compared)
  double rms_mv_10_100 = 0.0;      // NaN when there is no point
  double max_mv_10_100 = 0.0;
  double rms_mv_full = 0.0;
  double max_mv_full = 0.0;
  double temp_rms_k = 0.0;         // NaN unless the run is thermal and the reference is a lumped-thermal recording
  double temp_max_k = 0.0;
};
CellComparison compare(const CellRun& run, const ReferenceTrace& reference);

}  // namespace gaia
