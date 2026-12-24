cmake_minimum_required(VERSION 3.16)
project(ultrabot_simulation)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(DIRECTORY config launch worlds DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(launch_testing_ament_cmake REQUIRED)
  add_launch_test(test/test_simulation.py TARGET test_virtual ARGS simulator:=virtual TIMEOUT 180)
  if("$ENV{ROS_DISTRO}" STREQUAL "jazzy")
    add_launch_test(test/test_simulation.py TARGET test_gazebo ARGS simulator:=gazebo TIMEOUT 240)
  endif()
endif()

ament_package()
