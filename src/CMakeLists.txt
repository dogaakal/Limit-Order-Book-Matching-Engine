add_library(lob_core STATIC
    version.cpp
    order_book.cpp
    engine.cpp
    feed.cpp
    generator.cpp
    replay.cpp
)

target_include_directories(lob_core
    PUBLIC
        ${CMAKE_SOURCE_DIR}/include
)

target_compile_features(lob_core PUBLIC cxx_std_20)

# Add a project-wide alias so consumers can link via lob::core.
add_library(lob::core ALIAS lob_core)
