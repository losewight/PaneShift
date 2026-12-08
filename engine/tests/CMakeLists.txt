include(GoogleTest)

add_executable(paneshift_core_tests
    core_basic_tests.cpp
    ipc_protocol_tests.cpp
)

target_link_libraries(paneshift_core_tests
    PRIVATE
        paneshift::core
        nlohmann_json::nlohmann_json
        GTest::gtest_main
)

if(WIN32)
    target_sources(paneshift_core_tests
        PRIVATE
            win_a2_tests.cpp
    )
    target_link_libraries(paneshift_core_tests
        PRIVATE
            paneshift::platform_win
            ws2_32
    )
endif()

gtest_discover_tests(paneshift_core_tests)
