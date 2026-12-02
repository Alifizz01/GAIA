// CSV and JSON export of simulation data (port of gaia/data_logger.py).
// Number text differs from Python's repr (shortest round-trip digits, "1" for 1.0); the values parse back to the
// same doubles. The CSV rows end with "\r\n", as the Python csv module writes them.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "gaia/battery_pack.hpp"

namespace gaia {

// The data dict of log(): an unset key falls back to these defaults.
struct LogData {
  double time = 0.0;           // s
  double voltage = 0.0;        // V
  double current = 0.0;        // A
  double soc = 0.0;            // %
  double soh = 100.0;          // %
  double temperature = 298.15; // K
  double power = 0.0;          // W
  double energy = 0.0;         // Wh
};

// One logged row (the Python dict with the keys of fieldnames).
struct LogEntry {
  double timestamp = 0.0;  // s since the Unix epoch
  double time = 0.0;
  double voltage = 0.0;
  double current = 0.0;
  double soc = 0.0;
  double soh = 100.0;
  double temperature = 298.15;
  double power = 0.0;
  double energy = 0.0;
};

class DataLogger {
 public:
  // log_format "csv" or "json" (any case). Creates the directory and a timestamped file
  // bms_simulation_<YYYYmmdd_HHMMSS>.<log_format>; a CSV file gets its header row at once.
  DataLogger(const std::string& log_directory = "logs", const std::string& log_format = "csv");

  // timestamp unset: the current wall clock time. Writes to the file immediately.
  void log(const LogData& data, std::optional<double> timestamp = std::nullopt);
  void log_batch(const std::vector<LogData>& data_list);
  void log_pack_data(const PackStatistics& pack_statistics, double time);
  std::vector<LogEntry> get_log_data() const { return log_data; }
  // filename unset: the log file name with its extension replaced by .csv / .json
  void export_to_csv(const std::optional<std::string>& filename = std::nullopt) const;
  void export_to_json(const std::optional<std::string>& filename = std::nullopt) const;
  void clear();
  void close();

  std::string log_directory;
  std::string log_format;  // lower case
  std::string log_filename;
  std::vector<LogEntry> log_data;
  std::vector<std::string> fieldnames;

 private:
  std::string log_extension_;  // log_format as the caller wrote it (used in the file name)
  void _initialize_csv_file() const;
  void _write_csv_row(const LogEntry& row) const;
  void _write_json_data() const;
};

}  // namespace gaia
