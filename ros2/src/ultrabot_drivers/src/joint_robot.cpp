// The driver node of agv-platform on the wheel joints of an external simulator (Gazebo).
#include <memory>

#include <rclcpp/executors/multi_threaded_executor.hpp>
#include <rclcpp/rclcpp.hpp>

#include "somanet_lifecycle_node.hpp"
#include "ultrabot_drivers/joint_drive.hpp"

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  {
    auto io = std::make_shared<rclcpp::Node>("joint_drive");
    auto drive = std::make_shared<ultrabot::JointDrive>(io);
    auto driver = std::make_shared<SomanetLifecycleNode>(drive);
    rclcpp::executors::MultiThreadedExecutor executor(rclcpp::ExecutorOptions(), 2);
    executor.add_node(io);
    executor.add_node(driver->get_node_base_interface());
    executor.spin();
    drive->registerUpdateCallback(nullptr);
  }
  rclcpp::shutdown();
  return 0;
}
