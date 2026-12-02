// Open-circuit voltage (OCV) as a function of state of charge, per chemistry (port of gaia/ocv.py).
// The tables come from data_dir()/ocv_<chemistry>.csv. generate() is not ported: it needs PyBaMM.
#pragma once

#include <array>
#include <string>
#include <vector>

namespace gaia {

inline const std::array<std::string, 3> CHEMISTRIES{"NMC", "LFP", "NCA"};

// Monotonic OCV(SOC) lookup with its inverse and slope. SOC in 0..100 %.
class OCVCurve {
 public:
  OCVCurve(const std::vector<double>& soc, const std::vector<double>& ocv, std::string chemistry = "");

  double ocv(double soc_pct) const;           // V, clamped to the table ends (numpy.interp)
  double soc_from_ocv(double volt) const;     // %
  double slope(double soc_pct, double h = 0.5) const;  // dOCV/dSOC in V per % SOC

  double v_min() const { return v.front(); }
  double v_max() const { return v.back(); }

  std::vector<double> soc;  // % ascending
  std::vector<double> v;    // V, strictly increasing
  std::string chemistry;
};

// Reads data_dir()/ocv_<lowercase chemistry>.csv once and keeps it (Python: lru_cache).
// Throws std::runtime_error (Python: FileNotFoundError) if the table does not exist.
const OCVCurve& ocv_curve(const std::string& chemistry = "NMC");

}  // namespace gaia
