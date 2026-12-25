// The robot without hardware and without a simulator: the driver node of agv-platform and the sensor
// node on virtual devices. There is no EtherCAT code in this program.
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "ultrabot_drivers/simulated_robot.hpp"
#include "ultrabot_drivers/virtual_drive.hpp"
#include "ultrabot_drivers/virtual_sensors.hpp"

using ultrabot::Pose2D;

namespace
{
/// x1 y1 x2 y2 of each wall, one after the other.
std::vector<ultrabot::Segment> toWalls(const std::vector<double> & numbers)
{
  if (numbers.size() % 4 != 0) {
    throw std::invalid_argument("walls needs four numbers per wall");
  }
  std::vector<ultrabot::Segment> walls;
  for (size_t i = 0; i < numbers.size(); i += 4) {
    walls.push_back({numbers[i], numbers[i + 1], numbers[i + 2], numbers[i + 3]});
  }
  return walls;
}
}  // namespace

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  int status = 1;
  {
    auto simulation = std::make_shared<ultrabot::SimulationNode>();
    ultrabot::VirtualDrive::Geometry geometry;
    geometry.wheel_separation = simulation->declare_parameter("wheel_separation", geometry.wheel_separation);
    geometry.wheel_diameter = simulation->declare_parameter("wheel_diameter", geometry.wheel_diameter);
    auto drive = std::make_shared<ultrabot::VirtualDrive>(geometry, 0.05, simulation->start());

    // An invented room of 6 m by 4 m, when nothing else is given
    const auto walls = toWalls(simulation->declare_parameter("walls", std::vector<double>{
      -2, -2, 4, -2, 4, -2, 4, 2, 4, 2, -2, 2, -2, 2, -2, -2}));
    ultrabot::VirtualLidar::Config config;
    config.samples = static_cast<int>(simulation->declare_parameter("lidar_samples", config.samples));
    config.range_min = simulation->declare_parameter("lidar_range_min", config.range_min);
    config.range_max = simulation->declare_parameter("lidar_range_max", config.range_max);
    config.noise_stddev = simulation->declare_parameter("lidar_noise", 0.01);
    const double lidar_x = simulation->declare_parameter("lidar_x", 0.0);
    auto lidar = std::make_shared<ultrabot::VirtualLidar>(
      walls, [drive, lidar_x] {
        Pose2D pose = drive->truePose();
        pose.x += lidar_x * std::cos(pose.yaw);
        pose.y += lidar_x * std::sin(pose.yaw);
        return pose;
      }, config);

    const double metres_per_mrpm = 3.14159265358979323846 * geometry.wheel_diameter / 60000.0;
    const auto motion = [drive, metres_per_mrpm, separation = geometry.wheel_separation] {
        const auto [left, right] = drive->trueVelocity();
        return std::pair<double, double>{
          (left + right) / 2.0 * metres_per_mrpm, (right - left) * metres_per_mrpm / separation};
      };
    auto imu = std::make_shared<ultrabot::VirtualImu>(motion, 0.02);

    simulation->offerFaults({
        [drive](ultrabot::DriveFault fault) {drive->setFault(fault);},
        [lidar](bool available) {lidar->setAvailable(available);},
        [imu](bool available) {imu->setAvailable(available);}});
    const auto truth = simulation->create_wall_timer(
      std::chrono::milliseconds(20), [node = simulation.get(), drive, motion] {
        const auto [forward, yaw_rate] = motion();
        node->publishTruth(drive->truePose(), forward, yaw_rate);
      });
    status = ultrabot::runRobot(simulation, drive, drive, lidar, imu);
  }
  rclcpp::shutdown();
  return status;
}
