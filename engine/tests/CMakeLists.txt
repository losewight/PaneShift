include(GoogleTest)

add_executable(paneshift_core_tests
    core_basic_tests.cpp
)

target_link_libraries(paneshift_core_tests
    PRIVATE
        paneshift::core
        GTest::gtest_main
)

if(WIN32)
    target_link_libraries(paneshift_core_tests
        PRIVATE
            paneshift::platform_win
    )
endif()

gtest_discover_tests(paneshift_core_tests)
