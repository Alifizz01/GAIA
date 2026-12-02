// Where the data files (ocv_nmc.csv, ocv_lfp.csv, ocv_nca.csv, battery_specs.json) are read from.
#pragma once

#include <string>

namespace gaia {

// Order of precedence: set_data_dir(path) if it was called with a non-empty path, then the
// environment variable GAIA_DATA_DIR, then the repo's top-level data folder (compile definition
// GAIA_DEFAULT_DATA_DIR set by CMake).
std::string data_dir();

// An empty string removes the explicit setting again.
// Call it before the first ocv_curve(): like Python's lru_cache, ocv_curve() keeps every table it has read.
void set_data_dir(const std::string& path);

// data_dir() + "/" + file
std::string data_path(const std::string& file);

}  // namespace gaia
