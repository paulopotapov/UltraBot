cmake_minimum_required(VERSION 3.28)
project(ubos_process_supervisor LANGUAGES CXX)

if(NOT TARGET ubos_flags)
  include(${CMAKE_CURRENT_LIST_DIR}/cmake/flags.cmake)
endif()

find_package(Threads REQUIRED)

add_library(ubos_supervisor STATIC
  src/child_process.cpp
  src/proc_stats.cpp
  src/recovery.cpp
  src/service_log.cpp
  src/service_spec.cpp
  src/supervisor.cpp
  src/text.cpp
  src/unix_socket.cpp)
target_include_directories(ubos_supervisor PUBLIC include)
target_link_libraries(ubos_supervisor PUBLIC ubos_flags Threads::Threads)

if(UBOS_BUILD_TESTS)
  enable_testing()
  find_package(GTest REQUIRED)
  include(GoogleTest)

  # Never sanitized: it runs under RLIMIT_DATA and must be able to crash.
  add_executable(ubos-test-service tests/test_service.cpp)
  target_compile_features(ubos-test-service PRIVATE cxx_std_20)
  target_compile_options(ubos-test-service PRIVATE -Wall -Wextra -Werror)

  add_executable(supervisor_tests
    tests/proc_stats_test.cpp
    tests/recovery_test.cpp
    tests/service_log_test.cpp
    tests/supervisor_test.cpp
    tests/text_test.cpp)
  target_link_libraries(supervisor_tests PRIVATE ubos_supervisor GTest::gtest GTest::gtest_main)
  target_compile_definitions(supervisor_tests PRIVATE
    UBOS_TEST_SERVICE="$<TARGET_FILE:ubos-test-service>")
  add_dependencies(supervisor_tests ubos-test-service)
  ubos_test_program(supervisor_tests)
  gtest_discover_tests(supervisor_tests DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 60)
endif()
