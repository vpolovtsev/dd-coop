add_executable(ddcoop_tests
    main_tests.cpp
    test_core_net.cpp
    test_core_game.cpp
    test_golden.cpp
    test_session_runner.cpp
)

target_link_libraries(ddcoop_tests PRIVATE
    dd_coop_core
    udp_loopback
)

set_target_properties(ddcoop_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

ddcoop_enable_warnings(ddcoop_tests)

add_test(NAME ddcoop_tests COMMAND ddcoop_tests)
