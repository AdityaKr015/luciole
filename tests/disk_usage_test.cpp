#include "fs/disk_usage.h"
#include "fs/disk_usage_walk.h"
#include "test_check.h"

#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <glib.h>
#include <limits>
#include <print>
#include <set>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace {
  namespace fs = std::filesystem;
  using luciole::DiskUsagePhase;

  void pumpUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!done()) {
      while (g_main_context_iteration(nullptr, false) != 0) {
      }
      TEST_CHECK(std::chrono::steady_clock::now() < deadline);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  std::uint64_t fileBlocksBytes(const fs::path& path) {
    struct stat st{};
    TEST_CHECK(::lstat(path.c_str(), &st) == 0);
    return st.st_blocks > 0 ? static_cast<std::uint64_t>(st.st_blocks) * 512ULL : 0ULL;
  }

  // Allocated bytes of a tree as du counts them: every entry once, each hard-linked file once.
  std::uint64_t duBytes(const fs::path& root) {
    std::set<std::pair<dev_t, ino_t>> seen;
    std::uint64_t total = fileBlocksBytes(root);
    for (const auto& item : fs::recursive_directory_iterator(root)) {
      struct stat st{};
      TEST_CHECK(::lstat(item.path().c_str(), &st) == 0);
      if (st.st_nlink > 1 && !S_ISDIR(st.st_mode) && !seen.emplace(st.st_dev, st.st_ino).second) {
        continue;
      }
      total += fileBlocksBytes(item.path());
    }
    return total;
  }

  // Every non-root node is one child reference, numbered after its folder; child lists are sorted and point back.
  void checkTreeShape(const luciole::DiskUsageTree& tree) {
    std::size_t references = 0;
    for (std::uint32_t i = 0; i < tree.nodes.size(); ++i) {
      const auto& node = tree.nodes[i];
      TEST_CHECK(i == 0 || node.parent < i);
      const auto children = tree.childrenOf(i);
      TEST_CHECK(node.directory() || children.empty());
      references += children.size();
      for (std::size_t c = 0; c < children.size(); ++c) {
        TEST_CHECK(tree.nodes[children[c]].parent == i);
        if (c > 0) {
          TEST_CHECK(tree.nodes[children[c - 1]].bytes >= tree.nodes[children[c]].bytes);
        }
      }
    }
    TEST_CHECK(references + 1 == tree.nodes.size() && tree.children.size() == references);
  }

  void testWalkerBasics(const fs::path& root) {
    const auto treeDir = root / "walk-basics";
    fs::create_directories(treeDir / "big");
    fs::create_directories(treeDir / "small");
    fs::create_directories(treeDir / "unreadable");

    {
      std::ofstream out(treeDir / "big" / "payload.bin", std::ios::binary);
      out << std::string(128 * 1024, 'A');
    }
    fs::create_hard_link(treeDir / "big" / "payload.bin", treeDir / "big" / "payload-link.bin");

    {
      std::ofstream out(treeDir / "small" / "note.txt", std::ios::binary);
      out << "hello world";
    }

    const int sparseFd = ::open((treeDir / "small" / "sparse.bin").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    TEST_CHECK(sparseFd >= 0 && ::ftruncate(sparseFd, 1024 * 1024) == 0 && ::close(sparseFd) == 0);

    fs::create_symlink(".", treeDir / "cycle");
    fs::create_symlink("does-not-exist", treeDir / "broken");

    const std::uint64_t payloadAllocated = fileBlocksBytes(treeDir / "big" / "payload.bin");
    const std::uint64_t sparseAllocated = fileBlocksBytes(treeDir / "small" / "sparse.bin");
    TEST_CHECK(payloadAllocated >= 128 * 1024);
    TEST_CHECK(sparseAllocated == 0);

    const bool restricted = ::geteuid() != 0;
    if (restricted) {
      TEST_CHECK(::chmod((treeDir / "unreadable").c_str(), 0000) == 0);
    }

    const auto rootLoc = luciole::Location::fromPath(treeDir.native());
    const auto snap = luciole::walkDiskUsage(rootLoc, {}, [](const auto&) {});

    if (restricted) {
      TEST_CHECK(::chmod((treeDir / "unreadable").c_str(), 0700) == 0);
    }

    TEST_CHECK(snap.phase == DiskUsagePhase::Complete);
    TEST_CHECK(snap.tree != nullptr);
    TEST_CHECK(!snap.tree->nodes.empty());
    TEST_CHECK(snap.tree->filesystemTotalBytes.has_value());
    TEST_CHECK(snap.tree->filesystemFreeBytes.has_value());
    if (restricted) {
      TEST_CHECK(snap.unavailable >= 1);
      TEST_CHECK(snap.partial());
      const auto unreadable = snap.tree->findLocation(rootLoc.child("unreadable"));
      TEST_CHECK(unreadable && snap.tree->folderOf(*unreadable)->unreadable);
    }

    // Hardlink must be counted once: big/ bytes must be < 2 * payloadAllocated (actually payload + dir blocks).
    const auto bigIdx = snap.tree->findLocation(rootLoc.child("big"));
    TEST_CHECK(bigIdx.has_value());
    TEST_CHECK(snap.tree->nodes[*bigIdx].bytes >= payloadAllocated);
    TEST_CHECK(snap.tree->nodes[*bigIdx].bytes < payloadAllocated * 2);

    // Sparse file has 0 allocated blocks.
    const auto sparseIdx = snap.tree->findLocation(rootLoc.child("small").child("sparse.bin"));
    TEST_CHECK(sparseIdx.has_value());
    TEST_CHECK(snap.tree->nodes[*sparseIdx].bytes == 0);

    // Root children must be sorted descending by bytes, with "big" first.
    const auto rootChildren = snap.tree->childrenOf(0);
    TEST_CHECK(rootChildren.size() >= 3);
    TEST_CHECK(snap.tree->nodes[rootChildren[0]].name() == "big");
    for (std::size_t i = 1; i < rootChildren.size(); ++i) {
      const auto prev = rootChildren[i - 1];
      const auto curr = rootChildren[i];
      TEST_CHECK(snap.tree->nodes[prev].bytes >= snap.tree->nodes[curr].bytes);
    }

    // locationOf / pathIndices round-trip.
    const auto noteIdx = snap.tree->findLocation(rootLoc.child("small").child("note.txt"));
    TEST_CHECK(noteIdx.has_value());
    TEST_CHECK(snap.tree->locationOf(*noteIdx) == rootLoc.child("small").child("note.txt"));
    const auto chain = snap.tree->pathIndices(*noteIdx);
    TEST_CHECK(chain.size() == 3);
    TEST_CHECK(chain.front() == 0);
    TEST_CHECK(chain.back() == *noteIdx);
  }

  void testCancellationAndUnsupported(const fs::path& root) {
    const auto unsupported = luciole::walkDiskUsage(luciole::Location::trash(), {}, [](const auto&) {});
    TEST_CHECK(unsupported.phase == DiskUsagePhase::Unsupported);
    TEST_CHECK(unsupported.tree == nullptr);

    luciole::CancelToken token;
    token.cancel();
    const auto cancelled =
        luciole::walkDiskUsage(luciole::Location::fromPath(root.native()), token, [](const auto&) {});
    TEST_CHECK(cancelled.phase == DiskUsagePhase::Cancelled);
  }

  void testLimitsCountsAndPacking(const fs::path& root) {
    const auto dir = root / "limits";
    fs::create_directories(dir);
    for (const auto* name : {"a.bin", "b.bin", "c.bin"}) {
      std::ofstream(dir / name) << std::string(8192, 'x');
    }
    const auto rootLoc = luciole::Location::fromPath(dir.native());

    // Root plus three files is four items: an exact fit is not reported as limited, one fewer is.
    const auto exact = luciole::walkDiskUsage(rootLoc, {}, [](const auto&) {}, {.items = 4});
    TEST_CHECK(exact.phase == DiskUsagePhase::Complete && !exact.limited);
    TEST_CHECK(exact.tree->childrenOf(0).size() == 3);
    const auto cut = luciole::walkDiskUsage(rootLoc, {}, [](const auto&) {}, {.items = 3});
    TEST_CHECK(cut.limited);
    TEST_CHECK(cut.tree->childrenOf(0).size() == 2);

    // Symlinks are listed but are not files.
    fs::create_directories(dir / "sub");
    std::ofstream(dir / "sub" / "d.bin") << std::string(4096, 'y');
    fs::create_symlink("a.bin", dir / "link");
    const auto snap = luciole::walkDiskUsage(rootLoc, {}, [](const auto&) {});
    TEST_CHECK(snap.files == 4 && snap.tree->folderOf(0)->files == 4);
    TEST_CHECK(snap.tree->folderOf(0)->folders == 1);
    TEST_CHECK(snap.tree->folderOf(*snap.tree->findLocation(rootLoc.child("sub")))->files == 1);
    TEST_CHECK(snap.tree->folderOf(*snap.tree->findLocation(rootLoc.child("link"))) == nullptr);

    checkTreeShape(*snap.tree);
  }

  // Past the first few thousand items, folders are scanned on helper threads; totals, the item limit and the
  // owner of a hard-linked file stay the same on every run.
  void testParallelTree(const fs::path& root) {
    const auto dir = root / "wide";
    constexpr int kFolders = 64;
    constexpr int kFiles = 100;
    for (int folder = 0; folder < kFolders; ++folder) {
      const auto nested = dir / std::format("d{:02}", folder) / "inner";
      fs::create_directories(nested);
      for (int file = 0; file < kFiles; ++file) {
        std::ofstream(nested / std::to_string(file)) << std::string(file * 97, 'x');
      }
    }
    std::ofstream(dir / "d63" / "linked") << std::string(64 * 1024, 'L');
    fs::create_hard_link(dir / "d63" / "linked", dir / "d31" / "linked");
    fs::create_hard_link(dir / "d63" / "linked", dir / "d00" / "inner" / "linked");
    // Two names each, created in opposite orders, so listing order disagrees with name order for at least one pair.
    std::ofstream(dir / "pairs-b1") << std::string(8192, 'b');
    fs::create_hard_link(dir / "pairs-b1", dir / "pairs-a1");
    std::ofstream(dir / "pairs-a2") << std::string(8192, 'a');
    fs::create_hard_link(dir / "pairs-a2", dir / "pairs-b2");
    // Freshly written files can still change their allocated size until the filesystem writes them out.
    ::sync();
    const auto rootLoc = luciole::Location::fromPath(dir.native());
    const auto expected = duBytes(dir);
    const auto linkBytes = fileBlocksBytes(dir / "d63" / "linked");

    for (int run = 0; run < 5; ++run) {
      std::uint64_t previous = 0;
      bool monotonic = true;
      const auto snap = luciole::walkDiskUsage(rootLoc, {}, [&](const auto& progress) {
        monotonic = monotonic && progress.files >= previous;
        previous = progress.files;
      });
      TEST_CHECK(monotonic && snap.phase == DiskUsagePhase::Complete && !snap.partial());
      TEST_CHECK(snap.files == kFolders * kFiles + 7 && snap.folders == kFolders * 2);
      TEST_CHECK(snap.bytes == expected && snap.tree->nodes[0].bytes == expected);
      TEST_CHECK(snap.tree->nodes.size() == 1 + (kFolders * (2 + kFiles)) + 7);
      checkTreeShape(*snap.tree);
      // The first path in byte order holds the size, whichever thread reached a name first.
      const auto owner = snap.tree->findLocation(rootLoc.child("d00").child("inner").child("linked"));
      const auto second = snap.tree->findLocation(rootLoc.child("d31").child("linked"));
      const auto third = snap.tree->findLocation(rootLoc.child("d63").child("linked"));
      TEST_CHECK(owner && second && third);
      TEST_CHECK(snap.tree->nodes[*owner].bytes == linkBytes);
      TEST_CHECK(snap.tree->nodes[*second].bytes == 0 && snap.tree->nodes[*third].bytes == 0);
      for (const auto* pair : {"1", "2"}) {
        const auto first = snap.tree->findLocation(rootLoc.child(std::string("pairs-a") + pair));
        const auto last = snap.tree->findLocation(rootLoc.child(std::string("pairs-b") + pair));
        TEST_CHECK(first && last && snap.tree->nodes[*first].bytes > 0 && snap.tree->nodes[*last].bytes == 0);
      }
    }

    const auto limited = luciole::walkDiskUsage(rootLoc, {}, [](const auto&) {}, {.items = 5000});
    TEST_CHECK(limited.limited && limited.partial() && limited.tree->nodes.size() == 5000);
    checkTreeShape(*limited.tree);

    luciole::CancelToken cancel;
    const auto stopped = luciole::walkDiskUsage(rootLoc, cancel, [&](const auto& progress) {
      if (progress.files >= 4500) {
        cancel.cancel();
      }
    });
    TEST_CHECK(stopped.phase == DiskUsagePhase::Cancelled && stopped.partial());
    TEST_CHECK(stopped.tree && stopped.tree->nodes.size() < limited.tree->nodes.size() + 2000);
    checkTreeShape(*stopped.tree);
  }

  void testServiceLifecycle(const fs::path& root) {
    const auto dir = root / "service";
    fs::create_directories(dir / "sub");
    std::ofstream(dir / "sub" / "a.bin") << std::string(16384, 'x');

    luciole::DiskUsageService service;
    int notifications = 0;
    service.setChangedCallback([&] { ++notifications; });

    // Network check refuses before walking.
    service.setNetworkFilesystemCheck([](const std::string&) { return true; });
    TEST_CHECK(service.start(luciole::Location::fromPath(dir.native())));
    pumpUntil([&] { return !service.busy(); });
    TEST_CHECK(service.snapshot().phase == DiskUsagePhase::Unsupported);

    // Normal scan completes.
    service.setNetworkFilesystemCheck([](const std::string&) { return false; });
    TEST_CHECK(service.start(luciole::Location::fromPath(dir.native())));
    pumpUntil([&] { return !service.busy(); });
    TEST_CHECK(service.snapshot().phase == DiskUsagePhase::Complete);
    TEST_CHECK(service.snapshot().tree != nullptr);
    TEST_CHECK(notifications > 0);

    // The item limit set before a start caps that scan; lifting it scans the whole folder again.
    service.setItemLimit(2);
    TEST_CHECK(service.start(luciole::Location::fromPath(dir.native())));
    pumpUntil([&] { return !service.busy(); });
    TEST_CHECK(service.snapshot().limited && service.snapshot().tree->nodes.size() == 2);
    service.setItemLimit(std::numeric_limits<std::size_t>::max());
    TEST_CHECK(service.start(luciole::Location::fromPath(dir.native())));
    pumpUntil([&] { return !service.busy(); });
    TEST_CHECK(!service.snapshot().limited && service.snapshot().tree->nodes.size() == 3);
  }
} // namespace

int main() {
  const auto base = fs::temp_directory_path() / ("luciole-disk-usage-test-" + std::to_string(::getpid()));
  fs::remove_all(base);
  fs::create_directories(base);

  testWalkerBasics(base);
  testCancellationAndUnsupported(base);
  testLimitsCountsAndPacking(base);
  testParallelTree(base);
  testServiceLifecycle(base);

  fs::remove_all(base);
  std::println("disk_usage_test passed");
  return 0;
}
