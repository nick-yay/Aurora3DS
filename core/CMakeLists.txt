cmake_minimum_required(VERSION 3.16)
project(aurora_core LANGUAGES CXX)

add_library(aurora_core STATIC
    src/core.cpp
    src/program.cpp
    src/address_space.cpp
    src/kernel.cpp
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

option(AURORA_BUILD_TESTS "Build aurora_core tests" OFF)
if(AURORA_BUILD_TESTS)
    enable_testing()
    add_executable(aurora_core_tests tests/core_tests.cpp)
    target_link_libraries(aurora_core_tests PRIVATE aurora_core)
    add_test(NAME aurora_core_tests COMMAND aurora_core_tests)
    add_executable(aurora_program_tests tests/program_tests.cpp)
    target_link_libraries(aurora_program_tests PRIVATE aurora_core)
    target_include_directories(aurora_program_tests PRIVATE fixtures)
    add_test(NAME aurora_program_tests COMMAND aurora_program_tests)
    add_executable(aurora_address_space_tests tests/address_space_tests.cpp)
    target_link_libraries(aurora_address_space_tests PRIVATE aurora_core)
    add_test(NAME aurora_address_space_tests COMMAND aurora_address_space_tests)
    add_executable(aurora_kernel_tests tests/kernel_tests.cpp)
    target_link_libraries(aurora_kernel_tests PRIVATE aurora_core)
    add_test(NAME aurora_kernel_tests COMMAND aurora_kernel_tests)
endif()

