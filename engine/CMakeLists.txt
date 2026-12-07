add_subdirectory(core)

if(WIN32)
    add_subdirectory(platform/windows)
    # Phase 0 A2 will add apps/paneshift_engine/main.cpp here.
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/paneshift_engine/CMakeLists.txt")
        add_subdirectory(apps/paneshift_engine)
    endif()
endif()

add_subdirectory(tests)
