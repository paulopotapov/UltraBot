cmake_minimum_required(VERSION 3.16)
project(ultrabot_localization)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Wpedantic)

find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(tf2_ros REQUIRED)

add_executable(wheel_odometry src/wheel_odometry.cpp)
target_include_directories(wheel_odometry PRIVATE include)
target_link_libraries(wheel_odometry
  rclcpp::rclcpp tf2_ros::tf2_ros ${geometry_msgs_TARGETS} ${nav_msgs_TARGETS} ${sensor_msgs_TARGETS})
install(TARGETS wheel_odometry DESTINATION lib/${PROJECT_NAME})

ament_python_install_package(${PROJECT_NAME})
install(DIRECTORY config launch maps DESTINATION share/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_gtest(test_odometry_integrator test/test_odometry_integrator.cpp)
  target_include_directories(test_odometry_integrator PRIVATE include)
  ament_add_pytest_test(test_saved_map test/test_saved_map.py)
  ament_add_pytest_test(test_localization test/test_localization.py TIMEOUT 900
    ENV "RMW_IMPLEMENTATION=rmw_cyclonedds_cpp")
endif()

ament_package()
