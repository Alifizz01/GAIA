#pragma once

namespace paths {
// Before anything is loaded: a folder `data` next to the exe wins over GAIA_DATA_DIR and the compiled-in repo
// folder (gaia::data_dir() keeps that order: set_data_dir, then GAIA_DATA_DIR, then the repo's data folder).
void init();
}  // namespace paths
