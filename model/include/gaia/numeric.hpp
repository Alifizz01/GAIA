// Small helpers that reproduce what the Python code gets from NumPy and from Python itself, so the
// C++ port follows the same arithmetic (summation order, rounding rule, modulo sign).
#pragma once

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

namespace gaia {

// numpy.add.reduce on a contiguous float64 array (pairwise summation with 8 accumulators).
inline double np_pairwise_sum(const double* a, std::size_t n) {
  if (n < 8) {
    double res = 0.0;
    for (std::size_t i = 0; i < n; ++i) res += a[i];
    return res;
  }
  if (n <= 128) {
    double r[8];
    for (int j = 0; j < 8; ++j) r[j] = a[j];
    std::size_t i = 8;
    for (; i < n - (n % 8); i += 8)
      for (int j = 0; j < 8; ++j) r[j] += a[i + j];
    double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
    for (; i < n; ++i) res += a[i];
    return res;
  }
  std::size_t n2 = n / 2;
  n2 -= n2 % 8;
  return np_pairwise_sum(a, n2) + np_pairwise_sum(a + n2, n - n2);
}

inline double np_sum(const std::vector<double>& v) { return v.empty() ? 0.0 : np_pairwise_sum(v.data(), v.size()); }

// numpy.mean: NaN for an empty array, as NumPy returns.
inline double np_mean(const std::vector<double>& v) { return np_sum(v) / static_cast<double>(v.size()); }

// numpy.std (population, ddof = 0): sqrt(mean(|x - mean|^2)).
inline double np_std(const std::vector<double>& v) {
  const double m = np_mean(v);
  std::vector<double> sq(v.size());
  for (std::size_t i = 0; i < v.size(); ++i) {
    const double d = v[i] - m;
    sq[i] = d * d;
  }
  return std::sqrt(np_mean(sq));
}

// numpy.clip for scalars.
inline double np_clip(double x, double lo, double hi) { return x < lo ? lo : (x > hi ? hi : x); }

// Python 3.12 sum() over floats: Neumaier compensated summation.
inline double py_sum(const std::vector<double>& v) {
  double result = 0.0, c = 0.0;
  for (double x : v) {
    const double t = result + x;
    if (std::fabs(result) >= std::fabs(x))
      c += (result - t) + x;
    else
      c += (x - t) + result;
    result = t;
  }
  if (c != 0.0 && std::isfinite(c)) result += c;
  return result;
}

// Python round(x) for ties: round half to even (the default floating point rounding mode).
inline double py_round(double x) { return std::nearbyint(x); }

// Python round(x, 1): correctly rounded decimal, ties to even on the exact binary value.
inline double py_round1(double x) {
  char buf[64];
  const auto res = std::to_chars(buf, buf + sizeof buf, x, std::chars_format::fixed, 1);
  return std::strtod(std::string(buf, res.ptr).c_str(), nullptr);
}

// Python a % b for floats: the result takes the sign of b.
inline double py_mod(double a, double b) {
  double r = std::fmod(a, b);
  if (r != 0.0 && ((r < 0.0) != (b < 0.0))) r += b;
  return r;
}

}  // namespace gaia
