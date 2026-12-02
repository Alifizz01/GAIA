cmake_minimum_required(VERSION 3.16)
project(gaia VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Layers, each one a static library that only links the layers above it in this list:
#   model   OCV tables, cell, pack, SOC estimators, protection, balancing, BMS controller   (gaia_model)
#   sim     simulation engine, charge and discharge control, SOC benchmark, cell lab        (gaia_sim)
#   app     GAIA Studio, the Qt 6 desktop program                                           (gaia_studio)
option(GAIA_BUILD_SIM "Build the sim layer" ON)
option(GAIA_BUILD_APP "Build GAIA Studio (needs Qt 6)" ON)
option(GAIA_BUILD_TESTS "Build the C++ tests" ON)

add_subdirectory(model)
foreach(layer sim app)
  string(TOUPPER ${layer} LAYER)
  if(GAIA_BUILD_${LAYER} AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${layer}/CMakeLists.txt")
    add_subdirectory(${layer})
  endif()
endforeach()

if(GAIA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests/cpp)
endif()
