add_executable(ddcoop_bot
    src/main.cpp
)

target_link_libraries(ddcoop_bot PRIVATE
    dd_coop_core
    udp_loopback
)

set_target_properties(ddcoop_bot PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

ddcoop_enable_warnings(ddcoop_bot)
