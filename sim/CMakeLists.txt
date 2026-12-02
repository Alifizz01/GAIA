# gaia_sim: simulation engine (stepped in simulated time by the caller), data logger, and PackSession,
# the typed form of the pack functions of gaia/api.py that the desktop app calls.
# C++ port of the PyBaMM-free part of the Python package.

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

add_library(gaia_sim STATIC
  src/data_logger.cpp
  src/simulation_engine.cpp
  src/api.cpp
  src/cell_lab.cpp
  src/soc_benchmark.cpp)

target_include_directories(gaia_sim PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(gaia_sim PUBLIC cxx_std_17)
target_link_libraries(gaia_sim PUBLIC gaia_model)
target_link_libraries(gaia_sim PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(gaia_sim PRIVATE GAIA_VERSION="${PROJECT_VERSION}")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(gaia_sim PRIVATE -Wall -Wextra)
endif()
