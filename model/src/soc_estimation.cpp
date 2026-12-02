#include "gaia/soc_estimation.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <stdexcept>

#include "gaia/numeric.hpp"

namespace gaia {

std::string to_string(SOCEstimationMethod m) {
  switch (m) {
    case SOCEstimationMethod::COULOMB_COUNTING: return "coulomb_counting";
    case SOCEstimationMethod::KALMAN_FILTER: return "kalman_filter";
    case SOCEstimationMethod::AEKF: return "aekf";
  }
  return "";
}

SOCEstimationMethod soc_estimation_method_from_value(const std::string& value) {
  for (auto m : {SOCEstimationMethod::COULOMB_COUNTING, SOCEstimationMethod::KALMAN_FILTER, SOCEstimationMethod::AEKF})
    if (to_string(m) == value) return m;
  throw std::invalid_argument("'" + value + "' is not a valid SOCEstimationMethod");
}

SOCEstimationMethod soc_estimation_method_from_name(const std::string& name) {
  std::string up = name;
  std::transform(up.begin(), up.end(), up.begin(), [](unsigned char c) { return std::toupper(c); });
  if (up == "COULOMB_COUNTING") return SOCEstimationMethod::COULOMB_COUNTING;
  if (up == "KALMAN_FILTER") return SOCEstimationMethod::KALMAN_FILTER;
  if (up == "AEKF") return SOCEstimationMethod::AEKF;
  throw std::out_of_range("'" + name + "'");  // Python: KeyError
}

// ---------------------------------------------------------------- Coulomb counting
CoulombCountingSOC::CoulombCountingSOC(double nominal_capacity_, double initial_soc, double coulombic_efficiency_)
    : nominal_capacity(nominal_capacity_),
      current_soc(initial_soc / 100.0),
      coulombic_efficiency(coulombic_efficiency_),
      total_charge((initial_soc / 100.0) * nominal_capacity_) {}

double CoulombCountingSOC::update(double current, double dt) {
  const double dt_hours = dt / 3600.0;
  double charge_change;
  if (current < 0) {  // charging
    charge_change = std::fabs(current) * dt_hours * coulombic_efficiency;
  } else {  // discharging
    charge_change = -current * dt_hours / coulombic_efficiency;
  }
  total_charge += charge_change;
  current_soc = np_clip(total_charge / nominal_capacity, 0.0, 1.0);
  return current_soc * 100.0;
}

void CoulombCountingSOC::reset(double initial_soc) {
  current_soc = initial_soc / 100.0;
  total_charge = current_soc * nominal_capacity;
}

double CoulombCountingSOC::get_soc() const { return current_soc * 100.0; }

// ---------------------------------------------------------------- EKF
KalmanFilterSOC::KalmanFilterSOC(double nominal_capacity_, double initial_soc, double initial_covariance,
                                 double process_noise, double measurement_noise, const std::string& chemistry,
                                 std::optional<double> r0_, std::optional<double> r1_, double tau_)
    : nominal_capacity(nominal_capacity_), tau(tau_) {
  if (!chemistry.empty()) curve_ = &ocv_curve(chemistry);
  r0 = r0_ ? *r0_ : 0.06 / nominal_capacity_;
  r1 = r1_ ? *r1_ : 0.03 / nominal_capacity_;
  x = {initial_soc / 100.0, 0.0};
  P = {{{initial_covariance, 0.0}, {0.0, 1e-4}}};
  Q = {{{process_noise, 0.0}, {0.0, 1e-6}}};
  R = measurement_noise;  // V^2
  last_innovation = 0.0;
}

double KalmanFilterSOC::curve_ocv(double soc_pct) const { return curve_ ? curve_->ocv(soc_pct) : linear_.ocv(soc_pct); }

double KalmanFilterSOC::curve_slope(double soc_pct) const {
  return curve_ ? curve_->slope(soc_pct) : linear_.slope(soc_pct);
}

double KalmanFilterSOC::ocv_from_soc(double soc) const { return curve_ocv(soc * 100.0); }

void KalmanFilterSOC::step(double current, double voltage, double dt, double& innovation_out, double& s_out) {
  const double decay = std::exp(-dt / tau);
  // predict
  x[0] = np_clip(x[0] - current * dt / 3600.0 / nominal_capacity, 0.0, 1.0);
  x[1] = x[1] * decay + current * r1 * (1 - decay);
  // P = F P F^T + Q with F = diag(1, decay), evaluated as (F P) F^T
  const double fp00 = 1.0 * P[0][0], fp01 = 1.0 * P[0][1];
  const double fp10 = decay * P[1][0], fp11 = decay * P[1][1];
  P[0][0] = fp00 * 1.0 + Q[0][0];
  P[0][1] = fp01 * decay + Q[0][1];
  P[1][0] = fp10 * 1.0 + Q[1][0];
  P[1][1] = fp11 * decay + Q[1][1];
  // measure
  const double soc_pct = x[0] * 100.0;
  const double predicted = curve_ocv(soc_pct) - current * r0 - x[1];
  const double H0 = curve_slope(soc_pct) * 100.0, H1 = -1.0;
  const double innovation = voltage - predicted;
  // s = H P H + R, evaluated as (H P) H
  const double hp0 = H0 * P[0][0] + H1 * P[1][0];
  const double hp1 = H0 * P[0][1] + H1 * P[1][1];
  const double s = hp0 * H0 + hp1 * H1 + R;
  // K = P H / s
  const double K0 = (P[0][0] * H0 + P[0][1] * H1) / s;
  const double K1 = (P[1][0] * H0 + P[1][1] * H1) / s;
  x[0] = x[0] + K0 * innovation;
  x[1] = x[1] + K1 * innovation;
  x[0] = np_clip(x[0], 0.0, 1.0);
  // P = (I - K H^T) P
  const double a00 = 1.0 - K0 * H0, a01 = 0.0 - K0 * H1;
  const double a10 = 0.0 - K1 * H0, a11 = 1.0 - K1 * H1;
  const double p00 = a00 * P[0][0] + a01 * P[1][0], p01 = a00 * P[0][1] + a01 * P[1][1];
  const double p10 = a10 * P[0][0] + a11 * P[1][0], p11 = a10 * P[0][1] + a11 * P[1][1];
  P = {{{p00, p01}, {p10, p11}}};
  last_innovation = innovation;
  innovation_out = innovation;
  s_out = s;
}

double KalmanFilterSOC::update(double current, double voltage, double dt) {
  double innovation, s;
  step(current, voltage, dt, innovation, s);  // no adaptation in the plain EKF
  return x[0] * 100.0;
}

// ---------------------------------------------------------------- adaptive EKF
AdaptiveExtendedKalmanFilterSOC::AdaptiveExtendedKalmanFilterSOC(
    double nominal_capacity_, double initial_soc, double initial_covariance, double adaptive_factor_,
    int window_size_, double process_noise, double measurement_noise, const std::string& chemistry,
    std::optional<double> r0_, std::optional<double> r1_, double tau_)
    : KalmanFilterSOC(nominal_capacity_, initial_soc, initial_covariance, process_noise, measurement_noise, chemistry,
                      r0_, r1_, tau_),
      adaptive_factor(adaptive_factor_),
      window_size(window_size_) {}

double AdaptiveExtendedKalmanFilterSOC::update(double current, double voltage, double dt) {
  double innovation, s;
  step(current, voltage, dt, innovation, s);
  _adapt(innovation, s);
  return x[0] * 100.0;
}

void AdaptiveExtendedKalmanFilterSOC::_adapt(double innovation, double /*s*/) {
  innovation_window.push_back(innovation);
  if (static_cast<int>(innovation_window.size()) > window_size) innovation_window.erase(innovation_window.begin());
  if (innovation_window.size() >= 5) {
    std::vector<double> sq(innovation_window.size());
    for (std::size_t i = 0; i < sq.size(); ++i) sq[i] = innovation_window[i] * innovation_window[i];
    const double observed = np_mean(sq);
    R = np_clip(adaptive_factor * R + (1 - adaptive_factor) * observed, 1e-6, 1e-2);
  }
}

// ---------------------------------------------------------------- unified interface
SOCEstimator::SOCEstimator(SOCEstimationMethod method_, double nominal_capacity_, double initial_soc,
                           const SOCModel& model_)
    : method(method_), nominal_capacity(nominal_capacity_), model(model_) {
  build(initial_soc);
}

void SOCEstimator::build(double initial_soc) {
  cc_.reset();
  kf_.reset();
  aekf_.reset();
  switch (method) {
    case SOCEstimationMethod::COULOMB_COUNTING:
      cc_.emplace(nominal_capacity, initial_soc);
      break;
    case SOCEstimationMethod::KALMAN_FILTER:
      kf_.emplace(nominal_capacity, initial_soc, model.initial_covariance, model.process_noise,
                  model.measurement_noise, model.chemistry, model.r0, model.r1, model.tau);
      break;
    case SOCEstimationMethod::AEKF:
      aekf_.emplace(nominal_capacity, initial_soc, model.initial_covariance, model.adaptive_factor,
                    model.window_size, model.process_noise, model.measurement_noise, model.chemistry, model.r0,
                    model.r1, model.tau);
      break;
    default:
      throw std::invalid_argument("Unknown SOC estimation method");
  }
}

double SOCEstimator::update(double current, std::optional<double> voltage, double dt) {
  if (method == SOCEstimationMethod::COULOMB_COUNTING) return cc_->update(current, dt);
  if (!voltage) throw std::invalid_argument("Voltage measurement required for Kalman Filter methods");
  return method == SOCEstimationMethod::AEKF ? aekf_->update(current, *voltage, dt)
                                              : kf_->update(current, *voltage, dt);
}

double SOCEstimator::get_soc() const {
  if (cc_) return cc_->get_soc();
  if (aekf_) return aekf_->get_soc();
  return kf_->get_soc();
}

void SOCEstimator::reset(double initial_soc) {
  // Only the Coulomb counter has reset(); the Kalman filters are rebuilt, like the Python.
  if (cc_)
    cc_->reset(initial_soc);
  else
    build(initial_soc);
}

}  // namespace gaia
