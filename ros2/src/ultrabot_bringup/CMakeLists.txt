cmake_minimum_required(VERSION 3.16)
project(ultrabot_bringup)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/virtual_operator DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY launch DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_virtual_robot test/test_virtual_robot.py TIMEOUT 300
    ENV "RMW_IMPLEMENTATION=rmw_cyclonedds_cpp")
endif()

ament_package()
