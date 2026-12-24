cmake_minimum_required(VERSION 3.16)
project(ultrabot_bringup)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/bringup_manager scripts/virtual_operator DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY config launch DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(launch_testing_ament_cmake REQUIRED)
  add_launch_test(test/test_safety_chain.py TIMEOUT 180)
  add_launch_test(test/test_access_control.py TIMEOUT 300)
endif()

ament_package()
