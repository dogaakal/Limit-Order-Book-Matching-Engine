# ---------------------------------------------------------------------------
# Python bindings (pybind11) — builds the `lob` extension module.
#
# This target is OFF by default (see LOB_BUILD_PYTHON in the top-level
# CMakeLists): a normal C++ build of the engine, tests and benchmarks never
# touches Python or pybind11. It is turned ON by the Python packaging build
# (pyproject.toml / scikit-build-core) and can be turned on manually for a
# PYTHONPATH-style workflow — see python/README.md.
# ---------------------------------------------------------------------------

# pybind11 via FetchContent, mirroring how the tests fetch Catch2.
FetchContent_Declare(
    pybind11
    GIT_REPOSITORY https://github.com/pybind/pybind11.git
    GIT_TAG        v2.13.6
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(pybind11)

# The core is a STATIC library; linking it into a shared extension module
# requires position-independent code (a no-op where it is already the default,
# e.g. macOS, but necessary on Linux).
set_property(TARGET lob_core PROPERTY POSITION_INDEPENDENT_CODE ON)

pybind11_add_module(lob MODULE lob_bindings.cpp)
target_link_libraries(lob PRIVATE lob::core)

# Install the module at the wheel root so `pip install .` (scikit-build-core)
# yields `import lob`. Harmless for a plain CMake build that never installs.
install(TARGETS lob LIBRARY DESTINATION .)
