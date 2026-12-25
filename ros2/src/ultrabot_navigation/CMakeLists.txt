cmake_minimum_required(VERSION 3.16)
project(ultrabot_navigation)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Wpedantic)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)
find_package(action_msgs REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(nav2_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(rclcpp_components REQUIRED)
find_package(std_msgs REQUIRED)
find_package(tf2_ros REQUIRED)

add_executable(navigation src/navigation.cpp)
target_include_directories(navigation PRIVATE include)
target_link_libraries(navigation
  rclcpp::rclcpp rclcpp_action::rclcpp_action tf2_ros::tf2_ros ${action_msgs_TARGETS} ${geometry_msgs_TARGETS}
  ${nav2_msgs_TARGETS} ${std_msgs_TARGETS})
add_executable(nav2 src/nav2.cpp)
target_link_libraries(nav2 rclcpp::rclcpp rclcpp_components::component_manager)
install(TARGETS navigation nav2 DESTINATION lib/${PROJECT_NAME})

ament_python_install_package(${PROJECT_NAME})
install(PROGRAMS scripts/go DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY config launch DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_gtest(test_command_gate test/test_command_gate.cpp)
  target_include_directories(test_command_gate PRIVATE include)
  ament_add_pytest_test(test_configuration test/test_configuration.py)
  ament_add_pytest_test(test_navigation test/test_navigation.py TIMEOUT 1800
    ENV "RMW_IMPLEMENTATION=rmw_cyclonedds_cpp")
  ament_add_pytest_test(test_obstacles test/test_obstacles.py TIMEOUT 1200
    ENV "RMW_IMPLEMENTATION=rmw_cyclonedds_cpp")
endif()

ament_package()
