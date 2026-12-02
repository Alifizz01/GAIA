#include "gaia/data_logger.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "gaia/bms_controller.hpp"  // wall_clock_seconds

namespace gaia {

namespace {

std::string num(double v) {
  char buf[64];
  const auto res = std::to_chars(buf, buf + sizeof buf, v);
  return std::string(buf, res.ptr);
}

std::string csv_line(const LogEntry& e) {
  return num(e.timestamp) + "," + num(e.time) + "," + num(e.voltage) + "," + num(e.current) + "," + num(e.soc) +
         "," + num(e.soh) + "," + num(e.temperature) + "," + num(e.power) + "," + num(e.energy) + "\r\n";
}

void write_text(const std::string& path, const std::string& text, bool append) {
  std::ofstream f(path, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
  if (!f) throw std::runtime_error("cannot write " + path);
  f << text;
}

nlohmann::ordered_json entry_json(const LogEntry& e) {
  nlohmann::ordered_json j;
  j["timestamp"] = e.timestamp;
  j["time"] = e.time;
  j["voltage"] = e.voltage;
  j["current"] = e.current;
  j["soc"] = e.soc;
  j["soh"] = e.soh;
  j["temperature"] = e.temperature;
  j["power"] = e.power;
  j["energy"] = e.energy;
  return j;
}

std::string csv_header() { return "timestamp,time,voltage,current,soc,soh,temperature,power,energy\r\n"; }

}  // namespace

DataLogger::DataLogger(const std::string& log_directory_, const std::string& log_format_)
    : log_directory(log_directory_), log_format(log_format_), log_extension_(log_format_) {
  std::transform(log_format.begin(), log_format.end(), log_format.begin(), [](unsigned char c) { return std::tolower(c); });
  std::filesystem::create_directories(log_directory);

  // Create timestamped log file
  const std::time_t now = std::time(nullptr);
  char stamp[32];
  std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", std::localtime(&now));
  log_filename = (std::filesystem::path(log_directory) / (std::string("bms_simulation_") + stamp + "." + log_extension_)).string();

  fieldnames = {"timestamp", "time", "voltage", "current", "soc", "soh", "temperature", "power", "energy"};

  // Initialize log file
  if (log_format == "csv") _initialize_csv_file();
}

void DataLogger::_initialize_csv_file() const { write_text(log_filename, csv_header(), false); }

void DataLogger::log(const LogData& data, std::optional<double> timestamp) {
  LogEntry e;
  e.timestamp = timestamp ? *timestamp : wall_clock_seconds();
  e.time = data.time;
  e.voltage = data.voltage;
  e.current = data.current;
  e.soc = data.soc;
  e.soh = data.soh;
  e.temperature = data.temperature;
  e.power = data.power;
  e.energy = data.energy;

  log_data.push_back(e);

  // Write to file immediately
  if (log_format == "csv")
    _write_csv_row(e);
  else if (log_format == "json")
    _write_json_data();
}

void DataLogger::_write_csv_row(const LogEntry& row) const { write_text(log_filename, csv_line(row), true); }

void DataLogger::_write_json_data() const {
  nlohmann::ordered_json arr = nlohmann::ordered_json::array();
  for (const auto& e : log_data) arr.push_back(entry_json(e));
  write_text(log_filename, arr.dump(2), false);
}

void DataLogger::log_batch(const std::vector<LogData>& data_list) {
  for (const auto& d : data_list) log(d);
}

void DataLogger::log_pack_data(const PackStatistics& pack_statistics, double time) {
  LogData d;
  d.time = time;
  d.voltage = pack_statistics.pack_voltage;
  d.current = pack_statistics.pack_current;
  d.soc = pack_statistics.pack_soc;
  d.soh = pack_statistics.pack_soh;
  d.power = pack_statistics.pack_power;
  d.temperature = pack_statistics.imbalance.max_temperature;
  log(d);
}

// str.replace(old, new): every occurrence
static std::string replace_all(std::string s, const std::string& from, const std::string& to) {
  for (std::size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size()))
    s.replace(pos, from.size(), to);
  return s;
}

void DataLogger::export_to_csv(const std::optional<std::string>& filename) const {
  const std::string path = filename ? *filename : replace_all(log_filename, "." + log_format, ".csv");
  std::string text = csv_header();
  for (const auto& e : log_data) text += csv_line(e);
  write_text(path, text, false);
}

void DataLogger::export_to_json(const std::optional<std::string>& filename) const {
  const std::string path = filename ? *filename : replace_all(log_filename, "." + log_format, ".json");
  nlohmann::ordered_json arr = nlohmann::ordered_json::array();
  for (const auto& e : log_data) arr.push_back(entry_json(e));
  write_text(path, arr.dump(2), false);
}

void DataLogger::clear() {
  log_data.clear();
  if (log_format == "csv") _initialize_csv_file();
}

void DataLogger::close() {
  if (log_format == "json") _write_json_data();
}

}  // namespace gaia
