cmake_minimum_required(VERSION 3.16)
project(ultrabot_safety)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/graph_audit scripts/preflight scripts/make_keystore DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  set(CMAKE_CXX_STANDARD 17)
  find_package(ament_cmake_pytest REQUIRED)
  set(packages geometry_msgs lifecycle_msgs nav_msgs rclcpp rclcpp_lifecycle std_msgs tf2_geometry_msgs tf2_ros)
  foreach(package ${packages})
    find_package(${package} REQUIRED)
  endforeach()

  # The driver node of agv-platform on its own mock drive. Not installed: only the tests use it
  get_filename_component(here "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
  set(somanet "${here}/../../ws/src/somanet")
  add_executable(mock_driver test/mock_driver.cpp "${somanet}/src/somanet_lifecycle_node.cpp"
    "${somanet}/src/command_limiter.cpp" "${somanet}/src/command_watchdog.cpp"
    "${somanet}/src/odometry_publisher.cpp" "${somanet}/src/odometry_calculator.cpp")
  target_include_directories(mock_driver PRIVATE "${somanet}/include")
  ament_target_dependencies(mock_driver ${packages})

  ament_add_pytest_test(test_checks test/test_checks.py APPEND_ENV "PYTHONPATH=${here}/../agv_platform_checks/test")
  ament_add_pytest_test(test_rights test/test_rights.py TIMEOUT 600
    ENV "MOCK_DRIVER=$<TARGET_FILE:mock_driver>" "RMW_IMPLEMENTATION=rmw_cyclonedds_cpp"
    APPEND_ENV "PYTHONPATH=${here}/../agv_platform_checks/test")
endif()

ament_package()
