#pragma once

#include <string>
#include <string_view>
#include <memory>
#include <thread>
#include <vector>
#include <iterator>
#include <atomic>
#include <cstdint>
#include <filesystem>

namespace FH
{
    struct FileIndexImpl;
    struct BuildState;      // atomic progress state shared with the async build thread

    // Fast, RAM-resident index over a directory tree, built for two workloads:
    //   * aggregate  - file count + cumulative bytes for the whole tree or any subtree
    //   * point lookup - "is this path present, and how big?" run many thousands of times
    //
    // Build strategy is chosen automatically from what the platform and volume offer;
    // see Backend below for the full list. Whatever the backend, it falls back
    // transparently to a plain directory walk, so a build never fails for want of
    // privileges or a supported filesystem.
    //
    // Build once (the expensive step), then query cheaply and repeatedly:
    //   FileIndex idx(L"D:\\");
    //   auto tot = idx.total();                 // O(1): count + bytes under the root
    //   int64_t sz;
    //   if (idx.find(L"D:\\a\\b.txt", sz)) ...   // O(path-depth) per lookup
    //
    // Because building a large tree can take a while, the build can also run on a
    // background thread so the caller stays responsive and can watch its progress:
    //   FileIndex idx(root, /*async=*/true);    // returns immediately
    //   for (Progress p = idx.progress(); !p.complete; p = idx.progress())
    //       show(p.files, p.folders, p.bytes, p.totalFiles, p.totalFolders, p.totalBytes);
    //   // once p.complete && p.ok, query total()/find()/iterate() as usual
    //
    // Every backend is internally parallel; pass Options to steer the choice and the
    // worker count (see Options below).
    //
    // A build can be stopped part way: cancel() (or the flag in Options::cancel) makes
    // it finish early with progress().cancelled set and nothing queryable. Destroying
    // an index whose async build is still running cancels it rather than waiting it out.
    //
    // Each file also carries its last-write time, as a std::filesystem::file_time_type
    // so it compares directly with fs::last_write_time(). Directories carry none.
    //
    //── Paths and case ──────────────────────────────────────────────
    // Paths are std::wstring on both platforms, in the host's native form: separator
    // '\' and case-insensitive matching on Windows (NTFS semantics), separator '/'
    // and case-*sensitive* matching on POSIX (ext4/xfs/btrfs semantics). Both
    // separators are accepted on input; the paths handed back by iterate()/entry
    // use the native one.
    //
    // On POSIX a filename is a bag of bytes with no declared encoding. Names are
    // decoded as UTF-8 into the wide arena; bytes that are not valid UTF-8 are
    // preserved one-for-one as U+DC80..U+DCFF (the "surrogateescape" convention), so
    // a name always survives the round trip even when it is not text.
    class FileIndex
    {
    public:
        struct Aggregate { int64_t fileCount = 0; int64_t totalBytes = 0; };
        typedef std::filesystem::file_time_type FileTime;

        // size and mtime are 0 / FileTime{} for directories
        struct Entry { std::wstring name; bool isDir = false; int64_t size = 0; FileTime mtime{}; };

        // Which strategy actually built the index. Reported by backend() after the
        // build completes; None means the build failed and nothing is queryable.
        //
        //   Walk          - portable directory traversal. On Windows a parallel
        //                   std::filesystem walk; on POSIX a parallel getdents64 walk
        //                   that classifies from d_type and sizes files with statx()
        //                   relative to the parent's fd, so neither the enumeration
        //                   nor the stat re-resolves a full path. Needs no privileges
        //                   and works on every filesystem, including network mounts.
        //   WindowsMFT    - parses the volume's raw $MFT. Local NTFS drive-letter
        //                   volume, admin rights.
        //   BtrfsTree     - reads the subvolume's B-tree with BTRFS_IOC_TREE_SEARCH_V2.
        //                   btrfs, CAP_SYS_ADMIN. Works on a mounted filesystem; no
        //                   raw device access.
        enum class Backend { None, Walk, WindowsMFT, BtrfsTree };

        static const wchar_t* backendName(Backend b);

