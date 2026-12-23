#include "ubos/service_spec.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace ubos {

std::vector<ServiceSpec> dependency_order(std::vector<ServiceSpec> services) {
  std::set<std::string> names;
  for (const auto& service : services) {
    if (!names.insert(service.name).second) {
      throw std::invalid_argument("duplicate service " + service.name);
    }
  }
  for (const auto& service : services) {
    for (const auto& dependency : service.depends_on) {
      if (!names.contains(dependency)) {
        throw std::invalid_argument(service.name + " depends on unknown service " + dependency);
      }
    }
  }
  std::vector<ServiceSpec> ordered;
  std::set<std::string> placed;
  while (!services.empty()) {
    const auto next = std::find_if(services.begin(), services.end(), [&](const auto& service) {
      return std::all_of(service.depends_on.begin(), service.depends_on.end(),
                         [&](const auto& d) { return placed.contains(d); });
    });
    if (next == services.end()) {
      throw std::invalid_argument("dependency cycle at service " + services.front().name);
    }
    placed.insert(next->name);
    ordered.push_back(std::move(*next));
    services.erase(next);
  }
  return ordered;
}

}  // namespace ubos
