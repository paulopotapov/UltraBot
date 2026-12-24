find_package(GTest REQUIRED)
include(GoogleTest)

add_library(agent_test_support STATIC support.cpp)
target_link_libraries(agent_test_support PUBLIC ubos_agent_core GTest::gtest
  PRIVATE OpenSSL::Crypto LibArchive::LibArchive)
target_compile_definitions(agent_test_support PUBLIC
  UBOS_TEST_MANIFEST_LIMITS="${CMAKE_CURRENT_LIST_DIR}/../../communication/manifest-limits.json"
  UBOS_TEST_SERVICE="$<TARGET_FILE:ubos-test-service>"
  UBOS_TEST_BIN_DIR="$<TARGET_FILE_DIR:ubos-agent>")
add_dependencies(agent_test_support ubos-test-service ubos-netfault ubos-stress)

add_executable(core_tests
  archive_test.cpp
  commands_test.cpp
  crypto_manifest_test.cpp
  deployment_test.cpp
  faults_test.cpp
  metrics_test.cpp
  outbox_test.cpp
  store_test.cpp)
target_link_libraries(core_tests PRIVATE agent_test_support SQLite::SQLite3 GTest::gtest_main)
ubos_test_program(core_tests)
gtest_discover_tests(core_tests DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 90)

# Runs the session and the real ubos-agent program against an in-process fleet server.
add_executable(e2e_tests e2e_test.cpp container_test.cpp session_test.cpp fake_fleet.cpp)
target_link_libraries(e2e_tests PRIVATE agent_test_support ubos_agent_net OpenSSL::Crypto
  GTest::gtest_main)
add_dependencies(e2e_tests ubos-agent)
ubos_test_program(e2e_tests)
gtest_discover_tests(e2e_tests DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 120
  ENVIRONMENT "TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tsan.supp")
