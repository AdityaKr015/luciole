#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>

namespace luciole {
  enum class StorageKind : std::uint8_t { Unknown, SolidState, Spinning };

  // What /proc/self/mountinfo says a mount is backed by: a device number, which is 0:n for btrfs and other
  // filesystems without a single block device, and the mount source, such as /dev/nvme0n1p2.
  struct MountDevice {
    dev_t device = 0;
    std::string source;
  };
  std::optional<MountDevice> mountDevice(std::string_view mountinfo, std::uint64_t mountId);

  // Reads the block device's queue/rotational flag under `sysfs`; a partition reports its whole disk's flag.
  StorageKind blockStorageKind(dev_t device, const std::filesystem::path& sysfs = "/sys");

  // Worker-only. The kind of disk holding `path`, or Unknown for network, memory and virtual filesystems.
  StorageKind storageKind(const std::string& path);
} // namespace luciole
