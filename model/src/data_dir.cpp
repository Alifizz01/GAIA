#include "gaia/data_dir.hpp"

#include <cstdlib>

#ifndef GAIA_DEFAULT_DATA_DIR
#define GAIA_DEFAULT_DATA_DIR "data"
#endif

namespace gaia {

static std::string& explicit_dir() {
  static std::string dir;
  return dir;
}

std::string data_dir() {
  if (!explicit_dir().empty()) return explicit_dir();
  if (const char* env = std::getenv("GAIA_DATA_DIR"); env != nullptr && *env != '\0') return env;
  return GAIA_DEFAULT_DATA_DIR;
}

void set_data_dir(const std::string& path) { explicit_dir() = path; }

std::string data_path(const std::string& file) { return data_dir() + "/" + file; }

}  // namespace gaia
