add_executable(save_guard_cli
    src/main.cpp
)

target_link_libraries(save_guard_cli PRIVATE
    dd_coop_core
)

set_target_properties(save_guard_cli PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

ddcoop_enable_warnings(save_guard_cli)
