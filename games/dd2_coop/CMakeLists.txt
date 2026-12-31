if(NOT WIN32 OR NOT DDCOOP_IS_X64)
    return()
endif()

add_library(dd2_coop SHARED
    src/plugin_main.cpp
    src/dd2_adapter.cpp
    src/dd2_gameplay_hooks.cpp
    src/dd2_sdk_helpers.cpp
    src/dd2_save_gate.cpp
    src/dd2_runtime.cpp
    src/tdb_probe.cpp
)
target_include_directories(dd2_coop SYSTEM PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/reframework/sdk/include"
)
target_link_libraries(dd2_coop PRIVATE dd_coop_core udp_loopback steam_messages bcrypt)
ddcoop_enable_warnings(dd2_coop)

# scripts/deploy.ps1 looks for the DLL at the top of the Ninja build tree.
set_target_properties(dd2_coop PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
