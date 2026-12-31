if(NOT MSVC OR NOT DDCOOP_IS_X86)
    message(FATAL_ERROR "steam_legacy requires the MSVC x86 ABI")
endif()

# Both architectures compile the same lobby, callback and P2P implementation.
set(shared_dir "${CMAKE_CURRENT_SOURCE_DIR}/.")
add_library(steam_legacy STATIC src/steam_legacy.cpp
    "${shared_dir}/src/common/steam_common.cpp"
    "${shared_dir}/src/common/transport.cpp")
target_include_directories(steam_legacy PUBLIC include PRIVATE "${shared_dir}/src/common")
target_link_libraries(steam_legacy PUBLIC dd_coop_core)
ddcoop_enable_warnings(steam_legacy)

add_executable(steam_legacy_tests tests/steam_legacy_tests.cpp)
target_include_directories(steam_legacy_tests PRIVATE src "${shared_dir}/src/common" "${shared_dir}/tests")
target_link_libraries(steam_legacy_tests PRIVATE steam_legacy)
ddcoop_enable_warnings(steam_legacy_tests)
enable_testing()
add_test(NAME steam_legacy_tests COMMAND steam_legacy_tests)
