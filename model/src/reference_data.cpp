#include "gaia/reference_data.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "gaia/data_dir.hpp"

namespace gaia {

static std::string change_case(std::string s, bool to_upper) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [to_upper](unsigned char c) { return to_upper ? std::toupper(c) : std::tolower(c); });
  return s;
}

static ReferenceFile parse_file_entry(const nlohmann::json& e) {
  ReferenceFile r;
  r.file = e.at("file").get<std::string>();
  r.rows = e.at("rows").get<int>();
  r.columns = e.at("columns").get<std::vector<std::string>>();
  r.chemistry = e.at("chemistry").get<std::string>();
  r.parameter_set = e.value("parameter_set", "");
  r.capacity_ah = e.at("capacity_ah").get<double>();
  r.trace = e.value("trace", "");
  r.model = e.value("model", "");
  if (e.contains("c_rate")) r.c_rate = e.at("c_rate").get<double>();
  r.thermal = e.value("thermal", "");
  r.description = e.value("description", "");
  // "nmc_cc_1C_iso.csv" -> "cc_1C_iso"
  const std::string prefix = change_case(r.chemistry, false) + "_";
  std::string stem = r.file.size() > 4 ? r.file.substr(0, r.file.size() - 4) : r.file;
  r.name = stem.compare(0, prefix.size(), prefix) == 0 ? stem.substr(prefix.size()) : stem;
  return r;
}

ReferenceManifest load_reference_manifest() {
  const std::string path = data_path("reference/manifest.json");
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open reference manifest " + path);
  ReferenceManifest m;
  try {
    const nlohmann::json j = nlohmann::json::parse(f);
    m.t_init_k = j.at("t_init_k").get<double>();
    for (const auto& [chem, c] : j.at("cutoffs_v").items())
      m.cutoffs_v[chem] = {c.at("v_min").get<double>(), c.at("v_max").get<double>()};
    const auto& b = j.at("benchmark_conditions");
    m.benchmark_duration_s = b.at("duration").get<double>();
    m.benchmark_initial_soc_guess_pct = b.at("initial_soc_guess").get<double>();
    m.benchmark_voltage_noise_v = b.at("voltage_noise").get<double>();
    m.benchmark_current_noise_frac = b.at("current_noise").get<double>();
    m.benchmark_current_offset_frac = b.at("current_offset").get<double>();
    for (const auto& [chem, per] : j.at("benchmark_rmse_after_10min_pct").items())
      for (const auto& [method, value] : per.items()) m.benchmark_rmse_after_10min_pct[chem][method] = value.get<double>();
    for (const auto& e : j.at("files")) m.files.push_back(parse_file_entry(e));
    if (j.contains("ecm_files"))
      for (const auto& e : j.at("ecm_files")) m.ecm_files.push_back(parse_file_entry(e));
  } catch (const nlohmann::json::exception& e) {
    throw std::runtime_error("bad reference manifest " + path + ": " + e.what());
  }
  return m;
}

std::vector<std::string> reference_trace_names(const std::string& chemistry) {
  const std::string up = change_case(chemistry, true);
  std::vector<std::string> names;
  for (const auto& e : load_reference_manifest().files)
    if (e.chemistry == up) names.push_back(e.name);
  return names;
}

ReferenceTrace load_reference_trace(const std::string& chemistry, const std::string& name) {
  const std::string up = change_case(chemistry, true);
  const ReferenceManifest m = load_reference_manifest();
  for (const auto* list : {&m.files, &m.ecm_files})
    for (const auto& e : *list)
      if (e.chemistry == up && e.name == name) return load_reference_trace(e);
  throw std::invalid_argument("the manifest lists no trace '" + name + "' for chemistry '" + chemistry + "'");
}

static std::vector<double>* column_of(ReferenceTrace& t, const std::string& name) {
  if (name == "t_s") return &t.t_s;
  if (name == "current_a") return &t.current_a;
  if (name == "voltage_v") return &t.voltage_v;
  if (name == "soc_pct") return &t.soc_pct;
  if (name == "temperature_k") return &t.temperature_k;
  if (name == "meas_current_a") return &t.meas_current_a;
  if (name == "meas_voltage_v") return &t.meas_voltage_v;
  if (name == "est_cc_pct") return &t.est_cc_pct;
  if (name == "est_ekf_pct") return &t.est_ekf_pct;
  if (name == "est_aekf_pct") return &t.est_aekf_pct;
  return nullptr;
}

static std::vector<std::string> split_commas(const std::string& line) {
  std::vector<std::string> out;
  std::size_t start = 0;
  for (;;) {
    const std::size_t comma = line.find(',', start);
    if (comma == std::string::npos) {
      out.push_back(line.substr(start));
      return out;
    }
    out.push_back(line.substr(start, comma - start));
    start = comma + 1;
  }
}

ReferenceTrace load_reference_trace(const ReferenceFile& entry) {
  const std::string path = data_path("reference/" + entry.file);
  std::ifstream f(path);
  if (!f) throw std::runtime_error("reference trace missing: cannot open " + path);
  ReferenceTrace t;
  t.info = entry;
  std::string line;
  if (!std::getline(f, line)) throw std::runtime_error("reference trace " + path + " is empty");
  while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
  const std::vector<std::string> header = split_commas(line);
  if (header != entry.columns) throw std::runtime_error("reference trace " + path + ": columns differ from the manifest");
  std::vector<std::vector<double>*> cols;
  for (const auto& name : header) {
    std::vector<double>* c = column_of(t, name);
    if (!c) throw std::runtime_error("reference trace " + path + ": unknown column '" + name + "'");
    cols.push_back(c);
  }
  int rows = 0;
  while (std::getline(f, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (line.empty()) continue;
    const std::vector<std::string> cells = split_commas(line);
    if (cells.size() != cols.size())
      throw std::runtime_error("reference trace " + path + ": row " + std::to_string(rows + 1) + " has " +
                               std::to_string(cells.size()) + " cells, expected " + std::to_string(cols.size()));
    for (std::size_t i = 0; i < cells.size(); ++i) {
      char* end = nullptr;
      const double v = std::strtod(cells[i].c_str(), &end);
      if (cells[i].empty() || *end != '\0')
        throw std::runtime_error("reference trace " + path + ": bad number '" + cells[i] + "' in row " +
                                 std::to_string(rows + 1));
      cols[i]->push_back(v);
    }
    ++rows;
  }
  if (rows != entry.rows)
    throw std::runtime_error("reference trace " + path + ": " + std::to_string(rows) + " rows, the manifest says " +
                             std::to_string(entry.rows));
  return t;
}

}  // namespace gaia
