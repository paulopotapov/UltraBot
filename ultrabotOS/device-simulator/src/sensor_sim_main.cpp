#include <chrono>
#include <exception>
#include <iostream>

#include "line_socket.hpp"
#include "sensor_model.hpp"
#include "service_runtime.hpp"

int main() {
  using namespace ubos::sim;
  using Clock = std::chrono::steady_clock;
  try {
    blockTerminationSignals();
    const auto env = ServiceEnvironment::fromProcess();
    SensorModel model(env.device_id, static_cast<SensorModel::Features>(SIM_FEATURES), Clock::now());
    model.step(Clock::now());
    const auto handler = [&model](std::string_view request) {
      return model.handle(request, Clock::now());
    };
    LineServer data(env.sensorDataSocket(), handler);
    LineServer health(env.health_sock, handler);
    data.start();
    health.start();
    logLine("sensor-sim " SIM_VERSION " started: all readings are simulated");
    bool connected = true;
    while (!waitForTermination(std::chrono::milliseconds(100))) {
      const auto now = Clock::now();
      model.step(now);
      if (model.connected(now) != connected) {
        connected = !connected;
        logLine(connected ? "simulated sensors reconnected" : "simulated sensors disconnected");
      }
    }
    logLine("sensor-sim stopping");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "sensor-sim: " << error.what() << std::endl;
    return 1;
  }
}
