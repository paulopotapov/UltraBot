// The driver node of agv-platform on the mock drive of agv-platform. No hardware can be reached.
#include <chrono>
#include <memory>

#include <rclcpp/rclcpp.hpp>

#include "mock_driver.hpp"
#include "somanet_lifecycle_node.hpp"

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  auto drive = std::make_shared<MockDriver>();
  auto node = std::make_shared<SomanetLifecycleNode>(drive);
  node->configure();
  node->activate();
  // The real drive reports its speed in every cycle
  auto cycle = node->create_wall_timer(std::chrono::milliseconds(5), [drive] {drive->simulateCycle();});
  rclcpp::spin(node->get_node_base_interface());
  rclcpp::shutdown();
  return 0;
}
