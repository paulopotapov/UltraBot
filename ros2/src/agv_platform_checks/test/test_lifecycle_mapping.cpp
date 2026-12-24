// Patch 0002 replaces "the callback returned SUCCESS", which does not compile, by "the node reached
// the state that a successful transition leads to". This runs every transition with every outcome
// and compares the two questions, with the rclcpp_lifecycle that the workspace is built with.
#include <gtest/gtest.h>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp_lifecycle/lifecycle_node.hpp>

#include <set>
#include <stdexcept>
#include <string>

using lifecycle_msgs::msg::State;
using Return = rclcpp_lifecycle::node_interfaces::LifecycleNodeInterface::CallbackReturn;

namespace
{
class Scripted : public rclcpp_lifecycle::LifecycleNode
{
public:
  Scripted()
  : LifecycleNode("scripted") {}

  std::string failing;   // the transition that does not succeed
  std::string outcome;   // how: "FAILURE", "ERROR" or "throws"
  Return recovery{Return::FAILURE};  // of on_error; the default of rclcpp_lifecycle is FAILURE

  Return on_configure(const rclcpp_lifecycle::State &) override {return run("configure");}
  Return on_activate(const rclcpp_lifecycle::State &) override {return run("activate");}
  Return on_deactivate(const rclcpp_lifecycle::State &) override {return run("deactivate");}
  Return on_cleanup(const rclcpp_lifecycle::State &) override {return run("cleanup");}
  Return on_error(const rclcpp_lifecycle::State &) override {return recovery;}

private:
  Return run(const std::string & name)
  {
    if (name != failing || outcome == "SUCCESS") {return Return::SUCCESS;}
    if (outcome == "FAILURE") {return Return::FAILURE;}
    if (outcome == "ERROR") {return Return::ERROR;}
    throw std::runtime_error("scripted");
  }
};
}  // namespace

TEST(LifecycleMapping, StateReachedAnswersTheSameQuestionExceptOnce)
{
  std::set<std::string> differ;
  int compared = 0;
  for (const std::string transition : {"configure", "activate", "deactivate", "cleanup"}) {
    for (const std::string outcome : {"SUCCESS", "FAILURE", "ERROR", "throws"}) {
      for (const auto recovery : {Return::SUCCESS, Return::FAILURE}) {
        Scripted node;
        node.failing = transition;
        node.outcome = outcome;
        node.recovery = recovery;
        // The check of patch 0002, state by state
        uint8_t reached, expected;
        if (transition == "configure") {
          reached = node.configure().id();
          expected = State::PRIMARY_STATE_INACTIVE;
        } else {
          node.configure();
          if (transition == "activate") {
            reached = node.activate().id();
            expected = State::PRIMARY_STATE_ACTIVE;
          } else if (transition == "deactivate") {
            node.activate();
            reached = node.deactivate().id();
            expected = State::PRIMARY_STATE_INACTIVE;
          } else {
            reached = node.cleanup().id();
            expected = State::PRIMARY_STATE_UNCONFIGURED;
          }
        }
        compared++;
        if ((reached == expected) != (outcome == "SUCCESS")) {
          differ.insert(transition + "/" + outcome + "/" +
            (recovery == Return::SUCCESS ? "recovered" : "not recovered"));
        }
      }
    }
  }
  EXPECT_EQ(compared, 32);
  // A failed cleanup that on_error recovers from ends in the state that a good cleanup ends in.
  // main() then leaves out one log line, and the driver returns 0 instead of 1. At that point the
  // node is already deactivated and the process ends either way.
  EXPECT_EQ(differ, (std::set<std::string>{"cleanup/ERROR/recovered", "cleanup/throws/recovered"}));
}

int main(int argc, char ** argv)
{
  testing::InitGoogleTest(&argc, argv);
  rclcpp::init(argc, argv);
  const int result = RUN_ALL_TESTS();
  rclcpp::shutdown();
  return result;
}
