# One golden test per layer: tests/cpp/test_<layer>.cpp recomputes every number in
# tests/golden/<layer>.json, which tests/golden/dump_<layer>.py wrote from the Python reference.
get_filename_component(GAIA_GOLDEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../golden" ABSOLUTE)

function(gaia_golden_test layer)
  if(TARGET gaia_${layer} AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_${layer}.cpp")
    add_executable(test_${layer} test_${layer}.cpp)
    target_link_libraries(test_${layer} PRIVATE gaia_${layer})
    target_compile_definitions(test_${layer} PRIVATE
      GAIA_GOLDEN_JSON="${GAIA_GOLDEN_DIR}/${layer}.json")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(test_${layer} PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME ${layer}_golden COMMAND test_${layer})
  endif()
endfunction()

gaia_golden_test(model)
gaia_golden_test(sim)

# The cell model, the cell lab and the SOC benchmark are checked against the recorded PyBaMM
# traces and the Python prototype of the cell (data/reference, data/ecm), not against a JSON dump.
if(TARGET gaia_sim AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_cell.cpp")
  add_executable(test_cell test_cell.cpp)
  target_link_libraries(test_cell PRIVATE gaia_sim)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_cell PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME cell_reference COMMAND test_cell)
endif()
