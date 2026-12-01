#include "fs/storage_kind.h"

#include <fcntl.h>
#include <format>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/sysmacros.h>

namespace fs = std::filesystem;

std::optional<luciole::MountDevice> luciole::mountDevice(std::string_view mountinfo, std::uint64_t mountId) {
  const auto prefix = std::to_string(mountId) + " ";
  while (!mountinfo.empty()) {
    const auto end = mountinfo.find('\n');
    const auto line = mountinfo.substr(0, end);
    mountinfo.remove_prefix(end == std::string_view::npos ? mountinfo.size() : end + 1);
    if (!line.starts_with(prefix)) {
      continue;
    }
    // "<id> <parent> <major>:<minor> <root> <mount point> <options> [optional fields] - <type> <source> <options>"
    const auto separator = line.find(" - ");
    if (separator == std::string_view::npos) {
      return std::nullopt;
    }
    std::istringstream ids(std::string(line.substr(prefix.size(), separator - prefix.size())));
    std::istringstream filesystem(std::string(line.substr(separator + 3)));
    unsigned parent = 0, majorId = 0, minorId = 0;
    char colon = 0;
    MountDevice result;
    std::string type;
    if (!(ids >> parent >> majorId >> colon >> minorId) || colon != ':' || !(filesystem >> type >> result.source)) {
      return std::nullopt;
    }
    result.device = makedev(majorId, minorId);
    return result;
  }
  return std::nullopt;
}

luciole::StorageKind luciole::blockStorageKind(dev_t device, const fs::path& sysfs) {
  std::error_code error;
  auto block = fs::canonical(sysfs / "dev/block" / std::format("{}:{}", major(device), minor(device)), error);
  if (error) {
    return StorageKind::Unknown;
  }
  if (fs::exists(block / "partition", error)) {
    block = block.parent_path();
  }
  // Device-mapper and RAID devices report rotational when any device below them is.
  std::ifstream file(block / "queue/rotational");
  char flag = 0;
  file >> flag;
  if (flag == '1') {
    return StorageKind::Spinning;
  }
  return flag == '0' ? StorageKind::SolidState : StorageKind::Unknown;
}

luciole::StorageKind luciole::storageKind(const std::string& path) {
  struct statx mount{};
  if (::statx(AT_FDCWD, path.c_str(), AT_STATX_DONT_SYNC, STATX_MNT_ID, &mount) != 0
      || (mount.stx_mask & STATX_MNT_ID) == 0) {
    return StorageKind::Unknown;
  }
  std::ifstream file("/proc/self/mountinfo");
  std::ostringstream mountinfo;
  mountinfo << file.rdbuf();
  const auto entry = mountDevice(mountinfo.view(), mount.stx_mnt_id);
  if (!entry) {
    return StorageKind::Unknown;
  }
  if (major(entry->device) != 0) {
    return blockStorageKind(entry->device);
  }
  // Btrfs reports an anonymous device number; its source still names one of its block devices.
  struct stat source{};
  if (!entry->source.starts_with("/dev/") || ::stat(entry->source.c_str(), &source) != 0 || !S_ISBLK(source.st_mode)) {
    return StorageKind::Unknown;
  }
  return blockStorageKind(source.st_rdev);
}