        // A cheap, self-consistent snapshot of build progress: how many files and
        // folders, and how many bytes, have been discovered so far, alongside the
        // expected totals for the three. The totals are exact once 'complete'; while
        // building they are a running estimate (never less than the discovered count).
        // The counts match what total() reports once the build finishes.
        //
        // Mid-build the counts are whatever the running backend has seen, which for the
        // whole-volume backends (WindowsMFT, BtrfsTree) is the entire volume or
        // subvolume - neither the $MFT nor a btrfs FS tree carries any notion of the
        // requested root - so indexing a subtree can overshoot and then settle back to
        // the rooted figures at completion. WindowsMFT also has nothing to report until
        // its read of the volume finishes, so expect a quiet stretch at the start.
        //
        // BtrfsTree cannot estimate its totals: a B-tree scan gives no advance notion
        // of how many inodes it will meet, so the three totals track the counts exactly
        // and only become meaningful at completion.
        struct Progress
        {
            int64_t files        = 0;   // files discovered so far
            int64_t folders      = 0;   // folders discovered so far
            int64_t bytes        = 0;   // bytes discovered so far
            int64_t totalFiles   = 0;   // expected files   (estimate until complete)
            int64_t totalFolders = 0;   // expected folders (estimate until complete)
            int64_t totalBytes   = 0;   // expected bytes   (estimate until complete)
            bool    complete     = false;  // build has finished
            bool    ok           = false;  // a valid index is available to query
            bool    cancelled    = false;  // finished because it was cancelled (ok is then false)

            // A WindowsMFT build's phases, once each is done: reading the MFT, parsing it
            // and assembling the tree; and how big the MFT is, and how much of it was read.
            int64_t readMs       = 0;
            int64_t parseMs      = 0;
            int64_t finishMs     = 0;
            int64_t mftBytes     = 0;
            int64_t mftBytesRead = 0;
        };

        // How the index gets built. Defaults: synchronous, fastest backend available, worker count sized
        // from the machine.
        struct Options
        {
            // Build on a background thread; the constructor returns at once.
            bool async = false;

            // Skip every whole-volume backend and always walk the tree.
            // Those backends read and parse the *entire volume* (or subvolume) however
            // small the requested subtree is, so for a narrow subtree on a large drive
            // a directory walk finishes far sooner. Only the caller knows which case it
            // is in, hence this switch. Has no effect where no fast path applied anyway.
            bool forceFilesystem = false;

            // Workers for the parallel phases (volume read, record/item parse, directory
            // walk, index finalize). 0 means defaultThreadCount().
            unsigned threads = 0;

            // Skip well-known OS/system entries that sit at a filesystem or volume root:
            // on Linux the pseudo-filesystems (/proc, /sys, /dev, /run - /proc/kcore alone
            // reports ~128 TiB of virtual memory that is not stored anywhere), on Windows
            // the recycle bin, restore metadata and paging/hibernation files. Matched by
            // name only at the tree root, so a user directory that merely shares the name is
            // never affected. Has no effect when the indexed root is not itself a root.
            bool skipSystemPaths = true;

            // Optional caller-owned stop flag, polled alongside cancel(): setting it stops
            // the build as cancel() would. It lets a synchronous build, running on a thread
            // of the caller's, be stopped from elsewhere. Must outlive the build.
            const std::atomic<bool>* cancel = nullptr;
        };

        // Builds the index over 'root' synchronously. Never throws: check valid() afterwards.
        explicit FileIndex(const std::wstring& root);

        // As above, but when async==true the build runs on a background thread and the
        // constructor returns at once. Poll progress()/building() to follow it, or wait()
        // to block until done. Query methods (valid/total/aggregate/find/contains/
        // enumerate/iterate*) are safe only once progress().complete is observed (or
        // after wait()); calling them mid-build is undefined. Do not move a FileIndex
        // whose async build is still running - wait() first.
        FileIndex(const std::wstring& root, bool async);

        // Full control; 'options.async' carries the same contract as the bool overload.
        FileIndex(const std::wstring& root, const Options& options);

        // Default worker count: ~90% of the hardware concurrency, at least 1, so the caller's progress
        // thread still gets a timeslice
        static unsigned defaultThreadCount();

        ~FileIndex();
        FileIndex(FileIndex&&) noexcept;
        FileIndex& operator=(FileIndex&&) noexcept;
        FileIndex(const FileIndex&) = delete;
        FileIndex& operator=(const FileIndex&) = delete;

        // Progress observation. Valid in both sync and async modes (after a sync build
        // progress() simply reports complete==true). progress() is a lock-free atomic snapshot.
        Progress progress() const;
        bool     building() const;  // true while an async build is still running
        void     wait();            // block until the (async) build finishes; no-op otherwise

