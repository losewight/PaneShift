add_library(paneshift_platform_win STATIC
    win_clock_mmcss.cpp
    win_ipc_server.cpp
    win_paths.cpp
    win_presenter.cpp
)
add_library(paneshift::platform_win ALIAS paneshift_platform_win)

target_compile_features(paneshift_platform_win PUBLIC cxx_std_20)

target_compile_definitions(paneshift_platform_win
    PUBLIC
        UNICODE
        _UNICODE
)

target_include_directories(paneshift_platform_win
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

target_link_libraries(paneshift_platform_win
    PUBLIC
        paneshift::core
    PRIVATE
        avrt
        d3d11
        dwmapi
        dxgi
        ole32
        shell32
        user32
        winmm
        ws2_32
)
