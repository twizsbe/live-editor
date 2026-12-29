cmake_minimum_required(VERSION 3.22)
project(obs-timeline VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
option(BUILD_TESTS "Build the tests" OFF)

find_package(libobs REQUIRED)
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil libswscale libswresample)

if(MSVC)
  add_compile_options(/W3 /utf-8)
else()
  add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)
endif()

# Everything except the module entry point, so the tests can link it.
add_library(timeline-core STATIC src/edl.cpp src/music.cpp src/track.cpp src/engine.cpp)
target_include_directories(timeline-core PUBLIC src)
target_link_libraries(timeline-core PUBLIC OBS::libobs PkgConfig::FFMPEG Threads::Threads)

add_library(obs-timeline MODULE src/plugin.cpp)
target_link_libraries(obs-timeline PRIVATE timeline-core)
set_target_properties(obs-timeline PROPERTIES PREFIX "")

if(BUILD_TESTS)
  enable_testing()
  add_executable(unit-tests tests/unit.cpp src/edl.cpp)
  target_include_directories(unit-tests PRIVATE src)
  target_link_libraries(unit-tests PRIVATE Threads::Threads)
  add_test(NAME unit COMMAND unit-tests)

  # Runs the real thing inside headless OBS. Needs a display (xvfb-run).
  add_executable(obs-test tests/obs-test.cpp src/plugin.cpp)
  find_package(X11 REQUIRED)
  target_link_libraries(obs-test PRIVATE timeline-core X11::X11)
endif()
