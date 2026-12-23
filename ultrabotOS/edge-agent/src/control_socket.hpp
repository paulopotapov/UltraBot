#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <thread>

#include "ubos/unique_fd.hpp"

namespace ubos {

// The local, read-only control socket. One request per connection: "STATUS"
// is answered with one line of JSON, anything else with an error.
class ControlSocket {
 public:
  ControlSocket(std::filesystem::path path, std::function<std::string()> status);
  ~ControlSocket();
  ControlSocket(const ControlSocket&) = delete;
  ControlSocket& operator=(const ControlSocket&) = delete;

 private:
  void run();
  void serve(int client) const;

  std::filesystem::path path_;
  std::function<std::string()> status_;
  UniqueFd listener_;
  UniqueFd stop_;
  std::thread thread_;
};

}  // namespace ubos
