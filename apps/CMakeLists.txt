add_executable(lob_cli
    main.cpp
)

target_link_libraries(lob_cli
    PRIVATE
        lob::core
)
