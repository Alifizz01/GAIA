# GAIA Studio: the Qt 6 desktop program on top of gaia_sim. Built from the top-level CMakeLists
# (option GAIA_BUILD_APP). The version is the project version of the top level.
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets Svg)

# Windows: the .rc file puts app_icon.ico into the exe (Explorer, taskbar).
set(GAIA_WIN_RC "")
if(WIN32)
  enable_language(RC)
  set(GAIA_WIN_RC resources/app.rc)
  set_source_files_properties(resources/app.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/app_icon.ico")
endif()

add_executable(gaia_studio WIN32
  src/main.cpp
  src/theme.cpp
  src/mainwindow.cpp
  src/toolstrip.cpp
  src/blockcanvas.cpp
  src/propertyinspector.cpp
  src/plotwidget.cpp
  src/scopewidget.cpp
  src/diagnosticviewer.cpp
  src/paths.cpp
  src/loadprofile.cpp
  src/packcontroller.cpp
  src/systemview.cpp
  src/packtable.cpp
  src/celllabpage.cpp
  src/soclabpage.cpp
  src/nodeparams.cpp
  src/studio.cpp
  src/script.cpp
  src/selftest.cpp
  resources/resources.qrc
  ${GAIA_WIN_RC})

target_link_libraries(gaia_studio PRIVATE gaia_sim Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg)
target_compile_definitions(gaia_studio PRIVATE GAIA_STUDIO_VERSION="${PROJECT_VERSION}")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(gaia_studio PRIVATE -Wall -Wextra)
endif()

# Self-test: no window, offscreen Qt platform. Registered here; the top level calls enable_testing()
# after this directory, which is harmless to repeat.
if(GAIA_BUILD_TESTS)
  enable_testing()
  add_test(NAME app_selftest COMMAND gaia_studio --selftest)
  set_tests_properties(app_selftest PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "app")
endif()
