cmake_minimum_required(VERSION 3.16)
project(Aurora3DS LANGUAGES CXX)

option(AURORA_BUILD_TESTS "Build Aurora3DS native tests" OFF)

if(AURORA_BUILD_TESTS)
  enable_testing()
endif()

add_subdirectory(core)
add_subdirectory(platform)
