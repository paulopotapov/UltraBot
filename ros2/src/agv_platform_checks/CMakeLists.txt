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

  foreach(name certificate_validation patch_scope executables)
    ament_add_pytest_test(test_${name} test/test_${name}.py TIMEOUT 300
      ENV "PATCHED=${PATCHED}" "UNMODIFIED=${UNMODIFIED}" "PATCHES=${here}/../../patches/somanet"
        "BUILD=${CMAKE_CURRENT_BINARY_DIR}")
  endforeach()
endif()

ament_package()
