#include "fs/storage_kind.h"
#include "test_check.h"

#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  constexpr std::string_view kMountinfo =
      "22 1 259:2 / / rw,relatime shared:1 - ext4 /dev/nvme0n1p2 rw\n"
      "35 22 0:34 /@home /home rw,noatime shared:2 master:7 - btrfs /dev/mapper/crypt rw,ssd\n"
      "40 22 0:21 / /tmp rw shared:3 - tmpfs tmpfs rw\n"
      "41 22 8:1 / /broken rw\n";

  void testMountDevice() {
    const auto ext4 = luciole::mountDevice(kMountinfo, 22);
    TEST_CHECK(ext4 && ext4->device == makedev(259, 2) && ext4->source == "/dev/nvme0n1p2");
    // Optional fields before the separator are skipped; btrfs keeps its anonymous device number.
    const auto btrfs = luciole::mountDevice(kMountinfo, 35);
    TEST_CHECK(btrfs && major(btrfs->device) == 0 && btrfs->source == "/dev/mapper/crypt");
    const auto tmpfs = luciole::mountDevice(kMountinfo, 40);
    TEST_CHECK(tmpfs && tmpfs->source == "tmpfs");
    // An id is matched whole, never as the prefix of a longer one.
    TEST_CHECK(!luciole::mountDevice(kMountinfo, 2));
    TEST_CHECK(!luciole::mountDevice(kMountinfo, 99));
    TEST_CHECK(!luciole::mountDevice(kMountinfo, 41));
  }

  void writeFlag(const fs::path& path, const char* flag) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << flag << '\n';
  }

  // A fake sysfs: a spinning disk with one partition, a solid-state disk, and a disk without the flag.
  void testBlockStorageKind(const fs::path& sysfs) {
    writeFlag(sysfs / "devices/sda/queue/rotational", "1");
    writeFlag(sysfs / "devices/sda/sda1/partition", "1");
    writeFlag(sysfs / "devices/nvme0n1/queue/rotational", "0");
    fs::create_directories(sysfs / "devices/vda");
    fs::create_directories(sysfs / "dev/block");
    fs::create_directory_symlink("../../devices/sda", sysfs / "dev/block/8:0");
    fs::create_directory_symlink("../../devices/sda/sda1", sysfs / "dev/block/8:1");
    fs::create_directory_symlink("../../devices/nvme0n1", sysfs / "dev/block/259:0");
    fs::create_directory_symlink("../../devices/vda", sysfs / "dev/block/253:0");

    TEST_CHECK(luciole::blockStorageKind(makedev(8, 0), sysfs) == luciole::StorageKind::Spinning);
    TEST_CHECK(luciole::blockStorageKind(makedev(8, 1), sysfs) == luciole::StorageKind::Spinning);
    TEST_CHECK(luciole::blockStorageKind(makedev(259, 0), sysfs) == luciole::StorageKind::SolidState);
    TEST_CHECK(luciole::blockStorageKind(makedev(253, 0), sysfs) == luciole::StorageKind::Unknown);
    TEST_CHECK(luciole::blockStorageKind(makedev(8, 16), sysfs) == luciole::StorageKind::Unknown);
  }
} // namespace

int main() {
  const auto base = fs::temp_directory_path() / ("luciole-storage-kind-test-" + std::to_string(::getpid()));
  fs::remove_all(base);
  testMountDevice();
  testBlockStorageKind(base / "sys");
  // Whatever this machine's disk is, a real path resolves without throwing.
  static_cast<void>(luciole::storageKind(base.string()));
  fs::remove_all(base);
  std::println("storage_kind_test passed");
  return 0;
}
