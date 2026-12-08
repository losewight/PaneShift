# Pure cross-platform core static library.
# Tenet T4: MUST NEVER include OS platform/network SDK headers, nor link OS UI/network libs.
add_library(paneshift_core STATIC
    src/engine_controller.cpp
    src/ipc_protocol.cpp
    src/media_header.cpp
)
add_library(paneshift::core ALIAS paneshift_core)

target_compile_features(paneshift_core PUBLIC cxx_std_20)

target_include_directories(paneshift_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_link_libraries(paneshift_core
    PRIVATE
        nlohmann_json::nlohmann_json
)
