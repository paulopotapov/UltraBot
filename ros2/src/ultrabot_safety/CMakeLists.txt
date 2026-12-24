cmake_minimum_required(VERSION 3.16)
project(ultrabot_safety)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/graph_audit scripts/preflight scripts/make_keystore DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_checks test/test_checks.py)
endif()

ament_package()
