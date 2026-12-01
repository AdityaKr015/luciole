#pragma once

#include "fs/location.h"

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace luciole {
  inline constexpr std::uint32_t kDiskUsageNoParent = std::numeric_limits<std::uint32_t>::max();

  enum class DiskUsagePhase : std::uint8_t { Idle, Running, Complete, Cancelled, Unsupported, Error };

  inline constexpr std::uint32_t kDiskUsageNoFolder = std::numeric_limits<std::uint32_t>::max();

  // One item of a scanned tree. What only a folder needs lives in DiskUsageTree::folders, so files, most of a tree,
  // take 24 bytes each.
  struct DiskUsageNode {
    // Its name, as stored by DiskUsageNames::keep().
    const char* text = nullptr;
    std::uint64_t bytes = 0;
    std::uint32_t parent = kDiskUsageNoParent;
    // Its entry in DiskUsageTree::folders, or kDiskUsageNoFolder for anything but a folder.
    std::uint32_t folder = kDiskUsageNoFolder;

    std::string_view name() const;
    bool directory() const { return folder != kDiskUsageNoFolder; }
  };

  // Counts fit 32 bits because a tree never holds more nodes than its 32-bit indices can name.
  struct DiskUsageFolder {
    // Regular files and folders anywhere below it.
    std::uint32_t files = 0;
    std::uint32_t folders = 0;
    // Its children's node numbers, largest first, are DiskUsageTree::children[firstChild, firstChild + childCount).
    std::uint32_t firstChild = 0;
    std::uint32_t childCount = 0;
    bool unreadable = false;
  };

  // Node names packed into blocks that never move, each a 16-bit length followed by the text.
  class DiskUsageNames {
  public:
    const char* keep(std::string_view name);
    // Hands the blocks to a tree, which keeps them alive for its nodes.
    void moveInto(std::vector<std::unique_ptr<char[]>>& blocks);

  private:
    std::vector<std::unique_ptr<char[]>> m_blocks;
    char* m_next = nullptr;
    std::size_t m_free = 0;
  };

  // Items in blocks that double in size and never move, so a scan fills them from several threads without copying
  // and memory never holds two copies while the tree grows.
  template <class Item> class DiskUsageBlocks {
    static_assert(std::is_trivially_destructible_v<Item>, "blocks are released without running destructors");

  public:
    DiskUsageBlocks() = default;
    DiskUsageBlocks(std::initializer_list<Item> items) {
      for (const auto& item : items) {
        store(m_size++, item);
      }
    }
    DiskUsageBlocks(const DiskUsageBlocks&) = delete;
    DiskUsageBlocks& operator=(const DiskUsageBlocks&) = delete;
    DiskUsageBlocks(DiskUsageBlocks&& other) noexcept { *this = std::move(other); }
    DiskUsageBlocks& operator=(DiskUsageBlocks&& other) noexcept {
      if (this != &other) {
        release();
        for (unsigned block = 0; block < kBlockCount; ++block) {
          m_blocks[block].store(other.m_blocks[block].exchange(nullptr));
        }
        m_size = std::exchange(other.m_size, 0);
      }
      return *this;
    }
    ~DiskUsageBlocks() { release(); }

    Item& operator[](std::size_t index) {
      const auto slot = blockSlot(index);
      return m_blocks[slot.block].load(std::memory_order_relaxed)[slot.offset];
    }
    const Item& operator[](std::size_t index) const {
      const auto slot = blockSlot(index);
      return m_blocks[slot.block].load(std::memory_order_relaxed)[slot.offset];
    }
    std::size_t size() const { return m_size; }
    bool empty() const { return m_size == 0; }
    // Writes item `index`. Threads may store different indices at once; nothing reads until they are all done.
    void store(std::size_t index, const Item& item) {
      const auto slot = blockSlot(index);
      auto& block = m_blocks[slot.block];
      auto* items = block.load(std::memory_order_acquire);
      if (items == nullptr) {
        // Untouched pages of a large block stay unbacked, so a scan that ends early never pays for the rest.
        auto* fresh =
            static_cast<Item*>(::operator new((std::size_t{1} << (kFirstBlockBits + slot.block)) * sizeof(Item)));
        if (block.compare_exchange_strong(items, fresh, std::memory_order_acq_rel)) {
          items = fresh;
        } else {
          ::operator delete(fresh);
        }
      }
      new (items + slot.offset) Item(item);
    }
    // Every index below `size` must hold a stored item.
    void setSize(std::size_t size) { m_size = size; }

  private:
    static constexpr unsigned kFirstBlockBits = 10;
    static constexpr unsigned kBlockCount = 33 - kFirstBlockBits;
    struct Slot {
      unsigned block;
      std::size_t offset;
    };
    // Block b holds 2^(10 + b) items, so the first block stays small and 32-bit indices need few blocks.
    static Slot blockSlot(std::size_t index) {
      const auto shifted = static_cast<std::uint64_t>(index) + (std::uint64_t{1} << kFirstBlockBits);
      const auto block = static_cast<unsigned>(std::bit_width(shifted)) - 1 - kFirstBlockBits;
      return {block, static_cast<std::size_t>(shifted - (std::uint64_t{1} << (kFirstBlockBits + block)))};
    }
    void release() {
      for (auto& block : m_blocks) {
        ::operator delete(block.exchange(nullptr));
      }
      m_size = 0;
    }
    std::array<std::atomic<Item*>, kBlockCount> m_blocks{};
    std::size_t m_size = 0;
  };

  struct DiskUsageTree {
    Location root = Location::fromPath("/");
    DiskUsageBlocks<DiskUsageNode> nodes;
    DiskUsageBlocks<DiskUsageFolder> folders;
    std::vector<std::uint32_t> children;
    // Text blocks the node names point into.
    std::vector<std::unique_ptr<char[]>> names;
    std::optional<std::uint64_t> filesystemTotalBytes;
    std::optional<std::uint64_t> filesystemFreeBytes;

    // Null for anything but a folder.
    const DiskUsageFolder* folderOf(std::uint32_t index) const;
    // Child node numbers, largest first; empty for anything but a folder.
    std::span<const std::uint32_t> childrenOf(std::uint32_t index) const;
    Location locationOf(std::uint32_t index) const;
    std::vector<std::uint32_t> pathIndices(std::uint32_t index) const;
    std::optional<std::uint32_t> findLocation(const Location& target) const;
  };

  struct DiskUsageSnapshot {
    DiskUsagePhase phase = DiskUsagePhase::Idle;
    std::optional<Location> root;
    std::uint64_t bytes = 0;
    std::uint64_t files = 0;
    std::uint64_t folders = 0;
    std::uint64_t unavailable = 0;
    std::uint64_t skippedMounts = 0;
    // Folders renamed, replaced or changed (items added or removed) while they were listed, so the tree may not match
    // the disk.
    std::uint64_t changed = 0;
    bool limited = false;
    bool overflow = false;
    bool cancelRequested = false;
    std::string error;
    std::shared_ptr<const DiskUsageTree> tree;

    bool partial() const {
      return unavailable != 0
          || skippedMounts != 0
          || changed != 0
          || limited
          || overflow
          || phase == DiskUsagePhase::Cancelled;
    }
  };

  // Read-only native disk usage scanner for the Disk Usage overlay.
  // Measures allocated disk space (st_blocks * 512), deduplicating hardlinks and staying on one filesystem.
  // A large tree is scanned on several threads: more on solid-state storage, where they overlap disk reads.
  class DiskUsageService {
  public:
    DiskUsageService();
    ~DiskUsageService();
    DiskUsageService(const DiskUsageService&) = delete;
    DiskUsageService& operator=(const DiskUsageService&) = delete;

    using NetworkFilesystemCheck = std::function<bool(const std::string& path)>;

    bool start(const Location& root);
    void cancel();
    void clear();
    bool busy() const;
    const DiskUsageSnapshot& snapshot() const;
    void setChangedCallback(std::function<void()> changed);
    void setNetworkFilesystemCheck(NetworkFilesystemCheck check);
    // Items scanned before the result is marked limited; applies from the next start.
    void setItemLimit(std::size_t items);

  private:
    struct State;
    std::shared_ptr<State> m_state;
  };
} // namespace luciole
