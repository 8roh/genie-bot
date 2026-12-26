cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
project(genie VERSION 0.1.0)

option(GENIE_SELFTEST "Build the in-game self test (run with --geode:genie.bot.selftest=<level id>)" OFF)

add_library(${PROJECT_NAME} SHARED src/engine.cpp src/macro_io.cpp src/render.cpp src/ui.cpp)
if (GENIE_SELFTEST)
    target_sources(${PROJECT_NAME} PRIVATE tests/ingame_test.cpp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE GENIE_SELFTEST)
endif()

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set")
endif()
add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

setup_geode_mod(${PROJECT_NAME})
