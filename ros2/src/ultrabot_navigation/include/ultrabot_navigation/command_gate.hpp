#pragma once

#include <cmath>
#include <optional>
#include <string>

namespace ultrabot
{

struct Speed
{
  double linear{0.0};
  double angular{0.0};
};

/// Decides what of the navigation's wishes goes on to the arbitrator. Not a safety function.
class CommandGate
{
public:
  struct Limits
  {
    double min_linear, max_linear, max_angular;  // m/s, m/s, rad/s
    double command_timeout;                      // s
    double place_timeout;                        // s
  };

  struct Decision
  {
    std::optional<Speed> speed;  // nothing: say nothing
    std::string reason;          // why it is zero although something else was asked for
  };

  explicit CommandGate(const Limits & limits)
  : limits_(limits) {}

  void onCommand(const Speed & speed, double now)
  {
    asked_ = speed;
    asked_at_ = now;
  }

  /// A stop ends the goal. Otherwise the robot would drive off by itself when somebody releases the stop.
  void onStop(bool stopped)
  {
    stopped_ = stopped;
    held_ = held_ || stopped;
    letGo();
  }

  void onGoal(bool active)
  {
    goal_active_ = active;
    letGo();
  }

  /// Whether the goal has to be cancelled.
  bool unwanted() const {return held_ && goal_active_;}

  /// `place_age`: seconds since the robot knew its place on the map, or nothing when it never did.
  Decision decide(double now, std::optional<double> place_age) const
  {
    if (!asked_at_ || now - *asked_at_ > limits_.command_timeout + kZeros) {
      return {};
    }
    if (now - *asked_at_ > limits_.command_timeout) {
      return {Speed{}, ""};  // the arbitrator would repeat the last speed for two seconds
    }
    if (asked_.linear == 0.0 && asked_.angular == 0.0) {
      return {Speed{}, ""};
    }
    if (held_) {
      return {Speed{}, "it was stopped, and needs a new goal"};
    }
    if (!goal_active_) {
      return {Speed{}, ""};  // the smoother of Nav2 goes on for a second after a goal has ended
    }
    if (!place_age || !(std::abs(*place_age) <= limits_.place_timeout)) {
      return {Speed{}, "the robot does not know where it is"};
    }
    // Written so that a speed that is no number is refused too
    if (!(asked_.linear >= limits_.min_linear - kRounding && asked_.linear <= limits_.max_linear + kRounding &&
      std::abs(asked_.angular) <= limits_.max_angular + kRounding))
    {
      return {Speed{}, "the speed is not allowed"};
    }
    return {asked_, ""};
  }

private:
  void letGo() {held_ = held_ && (stopped_ || goal_active_);}

  static constexpr double kZeros = 2.5;  // seconds
  static constexpr double kRounding = 1e-3;
  Limits limits_;
  Speed asked_;
  std::optional<double> asked_at_;
  bool stopped_{false}, goal_active_{false}, held_{false};
};

}  // namespace ultrabot
