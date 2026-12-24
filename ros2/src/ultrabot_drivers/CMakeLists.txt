cmake_minimum_required(VERSION 3.16)
project(ultrabot_drivers)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Wpedantic)

find_package(ament_cmake REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_lifecycle REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(somanet REQUIRED)
find_package(std_msgs REQUIRED)
find_package(tf2_ros REQUIRED)
find_package(ultrabot_interfaces REQUIRED)

add_library(ultrabot_virtual_devices STATIC src/virtual_drive.cpp src/virtual_sensors.cpp)
target_include_directories(ultrabot_virtual_devices PUBLIC include)
target_link_libraries(ultrabot_virtual_devices PUBLIC somanet::somanet_driver_lib)

add_executable(virtual_robot src/virtual_robot.cpp)
target_link_libraries(virtual_robot ultrabot_virtual_devices
  ${sensor_msgs_TARGETS} ${nav_msgs_TARGETS} ${ultrabot_interfaces_TARGETS})

add_executable(joint_robot src/joint_robot.cpp src/joint_drive.cpp)
target_link_libraries(joint_robot ultrabot_virtual_devices ${sensor_msgs_TARGETS} ${std_msgs_TARGETS})

add_executable(wheel_odometry src/wheel_odometry.cpp)
target_include_directories(wheel_odometry PRIVATE include)
target_link_libraries(wheel_odometry rclcpp::rclcpp tf2_ros::tf2_ros
  ${sensor_msgs_TARGETS} ${nav_msgs_TARGETS})

install(TARGETS virtual_robot joint_robot wheel_odometry DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(test_virtual_devices test/test_virtual_devices.cpp)
  target_link_libraries(test_virtual_devices ultrabot_virtual_devices)
  ament_add_gtest(test_odometry_integrator test/test_odometry_integrator.cpp)
  target_include_directories(test_odometry_integrator PRIVATE include)
endif()

ament_package()
