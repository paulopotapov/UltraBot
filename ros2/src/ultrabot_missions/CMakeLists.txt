cmake_minimum_required(VERSION 3.16)
project(ultrabot_missions)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/mission_executive DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY launch DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_coverage test/test_coverage.py)
  ament_add_pytest_test(test_mission test/test_mission.py)
  ament_add_pytest_test(test_executive test/test_executive.py TIMEOUT 120)
  if("$ENV{ROS_DISTRO}" STREQUAL "jazzy")
    find_package(launch_testing_ament_cmake REQUIRED)
    add_launch_test(test/test_complete_mission.py TIMEOUT 900)
  endif()
endif()

ament_package()
