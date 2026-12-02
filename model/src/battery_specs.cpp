#include "gaia/battery_specs.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "gaia/data_dir.hpp"

namespace gaia {

BatterySpecs load_battery_specs() {
  const std::string path = data_path("battery_specs.json");
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open " + path);
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(f);
  } catch (const nlohmann::json::exception& e) {
    throw std::runtime_error("bad JSON in " + path + ": " + e.what());
  }
  BatterySpecs out;
  try {
    for (auto it = j.begin(); it != j.end(); ++it) {
      if (it.key() == "default") {
        out.default_chemistry = it.value().get<std::string>();
        continue;
      }
      BatterySpec s;
      const auto& o = it.value();
      s.nominal_voltage = o.at("nominal_voltage").get<double>();
      s.nominal_capacity = o.at("nominal_capacity").get<double>();
      s.internal_resistance = o.at("internal_resistance").get<double>();
      s.charge_efficiency = o.at("charge_efficiency").get<double>();
      s.discharge_efficiency = o.at("discharge_efficiency").get<double>();
      s.c_rate_max = o.at("c_rate_max").get<double>();
      for (auto p = o.at("ocv_lookup").begin(); p != o.at("ocv_lookup").end(); ++p)
        s.ocv_lookup.emplace_back(std::stod(p.key()), p.value().get<double>());
      std::sort(s.ocv_lookup.begin(), s.ocv_lookup.end());
      out.chemistries[it.key()] = std::move(s);
    }
  } catch (const nlohmann::json::exception& e) {
    throw std::runtime_error("bad content in " + path + ": " + e.what());
  }
  return out;
}

}  // namespace gaia
