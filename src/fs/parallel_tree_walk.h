#pragma once

#include "fs/cancel_token.h"
#include "fs/file_error.h"
#include "fs/posix_fd.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace luciole {
  // Same folder with the same listing: renaming, adding or removing a child changes its timestamps.
  bool sameFolderStamp(const struct stat& a, const struct stat& b);

  // A folder held open while it or any of its subfolders is being listed. Renaming or replacing a subfolder
  // changes this folder's timestamps, so one check after the last subfolder finishes covers them all.
  class OpenFolder {
  public:
    // A null `changes` only pins the descriptor, for a root that its caller checks by path instead.
    OpenFolder(Fd fd, const struct stat& baseline, std::atomic<std::uint64_t>* changes)
        : m_fd(std::move(fd)), m_baseline(baseline), m_changes(changes) {}
    OpenFolder(const OpenFolder&) = delete;
    OpenFolder& operator=(const OpenFolder&) = delete;
    ~OpenFolder();
    int get() const { return m_fd.get(); }

  private:
    Fd m_fd;
    struct stat m_baseline{};
    std::atomic<std::uint64_t>* m_changes;
  };

  // A folder still to be listed: `name` inside the pinned `parent`, opened only by the thread that lists it.
  struct FolderTask {
    std::shared_ptr<const OpenFolder> parent;
    std::string name;
    struct stat baseline{};
    std::size_t depth = 0;
    // Native path, kept only by walks that need to know where an entry is.
    std::string path;
    // The walk's own handle for this folder, such as its tree node.
    std::uint32_t node = 0;
  };

  // What one thread of a walk owns; each walk extends it with what that thread gathers.
  class WalkThread {
  public:
    WalkThread() = default;
    WalkThread(const WalkThread&) = delete;
    WalkThread& operator=(const WalkThread&) = delete;
    virtual ~WalkThread() = default;

  private:
    friend class ParallelTreeWalk;
    // One listing buffer per recursion depth, since a folder listed in place interrupts its parent's listing.
    std::vector<std::unique_ptr<std::byte[]>> m_buffers;
    std::size_t m_level = 0;
  };

  // What a walk does with the entries the traversal lists. Called from several threads at once, each passing its
  // own WalkThread.
  class TreeWalkVisitor {
  public:
    // State for a helper thread that is about to start.
    virtual std::unique_ptr<WalkThread> startThread() = 0;
    // One entry of the folder `listed`, which is open as `folder`. `value` is its fstatat() without following
    // links or triggering automounts.
    virtual void visit(
        WalkThread& thread, const FolderTask& listed, const std::shared_ptr<const OpenFolder>& folder,
        std::string_view name, const struct stat& value
    ) = 0;
    // `task`'s folder could not be opened or fully listed, or, with a null `task`, one entry could not be read.
    virtual void failed(WalkThread& thread, const FolderTask* task, const FileError& error) = 0;
    // A helper ran out of shared folders. The walk can end before it gets another, so this is its last chance to
    // publish what it gathered.
    virtual void idle(WalkThread& thread) = 0;

  protected:
    ~TreeWalkVisitor() = default;
  };

  // How many threads list a large tree.
  enum class WalkThreads : std::uint8_t {
    // One thread, so a network server sees no burst of requests.
    One,
    // Half the logical CPUs (one per physical core with SMT), at most 8. On a warm cache this is as fast as more
    // threads, without their extra CPU time.
    PerCore,
    // Two per logical CPU, at most 32, so solid-state storage stays busy while threads wait for metadata reads on a
    // cold cache.
    OverlapDiskReads,
  };

  struct ParallelTreeWalkLimits {
    std::size_t items = std::numeric_limits<std::size_t>::max();
    std::size_t depth = 128;
    // Reaching it stops the walk like the item limit does; unset walks without a time bound.
    std::optional<std::chrono::steady_clock::time_point> deadline = std::nullopt;
    WalkThreads threads = WalkThreads::PerCore;
  };

  // Lists a local tree with one fstatat() per entry; folders are opened once and listed with getdents64(). Folders
  // past the first few thousand items go to a shared stack that helper threads drain, like diskus and gdu. The
  // visitor decides what each entry means and which folders to schedule.
  class ParallelTreeWalk {
  public:
    ParallelTreeWalk(TreeWalkVisitor& visitor, const CancelToken& token, ParallelTreeWalkLimits limits);
    ParallelTreeWalk(const ParallelTreeWalk&) = delete;
    ParallelTreeWalk& operator=(const ParallelTreeWalk&) = delete;
    // An escaping exception still stops and joins the helpers before the visitor they call goes away.
    ~ParallelTreeWalk();

    // Lists `task`'s folder on this thread, or shares it with helpers once the tree has proven large. A folder at
    // the depth limit is never listed and marks the walk limited.
    void schedule(WalkThread& thread, FolderTask task);
    // Lists shared folders on this thread too, until none are left and no thread can share more.
    void drain(WalkThread& thread);
    // Stops and joins the helpers and frees what only their listing needed, then rethrows anything but a file error
    // that one of them hit.
    void finish();
    // Helper thread states, complete once finish() returned.
    const std::vector<std::unique_ptr<WalkThread>>& helperThreads() const { return m_helperThreads; }

    // True when the walk should stop. Call it with an entry in hand: reaching the item limit marks the walk limited.
    bool stopped();
    // Claims the next item number below the item limit, so threads together never count more than it allows.
    std::optional<std::size_t> reserveItem();
    // False when this folder was already reached under another name, such as through a bind mount.
    bool firstVisit(const struct stat& value);
    // Items reserved so far, never more than the item limit.
    std::size_t reservedItems() const { return std::min(m_items.load(), m_limits.items); }
    void markLimited() { m_limited.store(true, std::memory_order_relaxed); }
    bool limited() const { return m_limited.load(std::memory_order_relaxed); }
    // Folders found renamed or replaced while they were listed, since the last call.
    std::uint64_t takeChanges() { return m_changes.exchange(0, std::memory_order_relaxed); }

  private:
    // Cancelled, failed or past the deadline; the item limit is checked per entry instead.
    bool interrupted();
    void addHelper(const std::unique_lock<std::mutex>& queueLock);
    void list(WalkThread& thread, const FolderTask& task);
    void listChildren(WalkThread& thread, const FolderTask& task);
    void help(WalkThread& thread);
    void stopHelpers();

    TreeWalkVisitor& m_visitor;
    const CancelToken& m_token;
    ParallelTreeWalkLimits m_limits;
    std::atomic<std::size_t> m_items = 0;
    std::atomic<bool> m_limited = false;
    std::atomic<bool> m_failed = false;
    // Counted by OpenFolder on whichever thread releases a folder last; declared before the queue that holds them.
    std::atomic<std::uint64_t> m_changes = 0;

    struct DirectoryKeyHash {
      std::size_t operator()(const std::pair<dev_t, ino_t>& key) const noexcept;
    };
    std::mutex m_directoriesMutex;
    std::unordered_set<std::pair<dev_t, ino_t>, DirectoryKeyHash> m_directories;

    std::mutex m_queueMutex;
    std::condition_variable m_queueChanged;
    std::vector<FolderTask> m_queue;
    std::size_t m_active = 0, m_idleHelpers = 0;
    bool m_finished = false;
    std::exception_ptr m_failure;
    std::size_t m_maxHelpers;
    std::vector<std::unique_ptr<WalkThread>> m_helperThreads;
    // Last member: joining on destruction happens before anything the helpers use is destroyed.
    std::vector<std::jthread> m_helpers;
  };
} // namespace luciole
