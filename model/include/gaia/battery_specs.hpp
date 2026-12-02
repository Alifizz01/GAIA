// Typical cell data per chemistry, read from data_dir()/battery_specs.json.
// Not in the Python package: no Python module reads this file. Added for the desktop app.
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gaia {

struct BatterySpec {
  double nominal_voltage = 0.0;       // V
  double nominal_capacity = 0.0;      // Ah
  double internal_resistance = 0.0;   // ohm
  double charge_efficiency = 0.0;     // 0..1
  double discharge_efficiency = 0.0;  // 0..1
  double c_rate_max = 0.0;            // C
  std::vector<std::pair<double, double>> ocv_lookup;  // (SOC %, OCV V) ascending in SOC
};

struct BatterySpecs {
  std::string default_chemistry;               // JSON key "default" (a C++ keyword)
  std::map<std::string, BatterySpec> chemistries;  // NMC, NCA, LFP, LMO, LTO
};

// Throws std::runtime_error if the file is missing or malformed.
BatterySpecs load_battery_specs();

}  // namespace gaia
