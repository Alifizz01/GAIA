# gaia_model: OCV tables, cell state, pack, SOC estimators, protection, balancing, fault
# injection, charge and discharge profiles, the simulated hardware and the BMS controller.
# C++ port of the PyBaMM-free part of the Python package (gaia/*.py).

# nlohmann/json: installed copy first, FetchContent fallback.
if(NOT TARGET nlohmann_json::nlohmann_json)
  find_package(nlohmann_json QUIET)
endif()
if(NOT TARGET nlohmann_json::nlohmann_json)
  include(FetchContent)
  FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json
    GIT_TAG v3.11.3)
  FetchContent_MakeAvailable(nlohmann_json)
endif()

add_library(gaia_model STATIC
  src/data_dir.cpp
  src/ocv.cpp
  src/ecm_cell.cpp
  src/reference_data.cpp
  src/battery_specs.cpp
  src/battery_pack.cpp
  src/soc_estimation.cpp
  src/protection_system.cpp
  src/battery_balancing.cpp
  src/fault_injection.cpp
  src/charging_discharging_simulation.cpp
  src/hardware_interface.cpp
  src/bms_controller.cpp)

target_include_directories(gaia_model PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(gaia_model PUBLIC cxx_std_17)
target_link_libraries(gaia_model PUBLIC nlohmann_json::nlohmann_json)

# Where the OCV tables and battery_specs.json live when neither set_data_dir() nor
# the environment variable GAIA_DATA_DIR says otherwise: the repo's top-level data folder.
get_filename_component(GAIA_DEFAULT_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../data" ABSOLUTE)
target_compile_definitions(gaia_model PRIVATE GAIA_DEFAULT_DATA_DIR="${GAIA_DEFAULT_DATA_DIR}")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(gaia_model PRIVATE -Wall -Wextra)
endif()
