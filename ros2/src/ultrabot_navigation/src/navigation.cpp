// The one autonomous source of the arbitrator: cmd_vel_checked -> cmd_vel_auto.
//
// Only this process has the right to cmd_vel_auto, so nothing of Nav2 reaches the arbitrator without
// passing here. It lets a speed through while there is a goal and the robot knows where it is, and cancels
// the goal when the supervisor stops the robot. Not a safety function.
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>

#include <action_msgs/msg/goal_status_array.hpp>
#include <geometry_msgs/msg/twist.hpp>
#include <nav2_msgs/action/navigate_to_pose.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp_action/rclcpp_action.hpp>
#include <std_msgs/msg/bool.hpp>
#include <tf2_ros/buffer.h>
#include <tf2_ros/transform_listener.h>

#include "ultrabot_navigation/command_gate.hpp"

using action_msgs::msg::GoalStatus;
using nav2_msgs::action::NavigateToPose;

class Navigation : public rclcpp::Node
{
public:
  Navigation()
  : Node("navigation"),
    gate_({declare_parameter("min_linear", -0.04), declare_parameter("max_linear", 0.15),
        declare_parameter("max_angular", 0.19), declare_parameter("command_timeout", 0.4),
        declare_parameter("place_timeout", 0.7)}),
    buffer_(get_clock()), listener_(buffer_, this)
  {
    speed_pub_ = create_publisher<geometry_msgs::msg::Twist>("cmd_vel_auto", 10);
    speed_sub_ = create_subscription<geometry_msgs::msg::Twist>(
      "cmd_vel_checked", 10, [this](geometry_msgs::msg::Twist::ConstSharedPtr message) {
        gate_.onCommand({message->linear.x, message->angular.z}, seconds());
      });
    stop_sub_ = create_subscription<std_msgs::msg::Bool>(
      "safety_stop", 10, [this](std_msgs::msg::Bool::ConstSharedPtr message) {gate_.onStop(message->data);});
    goals_sub_ = create_subscription<action_msgs::msg::GoalStatusArray>(
      "navigate_to_pose/_action/status", rclcpp::QoS(1).transient_local(),
      [this](action_msgs::msg::GoalStatusArray::ConstSharedPtr message) {
        gate_.onGoal(std::any_of(message->status_list.begin(), message->status_list.end(),
          [](const GoalStatus & goal) {
            return goal.status == GoalStatus::STATUS_ACCEPTED || goal.status == GoalStatus::STATUS_EXECUTING ||
                   goal.status == GoalStatus::STATUS_CANCELING;
          }));
      });
    goals_ = rclcpp_action::create_client<NavigateToPose>(this, "navigate_to_pose");
    timer_ = create_wall_timer(std::chrono::milliseconds(50), [this] {onTimer();});
  }

private:
  static double seconds()
  {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  std::optional<double> placeAge()
  {
    try {
      const auto place = buffer_.lookupTransform("map", "base_link", tf2::TimePointZero);
      return (now() - rclcpp::Time(place.header.stamp)).seconds();
    } catch (const tf2::TransformException &) {
      return std::nullopt;
    }
  }

  void onTimer()
  {
    if (gate_.unwanted() && seconds() - cancelled_at_ > 1.0) {
      cancelled_at_ = seconds();
      goals_->async_cancel_all_goals();
    }
    const auto decision = gate_.decide(seconds(), placeAge());
    if (!decision.reason.empty()) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 2000, "Holding the robot: %s", decision.reason.c_str());
    }
    if (decision.speed) {
      geometry_msgs::msg::Twist message;
      message.linear.x = decision.speed->linear;
      message.angular.z = decision.speed->angular;
      speed_pub_->publish(message);
    }
  }

  ultrabot::CommandGate gate_;
  tf2_ros::Buffer buffer_;
  tf2_ros::TransformListener listener_;
  rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr speed_pub_;
  rclcpp::Subscription<geometry_msgs::msg::Twist>::SharedPtr speed_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr stop_sub_;
  rclcpp::Subscription<action_msgs::msg::GoalStatusArray>::SharedPtr goals_sub_;
  rclcpp_action::Client<NavigateToPose>::SharedPtr goals_;
  double cancelled_at_{0.0};
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<Navigation>());
  rclcpp::shutdown();
  return 0;
}
