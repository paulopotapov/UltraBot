#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ubos/recovery.hpp"

namespace ubos {

struct ServiceSpec {
  std::string name;
  std::string exec;  // relative to the release directory
  std::vector<std::string> args;
  std::vector<std::string> depends_on;
  bool critical = false;
  RecoveryPolicy policy;
  std::uint64_t memory_limit_bytes = 0;
  std::uint64_t max_open_files = 0;
};

// Dependencies before dependents; ties keep the declared order. Throws
// std::invalid_argument for duplicates, unknown dependencies and cycles.
std::vector<ServiceSpec> dependency_order(std::vector<ServiceSpec> services);

}  // namespace ubos
