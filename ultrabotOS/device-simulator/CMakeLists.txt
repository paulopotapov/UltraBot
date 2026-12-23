cmake_minimum_required(VERSION 3.22)
project(ultrabotos_device_simulator LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(UBOS_SIM_STATIC "Link the services statically" ON)
option(UBOS_SIM_TESTS "Build the unit tests" ON)
option(UBOS_SIM_SANITIZE "Build with AddressSanitizer and UBSan (implies dynamic linking)" OFF)
set(UBOS_AGV_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../agv-platform/Navigation/include"
    CACHE PATH "Folder with drive_interface.hpp and mock_driver.hpp from the agv-platform submodule")

if(NOT EXISTS "${UBOS_AGV_INCLUDE}/mock_driver.hpp")
  message(FATAL_ERROR "mock_driver.hpp not found in ${UBOS_AGV_INCLUDE}: run 'git submodule update --init agv-platform'")
endif()

find_package(Threads REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)

add_library(sim_options INTERFACE)
target_compile_options(sim_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
if(UBOS_SIM_SANITIZE)
  target_compile_options(sim_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(sim_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(sim_core STATIC
  src/line_socket.cpp src/service_runtime.cpp src/sensor_model.cpp src/nav_monitor.cpp src/motion_hold.cpp)
target_include_directories(sim_core PUBLIC src)
# The submodule is used unmodified, so its own warnings are not ours to fix.
target_include_directories(sim_core SYSTEM PUBLIC "${UBOS_AGV_INCLUDE}")
target_link_libraries(sim_core PUBLIC sim_options Threads::Threads nlohmann_json::nlohmann_json)

# One set of binaries per lab release, in releases/<version>/bin.
#   features  1: 1.0 behaviour, 2: 1.1 behaviour (filtered lidar, battery runtime, obstacle zones)
#   defect    0: none, 1: nav-core always answers FAIL, 2: nav-core exits at start-up
function(add_release version features defect)
  string(REPLACE "." "_" suffix "${version}")
  foreach(service sensor-sim nav-core motion-mock)
    string(REPLACE "-" "_" source "${service}")
    set(target "${source}_${suffix}")
    add_executable(${target} src/${source}_main.cpp)
    target_link_libraries(${target} PRIVATE sim_core)
    target_compile_definitions(${target} PRIVATE
      SIM_VERSION="${version}" SIM_FEATURES=${features} SIM_DEFECT=${defect})
    set_target_properties(${target} PROPERTIES
      OUTPUT_NAME "${service}"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/releases/${version}/bin")
    if(UBOS_SIM_STATIC AND NOT UBOS_SIM_SANITIZE)
      target_link_options(${target} PRIVATE -static)
    endif()
    # Without the build id and symbols the same source gives the same bytes in any folder.
    target_link_options(${target} PRIVATE -s -Wl,--build-id=none)
  endforeach()
endfunction()

add_release(1.0.0 1 0)
add_release(1.1.0 2 0)
add_release(1.2.0 2 1)
add_release(1.9.0 2 2)

if(UBOS_SIM_TESTS)
  enable_testing()
  find_package(GTest REQUIRED)
  include(GoogleTest)
  add_executable(sim_tests tests/line_socket_test.cpp tests/sensor_model_test.cpp
    tests/nav_monitor_test.cpp tests/motion_hold_test.cpp tests/services_test.cpp)
  target_link_libraries(sim_tests PRIVATE sim_core GTest::gtest GTest::gtest_main)
  target_compile_definitions(sim_tests PRIVATE SIM_RELEASES_DIR="${CMAKE_BINARY_DIR}/releases")
  foreach(suffix 1_0_0 1_1_0 1_2_0 1_9_0)
    add_dependencies(sim_tests sensor_sim_${suffix} nav_core_${suffix} motion_mock_${suffix})
  endforeach()
  gtest_discover_tests(sim_tests DISCOVERY_TIMEOUT 30)
endif()
