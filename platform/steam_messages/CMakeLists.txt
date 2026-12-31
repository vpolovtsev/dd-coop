if(NOT MSVC OR NOT DDCOOP_IS_X64)
    message(FATAL_ERROR "steam_messages requires the MSVC x64 ABI")
endif()

# Both architectures compile the same lobby, callback and P2P implementation.
set(shared_dir "${CMAKE_CURRENT_SOURCE_DIR}/../steam_legacy")
add_library(steam_messages STATIC src/steam_messages.cpp
    "${shared_dir}/src/common/steam_common.cpp"
    "${shared_dir}/src/common/transport.cpp")
target_include_directories(steam_messages PUBLIC include "${shared_dir}/include" PRIVATE "${shared_dir}/src/common")
target_link_libraries(steam_messages PUBLIC dd_coop_core)
ddcoop_enable_warnings(steam_messages)

add_executable(steam_messages_tests tests/steam_messages_tests.cpp)
target_include_directories(steam_messages_tests PRIVATE src "${shared_dir}/src/common" "${shared_dir}/tests")
target_link_libraries(steam_messages_tests PRIVATE steam_messages)
ddcoop_enable_warnings(steam_messages_tests)
enable_testing()
add_test(NAME steam_messages_tests COMMAND steam_messages_tests)
