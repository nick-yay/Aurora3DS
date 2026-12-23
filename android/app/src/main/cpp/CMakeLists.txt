cmake_minimum_required(VERSION 3.22.1)
project(aurora_android LANGUAGES CXX)

get_filename_component(
    AURORA_PROJECT_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../../.."
    ABSOLUTE
)

set(AURORA_BUILD_TESTS OFF)
add_subdirectory(
    "${AURORA_PROJECT_ROOT}/core"
    "${CMAKE_CURRENT_BINARY_DIR}/aurora-core"
)

add_library(aurora_android SHARED native_bridge.cpp)
target_compile_features(aurora_android PRIVATE cxx_std_17)
target_include_directories(aurora_android PRIVATE
    "${AURORA_PROJECT_ROOT}/core/fixtures"
)
target_link_libraries(aurora_android PRIVATE aurora_core)
