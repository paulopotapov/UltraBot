cmake_minimum_required(VERSION 3.16)
project(ultrabot_navigation)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(DIRECTORY config launch maps DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING AND "$ENV{ROS_DISTRO}" STREQUAL "jazzy")
  find_package(launch_testing_ament_cmake REQUIRED)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_saved_map test/test_saved_map.py)
  add_launch_test(test/test_mapping.py TIMEOUT 900)
  add_launch_test(test/test_navigation.py TIMEOUT 900)
  add_launch_test(test/test_sensor_loss.py TIMEOUT 300)
endif()

ament_package()
