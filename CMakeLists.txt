cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if ("${CMAKE_SYSTEM_NAME}" STREQUAL "iOS" OR IOS)
    set(IOS TRUE)
    set(CMAKE_OSX_ARCHITECTURES "arm64")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0")
    add_definitions(-DGLES_SILENCE_DEPRECATION)
elseif (APPLE)
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
endif()
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(GDPP VERSION 0.1.0 LANGUAGES CXX)

if (DEFINED ENV{GEODE_SDK})
    set(GDPP_BUILD_MOD_DEFAULT ON)
    set(GDPP_BUILD_TESTS_DEFAULT OFF)
else()
    set(GDPP_BUILD_MOD_DEFAULT OFF)
    set(GDPP_BUILD_TESTS_DEFAULT ON)
endif()

option(GDPP_BUILD_MOD "Build the Geode mod shared library" ${GDPP_BUILD_MOD_DEFAULT})
option(GDPP_BUILD_TESTS "Build native C++23 unit tests for gdpp_core" ${GDPP_BUILD_TESTS_DEFAULT})

# Pure C++23 core library (no Geode/Cocos dependencies)
file(GLOB_RECURSE GDPP_CORE_SOURCES CONFIGURE_DEPENDS src/core/*.cpp)
add_library(gdpp_core STATIC ${GDPP_CORE_SOURCES})
target_include_directories(gdpp_core PUBLIC src)
set_target_properties(gdpp_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

find_package(ZLIB QUIET)
if (ZLIB_FOUND)
    message(STATUS "Found ZLIB: enabling gzip/zlib m_levelString decompression in gdpp_core")
    target_link_libraries(gdpp_core PUBLIC ZLIB::ZLIB)
    target_compile_definitions(gdpp_core PUBLIC GDPP_HAS_ZLIB=1)
else()
    message(STATUS "ZLIB not found: gdpp_core will rely on parseDecompressed() fallback")
endif()

if (MSVC)
    target_compile_options(gdpp_core PRIVATE /W4)
else()
    target_compile_options(gdpp_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Geode mod target
if (GDPP_BUILD_MOD)
    if (NOT DEFINED ENV{GEODE_SDK})
        message(FATAL_ERROR "Unable to find Geode SDK! Define GEODE_SDK or set -DGDPP_BUILD_MOD=OFF.")
    endif()
    message(STATUS "Found Geode SDK: $ENV{GEODE_SDK}")
    add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

    add_library(${PROJECT_NAME} SHARED
        src/main.cpp
        src/bridge/EclipseBridge.cpp
        src/hooks/SafeNoclip.cpp
        src/hooks/LevelInfoHook.cpp
        src/hooks/MenuHook.cpp
        src/net/ArgonAuth.cpp
        src/net/SupabaseClient.cpp
        src/solver/InEngineSolver.cpp
        src/solver/ScanOverlayLayer.cpp
        src/ui/DifficultyGraphNode.cpp
        src/ui/LevelAnalysisPopup.cpp
        src/ui/TrajectoryCanvasNode.cpp
        src/ui/ClickEditorPopup.cpp
        src/ui/PPHudLayer.cpp
        src/ui/RunResultsPopup.cpp
        src/ui/LeaderboardPopup.cpp
        src/ui/PlayerProfilePopup.cpp
    )

    target_include_directories(${PROJECT_NAME} PRIVATE src)

    # .gdr2 binary replay export/import (matching eclipse_ulyx's libGDR format)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    CPMAddPackage("gh:prevter/msgpack-for-matjson#12edd5a")
    CPMAddPackage("gh:maxnut/GDR-converter#71104a9")

    target_link_libraries(${PROJECT_NAME} gdpp_core GDRconverter libGDR)

    setup_geode_mod(${PROJECT_NAME})

    file(GLOB_RECURSE GDPP_ARGON_HEADERS "${CMAKE_CURRENT_BINARY_DIR}/geode-deps/dankmeme.argon/*.hpp")
    if (GDPP_ARGON_HEADERS)
        message(STATUS "GD-PP found Argon API headers: ${GDPP_ARGON_HEADERS}")
    else()
        message(STATUS "GD-PP did not find Argon headers in ${CMAKE_CURRENT_BINARY_DIR}/geode-deps/dankmeme.argon")
    endif()
endif()

# Native unit tests (runs without Geode SDK or Geometry Dash)
if (GDPP_BUILD_TESTS)
    enable_testing()
    add_executable(gdpp_tests
        tests/test_main.cpp
        tests/test_phase1_session.cpp
        tests/test_phase2_physics_solver.cpp
        tests/test_phase3_strain.cpp
        tests/test_phase4_pp.cpp
        tests/test_phase5_ranking.cpp
        tests/test_phase6_in_engine_pipeline.cpp
    )
    target_include_directories(gdpp_tests PRIVATE src tests)
    target_link_libraries(gdpp_tests PRIVATE gdpp_core)
    if (MSVC)
        target_compile_options(gdpp_tests PRIVATE /W4)
    else()
        target_compile_options(gdpp_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gdpp_unit_tests COMMAND gdpp_tests)
endif()
