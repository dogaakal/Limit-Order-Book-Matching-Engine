add_executable(lob_cli
    main.cpp
)

target_link_libraries(lob_cli
    PRIVATE
        lob::core
)

add_executable(lob_gen
    lob_gen.cpp
)

target_link_libraries(lob_gen
    PRIVATE
        lob::core
)
