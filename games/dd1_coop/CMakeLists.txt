if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "dd1_coop requires an x86 MSVC-compatible Windows build")
endif()

set(mh "${PROJECT_SOURCE_DIR}/third_party/minhook")
add_library(dd1_minhook STATIC
    "${mh}/src/buffer.c"
    "${mh}/src/hook.c"
    "${mh}/src/trampoline.c"
    "${mh}/src/hde/hde32.c"
)
target_include_directories(dd1_minhook PUBLIC "${mh}/include")
target_compile_options(dd1_minhook PRIVATE /W0)

set(dd1_sources
    src/dd1_adapter.cpp
    src/dd1_hooks.cpp
    src/dd1_runtime.cpp
    src/dinput_inject.cpp
    src/dd1_probe.cpp
    src/hook_manager.cpp
    src/sig_scan.cpp
)
add_library(dd1_coop SHARED dinput8.def src/proxy.cpp src/dd1_crash.cpp src/dd1_overlay.cpp ${dd1_sources})
set_target_properties(dd1_coop PROPERTIES OUTPUT_NAME dinput8 PREFIX "")
target_link_libraries(dd1_coop PRIVATE dd_coop_core udp_loopback steam_legacy dd1_minhook bcrypt dxguid gdi32 user32)
ddcoop_enable_warnings(dd1_coop)

add_executable(dd1_sig_test src/sig_test.cpp ${dd1_sources})
target_compile_definitions(dd1_sig_test PRIVATE DD1_SIG_TEST)
target_include_directories(dd1_sig_test PRIVATE
    "${PROJECT_SOURCE_DIR}/platform/steam_legacy/src/common"
    "${PROJECT_SOURCE_DIR}/platform/steam_legacy/tests")
set_target_properties(dd1_sig_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_link_libraries(dd1_sig_test PRIVATE dd_coop_core udp_loopback steam_legacy dd1_minhook bcrypt dxguid)
add_dependencies(dd1_sig_test dd1_coop)
ddcoop_enable_warnings(dd1_sig_test)
