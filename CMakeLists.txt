cmake_minimum_required(VERSION 3.24)
cmake_policy(SET CMP0091 NEW)
project(PatchRibbon VERSION 0.5.0 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This milestone builds the Windows WASAPI adapter.")
endif()

# Match Qt's shared CRT and deploy the redistributable libraries app-local.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Svg)

add_library(patch-ribbon-wasapi STATIC
  src/wasapi.cpp
  src/route.cpp
  src/engine.cpp
  src/cable_manager.cpp)
target_compile_features(patch-ribbon-wasapi PUBLIC cxx_std_20)
target_compile_definitions(patch-ribbon-wasapi PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(patch-ribbon-wasapi PUBLIC src)
target_link_libraries(patch-ribbon-wasapi PUBLIC
  ole32 mmdevapi uuid avrt version shell32 setupapi cfgmgr32 wintrust crypt32 newdev advapi32)

add_executable(patch-ribbon src/main.cpp)
target_link_libraries(patch-ribbon PRIVATE patch-ribbon-wasapi)

add_executable(patch-ribbon-cable src/cable_cli.cpp)
target_link_libraries(patch-ribbon-cable PRIVATE patch-ribbon-wasapi)

add_library(patch-ribbon-ui STATIC
  native/Controls.cpp
  native/Desk.cpp
  native/Meter.cpp
  native/Routing.cpp
  native/Matrix.cpp
  native/Rail.cpp
  native/Dialogs.cpp
  native/Cables.cpp)
target_include_directories(patch-ribbon-ui PUBLIC native)
target_compile_features(patch-ribbon-ui PUBLIC cxx_std_20)
target_compile_definitions(patch-ribbon-ui PUBLIC QT_NO_KEYWORDS)
target_link_libraries(patch-ribbon-ui PUBLIC Qt6::Widgets Qt6::Svg)

add_executable(patch-ribbon-desktop WIN32 src/window.cpp src/patch-ribbon.rc native/resources.qrc)
set_target_properties(patch-ribbon-desktop PROPERTIES OUTPUT_NAME PatchRibbon AUTORCC ON)
target_link_libraries(patch-ribbon-desktop PRIVATE patch-ribbon-wasapi patch-ribbon-ui dwmapi)
add_custom_command(TARGET patch-ribbon-desktop POST_BUILD
  COMMAND "$<TARGET_FILE_DIR:Qt6::Core>/windeployqt.exe" --no-translations --no-compiler-runtime
          --no-opengl-sw --no-system-d3d-compiler --no-system-dxc-compiler
          "$<TARGET_FILE:patch-ribbon-desktop>" VERBATIM)

if(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
  foreach(target patch-ribbon-desktop patch-ribbon patch-ribbon-cable)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} "$<TARGET_FILE_DIR:${target}>"
      VERBATIM)
  endforeach()
endif()

add_executable(patch-ribbon-ui-test EXCLUDE_FROM_ALL tests/native.cpp native/resources.qrc)
set_target_properties(patch-ribbon-ui-test PROPERTIES AUTORCC ON)
target_link_libraries(patch-ribbon-ui-test PRIVATE patch-ribbon-ui)

add_executable(patch-ribbon-signal tests/signal.cpp)
target_link_libraries(patch-ribbon-signal PRIVATE patch-ribbon-wasapi)

add_executable(patch-ribbon-unit tests/unit.cpp)
target_link_libraries(patch-ribbon-unit PRIVATE patch-ribbon-wasapi)

add_executable(patch-ribbon-cable-ring-test tests/cable_ring_test.cpp)
target_include_directories(patch-ribbon-cable-ring-test PRIVATE drivers/windows/PatchRibbonCable)
target_link_libraries(patch-ribbon-cable-ring-test PRIVATE patch-ribbon-wasapi)

add_executable(patch-ribbon-benchmark EXCLUDE_FROM_ALL tests/benchmark.cpp)
target_link_libraries(patch-ribbon-benchmark PRIVATE patch-ribbon-wasapi)

set(PATCH_RIBBON_BASELINE_DIR "" CACHE PATH "Optional directory containing dsp-baseline.hpp for parity testing")
if(PATCH_RIBBON_BASELINE_DIR)
  add_executable(patch-ribbon-parity EXCLUDE_FROM_ALL tests/dsp-parity.cpp)
  target_compile_features(patch-ribbon-parity PRIVATE cxx_std_20)
  target_include_directories(patch-ribbon-parity PRIVATE src "${PATCH_RIBBON_BASELINE_DIR}")
endif()

if(MSVC)
  target_compile_options(patch-ribbon-ui PRIVATE /W4 /permissive- /utf-8 /MP)
  target_compile_options(patch-ribbon-ui-test PRIVATE /utf-8 /permissive-)
  foreach(target
      patch-ribbon-wasapi
      patch-ribbon
      patch-ribbon-cable
      patch-ribbon-desktop
      patch-ribbon-signal
      patch-ribbon-unit
      patch-ribbon-cable-ring-test)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
  endforeach()
endif()
