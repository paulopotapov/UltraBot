cmake_minimum_required(VERSION 3.16)
project(agv_platform_checks)

find_package(ament_cmake REQUIRED)

if(BUILD_TESTING)
  set(CMAKE_CXX_STANDARD 17)
  find_package(ament_cmake_gtest REQUIRED)
  find_package(ament_cmake_pytest REQUIRED)
  find_package(geometry_msgs REQUIRED)
  find_package(lifecycle_msgs REQUIRED)
  find_package(rclcpp REQUIRED)
  find_package(rclcpp_lifecycle REQUIRED)
  find_package(OpenSSL REQUIRED)
  find_package(yaml-cpp REQUIRED)

  # The two copies that scripts/prepare.sh makes
  get_filename_component(here "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
  set(PATCHED "${here}/../../ws/src/somanet")
  set(UNMODIFIED "${here}/../../ws/deps/somanet-unmodified")

  ament_add_gtest(test_lifecycle_mapping test/test_lifecycle_mapping.cpp)
  ament_target_dependencies(test_lifecycle_mapping rclcpp rclcpp_lifecycle lifecycle_msgs)

  ament_add_gtest(test_wheel_polarity test/test_wheel_polarity.cpp
    "${UNMODIFIED}/src/command_limiter.cpp" "${UNMODIFIED}/src/odometry_calculator.cpp")
  target_include_directories(test_wheel_polarity PRIVATE "${UNMODIFIED}/include")
  ament_target_dependencies(test_wheel_polarity rclcpp geometry_msgs)

  # The same certificate check, once from each copy
  foreach(copy patched unmodified)
    string(TOUPPER ${copy} directory)
    add_executable(validate_${copy} test/validate.cpp "${${directory}}/src/certified_params_validator.cpp")
    target_include_directories(validate_${copy} PRIVATE "${${directory}}/include")
    target_link_libraries(validate_${copy} OpenSSL::Crypto yaml-cpp)
  endforeach()

  # The three executables with failures on request, once with each version of patch 0002
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  foreach(package ament_index_cpp diagnostic_msgs nav_msgs std_msgs tf2 tf2_geometry_msgs tf2_ros)
    find_package(${package} REQUIRED)
  endforeach()
  file(GLOB both "${here}/../../patches/somanet/0002-*.patch")
  set(states_only "${here}/comparison/0002-states-only.patch")
  foreach(version both states_only)
    set(copy "${CMAKE_CURRENT_BINARY_DIR}/${version}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${${version}}" test/inject.py)
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${here}/test/inject.py" "${UNMODIFIED}" "${${version}}" "${copy}"
      COMMAND_ERROR_IS_FATAL ANY)
    add_executable(supervisor_${version} "${copy}/src/safety_supervisor_node.cpp"
      "${copy}/src/certified_params_validator.cpp" "${copy}/src/maintenance_mode_manager.cpp")
    target_link_libraries(supervisor_${version} OpenSSL::Crypto yaml-cpp)
    add_executable(arbitrator_${version} "${copy}/src/command_arbitrator_node.cpp")
    add_executable(driver_${version} "${copy}/src/main.cpp" "${copy}/src/somanet_lifecycle_node.cpp"
      "${copy}/src/command_limiter.cpp" "${copy}/src/command_watchdog.cpp"
      "${copy}/src/odometry_publisher.cpp" "${copy}/src/odometry_calculator.cpp")
    foreach(program supervisor arbitrator driver)
      target_include_directories(${program}_${version} PRIVATE "${PATCHED}/include")
      ament_target_dependencies(${program}_${version} rclcpp rclcpp_lifecycle lifecycle_msgs ament_index_cpp
        diagnostic_msgs geometry_msgs nav_msgs std_msgs tf2 tf2_geometry_msgs tf2_ros)
    endforeach()
  endforeach()

  foreach(name 0002_versions certificate_validation patch_scope executables)
    ament_add_pytest_test(test_${name} test/test_${name}.py TIMEOUT 300
      ENV "PATCHED=${PATCHED}" "UNMODIFIED=${UNMODIFIED}" "PATCHES=${here}/../../patches/somanet"
        "BUILD=${CMAKE_CURRENT_BINARY_DIR}")
  endforeach()
endif()

ament_package()
