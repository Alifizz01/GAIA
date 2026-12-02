#include "gaia/ocv.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <numeric>
#include <stdexcept>

#include "gaia/data_dir.hpp"
#include "gaia/numeric.hpp"

namespace gaia {

// numpy.interp(x, xp, fp) for a scalar x and an increasing xp: constant beyond both ends.
static double np_interp(double x, const std::vector<double>& xp, const std::vector<double>& fp) {
  const std::size_t n = xp.size();
  if (x != x) return x;
  if (n == 1) return fp[0];
  if (x > xp[n - 1]) return fp[n - 1];
  if (x < xp[0]) return fp[0];
  const std::size_t j = static_cast<std::size_t>(std::upper_bound(xp.begin(), xp.end(), x) - xp.begin()) - 1;
  if (j == n - 1) return fp[n - 1];
  if (xp[j] == x) return fp[j];
  const double slope = (fp[j + 1] - fp[j]) / (xp[j + 1] - xp[j]);
  return slope * (x - xp[j]) + fp[j];
}

OCVCurve::OCVCurve(const std::vector<double>& soc_in, const std::vector<double>& ocv_in, std::string chem)
    : chemistry(std::move(chem)) {
  const std::size_t n = soc_in.size();
  if (ocv_in.size() != n || n == 0) throw std::invalid_argument("OCVCurve needs soc and ocv of equal, non-zero length");
  std::vector<std::size_t> order(n);
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return soc_in[a] < soc_in[b]; });
  soc.resize(n);
  v.resize(n);
  // enforce strictly increasing OCV so the inverse is well defined:
  // running maximum plus numpy.linspace(0, 1e-6, n)
  const double step = n > 1 ? 1e-6 / static_cast<double>(n - 1) : 0.0;
  double running = ocv_in[order[0]];
  for (std::size_t k = 0; k < n; ++k) {
    soc[k] = soc_in[order[k]];
    running = std::max(running, ocv_in[order[k]]);
    const double lin = (n > 1 && k == n - 1) ? 1e-6 : static_cast<double>(k) * step;
    v[k] = running + lin;
  }
}

double OCVCurve::ocv(double soc_pct) const { return np_interp(soc_pct, soc, v); }

double OCVCurve::soc_from_ocv(double volt) const { return np_interp(volt, v, soc); }

double OCVCurve::slope(double soc_pct, double h) const {
  return (ocv(np_clip(soc_pct + h, 0, 100)) - ocv(np_clip(soc_pct - h, 0, 100))) / (2 * h);
}

// numpy.loadtxt(path, delimiter=",", skiprows=1) for a two column table
static void read_table(const std::string& path, std::vector<double>& a, std::vector<double>& b) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open " + path);
  std::string line;
  bool header = true;
  while (std::getline(f, line)) {
    if (header) {
      header = false;
      continue;
    }
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    const std::size_t comma = line.find(',');
    if (comma == std::string::npos) throw std::runtime_error("bad row in " + path + ": " + line);
    a.push_back(std::strtod(line.substr(0, comma).c_str(), nullptr));
    b.push_back(std::strtod(line.substr(comma + 1).c_str(), nullptr));
  }
}

const OCVCurve& ocv_curve(const std::string& chemistry) {
  static std::map<std::string, OCVCurve> cache;  // node based: references stay valid
  if (auto it = cache.find(chemistry); it != cache.end()) return it->second;
  std::string lower = chemistry;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
  const std::string path = data_path("ocv_" + lower + ".csv");
  if (!std::ifstream(path)) {
    std::string avail;
    for (const auto& c : CHEMISTRIES) avail += (avail.empty() ? "'" : ", '") + c + "'";
    throw std::runtime_error("no OCV table for '" + chemistry + "': available [" + avail + "]");
  }
  std::vector<double> soc, volt;
  read_table(path, soc, volt);
  return cache.emplace(chemistry, OCVCurve(soc, volt, chemistry)).first->second;
}

}  // namespace gaia
