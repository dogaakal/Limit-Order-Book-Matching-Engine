# ---------------------------------------------------------------------------
# Catch2 v3 via FetchContent
# ---------------------------------------------------------------------------
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.6.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(Catch2)

add_executable(lob_tests
    test_smoke.cpp
    test_types.cpp
    test_order_book.cpp
    test_engine.cpp
    test_events.cpp
    test_edge_cases.cpp
    test_feed.cpp
)

target_link_libraries(lob_tests
    PRIVATE
        lob::core
        Catch2::Catch2WithMain
)

# Register tests with CTest via Catch2's integration.
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(Catch)
catch_discover_tests(lob_tests)
