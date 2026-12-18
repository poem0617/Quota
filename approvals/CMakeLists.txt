cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()
project(quota_approvals LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(quota_approvals STATIC
    src/protocol.cpp
    src/pipe_channel.cpp
    src/pipe_server.cpp
)

target_include_directories(quota_approvals PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(quota_approvals PUBLIC Threads::Threads)
endif()

if(MSVC)
    target_compile_options(quota_approvals PRIVATE /W4 /utf-8 /permissive-)
else()
    target_compile_options(quota_approvals PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Only enable tests when built standalone (Guide.md: top-level release build links quota_approvals without test macros)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    enable_testing()
    add_executable(approvals_test tests/approvals_test.cpp)
    target_link_libraries(approvals_test PRIVATE quota_approvals)
    target_compile_definitions(approvals_test PRIVATE QUOTA_APPROVALS_TEST=1)
    add_test(NAME approvals_test COMMAND approvals_test)
endif()
