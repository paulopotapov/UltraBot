// ubos-stress: bounded CPU or memory load that always ends by itself.
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr const char* kUsage =
    "usage: ubos-stress cpu --percent 1-200 --duration-ms 1-120000\n"
    "       ubos-stress memory --mib 1-256 --duration-ms 1-120000\n";

std::optional<unsigned> number(const std::map<std::string, std::string>& options,
                               const char* name, unsigned max) {
  const auto it = options.find(name);
  if (it == options.end()) return std::nullopt;
  char* end = nullptr;
  const auto value = std::strtoul(it->second.c_str(), &end, 10);
  if (it->second.empty() || *end != '\0' || value < 1 || value > max) return std::nullopt;
  return static_cast<unsigned>(value);
}

// Busy for `percent` of every 50 ms slice.
void burn(unsigned percent, Clock::time_point until) {
  constexpr milliseconds kSlice{50};
  for (auto slice = Clock::now(); slice < until; slice += kSlice) {
    const auto busy_until = slice + kSlice * percent / 100;
    while (Clock::now() < std::min(busy_until, until)) {
    }
    std::this_thread::sleep_until(std::min(slice + kSlice, until));
  }
}

int hold_memory(std::size_t bytes, Clock::time_point until) {
  void* memory =
      ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED) {
    std::perror("mmap");
    return 1;
  }
  const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  auto* bytes_ptr = static_cast<volatile unsigned char*>(memory);
  unsigned char value = 1;
  // Touched again and again so that the pages stay resident.
  while (Clock::now() < until) {
    for (std::size_t i = 0; i < bytes && Clock::now() < until; i += page) bytes_ptr[i] = value;
    ++value;
    std::this_thread::sleep_until(std::min(Clock::now() + milliseconds(500), until));
  }
  ::munmap(memory, bytes);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  std::map<std::string, std::string> options;
  for (int i = 2; i + 1 < argc; i += 2) options[argv[i]] = argv[i + 1];
  const auto duration = number(options, "--duration-ms", 120000);
  const auto percent = number(options, "--percent", 200);
  const auto mib = number(options, "--mib", 256);
  if (!duration || (mode == "cpu" ? !percent : mode != "memory" || !mib)) {
    std::fputs(kUsage, stderr);
    return 2;
  }
  // Second line of defence should the loops below ever stall.
  ::alarm(*duration / 1000 + 2);
  const auto until = Clock::now() + milliseconds(*duration);
  if (mode == "memory") return hold_memory(std::size_t{*mib} << 20U, until);
  std::vector<std::thread> threads;
  for (unsigned left = *percent; left > 0; left -= std::min(left, 100U)) {
    threads.emplace_back(burn, std::min(left, 100U), until);
  }
  for (auto& thread : threads) thread.join();
  return 0;
}
