add_library(aurora_platform
  src/audio_ring_buffer.cpp
  src/frame_buffer.cpp
  src/input_state.cpp
)

target_compile_features(aurora_platform PUBLIC cxx_std_17)
target_include_directories(aurora_platform PUBLIC include)

option(AURORA_BUILD_TESTS "Build the Aurora3DS platform tests" OFF)
if(AURORA_BUILD_TESTS)
  add_executable(aurora_platform_tests tests/platform_tests.cpp)
  target_link_libraries(aurora_platform_tests PRIVATE aurora_platform)
  add_test(NAME aurora_platform_tests COMMAND aurora_platform_tests)
endif()
