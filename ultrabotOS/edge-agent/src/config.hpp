#pragma once

#include <filesystem>
#include <string>

namespace ubos {

struct Config {
  std::string device_id;
  std::string profile;
  bool is_virtual = false;
  std::string enroll_addr;  // host:port
  std::string fleet_addr;   // host:port
  std::string server_name;  // name expected in the server certificate
  std::filesystem::path ca_file;
  std::filesystem::path enrollment_token_file;
  std::filesystem::path trusted_keys_dir = "/etc/ultrabotos/trusted-keys";
  std::filesystem::path state_dir = "/var/lib/ultrabotos";
  std::filesystem::path run_dir = "/run/ultrabotos";
  std::string service_user;
  std::string network_interface = "eth0";  // target of lab network faults
  std::string log_level = "info";
};

bool valid_device_id(const std::string& id);
// Throws std::runtime_error naming the offending field.
Config parse_config(const std::string& json);

}  // namespace ubos
