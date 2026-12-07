cmake_minimum_required(VERSION 3.24)
project(FreeRoute VERSION 0.2.0 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This milestone builds the Windows WASAPI adapter.")
endif()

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

add_library(free-route-wasapi STATIC src/wasapi.cpp src/route.cpp src/engine.cpp)
target_compile_features(free-route-wasapi PUBLIC cxx_std_20)
target_compile_definitions(free-route-wasapi PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(free-route-wasapi PUBLIC src)
target_link_libraries(free-route-wasapi PUBLIC ole32 mmdevapi uuid avrt version gdiplus shell32)

add_executable(free-route src/main.cpp)
target_link_libraries(free-route PRIVATE free-route-wasapi)

add_executable(free-route-desktop WIN32 src/window.cpp)
set_target_properties(free-route-desktop PROPERTIES OUTPUT_NAME FreeRoute)
target_include_directories(free-route-desktop PRIVATE "${WEBVIEW2_SDK_DIR}/include")
target_link_libraries(free-route-desktop PRIVATE
  free-route-wasapi
  "${WEBVIEW2_SDK_DIR}/x64/WebView2LoaderStatic.lib"
  dwmapi
  shlwapi
  gdi32
  user32
  advapi32
)

# Copy built UI assets next to FreeRoute.exe after building
add_custom_command(TARGET free-route-desktop POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:free-route-desktop>/ui"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/ui/dist" "$<TARGET_FILE_DIR:free-route-desktop>/ui"
  COMMENT "Copying built Free Route UI assets alongside FreeRoute.exe"
)

add_executable(free-route-signal tests/signal.cpp)
target_link_libraries(free-route-signal PRIVATE free-route-wasapi)

if(MSVC)
  foreach(target free-route-wasapi free-route free-route-desktop free-route-signal)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
  endforeach()
endif()
