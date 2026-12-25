cmake_minimum_required(VERSION 3.16)
project(ultrabot_simulation)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/tour DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY config launch worlds DESTINATION share/${PROJECT_NAME})


if(BUILD_TESTING)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_layout test/test_layout.py)
  ament_add_pytest_test(test_simulation test/test_simulation.py TIMEOUT 600
    ENV "RMW_IMPLEMENTATION=rmw_cyclonedds_cpp")
endif()

ament_package()
