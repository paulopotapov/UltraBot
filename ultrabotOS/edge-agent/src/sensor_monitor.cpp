#include "sensor_monitor.hpp"

#include <cmath>
#include <nlohmann/json.hpp>

#include "ubos/text.hpp"
#include "ubos/unix_socket.hpp"

namespace ubos {

std::optional<std::vector<pb::SimulatedReading>> parse_readings(const std::string& text) {
  const auto list = nlohmann::json::parse(text, nullptr, false);
  if (!list.is_array() || list.size() > 64) return std::nullopt;
  std::vector<pb::SimulatedReading> readings;
  for (const auto& entry : list) {
    if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string() ||
        !entry.contains("value") || !entry["value"].is_number()) {
      return std::nullopt;
    }
    pb::SimulatedReading reading;
    reading.set_name(clean_text(entry["name"].get_ref<const std::string&>(), 64));
    reading.set_value(entry["value"].get<double>());
    if (!std::isfinite(reading.value())) return std::nullopt;
    if (entry.contains("unit") && entry["unit"].is_string()) {
      reading.set_unit(clean_text(entry["unit"].get_ref<const std::string&>(), 16));
    }
    readings.push_back(std::move(reading));
  }
  return readings;
}

SensorMonitor::SensorMonitor(const Supervisor& supervisor,
                             std::function<void(pb::DeviceEvent)> on_event)
    : supervisor_(supervisor), on_event_(std::move(on_event)) {}

std::vector<pb::SimulatedReading> SensorMonitor::poll(const std::string& experiment_id) {
  const auto service = supervisor_.service(kSensorService);
  // A service that is down is reported by the supervisor, not as a lost sensor.
  if (!service || service->state != ServiceState::kHealthy) return {};
  const auto answer = unix_request(supervisor_.socket_path(kSensorService), "READINGS", Millis(300));
  if (!answer) return {};
  auto readings = parse_readings(*answer).value_or(std::vector<pb::SimulatedReading>{});
  const auto now = std::chrono::steady_clock::now();
  if (readings.empty()) {
    if (seen_ && !disconnected_at_) {
      disconnected_at_ = now;
      experiment_id_ = experiment_id;
      pb::DeviceEvent event;
      event.set_kind("sensor.disconnected");
      event.set_severity("warning");
      event.set_service(kSensorService);
      event.set_experiment_id(experiment_id_);
      event.set_message("simulated sensors stopped delivering readings");
      on_event_(std::move(event));
    }
    return readings;
  }
  seen_ = true;
  if (disconnected_at_) {
    pb::DeviceEvent event;
    event.set_kind("sensor.reconnected");
    event.set_severity("info");
    event.set_service(kSensorService);
    event.set_experiment_id(experiment_id_);
    event.set_message("simulated sensors deliver readings again");
    (*event.mutable_attrs())["down_ms"] =
        std::to_string(std::chrono::duration_cast<Millis>(now - *disconnected_at_).count());
    disconnected_at_.reset();
    on_event_(std::move(event));
  }
  return readings;
}

}  // namespace ubos
