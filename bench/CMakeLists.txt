# ---------------------------------------------------------------------------
# Google Benchmark via FetchContent
# ---------------------------------------------------------------------------
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    benchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG        v1.8.4
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(benchmark)

# The exact optimization flags this build configured, threaded into the
# standalone harnesses so their printed numbers are self-describing. (The Google
# Benchmark binary reports its own build info.)
string(TOUPPER "${CMAKE_BUILD_TYPE}" _lob_build_upper)
set(_lob_bench_flags "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_lob_build_upper}}")
string(STRIP "${_lob_bench_flags}" _lob_bench_flags)

# ---------------------------------------------------------------------------
# Google Benchmark binary: the end-to-end replay benchmark plus the isolated
# hot-operation micro-benchmarks. replay_bench.cpp carries BENCHMARK_MAIN();
# micro_bench.cpp only registers benchmarks, so the two link into one runner.
# ---------------------------------------------------------------------------
add_executable(lob_bench
    replay_bench.cpp
    micro_bench.cpp
)

target_link_libraries(lob_bench
    PRIVATE
        lob::core
        benchmark::benchmark
)

# ---------------------------------------------------------------------------
# Standalone harnesses (no Google Benchmark dependency): a steady_clock-timed
# throughput run and a per-operation latency-distribution run. Both print a
# provenance banner (CPU / compiler / flags) above their numbers.
# ---------------------------------------------------------------------------
add_executable(lob_throughput throughput_bench.cpp)
target_link_libraries(lob_throughput PRIVATE lob::core)
target_compile_definitions(lob_throughput
    PRIVATE LOB_BENCH_FLAGS="${_lob_bench_flags}")

add_executable(lob_latency latency_bench.cpp)
target_link_libraries(lob_latency PRIVATE lob::core)
target_compile_definitions(lob_latency
    PRIVATE LOB_BENCH_FLAGS="${_lob_bench_flags}")

# ---------------------------------------------------------------------------
# Zero-allocation verifier: a global new/delete override counts allocations
# during an armed, steady-state churn region and asserts the book hot path
# allocates nothing. Registered with CTest so a regression that reintroduces
# hidden heap traffic fails the suite.
# ---------------------------------------------------------------------------
add_executable(lob_alloc_check alloc_check.cpp)
target_link_libraries(lob_alloc_check PRIVATE lob::core)
if(LOB_BUILD_TESTS)
    add_test(NAME alloc_check COMMAND lob_alloc_check)
endif()
