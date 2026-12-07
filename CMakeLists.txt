cmake_minimum_required(VERSION 3.24)
project(FreeRoute VERSION 0.1.0 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This milestone builds the Windows WASAPI adapter.")
endif()

add_library(free-route-wasapi STATIC src/wasapi.cpp src/route.cpp)
target_compile_features(free-route-wasapi PUBLIC cxx_std_20)
target_compile_definitions(free-route-wasapi PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(free-route-wasapi PUBLIC src)
target_link_libraries(free-route-wasapi PUBLIC ole32 mmdevapi uuid)

add_executable(free-route src/main.cpp)
target_link_libraries(free-route PRIVATE free-route-wasapi)

add_executable(free-route-desktop WIN32 src/window.cpp)
set_target_properties(free-route-desktop PROPERTIES OUTPUT_NAME FreeRoute)
target_link_libraries(free-route-desktop PRIVATE free-route-wasapi comctl32)

add_executable(free-route-signal tests/signal.cpp)
target_link_libraries(free-route-signal PRIVATE free-route-wasapi)

if(MSVC)
  foreach(target free-route-wasapi free-route free-route-desktop free-route-signal)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
  endforeach()
endif()
