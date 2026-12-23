#include <chrono>
#include <exception>
#include <iostream>

#include "line_socket.hpp"
#include "motion_hold.hpp"
#include "service_runtime.hpp"

int main() {
  using namespace ubos::sim;
  try {
    blockTerminationSignals();
    const auto env = ServiceEnvironment::fromProcess();
    MotionHold motion(makeMockDrive());
    if (!motion.start()) {
      std::cerr << "motion-mock: mock drive did not initialize" << std::endl;
      return 1;
    }
    motion.hold();
    LineServer health(env.health_sock, [&motion](std::string_view request) -> std::string {
      if (request != "HEALTH") return "FAIL unknown request";
      return motion.health();
    });
    health.start();
    logLine("motion-mock " SIM_VERSION " started: zero-velocity hold on a mock drive, no motion interface");
    while (!waitForTermination(std::chrono::milliseconds(50))) motion.hold();
    logLine("motion-mock stopping");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "motion-mock: " << error.what() << std::endl;
    return 1;
  }
}
