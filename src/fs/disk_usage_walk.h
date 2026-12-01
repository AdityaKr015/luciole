#pragma once

#include "fs/cancel_token.h"
#include "fs/disk_usage.h"

#include <cstddef>
#include <functional>
#include <limits>

namespace luciole {
  struct DiskUsageLimits {
    // Unbounded by default so a scan can be exact; the caller picks how much of a tree to keep in memory.
    std::size_t items = std::numeric_limits<std::size_t>::max();
    std::size_t depth = 128;
  };

  // Worker entry point. Builds a sorted DiskUsageTree with allocated block sizes and hardlink deduplication.
  DiskUsageSnapshot walkDiskUsage(
      const Location& root, const CancelToken& token, const std::function<void(const DiskUsageSnapshot&)>& progress,
      DiskUsageLimits limits = {}
  );
} // namespace luciole
