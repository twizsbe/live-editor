cmake_minimum_required(VERSION 3.22)
project(obs-timeline VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
option(BUILD_TESTS "Build the tests" OFF)

find_package(libobs REQUIRED)
find_package(Threads REQUIRED)
if(WIN32)
  # OBS's prebuilt FFmpeg comes without package files.
  find_path(FFMPEG_INCLUDE libavcodec/avcodec.h REQUIRED)
  add_library(ffmpeg INTERFACE)
  target_include_directories(ffmpeg INTERFACE "${FFMPEG_INCLUDE}")
  foreach(lib avcodec avformat avutil swscale swresample)
    find_library(FFMPEG_${lib} ${lib} REQUIRED)
    target_link_libraries(ffmpeg INTERFACE "${FFMPEG_${lib}}")
  endforeach()
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil libswscale libswresample)
  add_library(ffmpeg ALIAS PkgConfig::FFMPEG)
endif()

if(MSVC)
  add_compile_options(/W3 /utf-8)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)
endif()

# Everything except the module entry point, so the tests can link it.
add_library(timeline-core STATIC src/clips.cpp src/edl.cpp src/live-sound.cpp src/music.cpp src/previews.cpp src/review.cpp src/track.cpp src/video-file.cpp
  src/clip-saver.cpp src/engine.cpp)
target_include_directories(timeline-core PUBLIC src)
target_link_libraries(timeline-core PUBLIC OBS::libobs ffmpeg Threads::Threads)

find_package(obs-frontend-api REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_library(obs-timeline MODULE src/plugin.cpp src/dock.cpp src/dock.hpp
  src/timeline-view.cpp src/timeline-view.hpp src/widgets.cpp src/widgets.hpp)
target_link_libraries(obs-timeline PRIVATE timeline-core OBS::obs-frontend-api Qt6::Widgets)
set_target_properties(obs-timeline PROPERTIES PREFIX "" AUTOMOC ON)

# The folder OBS 33 expects: obs-timeline/{obs-timeline.dll,data/}
install(TARGETS obs-timeline LIBRARY DESTINATION obs-timeline RUNTIME DESTINATION obs-timeline)
install(DIRECTORY data DESTINATION obs-timeline)

if(BUILD_TESTS)
  enable_testing()
  add_executable(unit-tests tests/unit.cpp src/edl.cpp)
  target_include_directories(unit-tests PRIVATE src)
  target_link_libraries(unit-tests PRIVATE Threads::Threads)
  add_test(NAME unit COMMAND unit-tests)

  # Runs the real thing inside headless OBS. Needs a display (xvfb-run).
  add_executable(obs-test tests/obs-test.cpp)
  target_link_libraries(obs-test PRIVATE timeline-core)
  if(NOT WIN32)
    find_package(X11 REQUIRED)
    target_link_libraries(obs-test PRIVATE X11::X11)
  endif()
endif()
