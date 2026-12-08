cmake_minimum_required(VERSION 3.24)
cmake_policy(SET CMP0091 NEW)
project(PatchRibbon VERSION 0.3.0 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This milestone builds the Windows WASAPI adapter.")
endif()

# Statically link the MSVC C/C++ runtime so release executables run on any Windows 11 PC without VC++ redistributables
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Locate Microsoft Edge WebView2 SDK (NuGet cache or custom WEBVIEW2_SDK_DIR)
set(WEBVIEW2_SDK_DIR "" CACHE PATH "Path to Microsoft.Web.WebView2 build/native directory")
if(NOT WEBVIEW2_SDK_DIR)
  file(GLOB _wv2_candidates
    "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*/build/native"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/build/native"
  )
  list(SORT _wv2_candidates ORDER DESCENDING)
  list(LENGTH _wv2_candidates _wv2_count)
  if(_wv2_count GREATER 0)
    list(GET _wv2_candidates 0 WEBVIEW2_SDK_DIR)
  endif()
endif()

if(NOT EXISTS "${WEBVIEW2_SDK_DIR}/include/WebView2.h")
  message(FATAL_ERROR "Microsoft.Web.WebView2 SDK not found. Set WEBVIEW2_SDK_DIR to its build/native folder.")
endif()
message(STATUS "Using WebView2 SDK: ${WEBVIEW2_SDK_DIR}")

add_library(patch-ribbon-wasapi STATIC src/wasapi.cpp src/route.cpp src/engine.cpp)
target_compile_features(patch-ribbon-wasapi PUBLIC cxx_std_20)
target_compile_definitions(patch-ribbon-wasapi PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(patch-ribbon-wasapi PUBLIC src)
target_link_libraries(patch-ribbon-wasapi PUBLIC ole32 mmdevapi uuid avrt version gdiplus shell32)

add_executable(patch-ribbon src/main.cpp)
target_link_libraries(patch-ribbon PRIVATE patch-ribbon-wasapi)

add_executable(patch-ribbon-desktop WIN32 src/window.cpp src/patch-ribbon.rc)
set_target_properties(patch-ribbon-desktop PROPERTIES OUTPUT_NAME PatchRibbon)
target_include_directories(patch-ribbon-desktop PRIVATE "${WEBVIEW2_SDK_DIR}/include")
target_link_libraries(patch-ribbon-desktop PRIVATE
  patch-ribbon-wasapi
  "${WEBVIEW2_SDK_DIR}/x64/WebView2LoaderStatic.lib"
  dwmapi
  shlwapi
  gdi32
  user32
  advapi32
)

# Copy built UI assets next to PatchRibbon.exe after building (clean first so stale Vite hashes never accumulate)
add_custom_command(TARGET patch-ribbon-desktop POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E remove_directory "$<TARGET_FILE_DIR:patch-ribbon-desktop>/ui"
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:patch-ribbon-desktop>/ui"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/ui/dist" "$<TARGET_FILE_DIR:patch-ribbon-desktop>/ui"
  COMMENT "Copying clean Patch Ribbon UI assets alongside PatchRibbon.exe"
)

add_executable(patch-ribbon-signal tests/signal.cpp)
target_link_libraries(patch-ribbon-signal PRIVATE patch-ribbon-wasapi)

add_executable(patch-ribbon-unit tests/unit.cpp)
target_link_libraries(patch-ribbon-unit PRIVATE patch-ribbon-wasapi)

if(MSVC)
  foreach(target patch-ribbon-wasapi patch-ribbon patch-ribbon-desktop patch-ribbon-signal patch-ribbon-unit)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
  endforeach()
endif()
