cmake_minimum_required(VERSION 3.16)
project(aurora_core LANGUAGES CXX)

add_library(aurora_core STATIC
    src/core.cpp
    src/fs_archive.cpp
    src/romfs.cpp
    src/hid.cpp
    src/program.cpp
    src/address_space.cpp
    src/kernel.cpp
    src/ipc.cpp
    src/kernel_memory.cpp
    src/kernel_objects.cpp
    src/scheduler.cpp
    src/vfp.cpp
)
target_include_directories(aurora_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(aurora_core PUBLIC cxx_std_17)
set_target_properties(aurora_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
# VMLA and VMLS round twice, so the compiler must not fuse them.
if(NOT MSVC)
    target_compile_options(aurora_core PRIVATE -ffp-contract=off)
endif()

# Example programs for the tests and the app. The 3DSX is embedded as an array.
set(AURORA_CTRU_DEMO "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ctru_demo/ctru_demo.3dsx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AURORA_CTRU_DEMO}")
file(READ "${AURORA_CTRU_DEMO}" AURORA_CTRU_DEMO_HEX HEX)
string(REGEX REPLACE "(..)" "0x\\1," AURORA_CTRU_DEMO_BYTES "${AURORA_CTRU_DEMO_HEX}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fixtures/ctru_demo_3dsx.hpp"
"#pragma once

#include <cstdint>

namespace aurora::fixtures {
inline constexpr std::uint8_t ctru_demo_3dsx[] = {${AURORA_CTRU_DEMO_BYTES}};
}
")
add_library(aurora_fixtures INTERFACE)
target_include_directories(aurora_fixtures INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures
    ${CMAKE_CURRENT_BINARY_DIR}/fixtures
)

option(AURORA_BUILD_TESTS "Build aurora_core tests" OFF)
if(AURORA_BUILD_TESTS)
    enable_testing()
    add_executable(aurora_fs_archive_tests tests/fs_archive_tests.cpp)
    target_link_libraries(aurora_fs_archive_tests PRIVATE aurora_core)
    add_test(NAME aurora_fs_archive_tests COMMAND aurora_fs_archive_tests)
    add_executable(aurora_romfs_tests tests/romfs_tests.cpp)
    target_link_libraries(aurora_romfs_tests PRIVATE aurora_core)
    add_test(NAME aurora_romfs_tests COMMAND aurora_romfs_tests)
    add_executable(aurora_hid_tests tests/hid_tests.cpp)
    target_link_libraries(aurora_hid_tests PRIVATE aurora_core)
    add_test(NAME aurora_hid_tests COMMAND aurora_hid_tests)
    add_executable(aurora_core_tests tests/core_tests.cpp)
    target_link_libraries(aurora_core_tests PRIVATE aurora_core)
    add_test(NAME aurora_core_tests COMMAND aurora_core_tests)
    add_executable(aurora_program_tests tests/program_tests.cpp)
    target_link_libraries(aurora_program_tests PRIVATE aurora_core aurora_fixtures)
    add_test(NAME aurora_program_tests COMMAND aurora_program_tests)
    add_executable(aurora_address_space_tests tests/address_space_tests.cpp)
    target_link_libraries(aurora_address_space_tests PRIVATE aurora_core)
    add_test(NAME aurora_address_space_tests COMMAND aurora_address_space_tests)
    add_executable(aurora_kernel_tests tests/kernel_tests.cpp)
    target_link_libraries(aurora_kernel_tests PRIVATE aurora_core)
    add_test(NAME aurora_kernel_tests COMMAND aurora_kernel_tests)
endif()
