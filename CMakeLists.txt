cmake_minimum_required(VERSION 3.24)
project(dd_coop LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(DDCOOP_ARCH "x86")
    set(DDCOOP_IS_X86 ON)
    set(DDCOOP_IS_X64 OFF)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(DDCOOP_ARCH "x64")
    set(DDCOOP_IS_X86 OFF)
    set(DDCOOP_IS_X64 ON)
else()
    message(FATAL_ERROR "Unsupported pointer size: ${CMAKE_SIZEOF_VOID_P}")
endif()

message(STATUS "Configuring dd_coop for architecture: ${DDCOOP_ARCH}")

# Strict warning flags helper for first-party targets
function(ddcoop_enable_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /WX /permissive- /Zc:__cplusplus /EHsc /utf-8)
        target_compile_definitions(${target_name} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

# Static CRT option or dynamic CRT - use /MD / /MDd for consistent DLL/EXE boundary compatibility,
# actually static /MT avoids vcruntime dependency issues inside games, so use MultiThreaded.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ---------------------------------------------------------------------------
# Shared C++20 Core Library (OS/Steam/game-header-free)
# ---------------------------------------------------------------------------
add_library(dd_coop_core STATIC
    core/src/serialization.cpp
    core/src/protocol.cpp
    core/src/reliability.cpp
    core/src/session.cpp
    core/src/session_runner.cpp
    core/src/replication.cpp
    core/src/progression.cpp
    core/src/voice.cpp
    core/src/voice_subtitle.cpp
    core/src/save_guard.cpp
)
target_include_directories(dd_coop_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/core/include
)
ddcoop_enable_warnings(dd_coop_core)

# ---------------------------------------------------------------------------
# Platform: UDP Loopback + Deterministic Fault Injector (x86 & x64)
# ---------------------------------------------------------------------------
add_library(udp_loopback STATIC
    platform/udp_loopback/src/udp_loopback.cpp
    platform/src/backup_verifier.cpp
    platform/src/spatial_voice.cpp
    platform/src/coop_config.cpp
)
target_include_directories(udp_loopback PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/platform/udp_loopback/include
    ${CMAKE_CURRENT_SOURCE_DIR}/platform/include
)
target_link_libraries(udp_loopback PUBLIC dd_coop_core ws2_32 winmm ole32)
ddcoop_enable_warnings(udp_loopback)

# ---------------------------------------------------------------------------
# Optional subprojects (enabled automatically once their CMakeLists.txt exists)
# ---------------------------------------------------------------------------
if(DDCOOP_IS_X86 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/steam_legacy/CMakeLists.txt")
    add_subdirectory(platform/steam_legacy)
endif()

if(DDCOOP_IS_X64 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/steam_messages/CMakeLists.txt")
    add_subdirectory(platform/steam_messages)
endif()

if(DDCOOP_IS_X86 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/games/dd1_coop/CMakeLists.txt")
    add_subdirectory(games/dd1_coop)
endif()

if(DDCOOP_IS_X64 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/games/dd2_coop/CMakeLists.txt")
    add_subdirectory(games/dd2_coop)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/save_guard_cli/CMakeLists.txt")
    add_subdirectory(tools/save_guard_cli)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ddcoop_bot/CMakeLists.txt")
    add_subdirectory(tools/ddcoop_bot)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()
