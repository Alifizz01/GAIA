// State of Charge estimation: Coulomb counting, EKF, adaptive EKF (port of gaia/soc_estimation.py).
// The 2x2 matrix algebra of the Kalman filters is written out by hand, in the order NumPy evaluates it.
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "gaia/ocv.hpp"

namespace gaia {

// Available SOC estimation methods.
enum class SOCEstimationMethod { COULOMB_COUNTING, KALMAN_FILTER, AEKF };

std::string to_string(SOCEstimationMethod m);                       // "coulomb_counting", "kalman_filter", "aekf"
SOCEstimationMethod soc_estimation_method_from_value(const std::string& value);  // from the text above
SOCEstimationMethod soc_estimation_method_from_name(const std::string& name);    // Python SOCEstimationMethod["AEKF"]

// Integrates current over time.
class CoulombCountingSOC {
 public:
  CoulombCountingSOC(double nominal_capacity = 50.0, double initial_soc = 100.0,
                     double coulombic_efficiency = 0.98);
  double update(double current, double dt);  // current in A (positive = discharge), dt in s; returns SOC in %
  void reset(double initial_soc = 100.0);
  double get_soc() const;  // %

  double nominal_capacity;       // Ah
  double current_soc;            // fraction 0..1
  double coulombic_efficiency;   // calibration knob (charge / discharge)
  double total_charge;           // Ah, not clipped (like the Python)
};

// The original straight-line OCV model, the default when no chemistry is given.
class LinearOCV {
 public:
  LinearOCV(double v_min = 3.0, double v_max = 4.2) : v_min(v_min), v_max(v_max) {}
  double ocv(double soc_pct) const { return v_min + (v_max - v_min) * soc_pct / 100.0; }
  double slope(double /*soc_pct*/) const { return (v_max - v_min) / 100.0; }
  double v_min, v_max;
};

// EKF on a 1-RC equivalent circuit. State x = [SOC (fraction), V_rc (V)].
//   predict:  SOC -= I*dt / (3600*Q);   V_rc decays towards I*R1 with tau
//   measure:  V = OCV(SOC) - I*R0 - V_rc
// With a chemistry the OCV curve comes from ocv_curve(); without it a linear 3.0 to 4.2 V curve is used.
// r0 and r1 default to 0.06 / capacity and 0.03 / capacity ohm (calibration knobs).
class KalmanFilterSOC {
 public:
  KalmanFilterSOC(double nominal_capacity = 50.0, double initial_soc = 100.0, double initial_covariance = 0.01,
                  double process_noise = 1e-7, double measurement_noise = 2.5e-5, const std::string& chemistry = "",
                  std::optional<double> r0 = std::nullopt, std::optional<double> r1 = std::nullopt,
                  double tau = 30.0);

  double state() const { return x[0]; }  // Python property: array([[x[0]]])
  double ocv_from_soc(double soc) const; // soc as a fraction
  // One step. current in A (positive = discharge), voltage in V, dt in s. Returns SOC in %.
  // Not virtual: AdaptiveExtendedKalmanFilterSOC has its own update() that adds the adaptation.
  double update(double current, double voltage, double dt);
  double get_soc() const { return x[0] * 100.0; }

  double nominal_capacity;  // Ah
  double r0;                // ohm
  double r1;                // ohm
  double tau;               // s
  std::array<double, 2> x;                  // [SOC fraction, V_rc]
  std::array<std::array<double, 2>, 2> P;   // state covariance
  std::array<std::array<double, 2>, 2> Q;   // process noise
  double R;                                 // measurement noise, V^2
  double last_innovation;                   // V

 protected:
  // predict + measure; returns innovation and S through the references
  void step(double current, double voltage, double dt, double& innovation, double& s);
  double curve_ocv(double soc_pct) const;
  double curve_slope(double soc_pct) const;

 private:
  const OCVCurve* curve_ = nullptr;  // null: linear_
  LinearOCV linear_;
};

// Same model as KalmanFilterSOC, but R is re-estimated from a sliding window of innovations.
class AdaptiveExtendedKalmanFilterSOC : public KalmanFilterSOC {
 public:
  AdaptiveExtendedKalmanFilterSOC(double nominal_capacity = 50.0, double initial_soc = 100.0,
                                  double initial_covariance = 0.01, double adaptive_factor = 0.95,
                                  int window_size = 20, double process_noise = 1e-7,
                                  double measurement_noise = 2.5e-5, const std::string& chemistry = "",
                                  std::optional<double> r0 = std::nullopt, std::optional<double> r1 = std::nullopt,
                                  double tau = 30.0);
  double update(double current, double voltage, double dt);

  double adaptive_factor;  // calibration knob
  int window_size;         // calibration knob
  std::vector<double> innovation_window;

 private:
  void _adapt(double innovation, double s);
};

// The keyword arguments (**model) SOCEstimator hands to the Kalman filters. Defaults are the Python defaults.
struct SOCModel {
  std::string chemistry;  // "" = linear OCV
  std::optional<double> r0;
  std::optional<double> r1;
  double tau = 30.0;
  double initial_covariance = 0.01;
  double process_noise = 1e-7;
  double measurement_noise = 2.5e-5;
  double adaptive_factor = 0.95;  // AEKF only
  int window_size = 20;           // AEKF only
};

// Unified SOC estimation interface.
class SOCEstimator {
 public:
  SOCEstimator(SOCEstimationMethod method = SOCEstimationMethod::AEKF, double nominal_capacity = 50.0,
               double initial_soc = 100.0, const SOCModel& model = SOCModel());

  // current in A, voltage in V (required for the Kalman methods, std::invalid_argument otherwise), dt in s.
  double update(double current, std::optional<double> voltage = std::nullopt, double dt = 1.0);
  double get_soc() const;  // %
  void reset(double initial_soc = 100.0);

  // Python: estimator. Exactly one of the two is non-null. kalman() is for reading and setting the
  // state (x, P, R); call update() on the SOCEstimator, not on the returned pointer.
  CoulombCountingSOC* coulomb() { return cc_ ? &*cc_ : nullptr; }
  KalmanFilterSOC* kalman() { return aekf_ ? &*aekf_ : (kf_ ? &*kf_ : nullptr); }

  SOCEstimationMethod method;
  double nominal_capacity;
  SOCModel model;  // chemistry, r0, r1, tau for the Kalman filters

 private:
  void build(double initial_soc);
  std::optional<CoulombCountingSOC> cc_;
  std::optional<KalmanFilterSOC> kf_;
  std::optional<AdaptiveExtendedKalmanFilterSOC> aekf_;
};

}  // namespace gaia
