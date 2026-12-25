// The servers of Nav2 in one process, with one key. The usual container loads them on request, and
// with keys the launch file has no right to ask.
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>
#include <rclcpp_components/component_manager.hpp>

namespace
{
struct Server
{
  std::string package, type;
  std::vector<std::string> remappings;
};

const std::vector<Server> kServers = {
  {"nav2_controller", "nav2_controller::ControllerServer", {"cmd_vel:=cmd_vel_nav"}},
  {"nav2_planner", "nav2_planner::PlannerServer", {}},
  {"nav2_behaviors", "behavior_server::BehaviorServer", {"cmd_vel:=cmd_vel_nav"}},
  {"nav2_velocity_smoother", "nav2_velocity_smoother::VelocitySmoother", {"cmd_vel:=cmd_vel_nav"}},
  {"nav2_collision_monitor", "nav2_collision_monitor::CollisionMonitor", {}},
  {"nav2_bt_navigator", "nav2_bt_navigator::BtNavigator", {}},
  // Last: it starts the others
  {"nav2_lifecycle_manager", "nav2_lifecycle_manager::LifecycleManager", {"__node:=navigation_manager"}},
};

/// Finds the libraries. As a node it does nothing: nobody has the right to ask it.
class Finder : public rclcpp_components::ComponentManager
{
public:
  using ComponentManager::ComponentManager;
  std::shared_ptr<rclcpp_components::NodeFactory> find(const Server & server)
  {
    for (const auto & resource : get_component_resources(server.package)) {
      if (resource.first == server.type) {
        return create_component_factory(resource);
      }
    }
    throw std::runtime_error(server.type + " is not installed");
  }
};
}  // namespace

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  {
    auto finder = std::make_shared<Finder>(
      std::weak_ptr<rclcpp::Executor>(), "nav2",
      rclcpp::NodeOptions().start_parameter_services(false).start_parameter_event_publisher(false));
    std::vector<rclcpp_components::NodeInstanceWrapper> nodes;
    std::vector<std::shared_ptr<rclcpp::Executor>> executors;
    std::vector<std::thread> threads;
    for (const auto & server : kServers) {
      std::vector<std::string> arguments{"--ros-args"};
      for (const auto & remapping : server.remappings) {
        arguments.insert(arguments.end(), {"-r", remapping});
      }
      nodes.push_back(finder->find(server)->create_node_instance(rclcpp::NodeOptions().arguments(arguments)));
      executors.push_back(std::make_shared<rclcpp::executors::SingleThreadedExecutor>());
      executors.back()->add_node(nodes.back().get_node_base_interface());
      threads.emplace_back([executor = executors.back()] {executor->spin();});
    }
    for (auto & thread : threads) {
      thread.join();
    }
    executors.clear();
    nodes.clear();  // before the libraries that made them
  }
  rclcpp::shutdown();
  return 0;
}
