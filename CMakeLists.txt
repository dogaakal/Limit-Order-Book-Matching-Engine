cmake_minimum_required(VERSION 3.20)

project(lob
    VERSION 0.1.0
    DESCRIPTION "Limit Order Book Matching Engine"
    LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Global settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Honor CMAKE_CXX_STANDARD etc. in FetchContent subprojects.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Put all binaries in predictable locations.
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

option(LOB_BUILD_TESTS  "Build unit tests"                ON)
option(LOB_BUILD_BENCH  "Build benchmarks"               ON)
option(LOB_BUILD_APPS   "Build CLI apps"                 ON)
option(LOB_BUILD_PYTHON "Build the pybind11 `lob` module" OFF)

include(FetchContent)

# ---------------------------------------------------------------------------
# Core library
# ---------------------------------------------------------------------------
add_subdirectory(src)

# ---------------------------------------------------------------------------
# Apps
# ---------------------------------------------------------------------------
if(LOB_BUILD_APPS)
    add_subdirectory(apps)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(LOB_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Benchmarks
# ---------------------------------------------------------------------------
if(LOB_BUILD_BENCH)
    add_subdirectory(bench)
endif()

# ---------------------------------------------------------------------------
# Python bindings (pybind11) — off by default; on for the pip/scikit-build
# packaging build. See bindings/CMakeLists.txt and python/README.md.
# ---------------------------------------------------------------------------
if(LOB_BUILD_PYTHON)
    add_subdirectory(bindings)
endif()
