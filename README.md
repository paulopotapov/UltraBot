# UltraBot

UltraBot is a hospital disinfection robot. This repository brings its software together in one place.

| Folder | What it is | Main technologies |
| --- | --- | --- |
| [agv-platform](https://github.com/geralmedrobots/ultrabot_coding_robtic) | Mobile base control, safety supervision and depth-based object segmentation | ROS 2, C++, EtherCAT, OpenCV, Intel RealSense, Ouster LiDAR |
| [autonomous-navigation](https://github.com/geralmedrobots/Miguel_Robo) | Mapping, localisation and autonomous navigation on the same base | ROS 2, C++, EtherCAT, Nav2, SLAM Toolbox, Cartographer |
| [ultrabotOS](ultrabotOS) | Software releases, process supervision and monitoring for a robot fleet, run on simulated robots | C++20, Go, gRPC, PostgreSQL, React, Prometheus, Docker |

The first two folders link to their own repositories. ultrabotOS lives in this one.
