cmake_minimum_required(VERSION 3.16)
project(ultrabot_drivers)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Wpedantic)

find_package(ament_cmake REQUIRED)
find_package(lifecycle_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(somanet REQUIRED)
find_package(std_msgs REQUIRED)
find_package(ultrabot_interfaces REQUIRED)

# Knows the interfaces of devices.hpp only
add_library(ultrabot_sensor_node STATIC src/sensor_node.cpp)
target_include_directories(ultrabot_sensor_node PUBLIC include)
target_link_libraries(ultrabot_sensor_node PUBLIC
  somanet::somanet_driver_lib rclcpp::rclcpp ${sensor_msgs_TARGETS})

add_library(ultrabot_virtual_devices STATIC src/virtual_drive.cpp src/virtual_sensors.cpp)
target_include_directories(ultrabot_virtual_devices PUBLIC include)
target_link_libraries(ultrabot_virtual_devices PUBLIC somanet::somanet_driver_lib)

# Devices that live in Gazebo. They only know its topics, so this builds without Gazebo too
add_library(ultrabot_gazebo_devices STATIC src/gazebo_devices.cpp)
target_include_directories(ultrabot_gazebo_devices PUBLIC include)
target_link_libraries(ultrabot_gazebo_devices PUBLIC ultrabot_virtual_devices
  rclcpp::rclcpp ${nav_msgs_TARGETS} ${sensor_msgs_TARGETS} ${std_msgs_TARGETS})

add_library(ultrabot_simulated_robot STATIC src/simulated_robot.cpp)
target_include_directories(ultrabot_simulated_robot PUBLIC include)
target_link_libraries(ultrabot_simulated_robot PUBLIC ultrabot_virtual_devices ultrabot_sensor_node
  ${lifecycle_msgs_TARGETS} ${nav_msgs_TARGETS} ${ultrabot_interfaces_TARGETS})

add_executable(virtual_robot src/virtual_robot.cpp)
target_link_libraries(virtual_robot ultrabot_simulated_robot)
add_executable(gazebo_robot src/gazebo_robot.cpp)
target_link_libraries(gazebo_robot ultrabot_simulated_robot ultrabot_gazebo_devices)
install(TARGETS virtual_robot gazebo_robot DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(test_virtual_devices test/test_virtual_devices.cpp)
  target_link_libraries(test_virtual_devices ultrabot_virtual_devices)
  ament_add_gtest(test_sensor_node test/test_sensor_node.cpp)
  target_link_libraries(test_sensor_node ultrabot_sensor_node)
  ament_add_gtest(test_gazebo_devices test/test_gazebo_devices.cpp)
  target_link_libraries(test_gazebo_devices ultrabot_gazebo_devices)
endif()

ament_package()
