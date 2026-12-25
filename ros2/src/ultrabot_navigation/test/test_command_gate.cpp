#include <gtest/gtest.h>

#include <cmath>

#include "ultrabot_navigation/command_gate.hpp"

using ultrabot::CommandGate;

namespace
{
CommandGate gate() {return CommandGate({-0.04, 0.15, 0.19, 0.4, 0.7});}

void expectZero(const CommandGate::Decision & decision, bool with_reason)
{
  ASSERT_TRUE(decision.speed);
  EXPECT_EQ(decision.speed->linear, 0.0);
  EXPECT_EQ(decision.speed->angular, 0.0);
  EXPECT_EQ(!decision.reason.empty(), with_reason);
}
}  // namespace

TEST(CommandGate, LetsAnAllowedSpeedThrough)
{
  auto g = gate();
  g.onGoal(true);
  g.onCommand({0.15, -0.19}, 10.0);
  const auto decision = g.decide(10.1, 0.1);
  ASSERT_TRUE(decision.speed);
  EXPECT_EQ(decision.speed->linear, 0.15);
  EXPECT_EQ(decision.speed->angular, -0.19);
}

TEST(CommandGate, SaysNothingWhenNobodyAsks)
{
  EXPECT_FALSE(gate().decide(10.0, 0.1).speed);
}

TEST(CommandGate, StopsAndThenFallsSilentWhenTheWishesEnd)
{
  auto g = gate();
  g.onGoal(true);
  g.onCommand({0.1, 0.0}, 10.0);
  expectZero(g.decide(10.5, 0.1), false);
  expectZero(g.decide(12.8, 0.1), false);
  EXPECT_FALSE(g.decide(13.0, 0.1).speed);
}

TEST(CommandGate, HoldsARobotThatDoesNotKnowItsPlace)
{
  auto g = gate();
  g.onGoal(true);
  g.onCommand({0.1, 0.0}, 10.0);
  expectZero(g.decide(10.1, std::nullopt), true);
  expectZero(g.decide(10.1, 0.8), true);
  expectZero(g.decide(10.1, -5.0), true);  // a place from the future: a clock is wrong
  expectZero(g.decide(10.1, std::nan("")), true);
}

TEST(CommandGate, RefusesSpeedsThatAreNotAllowed)
{
  for (const ultrabot::Speed speed : {
      ultrabot::Speed{0.2, 0.0}, {-0.1, 0.0}, {0.1, 0.3}, {0.1, -0.3}, {std::nan(""), 0.0}, {0.1, std::nan("")},
      {INFINITY, 0.0}})
  {
    auto g = gate();
    g.onGoal(true);
    g.onCommand(speed, 10.0);
    expectZero(g.decide(10.1, 0.1), true);
  }
}

TEST(CommandGate, AStopEndsTheGoal)
{
  auto g = gate();
  g.onGoal(true);
  g.onStop(true);
  EXPECT_TRUE(g.unwanted());
  g.onStop(false);  // released, but the old goal is still there
  g.onCommand({0.1, 0.0}, 10.0);
  EXPECT_TRUE(g.unwanted());
  expectZero(g.decide(10.1, 0.1), true);
  g.onGoal(false);
  EXPECT_FALSE(g.unwanted());
  g.onGoal(true);  // a new one
  EXPECT_FALSE(g.unwanted());
  EXPECT_EQ(g.decide(10.1, 0.1).speed->linear, 0.1);
}

TEST(CommandGate, GoalsDuringAStopAreUnwanted)
{
  auto g = gate();
  g.onStop(true);
  g.onGoal(true);
  EXPECT_TRUE(g.unwanted());
}

TEST(CommandGate, NothingMovesWithoutAGoal)
{
  auto g = gate();
  g.onCommand({0.1, 0.0}, 10.0);
  expectZero(g.decide(10.1, 0.1), false);
}
