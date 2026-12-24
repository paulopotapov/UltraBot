// The original asks "did the callback return SUCCESS?" in a way that does not compile. This runs
// every transition with every outcome and compares three ways to ask: by the state that was
// reached, by the result of the callback, and by both, with the rclcpp_lifecycle of the workspace.
#include <gtest/gtest.h>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/version.h>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp_lifecycle/lifecycle_node.hpp>

#include <memory>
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
  explicit Scripted(const rclcpp::NodeOptions & options)
  : LifecycleNode("scripted", options) {}

  std::string failing;   // the transition that does not succeed
  std::string outcome;   // how: "FAILURE", "ERROR" or "throws"
  Return recovery{Return::FAILURE};  // of on_error; without one, rclcpp_lifecycle returns SUCCESS
  bool called{false};

  Return on_configure(const rclcpp_lifecycle::State &) override {return run("configure");}
  Return on_activate(const rclcpp_lifecycle::State &) override {return run("activate");}
  Return on_deactivate(const rclcpp_lifecycle::State &) override {return run("deactivate");}
  Return on_cleanup(const rclcpp_lifecycle::State &) override {return run("cleanup");}
  Return on_error(const rclcpp_lifecycle::State &) override {return recovery;}

private:
  Return run(const std::string & name)
  {
    if (name != failing) {return Return::SUCCESS;}
    called = true;
    if (outcome == "SUCCESS") {return Return::SUCCESS;}
    if (outcome == "context ends during") {
      get_node_base_interface()->get_context()->shutdown("scripted");
      return Return::SUCCESS;
    }
    if (outcome == "FAILURE") {return Return::FAILURE;}
    if (outcome == "ERROR") {return Return::ERROR;}
    throw std::runtime_error("scripted");
  }
};

struct Answer
{
  bool state;   // the state that a successful transition leads to was reached
  bool result;  // the callback returned SUCCESS
  bool called;
};

Answer ask(const std::string & transition, const std::string & outcome, Return recovery)
{
  auto context = std::make_shared<rclcpp::Context>();
  context->init(0, nullptr);
  Scripted node(rclcpp::NodeOptions().context(context));
  node.failing = transition;
  node.outcome = outcome;
  node.recovery = recovery;
  if (transition != "configure") {node.configure();}
  if (transition == "deactivate") {node.activate();}
  if (outcome == "context ended before") {context->shutdown("scripted");}

  Return result = Return::ERROR;
  bool state;
  if (transition == "configure") {
    state = node.configure(result).id() == State::PRIMARY_STATE_INACTIVE;
  } else if (transition == "activate") {
    state = node.activate(result).id() == State::PRIMARY_STATE_ACTIVE;
  } else if (transition == "deactivate") {
    state = node.deactivate(result).id() == State::PRIMARY_STATE_INACTIVE;
  } else {
    state = node.cleanup(result).id() == State::PRIMARY_STATE_UNCONFIGURED;
  }
  return {state, result == Return::SUCCESS, node.called};
}
}  // namespace

TEST(LifecycleMapping, ResultAndStateSeeEveryFailure)
{
  std::set<std::string> state_misses, result_misses, both_miss;
  int compared = 0;
  for (const std::string transition : {"configure", "activate", "deactivate", "cleanup"}) {
    for (const std::string outcome :
      {"SUCCESS", "FAILURE", "ERROR", "throws", "context ended before"})
    {
      for (const auto recovery : {Return::SUCCESS, Return::FAILURE}) {
        const Answer answer = ask(transition, outcome, recovery);
        compared++;
        const std::string name = transition + "/" + outcome + "/" +
          (recovery == Return::SUCCESS ? "recovers" : "does not recover");
        if (outcome == "SUCCESS") {
          EXPECT_TRUE(answer.state && answer.result) << name;
          continue;
        }
        if (answer.state) {state_misses.insert(name);}
        if (answer.result) {result_misses.insert(name);}
        if (answer.state && answer.result) {both_miss.insert(name);}
        if (outcome == "context ended before") {EXPECT_FALSE(answer.called) << name;}
      }
    }
  }
  EXPECT_EQ(compared, 40);
  // Only the state, as in comparison/0002-states-only.patch: a cleanup that fails and that
  // on_error() recovers from ends in the same state as a good one
  EXPECT_EQ(state_misses, (std::set<std::string>{"cleanup/ERROR/recovers", "cleanup/throws/recovers"}));
  // Only the result, as the original compares
  EXPECT_EQ(result_misses, std::set<std::string>{});
  // Both, as in patch 0002
  EXPECT_EQ(both_miss, std::set<std::string>{});
}

// The case that the result alone cannot see: the callback returns SUCCESS and ROS 2 does not finish
// the transition. Jazzy then stays in the old state. Humble completes it, so nothing failed there.
TEST(LifecycleMapping, TheContextEndsDuringTheCallback)
{
  for (const std::string transition : {"configure", "activate", "deactivate", "cleanup"}) {
    const Answer answer = ask(transition, "context ends during", Return::SUCCESS);
    EXPECT_TRUE(answer.called && answer.result) << transition;
#if RCLCPP_VERSION_GTE(28, 0, 0)
    EXPECT_FALSE(answer.state) << transition;
#else
    EXPECT_TRUE(answer.state) << transition;
#endif
  }
}

TEST(LifecycleMapping, WithoutOnErrorANodeRecovers)
{
  rclcpp::init(0, nullptr);
  rclcpp_lifecycle::LifecycleNode node("plain");
  EXPECT_EQ(node.on_error(node.get_current_state()), Return::SUCCESS);
  rclcpp::shutdown();
}

int main(int argc, char ** argv)
{
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
