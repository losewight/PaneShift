add_executable(paneshift_engine
    main.cpp
)

target_link_libraries(paneshift_engine
    PRIVATE
        paneshift::core
        paneshift::platform_win
)
