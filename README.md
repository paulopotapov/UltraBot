# UltraBot

UltraBot is a hospital disinfection robot. This repository brings its software together in one place.

| Folder | What it is | Main technologies |
| --- | --- | --- |
| [agv-platform](https://github.com/geralmedrobots/ultrabot_coding_robtic) | Mobile base control, safety supervision and depth-based object segmentation | ROS 2, C++, EtherCAT, OpenCV, Intel RealSense, Ouster LiDAR |
| [autonomous-navigation](https://github.com/geralmedrobots/Miguel_Robo) | Mapping, localisation and autonomous navigation on the same base | ROS 2, C++, EtherCAT, Nav2, SLAM Toolbox, Cartographer |
| [ultrabotOS](ultrabotOS) | Software releases, process supervision and monitoring for a robot fleet, run on simulated robots | C++20, Go, gRPC, PostgreSQL, React, Prometheus, Docker |
| [ros2](ros2) | agv-platform on ROS 2 Jazzy and Humble with a virtual robot: mapping, navigation and simulated missions. For development only | ROS 2, Gazebo, Nav2, SLAM Toolbox, C++, Python |

The first two folders link to their own repositories. ultrabotOS and ros2 live in this one.
