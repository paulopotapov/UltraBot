# Compiles the unmodified upstream sources of two nodes with the dependencies that their #include
# lines need, so that a fault in upstream's CMakeLists.txt can be told apart from one in its code.
cmake_minimum_required(VERSION 3.22)
project(ubos_ros2_check LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(NAVIGATION_DIR "" CACHE PATH "agv-platform/Navigation")
foreach(package ament_index_cpp rclcpp rclcpp_lifecycle lifecycle_msgs geometry_msgs nav_msgs std_msgs
        diagnostic_msgs OpenSSL yaml-cpp)
  find_package(${package} REQUIRED)
endforeach()
add_executable(command_arbitrator_node "${NAVIGATION_DIR}/src/command_arbitrator_node.cpp")
add_executable(safety_supervisor_node
  "${NAVIGATION_DIR}/src/safety_supervisor_node.cpp"
  "${NAVIGATION_DIR}/src/certified_params_validator.cpp"
  "${NAVIGATION_DIR}/src/maintenance_mode_manager.cpp")
foreach(node command_arbitrator_node safety_supervisor_node)
  target_include_directories(${node} PRIVATE "${NAVIGATION_DIR}/include")
  target_link_libraries(${node} PRIVATE
    rclcpp::rclcpp rclcpp_lifecycle::rclcpp_lifecycle ament_index_cpp::ament_index_cpp
    ${lifecycle_msgs_TARGETS} ${geometry_msgs_TARGETS} ${nav_msgs_TARGETS} ${std_msgs_TARGETS}
    ${diagnostic_msgs_TARGETS} OpenSSL::SSL OpenSSL::Crypto yaml-cpp::yaml-cpp)
endforeach()
