cmake_minimum_required(VERSION 3.16)
project(ultrabot_description)

find_package(ament_cmake REQUIRED)
install(DIRECTORY config urdf DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_geometry test/test_geometry.py)
endif()

ament_package()
