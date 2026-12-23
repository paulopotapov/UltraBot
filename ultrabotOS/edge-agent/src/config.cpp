#include "config.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace ubos {

bool valid_device_id(const std::string& id) {
  const auto alnum = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
  return id.size() >= 3 && id.size() <= 63 && alnum(id.front()) &&
         std::all_of(id.begin(), id.end(), [&](char c) { return alnum(c) || c == '-'; });
}

Config parse_config(const std::string& text) {
  const auto root = nlohmann::json::parse(text, nullptr, false);
  if (!root.is_object()) throw std::runtime_error("agent.json is not a JSON object");
  Config config;
  const auto read = [&](const char* key, auto& target, bool required) {
    const auto it = root.find(key);
    if (it == root.end()) {
      if (required) throw std::runtime_error(std::string("agent.json: missing ") + key);
      return;
    }
    if (!it->is_string() || (required && it->template get<std::string>().empty())) {
      throw std::runtime_error(std::string("agent.json: not a usable text: ") + key);
    }
    target = it->template get<std::string>();
  };
  read("device_id", config.device_id, true);
  if (!valid_device_id(config.device_id)) throw std::runtime_error("agent.json: invalid device_id");
  read("profile", config.profile, true);
  // No default: a forgotten field must not enable fault injection.
  const auto is_virtual = root.find("virtual");
  if (is_virtual == root.end() || !is_virtual->is_boolean()) {
    throw std::runtime_error("agent.json: virtual must be true or false");
  }
  config.is_virtual = is_virtual->get<bool>();
  read("enroll_addr", config.enroll_addr, true);
  read("fleet_addr", config.fleet_addr, true);
  read("server_name", config.server_name, true);
  read("ca_file", config.ca_file, true);
  read("enrollment_token_file", config.enrollment_token_file, false);
  read("trusted_keys_dir", config.trusted_keys_dir, false);
  read("state_dir", config.state_dir, false);
  read("run_dir", config.run_dir, false);
  read("service_user", config.service_user, false);
  read("network_interface", config.network_interface, false);
  read("log_level", config.log_level, false);
  for (const auto& path : {config.ca_file, config.trusted_keys_dir, config.state_dir,
                           config.run_dir}) {
    if (!path.is_absolute()) throw std::runtime_error("agent.json: path is not absolute: " + path.string());
  }
  return config;
}

}  // namespace ubos
