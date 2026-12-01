// Headless disk usage benchmark: one walkDiskUsage() call per measured run over a native folder.
// Prints one JSON object per measured run on stdout. Usage: luciole-disk-usage-bench <folder> [runs]

#include "fs/disk_usage_walk.h"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <print>
#include <string_view>
#include <sys/resource.h>

namespace {
  using Clock = std::chrono::steady_clock;

  double processCpuMs() {
    timespec value{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &value);
    return (static_cast<double>(value.tv_sec) * 1e3) + (static_cast<double>(value.tv_nsec) / 1e6);
  }

  // Highest resident memory of the process so far, which includes the tree the last run kept alive.
  long peakResidentMiB() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_maxrss / 1024;
  }
} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::println(stderr, "usage: {} <folder> [runs]", argv[0]);
    return EXIT_FAILURE;
  }
  int runs = 3;
  if (argc > 2) {
    const std::string_view text(argv[2]);
    if (std::from_chars(text.data(), text.data() + text.size(), runs).ec != std::errc{} || runs < 1) {
      std::println(stderr, "runs must be a positive number");
      return EXIT_FAILURE;
    }
  }
  const auto root = luciole::Location::fromPath(argv[1]);
  const luciole::DiskUsageLimits unbounded{.items = static_cast<std::size_t>(-1)};
  for (int run = 0; run < runs; ++run) {
    const double cpuStart = processCpuMs();
    const auto start = Clock::now();
    const auto snapshot = luciole::walkDiskUsage(root, {}, [](const auto&) {}, unbounded);
    const double wallMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    std::println(
        R"({{"run":{},"wall_ms":{:.1f},"cpu_ms":{:.1f},"peak_rss_mib":{},"bytes":{},"files":{},"folders":{},)"
        R"("nodes":{},"unavailable":{},"skipped_mounts":{},"partial":{}}})",
        run, wallMs, processCpuMs() - cpuStart, peakResidentMiB(), snapshot.bytes, snapshot.files, snapshot.folders,
        snapshot.tree ? snapshot.tree->nodes.size() : 0, snapshot.unavailable, snapshot.skippedMounts,
        snapshot.partial()
    );
  }
}