        // Ask a running build to stop; returns at once, safe from any thread. The build
        // then finishes with complete, cancelled and !ok - unless it was already past its
        // last check (or done), in which case it completes normally. Pair with wait().
        // A stop is checked between directory entries, MFT read chunks and record
        // batches, so a single listing blocked on a slow share still runs its course.
        void     cancel();

        bool    valid() const;         // false if 'root' could not be indexed at all
        Backend backend() const;       // which strategy built it
        bool    usedFastPath() const;  // true if a whole-volume backend was used (else Walk)

        // Would a whole-volume backend apply to 'root' right now? Probes the volume
        // (privileges, filesystem type) without building anything.
        static bool fastPathAvailable(const std::wstring& root);

        // Workload 1 - aggregates.
        Aggregate total() const;                                            // whole indexed root, O(1)
        bool aggregate(const std::wstring& dirPath, Aggregate& out) const;   // any subtree, O(path-depth)

        // Workload 2 - point lookups (O(path-depth); case-folded per the platform rule above).
        bool find(const std::wstring& filePath, int64_t& sizeOut) const;     // true only for files
        bool find(const std::wstring& filePath, int64_t& sizeOut, FileTime& mtimeOut) const;
        bool contains(const std::wstring& path) const;                       // file or directory

        // Immediate children of a directory (like readdir), in no particular order.
        // Empty if the path is absent, is a file, or is an empty directory - use
        // contains()/aggregate() to disambiguate. O(#children); copies each name.
        std::vector<Entry> enumerate(const std::wstring& dirPath) const;

        //── std::filesystem-style iteration ─────────────────────────────
        // Drop-in for directory_iterator / recursive_directory_iterator: only the
        // range expression changes (idx.iterate(p) instead of fs::directory_iterator(p)).
        // Lean value type - path() is a std::wstring (not fs::path) and name() a view.

        class entry
        {
        public:
            const std::wstring& path() const { return mPath; }          // full path
            std::wstring_view   name() const;                           // filename component
            bool     is_directory()    const { return mIsDir; }
            bool     is_regular_file() const { return !mIsDir; }
            int64_t  file_size()       const { return mSize; }          // 0 for directories
            FileTime last_write_time() const { return mMTime; }         // FileTime{} for directories

        private:
            friend class FileIndex;
            std::wstring mPath;
            bool         mIsDir = false;
            int64_t      mSize  = 0;
            FileTime     mMTime{};
        };

        // Single-pass input iterator; default-constructed is the end iterator.
        class iterator
        {
        public:
            using value_type        = entry;
            using reference         = const entry&;
            using pointer           = const entry*;
            using difference_type   = std::ptrdiff_t;
            using iterator_category = std::input_iterator_tag;

            iterator() = default;

            const entry& operator*()  const { return mEntry; }
            const entry* operator->() const { return &mEntry; }
            iterator& operator++();
            iterator  operator++(int) { iterator t = *this; ++*this; return t; }
            bool operator==(const iterator& o) const { return mImpl == o.mImpl; }
            bool operator!=(const iterator& o) const { return mImpl != o.mImpl; }

            // recursive-only; no-ops / 0 on the flat iterator.
            int  depth() const { return mStack.empty() ? 0 : static_cast<int>(mStack.size()) - 1; }
            void disable_recursion_pending() { mRecursionPending = false; }
            void pop();

        private:
            friend class FileIndex;
            struct Frame { uint32_t cur = 0; uint32_t end = 0; std::wstring dir; };

            iterator(const FileIndexImpl* impl, uint32_t node, std::wstring dir, bool recursive);
            void refresh();
            void ascend();

            const FileIndexImpl* mImpl = nullptr;      // null => end
            std::vector<Frame>   mStack;
            entry                mEntry;
            bool                 mRecursive = false;
            bool                 mRecursionPending = false;
        };

        // Same range type for both; the iterator carries the flat/recursive mode.
        class range
        {
        public:
            iterator begin() const { return mBegin; }
            iterator end()   const { return iterator{}; }
        private:
            friend class FileIndex;
            iterator mBegin;
        };

        range iterate(const std::wstring& dirPath) const;            // like directory_iterator
        range iterate_recursive(const std::wstring& dirPath) const;  // like recursive_directory_iterator

    private:
        void buildInto(const std::wstring& root);   // shared body for every constructor

        std::unique_ptr<FileIndexImpl> mImpl;
        std::shared_ptr<BuildState>    mBuild;       // progress; stable across mImpl resets, shared with the worker
        std::thread                    mThread;      // the async build thread (empty in sync mode)
        Options                        mOptions;     // resolved at construction, read by buildInto
    };
}
