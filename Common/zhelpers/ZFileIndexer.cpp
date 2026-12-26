#include "ZFileIndexer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <ratio>
#include <thread>
#include <tuple>
#include <vector>

#ifdef _WIN64
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#else
    #include <dirent.h>
    #include <fcntl.h>
    #include <sys/ioctl.h>
    #include <sys/stat.h>
    #include <sys/types.h>
    #ifdef __linux__
        #include <sys/syscall.h>
        #include <sys/vfs.h>
    #endif
    #include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace FH
{
    //==============================================================
    // Platform policy: separators and case folding.
    //
    // The index stores and compares paths the way its host filesystem does.
    // Windows/NTFS: '\' separator, case-insensitive. POSIX: '/' separator,
    // case-sensitive. '\' is a legal character in a
    // POSIX filename, so it must not be treated as a separator there or names
    // containing one would be split apart.
    //==============================================================
#ifdef _WIN64
    static constexpr wchar_t kSep = L'\\';
    static inline bool    fi_isSep(wchar_t c) { return c == L'\\' || c == L'/'; }
    static inline wchar_t fi_fold(wchar_t c)  { return static_cast<wchar_t>(towupper(static_cast<wint_t>(c))); }
#else
    static constexpr wchar_t kSep = L'/';
    static inline bool    fi_isSep(wchar_t c) { return c == L'/'; }
    static inline wchar_t fi_fold(wchar_t c)  { return c; }
#endif

    // Canonical internal form: native separators, no trailing separator. A POSIX root ("/") normalizes to
    // the empty string and a Windows drive root ("c:\") to "c:": the prefix that a child path extends by
    // separator + name, as relativize() and the iterator expect.
    static std::wstring fi_normPath(const std::wstring& in)
    {
        std::wstring s = in;
#ifdef _WIN64
        for (auto& c : s) if (c == L'/') c = L'\\';
#endif
        while (!s.empty() && s.back() == kSep) s.pop_back();
        return s;
    }

    //==============================================================
    // FileIndex implementation (platform-neutral substrate)
    //
    // The tree is stored as flat arrays so it scales to millions of
    // entries without per-node allocation:
    //   nodes[]  - one Node per entry, indexed by MFT record number (Windows
    //              fast path) or by insertion order (every other backend).
    //   arena    - every name stored once; Node points into it (off,len).
    //   hKey/hVal- open-addressing hash: (parent, folded name) -> node index,
    //              which makes point lookups O(path-depth).
    //   subCount/subBytes - precomputed subtree aggregates, so total() is O(1)
    //              and aggregate(dir) is O(path-depth).
    //==============================================================

    // Run fn(0)..fn(count-1) over at most 'threads' workers, the calling thread being one of them. Items
    // are claimed off an atomic counter rather than sliced up front, so an uneven item cost doesn't leave
    // one worker finishing alone.
    template <class Fn>
    static void fi_parallelFor(unsigned count, unsigned threads, Fn&& fn)
    {
        if (count == 0) return;

        const unsigned workers = std::min<unsigned>(count, std::max(1u, threads));
        if (workers == 1)
        {
            for (unsigned i = 0; i < count; ++i) fn(i);
            return;
        }

        std::atomic<unsigned>    next{ 0 };
        std::vector<std::thread> pool;
        // Joins on every way out, including a throwing thread spawn
        struct Joiner
        {
            std::vector<std::thread>& p;
            explicit Joiner(std::vector<std::thread>& v) : p(v) {}
            ~Joiner() { for (auto& th : p) if (th.joinable()) th.join(); }
        } joiner(pool);

        auto loop = [&]
        {
            for (unsigned i = next.fetch_add(1, std::memory_order_relaxed); i < count;
                 i = next.fetch_add(1, std::memory_order_relaxed))
                fn(i);
        };

        pool.reserve(workers - 1);
        for (unsigned t = 1; t < workers; ++t) pool.emplace_back(loop);
        loop();
    }

    // Atomic progress the build writes and progress() reads. Lives in its own heap
    // object (shared_ptr) rather than in FileIndexImpl, because the constructor resets
    // the impl with '*mImpl = FileIndexImpl{}' on fallback/failure - atomics are not
    // assignable, and the counters must survive that reset and the impl's own lifetime.
    struct BuildState
    {
        // Discovered so far.
        std::atomic<int64_t> files{ 0 };
        std::atomic<int64_t> folders{ 0 };
        std::atomic<int64_t> bytes{ 0 };

        // Internal driver used to project the totals while building: 'scanDone' of
        // 'scanTotal' units processed (MFT records, or estimated tree entries). The
        // three totals are projected as count * scanTotal / scanDone. 0 => no estimate yet.
        std::atomic<int64_t> scanDone{ 0 };
        std::atomic<int64_t> scanTotal{ 0 };

        // An MFT build's phases (see Progress).
        std::atomic<int64_t> readMs{ 0 }, parseMs{ 0 }, finishMs{ 0 };
        std::atomic<int64_t> mftBytes{ 0 }, mftBytesRead{ 0 };

        std::atomic<bool>    okFlag{ false };
        std::atomic<bool>    cancelledFlag{ false };    // the build ended because of a stop request
        std::atomic<bool>    finished{ false }; // release-store last; acquire-load establishes happens-before

        // Stop requests: our own (cancel(), the destructor) and the caller's optional flag.
        std::atomic<bool>        stop{ false };
        const std::atomic<bool>* extStop = nullptr;

        bool stopRequested() const
        {
            return stop.load(std::memory_order_relaxed)
                || (extStop && extStop->load(std::memory_order_relaxed));
        }
    };

    static inline bool fi_stopped(const BuildState* bs) { return bs && bs->stopRequested(); }

    //── Last-write times ────────────────────────────────────────────
    // Nodes hold a FileTime as its raw tick count, so the platform's own clock and epoch
    // come straight back out: on MSVC file_clock is FILETIME (100ns since 1601), so the
    // MFT's timestamps drop in unchanged; on POSIX the kernel's Unix time is converted.
    typedef FileIndex::FileTime FiTime;

    static inline FiTime fi_fileTime(int64_t ticks) { return FiTime(FiTime::duration(ticks)); }

#ifdef _WIN64
    static_assert(std::ratio_equal_v<FiTime::period, std::ratio<1, 10000000>>,
                  "file_clock is expected to tick in FILETIME units on Windows");
#else
    static int64_t fi_ticksFromUnix(int64_t sec, uint32_t nsec)
    {
        using namespace std::chrono;
        const sys_time<nanoseconds> st{ seconds(sec) + nanoseconds(nsec) };
        return time_point_cast<FiTime::duration>(file_clock::from_sys(st)).time_since_epoch().count();
    }
#endif

    struct FileIndexImpl
    {
        static constexpr uint8_t  kInUse   = 0x01;
        static constexpr uint8_t  kDir     = 0x02;
        static constexpr uint8_t  kHasData = 0x04;   // size came from a $DATA attribute
        static constexpr uint8_t  kNonRes  = 0x08;   // ...and that $DATA was non-resident
        static constexpr uint32_t kNone    = 0xFFFFFFFFu;

        struct Node
        {
            uint32_t parent  = 0;   // index into nodes[]; root points to itself
            uint32_t nameOff = 0;   // offset into arena
            uint32_t nameLen = 0;
            int64_t  size    = 0;
            int64_t  mtime   = 0;   // FileTime ticks (see fi_fileTime); 0 for directories
            uint8_t  flags   = 0;
        };

        std::vector<Node>     nodes;
        std::vector<wchar_t>  arena;
        std::vector<uint64_t> hKey;
        std::vector<uint32_t> hVal;
        size_t                hMask = 0;
        std::vector<int64_t>  subCount;
        std::vector<int64_t>  subBytes;
        std::vector<uint32_t> childOff;   // CSR: children of node i are childIdx[childOff[i]..childOff[i+1])
        std::vector<uint32_t> childIdx;

        uint32_t             rootIndex = 0;
        std::wstring         rootPath;      // normalized (native separators, no trailing sep)
        int64_t              subFolders = 0; // folders under the root (excludes the root itself)
        FileIndex::Backend   backend = FileIndex::Backend::None;
        bool                 ok       = false;

        std::wstring_view nameOf(uint32_t idx) const
        {
            const Node& n = nodes[idx];
            return std::wstring_view(arena.data() + n.nameOff, n.nameLen);
        }

        static uint64_t hashName(std::wstring_view s)
        {
            uint64_t h = 1469598103934665603ull;            // FNV-1a over folded chars
            for (wchar_t c : s)
            {
                // uint32_t, not uint16_t: wchar_t is 32-bit on POSIX and truncating it
                // would collapse every character outside the BMP onto its low half.
                h ^= static_cast<uint32_t>(fi_fold(c));
                h *= 1099511628211ull;
            }
            return h;
        }

        static uint64_t mixKey(uint32_t parent, uint64_t nameHash)
        {
            return nameHash ^ ((static_cast<uint64_t>(parent) + 0x9E3779B97F4A7C15ull) * 0xFF51AFD7ED558CCDull);
        }

        static bool iequals(std::wstring_view a, std::wstring_view b)
        {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (fi_fold(a[i]) != fi_fold(b[i]))
                    return false;
            return true;
        }

        // Well-known OS/system entries that sit directly at a filesystem or volume root and
        // are excluded from indexing by default. On Linux these are the pseudo-filesystems
        // (/proc alone reports ~128 TiB through /proc/kcore, which is virtual memory, not
        // stored bytes); on Windows the recycle bin, restore metadata and the paging /
        // hibernation files. Matched by name only at the tree root (see finalize), so a user
        // directory that merely shares one of these names, deeper in the tree, is untouched.
        static bool isExcludedSystemName(std::wstring_view name)
        {
#ifdef _WIN64
            static const wchar_t* const kNames[] = {
                L"$Recycle.Bin", L"System Volume Information",
                L"pagefile.sys", L"hiberfil.sys", L"swapfile.sys",
            };
            for (const wchar_t* n : kNames)
                if (iequals(name, n)) return true;   // Windows names are case-insensitive
            return false;
#else
#ifdef __APPLE__
            // Volumes holds the other disks. System holds the OS, and /System/Volumes/Data, which is
            // this same disk over again.
            return name == L"dev" || name == L"Volumes" || name == L"System";
#else
            return name == L"proc" || name == L"sys" || name == L"dev" || name == L"run";
#endif
#endif
        }

        // Should node 'i' participate in the tree (child hash + aggregates)?
        bool linked(uint32_t i) const
        {
            const Node& n = nodes[i];
            return (n.flags & kInUse) && i != rootIndex
                && n.parent < nodes.size() && n.parent != i;
        }

        // Build the child hash and subtree aggregates. Call once nodes/arena are filled.
        //
        // The three O(N) scatter passes (hash insert, CSR count, CSR fill) each touch the
        // node array once in random order, which is where the time goes on a multi-million
        // entry volume, so they run across 'threadCount' workers. Every destination is
        // claimed with an atomic - a hash slot by CAS, a child position by fetch_add - so
        // no pass needs a lock. The closing preorder walk is a pointer chase and stays
        // sequential. Children land in an unspecified order within each parent, which is
        // what enumerate()/iterate() already promise.
        void finalize(unsigned threadCount, bool skipSystemPaths)
        {
            const uint32_t N = static_cast<uint32_t>(nodes.size());
            const unsigned T = std::max(1u, threadCount);

            // Root-anchored OS/system exclusion. Only when the indexed root is itself a
            // filesystem/volume root do we drop its well-known system children: on POSIX the
            // filesystem root "/" normalizes to the empty string, on Windows a volume root to
            // "X:". Unlinking just the top node of each match makes its whole subtree
            // unreachable from the root, so it falls out of every aggregate, lookup and walk
            // (the orphaned descendants are never visited). A caller can opt back in via
            // Options::skipSystemPaths.
            if (skipSystemPaths && N > 0)
            {
#ifdef _WIN64
                const bool rootAtFsRoot = (rootPath.size() == 2 && rootPath[1] == L':');
#else
                const bool rootAtFsRoot = rootPath.empty();
#endif
                if (rootAtFsRoot)
                {
                    for (uint32_t i = 0; i < N; ++i)
                        if (i != rootIndex && (nodes[i].flags & kInUse)
                            && nodes[i].parent == rootIndex
                            && isExcludedSystemName(nameOf(i)))
                            nodes[i].flags &= static_cast<uint8_t>(~kInUse);
                }
            }

            // One chunking shared by every parallel pass below. Chunks are over-subscribed
            // relative to the workers so a chunk landing on a dense stretch can't stall the
            // pass; under ~64K nodes the thread handoff costs more than the pass itself.
            const unsigned chunks = (T == 1 || N < 65536u) ? 1u : T * 4u;
            const uint32_t span   = (N + chunks - 1) / chunks;

            auto forEachChunk = [&](auto&& body)
            {
                fi_parallelFor(chunks, T, [&](unsigned c)
                {
                    uint64_t lo64 = static_cast<uint64_t>(c) * span;
                    if (lo64 >= N) return;
                    body(c, static_cast<uint32_t>(lo64),
                            static_cast<uint32_t>(std::min<uint64_t>(lo64 + span, N)));
                });
            };

            // ---- child hash: (parent, folded name) -> node index ----
            std::vector<size_t> perChunk(chunks, 0);
            forEachChunk([&](unsigned c, uint32_t lo, uint32_t hi)
            {
                size_t k = 0;
                for (uint32_t i = lo; i < hi; ++i) if (linked(i)) ++k;
                perChunk[c] = k;
            });
            size_t inUse = 0;
            for (size_t k : perChunk) inUse += k;

            size_t cap = 16;
            while (cap < inUse * 2 + 1) cap <<= 1;
            hKey.assign(cap, 0);
            hVal.assign(cap, kNone);
            hMask = cap - 1;

            {
                // Claim slots by CAS into a side table (0 = free, else node index + 1) and
                // fold it back into hVal afterwards. A probe only ever tests occupancy and
                // a claimed slot is never released, so every slot a thread skipped past is
                // still occupied later - which is exactly what resolve()'s linear probe
                // relies on to find the key it is after. hKey is written after the claim,
                // and nothing reads it until the workers have joined.
                std::vector<std::atomic<uint32_t>> claim(cap);

                forEachChunk([&](unsigned, uint32_t lo, uint32_t hi)
                {
                    for (uint32_t i = lo; i < hi; ++i)
                    {
                        if (!linked(i)) continue;
                        uint64_t key = mixKey(nodes[i].parent, hashName(nameOf(i)));
                        size_t slot = key & hMask;
                        for (;;)
                        {
                            uint32_t expect = 0;
                            if (claim[slot].compare_exchange_strong(expect, i + 1,
                                    std::memory_order_relaxed, std::memory_order_relaxed))
                                break;
                            slot = (slot + 1) & hMask;
                        }
                        hKey[slot] = key;
                    }
                });

                for (size_t s = 0; s < cap; ++s)
                {
                    uint32_t v = claim[s].load(std::memory_order_relaxed);
                    if (v) hVal[s] = v - 1;
                }
            }

            // ---- subtree aggregates via CSR children + preorder/reverse-accumulate ----
            subCount.assign(N, 0);
            subBytes.assign(N, 0);
            if (N == 0) { ok = true; return; }

            // CSR adjacency (kept: also serves directory enumeration). One counter array
            // serves twice: first as the per-parent child count, then, reloaded with the
            // row starts, as the per-parent write cursor for the scatter.
            childOff.assign(N + 1, 0);
            {
                std::vector<std::atomic<uint32_t>> cursor(static_cast<size_t>(N) + 1);

                forEachChunk([&](unsigned, uint32_t lo, uint32_t hi)
                {
                    for (uint32_t i = lo; i < hi; ++i)
                        if (linked(i))
                            cursor[nodes[i].parent + 1].fetch_add(1, std::memory_order_relaxed);
                });

                for (uint32_t i = 1; i <= N; ++i)
                    childOff[i] = childOff[i - 1] + cursor[i].load(std::memory_order_relaxed);

                childIdx.assign(childOff[N], 0);

                for (uint32_t i = 0; i < N; ++i)
                    cursor[i].store(childOff[i], std::memory_order_relaxed);

                forEachChunk([&](unsigned, uint32_t lo, uint32_t hi)
                {
                    for (uint32_t i = lo; i < hi; ++i)
                        if (linked(i))
                            childIdx[cursor[nodes[i].parent].fetch_add(1, std::memory_order_relaxed)] = i;
                });
            }

            std::vector<uint32_t> order;
            order.reserve(inUse + 1);
            std::vector<uint32_t> stack;
            if (rootIndex < N) stack.push_back(rootIndex);
            int64_t folders = 0;
            while (!stack.empty())
            {
                uint32_t u = stack.back(); stack.pop_back();
                order.push_back(u);
                bool isFile = !(nodes[u].flags & kDir);
                if (!isFile && u != rootIndex) ++folders;
                subCount[u] = isFile ? 1 : 0;
                subBytes[u] = isFile ? nodes[u].size : 0;
                for (uint32_t k = childOff[u]; k < childOff[u + 1]; ++k)
                    stack.push_back(childIdx[k]);
            }
            subFolders = folders;
            for (size_t i = order.size(); i-- > 1; )
            {
                uint32_t u = order[i];
                uint32_t p = nodes[u].parent;
                subCount[p] += subCount[u];
                subBytes[p] += subBytes[u];
            }
            ok = true;
        }

        // Descend from the root through path components. Returns node index or kNone.
        uint32_t resolve(std::wstring_view rel) const
        {
            if (hMask == 0) return kNone;
            uint32_t cur = rootIndex;
            size_t i = 0;
            while (i < rel.size())
            {
                while (i < rel.size() && fi_isSep(rel[i])) ++i;
                size_t start = i;
                while (i < rel.size() && !fi_isSep(rel[i])) ++i;
                if (i == start) break;                       // trailing separator
                std::wstring_view comp = rel.substr(start, i - start);

                uint64_t key = mixKey(cur, hashName(comp));
                size_t slot = key & hMask;
                uint32_t found = kNone;
                while (hVal[slot] != kNone)
                {
                    if (hKey[slot] == key)
                    {
                        uint32_t cand = hVal[slot];
                        if (nodes[cand].parent == cur && iequals(nameOf(cand), comp)) { found = cand; break; }
                    }
                    slot = (slot + 1) & hMask;
                }
                if (found == kNone) return kNone;
                cur = found;
            }
            return cur;
        }

        // Strip the root prefix from an absolute path, leaving the relative remainder.
        bool relativize(const std::wstring& normPath, std::wstring_view& rel) const
        {
            if (normPath.size() < rootPath.size()) return false;
            for (size_t i = 0; i < rootPath.size(); ++i)
                if (fi_fold(normPath[i]) != fi_fold(rootPath[i]))
                    return false;
            size_t p = rootPath.size();
            if (p == normPath.size()) { rel = std::wstring_view(); return true; }
            if (normPath[p] != kSep) return false;           // prefix not on a separator boundary
            rel = std::wstring_view(normPath).substr(p + 1);
            return true;
        }

        bool queryNode(const std::wstring& path, uint32_t& idx) const
        {
            std::wstring norm = fi_normPath(path);
            std::wstring_view rel;
            if (!relativize(norm, rel)) return false;
            idx = resolve(rel);
            return idx != kNone;
        }

        void buildFromWalk(const std::wstring& root, BuildState* bs, unsigned threadCount, bool skipSystemPaths);
    };


    //==============================================================
    // Parallel directory walk (portable backend)
    //
    // We drive the recursion ourselves with explicit directory stacks (rather than a
    // recursive iterator) for three reasons: each directory carries its own node
    // reference, so children link to their parent directly (no parent-path lookup
    // map); finishing a directory is the natural point to update the live counts and
    // refine the total estimate, the tree's size being unknown up front; and it lets
    // the walk run wide.
    //
    // A directory is the unit of work. Each worker owns a shard - its own node, parent
    // and name storage - so enumerating costs no synchronization at all; the shards are
    // stitched into the global arrays once the walk is done. Parent links cannot be
    // global indices during the walk (a shard's base offset isn't known until every
    // shard has stopped growing), so they travel as packed (shard, local index) refs
    // and are remapped in that merge pass.
    //
    // Newly found subdirectories stay on the finder's private stack - keeping a worker
    // on one region of the tree, where the OS's metadata caches are already warm - and
    // are only handed to the shared stack once another worker has run dry. Symlinked
    // directories are recorded but not descended, which also avoids cycles.
    //
    // Only the per-directory enumeration differs by platform; the scheduler, the shard
    // merge and the progress estimator below are shared.
    //==============================================================

    // The string type the platform's enumerator wants for a directory path: wide for
    // std::filesystem on Windows, raw bytes for the POSIX syscalls.
#ifdef _WIN64
    using fi_nstring = std::wstring;
#else
    using fi_nstring = std::string;
#endif

    struct WalkShard
    {
        std::vector<FileIndexImpl::Node> nodes;
        std::vector<uint64_t>            parentRef;   // packed parent ref, parallel to nodes
        std::vector<wchar_t>             arena;
    };

    struct DirTask { uint64_t parentRef; fi_nstring path; };

    struct DirCounts { int64_t files = 0; int64_t folders = 0; int64_t bytes = 0; };

    static inline uint64_t fi_packRef(unsigned shard, uint32_t local)
    {
        return (static_cast<uint64_t>(shard) << 32) | local;
    }

    // Append one child entry to a shard, returning its shard-local index.
    [[maybe_unused]] static uint32_t fi_emitNode(WalkShard& sh, uint64_t parentRef, const wchar_t* name,
                                size_t nameLen, bool isDir, int64_t size, int64_t mtime)
    {
        FileIndexImpl::Node n{};
        n.nameOff = static_cast<uint32_t>(sh.arena.size());
        n.nameLen = static_cast<uint32_t>(nameLen);
        n.size    = isDir ? 0 : size;
        n.mtime   = isDir ? 0 : mtime;
        n.flags   = static_cast<uint8_t>(FileIndexImpl::kInUse | (isDir ? FileIndexImpl::kDir : 0));
        sh.arena.insert(sh.arena.end(), name, name + nameLen);

        uint32_t local = static_cast<uint32_t>(sh.nodes.size());
        sh.nodes.push_back(n);
        sh.parentRef.push_back(parentRef);
        return local;
    }

    // Drive 'enumDir' over the whole tree on T workers. Returns with 'shards' filled;
    // the caller merges them.
    //
    // enumDir(unsigned worker, WalkShard&, const DirTask&, std::vector<DirTask>& subdirs, DirCounts&)
    // must append one node per child, push a DirTask for each descendable subdirectory,
    // and report what it saw in DirCounts.
    template <class EnumDir>
    static void fi_walkTree(unsigned T, DirTask seed, BuildState* bs,
                            std::vector<WalkShard>& shards, EnumDir&& enumDir)
    {
        std::mutex              qMutex;
        std::condition_variable qCv;
        std::vector<DirTask>    shared;
        unsigned                idle = 0;        // workers parked in the wait below (guarded by qMutex)
        bool                    quit = false;
        std::atomic<unsigned>   idleHint{ 0 };   // same value, readable without taking the lock

        shared.push_back(std::move(seed));

        std::atomic<int64_t> aDirsDone{ 0 }, aPending{ 1 };

        auto worker = [&](unsigned w)
        {
            WalkShard& sh = shards[w];
            std::vector<DirTask> local;

            for (;;)
            {
                // A stop ends the walk for everyone: 'quit' releases the parked workers too.
                if (fi_stopped(bs))
                {
                    std::lock_guard<std::mutex> lk(qMutex);
                    quit = true;
                    qCv.notify_all();
                    return;
                }

                DirTask task;
                if (!local.empty())
                {
                    task = std::move(local.back());
                    local.pop_back();
                }
                else
                {
                    std::unique_lock<std::mutex> lk(qMutex);
                    while (shared.empty())
                    {
                        // A worker only parks with nothing of its own left to do, so
                        // idle == T means every stack everywhere is empty: the walk is
                        // over and there is no one left who could refill it.
                        if (++idle == T) { quit = true; qCv.notify_all(); }
                        idleHint.store(idle, std::memory_order_relaxed);
                        qCv.wait(lk, [&] { return !shared.empty() || quit; });
                        --idle;
                        idleHint.store(idle, std::memory_order_relaxed);
                        if (quit) return;       // finished (shared is empty) or stopped
                    }
                    task = std::move(shared.back());
                    shared.pop_back();
                }

                const size_t beforeSubdirs = local.size();
                DirCounts    c;
                enumDir(w, sh, task, local, c);

                const int64_t found = static_cast<int64_t>(local.size() - beforeSubdirs);

                int64_t dirsProcessed = aDirsDone.fetch_add(1, std::memory_order_relaxed) + 1;
                int64_t pending       = aPending.fetch_add(found - 1, std::memory_order_relaxed) + found - 1;

                if (bs)
                {
                    // The published counters are the accumulators themselves rather than a
                    // locally summed total stored back: with several workers reporting, a
                    // store can land after a later worker's and walk the display backwards.
                    int64_t fileCount   = bs->files.fetch_add(c.files, std::memory_order_relaxed) + c.files;
                    int64_t folderCount = bs->folders.fetch_add(c.folders, std::memory_order_relaxed) + c.folders;
                    bs->bytes.fetch_add(c.bytes, std::memory_order_relaxed);
                    bs->scanDone.fetch_add(c.files + c.folders, std::memory_order_relaxed);

                    // Estimate the final entry count so the totals can be projected while the
                    // walk is still running. Model it as a branching process: each processed
                    // directory yields, on average, 'avgEntries' entries and 'avgSubdirs'
                    // subdirectories; the pending directories will themselves spawn more, so
                    // the remaining directory count is the geometric sum
                    // pending * (1 + r + r^2 + ...) = pending / (1 - r), with r = avgSubdirs
                    // clamped below 1 to stay finite for branchy trees. It is only an estimate,
                    // but converges as more of the tree is seen and is exact once complete.
                    int64_t entriesDone = fileCount + folderCount;
                    if (pending < 0) pending = 0;
                    double  avgEntries  = static_cast<double>(entriesDone) / static_cast<double>(dirsProcessed);
                    double  avgSubdirs  = static_cast<double>(dirsProcessed + pending - 1) / static_cast<double>(dirsProcessed);
                    double  localR      = avgSubdirs < 0.95 ? avgSubdirs : 0.95;
                    double  futureDirs  = static_cast<double>(pending) / (1.0 - localR);
                    int64_t estTotal    = entriesDone + static_cast<int64_t>(futureDirs * avgEntries);
                    if (estTotal < entriesDone) estTotal = entriesDone;

                    bs->scanTotal.store(estTotal, std::memory_order_relaxed);
                }

                // Hand over the oldest half of the private stack once somebody is idle,
                // keeping the most recently found (warmest) directories for ourselves.
                if (local.size() > 1 && idleHint.load(std::memory_order_relaxed) > 0)
                {
                    std::lock_guard<std::mutex> lk(qMutex);
                    auto giveEnd = local.begin() + static_cast<ptrdiff_t>(local.size() / 2);
                    shared.insert(shared.end(), std::make_move_iterator(local.begin()),
                                                std::make_move_iterator(giveEnd));
                    local.erase(local.begin(), giveEnd);
                    qCv.notify_all();
                }
            }
        };

        fi_parallelFor(T, T, worker);
    }


#ifdef _WIN64
    //── Windows: std::filesystem enumeration ────────────────────────
    struct FiEnumDirWin
    {
        bool              skipSystem = true;
        const BuildState* bs = nullptr;

        void operator()(unsigned w, WalkShard& sh, const DirTask& task,
                        std::vector<DirTask>& subdirs, DirCounts& c) const
        {
            std::error_code ec;
            fs::directory_iterator it(task.path, fs::directory_options::skip_permission_denied, ec), end;
            if (ec) return;

            // At a volume root ("X:\") drop the well-known system entries entirely, so they
            // are never walked, counted, or shown in progress (see finalize's matching prune
            // for the whole-volume backends).
            const bool atVolRoot = skipSystem && task.path.size() == 3 && task.path[1] == L':';

            for (; it != end; it.increment(ec))
            {
                if (ec) { ec.clear(); continue; }
                if (fi_stopped(bs)) return;
                std::error_code e;
                bool isDir = it->is_directory(e);
                if (e) continue;
                std::error_code le;
                bool isSymlink = it->is_symlink(le);   // don't descend links (avoids cycles)

                const fs::path& p = it->path();
                std::wstring nm = p.filename().wstring();

                if (atVolRoot && FileIndexImpl::isExcludedSystemName(nm))
                    continue;

                // Both come from the directory listing itself (MSVC caches FindNextFile's
                // data in the entry), so neither costs another trip to the filesystem.
                int64_t size = 0, mtime = 0;
                if (!isDir)
                {
                    std::error_code se;
                    auto sz = it->file_size(se);
                    if (!se) size = static_cast<int64_t>(sz);
                    std::error_code te;
                    auto t = it->last_write_time(te);
                    if (!te) mtime = t.time_since_epoch().count();
                }

                uint32_t local = fi_emitNode(sh, task.parentRef, nm.data(), nm.size(), isDir, size, mtime);

                if (isDir)
                {
                    ++c.folders;
                    if (!isSymlink)
                        subdirs.push_back({ fi_packRef(w, local), fi_normPath(p.wstring()) });
                }
                else
                {
                    ++c.files;
                    c.bytes += size;
                }
            }
        }
    };

    // An openable form of the normalized root. A bare drive letter ("c:") is
    // drive-*relative* to the process CWD, not the drive root.
    static fi_nstring fi_iterablePath(const std::wstring& norm)
    {
        if (norm.size() == 2 && norm[1] == L':') return norm + L'\\';
        return norm;
    }

#else
    // ── POSIX: getdents64 + statx, both relative to the directory's fd ──
    //
    // Cheaper than a path-based walk: getdents64 (readdir on macOS) returns many entries per syscall,
    // d_type classifies most entries with no stat at all, and the stat that files still need is issued
    // against the parent's fd, so the kernel resolves one name instead of re-walking the whole path.
    // Symlinks are recorded from lstat semantics and never followed, matching what du/find do by default
    // and what the btrfs backend below reports.

#ifdef __linux__
    // struct linux_dirent64. d_name is a trailing char[] at offset 19 - no padding
    // precedes a char array - and is read through a plain char* below rather than as an
    // array member, which would put -Warray-bounds on the indexing.
    struct fi_linux_dirent64
    {
        uint64_t       d_ino;
        int64_t        d_off;
        unsigned short d_reclen;
        unsigned char  d_type;
        char           d_name[1];
    };
    static constexpr size_t kDirentNameOff = offsetof(fi_linux_dirent64, d_name);
    static_assert(kDirentNameOff == 19, "linux_dirent64 layout");
#endif

    // stat one child of 'dfd' without following symlinks. Returns false if it vanished.
    // 'mtime' comes back in FileTime ticks.
    static bool fi_statAt(int dfd, const char* name, bool& isDir, int64_t& size, int64_t& mtime)
    {
#if defined(STATX_TYPE) && defined(AT_STATX_DONT_SYNC)
    #ifdef AT_NO_AUTOMOUNT
        #define FI_STATX_EXTRA (AT_STATX_DONT_SYNC | AT_NO_AUTOMOUNT)
    #else
        #define FI_STATX_EXTRA (AT_STATX_DONT_SYNC)
    #endif
        // Narrow mask, and DONT_SYNC so a network filesystem doesn't round-trip for
        // attributes we are not going to look at.
        struct statx stx;
        if (::statx(dfd, name, AT_SYMLINK_NOFOLLOW | FI_STATX_EXTRA,
                    STATX_TYPE | STATX_SIZE | STATX_MTIME, &stx) == 0)
        {
            isDir = S_ISDIR(stx.stx_mode);
            size  = isDir ? 0 : static_cast<int64_t>(stx.stx_size);
            mtime = isDir ? 0 : fi_ticksFromUnix(stx.stx_mtime.tv_sec, stx.stx_mtime.tv_nsec);
            return true;
        }
        // Kernel too old for statx (ENOSYS) - fall through to fstatat.
#endif
        struct stat st;
        if (::fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return false;
        isDir = S_ISDIR(st.st_mode);
        size  = isDir ? 0 : static_cast<int64_t>(st.st_size);
#ifdef __APPLE__
        const struct timespec& modified = st.st_mtimespec;
#else
        const struct timespec& modified = st.st_mtim;
#endif
        mtime = isDir ? 0 : fi_ticksFromUnix(modified.tv_sec, static_cast<uint32_t>(modified.tv_nsec));
        return true;
    }

    // Decode a POSIX filename into the wide arena. Bytes that are not valid UTF-8 are
    // preserved one-for-one as U+DC80..U+DCFF ("surrogateescape"), so an arbitrary byte
    // string still survives the round trip through a wchar_t arena. Returns the number
    // of wchar_t appended.
    static uint32_t fi_appendUtf8(std::vector<wchar_t>& arena, const char* s, size_t n)
    {
        const size_t before = arena.size();
        for (size_t i = 0; i < n; )
        {
            unsigned char b0 = static_cast<unsigned char>(s[i]);
            uint32_t cp = 0;
            size_t   len = 0;

            if      (b0 < 0x80)                  { cp = b0;         len = 1; }
            else if ((b0 & 0xE0) == 0xC0)        { cp = b0 & 0x1Fu; len = 2; }
            else if ((b0 & 0xF0) == 0xE0)        { cp = b0 & 0x0Fu; len = 3; }
            else if ((b0 & 0xF8) == 0xF0)        { cp = b0 & 0x07u; len = 4; }
            else                                 { len = 0; }

            bool good = len != 0 && i + len <= n;
            for (size_t k = 1; good && k < len; ++k)
            {
                unsigned char bk = static_cast<unsigned char>(s[i + k]);
                if ((bk & 0xC0) != 0x80) { good = false; break; }
                cp = (cp << 6) | (bk & 0x3Fu);
            }
            // Reject overlongs, surrogates and out-of-range values so that decoding is
            // never lossy in a way that two different names could collide.
            if (good)
            {
                if      (len == 2 && cp < 0x80)     good = false;
                else if (len == 3 && cp < 0x800)    good = false;
                else if (len == 4 && cp < 0x10000)  good = false;
                else if (cp > 0x10FFFF)             good = false;
                else if (cp >= 0xD800 && cp <= 0xDFFF) good = false;
            }

            if (good)
            {
                arena.push_back(static_cast<wchar_t>(cp));
                i += len;
            }
            else
            {
                arena.push_back(static_cast<wchar_t>(0xDC00u + b0));   // lone low surrogate
                ++i;
            }
        }
        return static_cast<uint32_t>(arena.size() - before);
    }

    // Inverse of the above, for handing a path back to the kernel.
    static std::string fi_wideToUtf8(std::wstring_view w)
    {
        std::string out;
        out.reserve(w.size());
        for (wchar_t wc : w)
        {
            uint32_t cp = static_cast<uint32_t>(wc);
            if (cp >= 0xDC80 && cp <= 0xDCFF)                       // escaped raw byte
            {
                out.push_back(static_cast<char>(cp - 0xDC00u));
            }
            else if (cp < 0x80)
            {
                out.push_back(static_cast<char>(cp));
            }
            else if (cp < 0x800)
            {
                out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
            else if (cp < 0x10000)
            {
                out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
            else
            {
                out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
        }
        return out;
    }

    struct FiFdGuard
    {
        int fd;
        explicit FiFdGuard(int f) : fd(f) {}
        ~FiFdGuard() { if (fd >= 0) ::close(fd); }
        FiFdGuard(const FiFdGuard&) = delete;
        FiFdGuard& operator=(const FiFdGuard&) = delete;
    };

    struct FiEnumDirPosix
    {
        bool              skipSystem = true;
        const BuildState* bs = nullptr;

        void operator()(unsigned w, WalkShard& sh, const DirTask& task,
                        std::vector<DirTask>& subdirs, DirCounts& c) const
        {
            int dfd = ::open(task.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (dfd < 0) return;                       // unreadable - skipped, like the Windows walk
            FiFdGuard guard(dfd);

            // At the filesystem root ("/") drop the pseudo-filesystem mounts entirely, so
            // /proc & friends are never walked, counted, or shown in progress (see finalize's
            // matching prune for the whole-volume backends). Their names are pure ASCII.
            const bool atFsRoot = skipSystem && task.path == "/";

            auto Entry = [&](const char* nm, unsigned char nType)
            {
                if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0')))
                    return;
                const size_t nmLen = std::strlen(nm);

                if (atFsRoot && FileIndexImpl::isExcludedSystemName(
                        std::wstring(nm, nm + nmLen)))   // ASCII system names widen 1:1
                    return;

                bool    isDir = false;
                int64_t size  = 0;
                int64_t mtime = 0;

                switch (nType)
                {
                case DT_DIR:
                    isDir = true;                     // no stat needed at all
                    break;
                case DT_LNK:
                    // Recorded at its own (link) size and never descended, which is
                    // what du/find do by default and what the btrfs backend reports.
                    if (!fi_statAt(dfd, nm, isDir, size, mtime)) size = mtime = 0;
                    isDir = false;
                    break;
                default:
                    // DT_REG, and DT_UNKNOWN on the filesystems that don't fill d_type:
                    // one stat settles the type, the size and the time.
                    if (!fi_statAt(dfd, nm, isDir, size, mtime)) return;
                    break;
                }

                FileIndexImpl::Node node{};
                node.nameOff = static_cast<uint32_t>(sh.arena.size());
                node.nameLen = fi_appendUtf8(sh.arena, nm, nmLen);
                node.size    = isDir ? 0 : size;
                node.mtime   = isDir ? 0 : mtime;
                node.flags   = static_cast<uint8_t>(FileIndexImpl::kInUse
                             | (isDir ? FileIndexImpl::kDir : 0));

                uint32_t local = static_cast<uint32_t>(sh.nodes.size());
                sh.nodes.push_back(node);
                sh.parentRef.push_back(task.parentRef);

                if (isDir)
                {
                    ++c.folders;
                    std::string child = task.path;
                    if (child.empty() || child.back() != '/') child += '/';
                    child.append(nm, nmLen);
                    subdirs.push_back({ fi_packRef(w, local), std::move(child) });
                }
                else
                {
                    ++c.files;
                    c.bytes += size;
                }
            };

#ifdef __linux__
            alignas(8) char buf[64 * 1024];
            for (;;)
            {
                long n = ::syscall(SYS_getdents64, dfd, buf, sizeof(buf));
                if (n <= 0) break;                     // 0 = end, <0 = error; either way we're done

                for (long off = 0; off < n; )
                {
                    const fi_linux_dirent64* d =
                        reinterpret_cast<const fi_linux_dirent64*>(buf + off);
                    if (d->d_reclen == 0) break;          // malformed - would spin forever
                    off += d->d_reclen;
                    if (fi_stopped(bs)) return;

                    Entry(reinterpret_cast<const char*>(d) + kDirentNameOff, d->d_type);
                }
            }
#else
            DIR* pDir = ::fdopendir(dfd);
            if (!pDir) return;
            guard.fd = -1;                             // closedir closes it
            while (const dirent* d = ::readdir(pDir))
            {
                if (fi_stopped(bs)) break;
                Entry(d->d_name, d->d_type);
            }
            ::closedir(pDir);
#endif
        }
    };

    static fi_nstring fi_iterablePath(const std::wstring& norm)
    {
        // The normalized root of a POSIX tree is "" - restore the separator so it opens.
        std::string s = fi_wideToUtf8(norm);
        if (s.empty()) s = "/";
        return s;
    }
#endif

    // Portable backend: walk the tree with the platform's enumerator, then stitch the
    // per-worker shards into the flat arrays.
    void FileIndexImpl::buildFromWalk(const std::wstring& root, BuildState* bs, unsigned threadCount, bool skipSystemPaths)
    {
#ifdef _WIN64
        std::error_code dec;
        if (!fs::is_directory(root, dec) || dec) { ok = false; return; }
#else
        // Not fs::is_directory: constructing an fs::path from a wstring goes through the
        // locale's codecvt, which chokes on the surrogate-escaped bytes this backend can
        // legitimately produce. Ask the kernel directly instead.
        {
            std::string nat = fi_wideToUtf8(fi_normPath(root));
            if (nat.empty()) nat = "/";
            struct stat rst;
            if (::stat(nat.c_str(), &rst) != 0 || !S_ISDIR(rst.st_mode)) { ok = false; return; }
        }
#endif

        rootPath = fi_normPath(root);
        backend  = FileIndex::Backend::Walk;

        if (bs)
        {
            bs->files.store(0, std::memory_order_relaxed);
            bs->folders.store(0, std::memory_order_relaxed);
            bs->bytes.store(0, std::memory_order_relaxed);
            bs->scanDone.store(0, std::memory_order_relaxed);
            bs->scanTotal.store(0, std::memory_order_relaxed);
        }

        const unsigned T = std::max(1u, threadCount);
        std::vector<WalkShard> shards(T);

        // The root occupies shard 0's first slot, so its base offset is 0 and it keeps
        // the global index 0 that rootIndex/linked() expect.
        {
            Node r{};
            r.parent = 0;
            r.flags  = static_cast<uint8_t>(kInUse | kDir);
            shards[0].nodes.push_back(r);
            shards[0].parentRef.push_back(fi_packRef(0, 0));
        }
        rootIndex = 0;

        DirTask seed{ fi_packRef(0, 0), fi_iterablePath(rootPath) };

#ifdef _WIN64
        fi_walkTree(T, std::move(seed), bs, shards, FiEnumDirWin{skipSystemPaths, bs});
#else
        fi_walkTree(T, std::move(seed), bs, shards, FiEnumDirPosix{skipSystemPaths, bs});
#endif
        if (fi_stopped(bs)) { ok = false; return; }     // part of a tree: nothing to merge

        // ---- merge the shards: concatenate, then rewrite the shard-local refs ----
        std::vector<uint32_t> nodeBase(T, 0), arenaBase(T, 0);
        uint64_t totalNodes = 0, totalChars = 0;
        for (unsigned w = 0; w < T; ++w)
        {
            nodeBase[w]  = static_cast<uint32_t>(totalNodes);
            arenaBase[w] = static_cast<uint32_t>(totalChars);
            totalNodes  += shards[w].nodes.size();
            totalChars  += shards[w].arena.size();
        }
        if (totalNodes > 0xFFFFFFFFull || totalChars > 0xFFFFFFFFull) { ok = false; return; }

        nodes.resize(static_cast<size_t>(totalNodes));
        arena.resize(static_cast<size_t>(totalChars));

        fi_parallelFor(T, T, [&](unsigned w)
        {
            const WalkShard& sh = shards[w];
            Node* dst = nodes.data() + nodeBase[w];
            for (size_t j = 0; j < sh.nodes.size(); ++j)
            {
                Node n = sh.nodes[j];
                n.nameOff += arenaBase[w];
                uint64_t pr = sh.parentRef[j];
                n.parent = nodeBase[static_cast<unsigned>(pr >> 32)] + static_cast<uint32_t>(pr);
                dst[j] = n;
            }
            if (!sh.arena.empty())
                std::copy(sh.arena.begin(), sh.arena.end(), arena.begin() + arenaBase[w]);
        });

        finalize(T, skipSystemPaths);
    }


#ifdef _WIN64
    //==============================================================
    // Windows fast path: raw $MFT parse
    //==============================================================
#pragma pack(push, 1)
    struct NTFSBoot
    {
        uint8_t  jmp[3];
        char     oem[8];            // 0x03
        uint16_t bytesPerSector;    // 0x0B
        uint8_t  sectorsPerCluster; // 0x0D
        uint8_t  pad[26];           // 0x0E-0x27
        uint64_t totalSectors;      // 0x28
        uint64_t mftStartLCN;       // 0x30
        uint64_t mftMirrorLCN;      // 0x38
        int8_t   clustersPerRecord; // 0x40
    };

    struct MFTRecordHdr
    {
        char     magic[4];
        uint16_t usnOffset;
        uint16_t usnCount;
        uint64_t lsn;
        uint16_t seqNumber;
        uint16_t linkCount;
        uint16_t attrOffset;
        uint16_t flags;
        uint32_t usedSize;
        uint32_t allocSize;
        uint64_t baseRecord;
        uint16_t nextAttrId;
        uint16_t pad;
        uint32_t recordNo;
    };

    struct AttrHdr
    {
        uint32_t type;
        uint32_t length;
        uint8_t  nonResident;
        uint8_t  nameLen;
        uint16_t nameOffset;
        uint16_t flags;
        uint16_t attrId;
    };
#pragma pack(pop)

    static_assert(offsetof(NTFSBoot, totalSectors) == 0x28);
    static_assert(offsetof(NTFSBoot, mftStartLCN) == 0x30);
    static_assert(offsetof(NTFSBoot, clustersPerRecord) == 0x40);

    static constexpr uint32_t kAttrStdInfo  = 0x10;     // $STANDARD_INFORMATION: the times Win32 reports
    static constexpr uint32_t kAttrFileName = 0x30;
    static constexpr uint32_t kAttrData     = 0x80;
    static constexpr uint32_t kAttrEnd      = 0xFFFFFFFF;
    static constexpr uint64_t kFRNMask      = 0x0000FFFFFFFFFFFFULL;

    //──────────────────────────────────────────────────────────────
    // Apply update-sequence fixup
    //──────────────────────────────────────────────────────────────
    static void Fixup(uint8_t* rec, uint32_t recSize)
    {
        if (recSize < sizeof(MFTRecordHdr)) return;

        auto* hdr = reinterpret_cast<MFTRecordHdr*>(rec);
        if (memcmp(hdr->magic, "FILE", 4) != 0) return;
        if (hdr->usnCount < 1) return;
        if (hdr->usnOffset + hdr->usnCount * 2u > recSize) return;

        auto* usn = reinterpret_cast<uint16_t*>(rec + hdr->usnOffset);
        uint16_t check = usn[0];

        for (uint32_t i = 0; i < hdr->usnCount - 1u; ++i)
        {
            uint32_t tailOffset = (i + 1) * 512 - 2;
            if (tailOffset + 2 > recSize) break;
            auto* tail = reinterpret_cast<uint16_t*>(rec + tailOffset);
            if (*tail != check) return;
            *tail = usn[i + 1];
        }
    }

    //──────────────────────────────────────────────────────────────
    // Read MFT record 0's $DATA attr to get total MFT byte size
    //──────────────────────────────────────────────────────────────
    static uint64_t MFTDataSize(const uint8_t* rec0, uint32_t recSize)
    {
        if (recSize < sizeof(MFTRecordHdr)) return 0;

        auto* hdr = reinterpret_cast<const MFTRecordHdr*>(rec0);
        uint32_t offset = hdr->attrOffset;

        while (offset + sizeof(AttrHdr) <= recSize)
        {
            auto* attr = reinterpret_cast<const AttrHdr*>(rec0 + offset);
            if (attr->type == kAttrEnd) break;
            if (attr->length < sizeof(AttrHdr) || offset + attr->length > recSize) break;

            if (attr->type == kAttrData && attr->nonResident)
            {
                // data size is at +48 from attr start; need 56 bytes total to read it
                if (offset + 56 <= recSize)
                    return *reinterpret_cast<const uint64_t*>(rec0 + offset + 48);
            }
            offset += attr->length;
        }
        return 0;
    }

    //──────────────────────────────────────────────────────────────
    // Extract unnamed $DATA size from any record
    //──────────────────────────────────────────────────────────────
    static bool ExtractDataSize(const uint8_t* rec, uint32_t recSize,
        const MFTRecordHdr* hdr, int64_t& outSize,
        bool& outIsNonResident)
    {
        uint32_t bound = std::min(hdr->usedSize, recSize);
        uint32_t offset = hdr->attrOffset;
        if (offset >= bound) return false;

        while (offset + sizeof(AttrHdr) <= bound)
        {
            auto* attr = reinterpret_cast<const AttrHdr*>(rec + offset);
            if (attr->type == kAttrEnd) break;
            if (attr->length < sizeof(AttrHdr) || offset + attr->length > bound) break;

            if (attr->type == kAttrData && attr->nameLen == 0)
            {
                if (attr->nonResident)
                {
                    if (offset + 56 <= bound)
                    {
                        outSize = static_cast<int64_t>(
                            *reinterpret_cast<const uint64_t*>(rec + offset + 48));
                        outIsNonResident = true;
                        return true;
                    }
                }
                else
                {
                    if (offset + 20 <= bound)
                    {
                        outSize = static_cast<int64_t>(
                            *reinterpret_cast<const uint32_t*>(rec + offset + 16));
                        outIsNonResident = false;
                        return true;
                    }
                }
            }
            offset += attr->length;
        }
        return false;
    }

    //──────────────────────────────────────────────────────────────
    // Get FRN for any path (file or directory)
    //──────────────────────────────────────────────────────────────
    static uint64_t PathToFRN(const std::wstring& path)
    {
        HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);

        if (h == INVALID_HANDLE_VALUE)
            throw std::runtime_error("PathToFRN: cannot open path");

        BY_HANDLE_FILE_INFORMATION info{};
        BOOL bOK = GetFileInformationByHandle(h, &info);
        CloseHandle(h);

        if (!bOK)
            throw std::runtime_error("PathToFRN: GetFileInformationByHandle failed");

        return ((static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow) & kFRNMask;
    }

    /// Parse a single data run, advancing ptr. Returns false when runs exhausted.
// lcn is updated relatively (NTFS delta-encodes LCNs)
    static bool NextDataRun(const uint8_t*& ptr, const uint8_t* end,
        uint64_t& length, int64_t& lcn)
    {
        if (ptr >= end || *ptr == 0x00) return false;

        uint8_t header = *ptr++;
        uint8_t lenBytes = static_cast<uint8_t>(header & 0x0F);
        uint8_t lcnBytes = static_cast<uint8_t>(header >> 4);

        if (lenBytes == 0 || ptr + lenBytes + lcnBytes > end) return false;

        length = 0;
        for (uint8_t i = 0; i < lenBytes; ++i)
            length |= (uint64_t)(*ptr++) << (i * 8);

        if (lcnBytes == 0) { lcn = 0; return true; } // sparse run

        // LCN is signed delta
        int64_t delta = 0;
        for (uint8_t i = 0; i < lcnBytes; ++i)
            delta |= (int64_t)(*ptr++) << (i * 8);

        // Sign-extend
        uint8_t signBit = static_cast<uint8_t>(lcnBytes * 8 - 1);
        if ((delta >> signBit) & 1)
            delta |= -(1LL << (lcnBytes * 8));

        lcn += delta;
        return true;
    }

    //──────────────────────────────────────────────────────────────
    // $MFT's unnamed $BITMAP, from record 0: bit r is set when record r is in use. Empty
    // when it can't be read here (it lives in an extension record, or a run is sparse),
    // which the caller takes as "every record may be in use".
    //──────────────────────────────────────────────────────────────
    static constexpr uint32_t kAttrBitmap = 0xB0;

    static std::vector<uint8_t> ReadMFTBitmap(HANDLE vol, const uint8_t* rec0, uint32_t recSize, uint64_t bytesPerCluster)
    {
        auto* hdr = reinterpret_cast<const MFTRecordHdr*>(rec0);
        const uint32_t bound = std::min<uint32_t>(hdr->usedSize, recSize);
        for (uint32_t off = hdr->attrOffset; off + sizeof(AttrHdr) <= bound; )
        {
            auto* attr = reinterpret_cast<const AttrHdr*>(rec0 + off);
            if (attr->type == kAttrEnd) break;
            if (attr->length < sizeof(AttrHdr) || off + attr->length > bound) break;

            if (attr->type == kAttrBitmap && attr->nameLen == 0)
            {
                if (!attr->nonResident)
                {
                    if (off + 22 > bound) return {};
                    uint32_t len    = *reinterpret_cast<const uint32_t*>(rec0 + off + 16);
                    uint16_t valOff = *reinterpret_cast<const uint16_t*>(rec0 + off + 20);
                    if (off + valOff + len > bound) return {};
                    return std::vector<uint8_t>(rec0 + off + valOff, rec0 + off + valOff + len);
                }

                if (off + 56 > bound) return {};
                uint16_t runListOffset = *reinterpret_cast<const uint16_t*>(rec0 + off + 32);
                uint64_t dataSize      = *reinterpret_cast<const uint64_t*>(rec0 + off + 48);
                if (dataSize == 0 || dataSize > (512ull << 20)) return {};

                const uint8_t* runPtr = rec0 + off + runListOffset;
                const uint8_t* runEnd = rec0 + off + attr->length;
                std::vector<uint8_t> bits;
                uint64_t length = 0; int64_t lcn = 0;
                while (bits.size() < dataSize && NextDataRun(runPtr, runEnd, length, lcn))
                {
                    const uint64_t runBytes = length * bytesPerCluster;
                    if (lcn <= 0 || runBytes == 0 || bits.size() + runBytes > dataSize + (64ull << 20)) return {};
                    const size_t at = bits.size();
                    bits.resize(at + static_cast<size_t>(runBytes));

                    LARGE_INTEGER pos{}; pos.QuadPart = static_cast<LONGLONG>(static_cast<uint64_t>(lcn) * bytesPerCluster);
                    DWORD got = 0;
                    if (!SetFilePointerEx(vol, pos, nullptr, FILE_BEGIN)
                     || !ReadFile(vol, bits.data() + at, static_cast<DWORD>(runBytes), &got, nullptr) || got != runBytes)
                        return {};
                }
                if (bits.size() < dataSize) return {};
                bits.resize(static_cast<size_t>(dataSize));
                return bits;
            }
            off += attr->length;
        }
        return {};
    }


    //==============================================================
    // Fast path for FileIndex: parse the whole $MFT into the flat
    // arrays, in parallel. Decodes the NTFS boot sector and MFT $DATA
    // extents, reads the entire MFT into RAM up front, then parses record ranges
    // across the worker pool (base records write disjoint node slots, so no
    // locking; extension-record sizes are stashed per-thread and merged
    // afterwards). Both phases are parallel: the read is split into chunks
    // with precomputed destinations and pulled in over several volume handles
    // at once, since one sequential ReadFile leaves most of an NVMe's queue
    // idle. Returns false on any failure so the caller can fall back to the
    // filesystem walk.
    //==============================================================
    static bool BuildFileIndexFromMFT(const std::wstring& root, FileIndexImpl& impl,
                                      BuildState* bs, unsigned threadCount, bool skipSystemPaths)
    {
        using Node = FileIndexImpl::Node;

        if (root.size() < 2 || root[1] != L':')
            return false;

        wchar_t volPath[8];
        swprintf_s(volPath, L"\\\\.\\%c:", root[0]);

        HANDLE vol = CreateFileW(volPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (vol == INVALID_HANDLE_VALUE)
            return false;

        struct HandleGuard { HANDLE h; ~HandleGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } guard{ vol };

        uint8_t sector[512] = {};
        DWORD   bytesRead = 0;
        if (!ReadFile(vol, sector, sizeof(sector), &bytesRead, nullptr) || bytesRead != 512)
            return false;
        if (memcmp(sector + 3, "NTFS    ", 8) != 0)
            return false;

        NTFSBoot boot{};
        memcpy(&boot, sector, sizeof(boot));
        if (boot.bytesPerSector == 0 || boot.sectorsPerCluster == 0)
            return false;

        uint64_t bytesPerCluster = (uint64_t)boot.bytesPerSector * boot.sectorsPerCluster;
        uint64_t mftByteOffset   = boot.mftStartLCN * bytesPerCluster;
        uint32_t recSize = (boot.clustersPerRecord < 0)
            ? (1u << (uint32_t)(-boot.clustersPerRecord))
            : (uint32_t)((uint32_t)boot.clustersPerRecord * bytesPerCluster);
        if (recSize < sizeof(MFTRecordHdr) || recSize > 65536)
            return false;

        std::vector<uint8_t> rec0(recSize);
        LARGE_INTEGER seekPos{}; seekPos.QuadPart = (LONGLONG)mftByteOffset;
        SetFilePointerEx(vol, seekPos, nullptr, FILE_BEGIN);
        if (!ReadFile(vol, rec0.data(), recSize, &bytesRead, nullptr) || bytesRead != recSize)
            return false;
        Fixup(rec0.data(), recSize);

        // Data runs of MFT record 0's unnamed $DATA give the on-disk extents.
        struct Extent { uint64_t byteOffset; uint64_t byteLength; };
        std::vector<Extent> extents;
        {
            auto* hdr = reinterpret_cast<const MFTRecordHdr*>(rec0.data());
            uint32_t off = hdr->attrOffset;
            while (off + sizeof(AttrHdr) <= recSize)
            {
                auto* attr = reinterpret_cast<const AttrHdr*>(rec0.data() + off);
                if (attr->type == kAttrEnd) break;
                if (attr->length < sizeof(AttrHdr) || off + attr->length > recSize) break;

                if (attr->type == kAttrData && attr->nonResident && attr->nameLen == 0)
                {
                    if (off + 56 > recSize) break;
                    uint16_t runListOffset = *reinterpret_cast<const uint16_t*>(rec0.data() + off + 32);
                    const uint8_t* runPtr = rec0.data() + off + runListOffset;
                    const uint8_t* runEnd = rec0.data() + off + attr->length;
                    uint64_t length = 0; int64_t lcn = 0;
                    while (NextDataRun(runPtr, runEnd, length, lcn))
                        if (lcn > 0)
                            extents.push_back({ (uint64_t)lcn * bytesPerCluster, length * bytesPerCluster });
                    break;
                }
                off += attr->length;
            }
        }

        if (extents.empty())
        {
            uint64_t mftBytes0 = MFTDataSize(rec0.data(), recSize);
            if (mftBytes0 == 0) return false;
            extents.push_back({ mftByteOffset, mftBytes0 });
        }

        uint64_t mftBytes = 0;
        for (auto& e : extents) mftBytes += e.byteLength;
        uint64_t totalRecs = mftBytes / recSize;
        if (totalRecs == 0 || totalRecs > 0xFFFFFFFFull)     // FRN must fit a uint32 node index
            return false;

        unsigned T = std::max(1u, threadCount);
        if (T > 64) T = 64;                                  // nameThread below indexes threads by byte

        using Clock = std::chrono::steady_clock;
        auto MsSince = [](Clock::time_point t) { return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count()); };
        const Clock::time_point readStart = Clock::now();

        // Only the stretches of the MFT that hold a record in use are read: the MFT never shrinks, so a
        // volume that once held many more files keeps every record it ever had. Records past the end of the
        // bitmap, or all of them without one, count as in use.
        std::vector<uint8_t> inUse = ReadMFTBitmap(vol, rec0.data(), recSize, bytesPerCluster);
        auto RecordInUse = [&inUse](uint64_t r) { return r / 8 >= inUse.size() || ((inUse[static_cast<size_t>(r / 8)] >> (r % 8)) & 1); };

        // Read the whole MFT into RAM (the caller has opted for speed over memory). The
        // buffer covers every extent byte so the chunk tiling below is exact; anything
        // past the last whole record is simply never parsed. Page aligned, for the
        // unbuffered reads below.
        struct PageBuffer
        {
            uint8_t* p = nullptr;
            ~PageBuffer() { if (p) VirtualFree(p, 0, MEM_RELEASE); }
            uint8_t* data() const { return p; }
        } mft;
        // Whole clusters: the size read from record 0, when there are no runs, needn't be.
        auto WholeClusters = [bytesPerCluster](uint64_t n) { return (n + bytesPerCluster - 1) / bytesPerCluster * bytesPerCluster; };
        mft.p = static_cast<uint8_t*>(VirtualAlloc(nullptr, static_cast<SIZE_T>(WholeClusters(mftBytes)), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!mft.p) return false;

        // The extents are tiled in blocks of whole clusters and records; a block is read
        // when any record in it is in use, and neighboring ones go in one request.
        struct Chunk { uint64_t src; size_t dst; DWORD len; };
        std::vector<Chunk> chunks;
        uint64_t bytesToRead = 0;
        {
            constexpr uint64_t kChunkBytes = 1ull * 1024 * 1024;     // what another request on the drive may wait behind
            const uint64_t     kBlock      = std::max<uint64_t>(64 * 1024, bytesPerCluster);
            size_t dst = 0;
            for (const auto& e : extents)
            {
                for (uint64_t off = 0; off < e.byteLength; )
                {
                    const uint64_t len = std::min<uint64_t>(kBlock, e.byteLength - off);
                    bool bWanted = false;
                    for (uint64_t r = dst / recSize, rEnd = (dst + len + recSize - 1) / recSize; r < rEnd && !bWanted; ++r)
                        bWanted = RecordInUse(r);
                    if (bWanted)
                    {
                        Chunk* pLast = chunks.empty() ? nullptr : &chunks.back();
                        if (pLast && pLast->src + pLast->len == e.byteOffset + off && pLast->dst + pLast->len == dst && pLast->len + len <= kChunkBytes)
                            pLast->len += static_cast<DWORD>(len);
                        else
                            chunks.push_back({ e.byteOffset + off, dst, static_cast<DWORD>(len) });
                        bytesToRead += len;
                    }
                    off += len;
                    dst += static_cast<size_t>(len);
                }
            }
        }

        // Concurrent reads help only up to a point: past a handful of outstanding requests the volume, not
        // the CPU, is the limit. Each needs its own handle because the file pointer is per-handle.
        //
        // At background I/O priority, in small requests, so everything else on the drive goes first. At
        // full priority, a drive that reads its MFT slowly stalls every open, listing and close until the
        // read is done.
        //
        // Unbuffered: the MFT is read once and kept here, so caching it only pushes out what others need.
        // Every chunk starts, ends and lands on a cluster boundary in a page aligned buffer, which meets
        // the sector alignment that asks for.
        std::atomic<size_t> nextChunk{ 0 };
        std::atomic<bool>   readFailed{ false };
        fi_parallelFor(std::min<unsigned>(T, 8u), std::min<unsigned>(T, 8u), [&](unsigned)
        {
            struct Background
            {
                bool on = SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != 0;
                ~Background() { if (on) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); }
            } background;

            HANDLE h = CreateFileW(volPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);
            if (h == INVALID_HANDLE_VALUE) { readFailed.store(true, std::memory_order_relaxed); return; }
            struct HandleGuard2 { HANDLE h; ~HandleGuard2() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } own{ h };

            for (size_t c = nextChunk.fetch_add(1, std::memory_order_relaxed);
                 c < chunks.size() && !readFailed.load(std::memory_order_relaxed) && !fi_stopped(bs);
                 c = nextChunk.fetch_add(1, std::memory_order_relaxed))
            {
                const Chunk& ch = chunks[c];
                LARGE_INTEGER at{}; at.QuadPart = static_cast<LONGLONG>(ch.src);
                if (!SetFilePointerEx(h, at, nullptr, FILE_BEGIN))
                { readFailed.store(true, std::memory_order_relaxed); return; }

                const DWORD len = static_cast<DWORD>(WholeClusters(ch.len));
                for (DWORD done = 0; done < len; )
                {
                    DWORD got = 0;
                    if (!ReadFile(h, mft.data() + ch.dst + done, len - done, &got, nullptr) || got == 0)
                    { readFailed.store(true, std::memory_order_relaxed); return; }
                    done += got;
                }
            }
        });
        // A hole in the buffer would silently drop whole subtrees, so a short read is a
        // hard failure here; the caller falls back to the (complete) filesystem walk.
        if (readFailed.load(std::memory_order_relaxed) || fi_stopped(bs)) return false;

        if (bs)
        {
            bs->readMs.store(MsSince(readStart), std::memory_order_relaxed);
            bs->mftBytes.store(static_cast<int64_t>(mftBytes), std::memory_order_relaxed);
            bs->mftBytesRead.store(static_cast<int64_t>(bytesToRead), std::memory_order_relaxed);
        }
        const Clock::time_point parseStart = Clock::now();

        impl.nodes.assign(static_cast<size_t>(totalRecs), Node{});

        std::vector<std::vector<wchar_t>>                            tArena(T);
        std::vector<std::vector<std::tuple<uint32_t, int64_t, bool>>> tPending(T); // (baseFRN, size, nonResident)
        std::vector<uint8_t>                                        nameThread(static_cast<size_t>(totalRecs), 0);

        // Live progress for the parse phase. The counts are volume-wide - the MFT
        // knows nothing of the requested root - so they run ahead of the rooted totals
        // that buildInto() pins on completion.
        if (bs)
        {
            bs->files.store(0, std::memory_order_relaxed);
            bs->folders.store(0, std::memory_order_relaxed);
            bs->bytes.store(0, std::memory_order_relaxed);
            bs->scanDone.store(0, std::memory_order_relaxed);
            bs->scanTotal.store(static_cast<int64_t>(totalRecs), std::memory_order_relaxed);
        }

        auto worker = [&](unsigned w, uint64_t lo, uint64_t hi)
        {
            auto& arena = tArena[w];
            auto& pend  = tPending[w];
            int64_t files = 0, folders = 0, bytes = 0, sinceReport = 0;
            for (uint64_t r = lo; r < hi; ++r)
            {
                // Publishing in batches keeps the shared counters off the hot path while
                // still moving often enough for a 4Hz progress display.
                if (bs && ++sinceReport == 8192)
                {
                    if (fi_stopped(bs)) break;
                    bs->files.fetch_add(files, std::memory_order_relaxed);
                    bs->folders.fetch_add(folders, std::memory_order_relaxed);
                    bs->bytes.fetch_add(bytes, std::memory_order_relaxed);
                    bs->scanDone.fetch_add(sinceReport, std::memory_order_relaxed);
                    files = folders = bytes = sinceReport = 0;
                }

                if (!RecordInUse(r)) continue;              // free, and not read

                uint8_t* rec = mft.data() + static_cast<size_t>(r) * recSize;
                Fixup(rec, recSize);

                auto* hdr = reinterpret_cast<const MFTRecordHdr*>(rec);
                if (memcmp(hdr->magic, "FILE", 4) != 0) continue;
                if (!(hdr->flags & 0x01))               continue;   // not in use
                if (hdr->attrOffset >= recSize)         continue;

                if (hdr->baseRecord == 0)
                {
                    bool           isDir = (hdr->flags & 0x02) != 0;
                    uint64_t       parentFRN = 0;
                    const wchar_t* namePtr = nullptr;
                    uint8_t        nameLen = 0;
                    bool           gotName = false;
                    int64_t        mtime = 0;

                    uint32_t bound = std::min<uint32_t>(hdr->usedSize, recSize);
                    uint32_t off   = hdr->attrOffset;
                    while (off + sizeof(AttrHdr) <= bound)
                    {
                        auto* attr = reinterpret_cast<const AttrHdr*>(rec + off);
                        if (attr->type == kAttrEnd) break;
                        if (attr->length < sizeof(AttrHdr) || off + attr->length > bound) break;

                        if (attr->type == kAttrStdInfo && !attr->nonResident && !isDir)
                        {
                            // Always resident, always in the base record. The modification
                            // time is its second FILETIME. ($FILE_NAME carries times too, but
                            // NTFS only refreshes those on a rename, so they go stale.)
                            if (attr->length >= 22)
                            {
                                uint16_t valOff = *reinterpret_cast<const uint16_t*>(rec + off + 20);
                                if (valOff >= sizeof(AttrHdr) && off + valOff + 16 <= bound)
                                    mtime = static_cast<int64_t>(*reinterpret_cast<const uint64_t*>(rec + off + valOff + 8));
                            }
                        }
                        else if (attr->type == kAttrFileName && !attr->nonResident)
                        {
                            if (attr->length < 22) { off += attr->length; continue; }
                            uint16_t valOff = *reinterpret_cast<const uint16_t*>(rec + off + 20);
                            if (valOff < sizeof(AttrHdr) || off + valOff + 66 > bound) { off += attr->length; continue; }

                            const uint8_t* v = rec + off + valOff;
                            uint8_t nlen  = v[64];
                            uint8_t ntype = v[65];
                            if (off + valOff + 66 + (uint32_t)nlen * sizeof(wchar_t) > bound) { off += attr->length; continue; }

                            // Prefer Win32 / Win32+DOS names over the 8.3 (DOS-only) name.
                            if (!gotName || ntype == 1 || ntype == 3)
                            {
                                parentFRN = *reinterpret_cast<const uint64_t*>(v) & kFRNMask;
                                namePtr   = reinterpret_cast<const wchar_t*>(v + 66);
                                nameLen   = nlen;
                                gotName   = true;
                            }
                        }
                        off += attr->length;
                    }
                    if (!gotName) continue;

                    int64_t size = 0; bool hasData = false, nonRes = false;
                    if (!isDir) hasData = ExtractDataSize(rec, recSize, hdr, size, nonRes);

                    Node& n = impl.nodes[static_cast<size_t>(r)];
                    n.parent  = (parentFRN < totalRecs) ? (uint32_t)parentFRN : (uint32_t)r; // orphan -> self (excluded)
                    n.nameOff = static_cast<uint32_t>(arena.size());
                    n.nameLen = nameLen;
                    n.size    = size;
                    n.mtime   = mtime;
                    n.flags   = static_cast<uint8_t>(FileIndexImpl::kInUse
                              | (isDir   ? FileIndexImpl::kDir     : 0)
                              | (hasData ? FileIndexImpl::kHasData : 0)
                              | (nonRes  ? FileIndexImpl::kNonRes  : 0));
                    arena.insert(arena.end(), namePtr, namePtr + nameLen);
                    nameThread[static_cast<size_t>(r)] = static_cast<uint8_t>(w);

                    if (isDir) ++folders;
                    else     { ++files; bytes += size; }
                }
                else
                {
                    uint64_t baseFRN = hdr->baseRecord & kFRNMask;
                    int64_t  size = 0; bool nonRes = false;
                    if (baseFRN < totalRecs && ExtractDataSize(rec, recSize, hdr, size, nonRes))
                        pend.emplace_back((uint32_t)baseFRN, size, nonRes);
                }
            }

            if (bs)
            {
                bs->files.fetch_add(files, std::memory_order_relaxed);
                bs->folders.fetch_add(folders, std::memory_order_relaxed);
                bs->bytes.fetch_add(bytes, std::memory_order_relaxed);
                bs->scanDone.fetch_add(sinceReport, std::memory_order_relaxed);
            }
        };

        // Contiguous record ranges, one per worker: the parse is uniform per record, and
        // keeping each worker on its own stretch of the buffer keeps the reads sequential.
        {
            const uint64_t per = (totalRecs + T - 1) / T;
            fi_parallelFor(T, T, [&](unsigned w)
            {
                uint64_t lo = static_cast<uint64_t>(w) * per;
                uint64_t hi = std::min<uint64_t>(lo + per, totalRecs);
                if (lo < hi) worker(w, lo, hi);
            });
        }
        if (fi_stopped(bs)) return false;

        // Concatenate per-thread name arenas and fix up the (thread-local) name offsets.
        std::vector<uint32_t> base(T, 0);
        size_t totalChars = 0;
        for (unsigned w = 0; w < T; ++w) { base[w] = (uint32_t)totalChars; totalChars += tArena[w].size(); }
        impl.arena.resize(totalChars);
        fi_parallelFor(T, T, [&](unsigned w)
        {
            if (!tArena[w].empty())
                std::copy(tArena[w].begin(), tArena[w].end(), impl.arena.begin() + base[w]);
        });
        fi_parallelFor(T, T, [&](unsigned w)
        {
            const uint64_t per = (totalRecs + T - 1) / T;
            uint64_t hi = std::min<uint64_t>(static_cast<uint64_t>(w) * per + per, totalRecs);
            for (uint64_t r = static_cast<uint64_t>(w) * per; r < hi; ++r)
            {
                Node& n = impl.nodes[static_cast<size_t>(r)];
                if (n.flags & FileIndexImpl::kInUse)
                    n.nameOff += base[nameThread[static_cast<size_t>(r)]];
            }
        });

        // Merge extension-record sizes into their base records (non-resident wins).
        for (unsigned w = 0; w < T; ++w)
            for (auto& [baseFRN, size, nonRes] : tPending[w])
            {
                if (baseFRN >= impl.nodes.size()) continue;
                Node& n = impl.nodes[baseFRN];
                if (!(n.flags & FileIndexImpl::kInUse)) continue;
                bool has       = (n.flags & FileIndexImpl::kHasData) != 0;
                bool curNonRes = (n.flags & FileIndexImpl::kNonRes)  != 0;
                if (!has || (nonRes && !curNonRes))
                {
                    n.size  = size;
                    n.flags = static_cast<uint8_t>(n.flags | FileIndexImpl::kHasData);
                    n.flags = static_cast<uint8_t>(nonRes ? (n.flags | FileIndexImpl::kNonRes)
                                                          : (n.flags & ~FileIndexImpl::kNonRes));
                }
            }

        if (bs) bs->parseMs.store(MsSince(parseStart), std::memory_order_relaxed);
        const Clock::time_point finishStart = Clock::now();

        impl.rootPath = fi_normPath(root);
        impl.backend  = FileIndex::Backend::WindowsMFT;

        uint64_t rootFRN = PathToFRN(root);          // throws if the path can't be opened
        if (rootFRN >= impl.nodes.size()) return false;
        impl.rootIndex = (uint32_t)rootFRN;

        impl.finalize(T, skipSystemPaths);
        if (bs) bs->finishMs.store(MsSince(finishStart), std::memory_order_relaxed);
        return impl.ok;
    }

    // Volume-level precondition for the raw-MFT fast path: can we open 'root's volume
    // for raw reads (implicitly requires admin) and is it NTFS? Mirrors the opening of
    // BuildFileIndexFromMFT, but only probes - opens, reads the boot sector, closes.
    static bool VolumeSupportsMFTScan(const std::wstring& root)
    {
        if (root.size() < 2 || root[1] != L':')
            return false;

        wchar_t volPath[8];
        swprintf_s(volPath, L"\\\\.\\%c:", root[0]);

        HANDLE vol = CreateFileW(volPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (vol == INVALID_HANDLE_VALUE)
            return false;

        struct HandleGuard { HANDLE h; ~HandleGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } guard{ vol };

        uint8_t sector[512] = {};
        DWORD   bytesRead = 0;
        if (!ReadFile(vol, sector, sizeof(sector), &bytesRead, nullptr) || bytesRead != 512)
            return false;

        return memcmp(sector + 3, "NTFS    ", 8) == 0;
    }

#else
#ifdef __linux__
    //==============================================================
    // POSIX fast path: btrfs B-tree scan (BTRFS_IOC_TREE_SEARCH_V2)
    //
    // btrfs is the one common Linux filesystem whose bulk-metadata interface is a
    // true $MFT analogue. Every subvolume is a B-tree of items keyed
    // (objectid, type, offset), and TREE_SEARCH_V2 hands raw items straight to
    // userspace from a *mounted* filesystem - no raw device access, no unmount, no
    // journal replay to worry about. Two item types carry everything the index needs:
    //
    //   INODE_ITEM (type 1)  objectid = inode      -> mode (file/dir) and size
    //   DIR_INDEX  (type 96) objectid = parent dir -> child name + child inode
    //
    // Between them they give name, parent and size in a single sequential scan, which
    // is exactly the shape of the MFT parse above. (ext4 and XFS deliberately are not
    // handled here: their inodes carry no name and no parent, so a bulk inode scan
    // yields sizes but no tree, and reconstructing one means a second pass over every
    // directory's data blocks.)
    //
    //── The one wrinkle: the search key is a *range in tree order* ──
    // min_*/max_* are compared as whole (objectid, type, offset) tuples, not
    // field-by-field, so setting max_type=96 does not filter out an inode's
    // EXTENT_DATA (type 108) items - it only bounds the very last objectid. Since
    // extent items vastly outnumber everything else on a real filesystem, we instead
    // steer the scan between ioctls: on seeing an item at or past EXTENT_DATA, the
    // next search key jumps to (objectid + 1, 0, 0), skipping the rest of that file's
    // extents. Per-inode items are contiguous in tree order and nothing we want sorts
    // after 108, so this is lossless; the only waste is whatever extent items shared
    // a buffer with the last item of interest.
    //
    // Requires CAP_SYS_ADMIN. Returns false on anything unexpected so the caller can
    // fall back to the (unprivileged) walk.
    //==============================================================

    static constexpr uint64_t kBtrfsSuperMagic      = 0x9123683Eull;
    static constexpr uint32_t kBtrfsInodeItemKey    = 1;
    static constexpr uint32_t kBtrfsDirIndexKey     = 96;
    static constexpr uint32_t kBtrfsExtentDataKey   = 108;
    static constexpr uint8_t  kBtrfsRootItemKey     = 132;
    static constexpr uint64_t kBtrfsFirstFreeObjId  = 256ull;
    static constexpr uint64_t kBtrfsLastFreeObjId   = 0xFFFFFFFFFFFFFF00ull;  // -256
    static constexpr uint8_t  kBtrfsFtDir           = 2;

    // The kernel ABI, restated locally so the build does not depend on the age of the
    // installed linux/btrfs.h. The static_asserts pin the layouts that the ioctl
    // numbers below are computed from - get one wrong and the ioctl simply won't match.
    struct fi_btrfs_search_key
    {
        uint64_t tree_id;
        uint64_t min_objectid;
        uint64_t max_objectid;
        uint64_t min_offset;
        uint64_t max_offset;
        uint64_t min_transid;
        uint64_t max_transid;
        uint32_t min_type;
        uint32_t max_type;
        uint32_t nr_items;
        uint32_t unused;
        uint64_t unused1;
        uint64_t unused2;
        uint64_t unused3;
        uint64_t unused4;
    };
    static_assert(sizeof(fi_btrfs_search_key) == 104, "btrfs search key ABI");

    // The kernel struct ends in a flexible '__u64 buf[]'; leaving it off keeps sizeof
    // (and therefore the _IOWR number) correct, and the payload starts immediately
    // after the struct either way.
    struct fi_btrfs_search_args_v2
    {
        fi_btrfs_search_key key;
        uint64_t            buf_size;
    };
    static_assert(sizeof(fi_btrfs_search_args_v2) == 112, "btrfs search args ABI");

    struct fi_btrfs_search_header
    {
        uint64_t transid;
        uint64_t objectid;
        uint64_t offset;
        uint32_t type;
        uint32_t len;
    };
    static_assert(sizeof(fi_btrfs_search_header) == 32, "btrfs search header ABI");

    struct fi_btrfs_ino_lookup_args
    {
        uint64_t treeid;
        uint64_t objectid;
        char     name[4080];
    };
    static_assert(sizeof(fi_btrfs_ino_lookup_args) == 4096, "btrfs ino lookup ABI");

    #define FI_BTRFS_IOC_TREE_SEARCH_V2 _IOWR(0x94, 17, struct fi_btrfs_search_args_v2)
    #define FI_BTRFS_IOC_INO_LOOKUP     _IOWR(0x94, 18, struct fi_btrfs_ino_lookup_args)

    // Items are packed with no padding, so every multi-byte field can land unaligned.
    static inline uint16_t fi_rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
    static inline uint32_t fi_rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
    static inline uint64_t fi_rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

    // btrfs_inode_item field offsets (packed, little-endian).
    static constexpr uint32_t kBtrfsInodeSizeOff = 16;
    static constexpr uint32_t kBtrfsInodeModeOff = 52;
    static constexpr uint32_t kBtrfsInodeMTimeOff = 136;    // btrfs_timespec: sec (u64), nsec (u32)
    static constexpr uint32_t kBtrfsInodeItemLen = 160;

    // btrfs_dir_item: disk_key(17) + transid(8) + data_len(2) + name_len(2) + type(1),
    // then the name.
    static constexpr uint32_t kBtrfsDirItemHdrLen  = 30;
    static constexpr uint32_t kBtrfsDirNameLenOff  = 27;
    static constexpr uint32_t kBtrfsDirTypeOff     = 29;

    struct FiBtrfsInode { uint64_t ino; int64_t size; int64_t mtime; uint8_t isDir; };
    struct FiBtrfsEdge
    {
        uint64_t parent;
        uint64_t child;      // inode, or subvolume tree id when isSubvol
        uint32_t nameOff;    // into the scan's byte arena
        uint32_t nameLen;
        uint8_t  isDir;
        uint8_t  isSubvol;
    };

    // Scan one subvolume tree and append its entries to 'impl'. 'graftNode' is the node
    // that already represents this tree's root directory (node 0 for the first tree, the
    // mount-point node for a nested subvolume). Nested subvolumes found along the way
    // are appended to 'subvolOut' as (tree id, graft node) for the caller to drain.
    static bool fi_btrfsScanTree(int fd, uint64_t treeId, uint32_t graftNode,
                                 FileIndexImpl& impl,
                                 std::vector<std::pair<uint64_t, uint32_t>>& subvolOut,
                                 uint64_t wantIno, uint32_t& wantNode,
                                 BuildState* bs)
    {
        constexpr size_t kBufBytes = 256u * 1024u;

        std::vector<uint8_t> argbuf(sizeof(fi_btrfs_search_args_v2) + kBufBytes, 0);
        auto*    args = reinterpret_cast<fi_btrfs_search_args_v2*>(argbuf.data());
        uint8_t* payload = argbuf.data() + sizeof(fi_btrfs_search_args_v2);

        args->buf_size            = kBufBytes;
        args->key.tree_id         = treeId;
        args->key.min_objectid    = kBtrfsFirstFreeObjId;
        args->key.max_objectid    = kBtrfsLastFreeObjId;
        args->key.min_offset      = 0;
        args->key.max_offset      = UINT64_MAX;
        args->key.min_transid     = 0;
        args->key.max_transid     = UINT64_MAX;
        args->key.min_type        = 0;
        args->key.max_type        = UINT32_MAX;

        std::vector<FiBtrfsInode> inodes;
        std::vector<FiBtrfsEdge>  edges;
        std::vector<char>         nameArena;

        int64_t pFiles = 0, pFolders = 0, pBytes = 0, pSince = 0;   // batched progress

        for (;;)
        {
            if (fi_stopped(bs)) return false;

            args->key.nr_items = 65536;
            if (::ioctl(fd, FI_BTRFS_IOC_TREE_SEARCH_V2, args) < 0)
                return false;

            const uint32_t n = args->key.nr_items;
            if (n == 0) break;

            const uint8_t* p   = payload;
            const uint8_t* end = payload + kBufBytes;

            uint64_t lastObj = 0, lastOff = 0;
            uint32_t lastType = 0;

            for (uint32_t i = 0; i < n; ++i)
            {
                if (p + sizeof(fi_btrfs_search_header) > end) return false;
                fi_btrfs_search_header sh;
                memcpy(&sh, p, sizeof(sh));
                p += sizeof(sh);
                if (p + sh.len > end) return false;
                const uint8_t* item = p;
                p += sh.len;

                lastObj  = sh.objectid;
                lastType = sh.type;
                lastOff  = sh.offset;

                if (sh.type == kBtrfsInodeItemKey)
                {
                    if (sh.len < kBtrfsInodeItemLen) continue;
                    uint64_t size = fi_rd64(item + kBtrfsInodeSizeOff);
                    uint32_t mode = fi_rd32(item + kBtrfsInodeModeOff);
                    const bool isDir = S_ISDIR(mode) != 0;
                    const int64_t mtime = isDir ? 0 : fi_ticksFromUnix(
                        static_cast<int64_t>(fi_rd64(item + kBtrfsInodeMTimeOff)),
                        fi_rd32(item + kBtrfsInodeMTimeOff + 8));
                    inodes.push_back({ sh.objectid, static_cast<int64_t>(size), mtime,
                                       static_cast<uint8_t>(isDir ? 1 : 0) });

                    // Live progress, counted off the inodes as they stream past rather
                    // than off the directory entries below - the entry pass only runs
                    // once the whole tree has been read, which on a big subvolume would
                    // leave the display pinned at zero for the entire scan. Counting
                    // inodes means a hardlinked file is counted once here and once per
                    // name in the final aggregates; buildInto() pins the terminal numbers
                    // to the rooted aggregates either way.
                    if (isDir) ++pFolders;
                    else     { ++pFiles; pBytes += static_cast<int64_t>(size); }
                    if (bs && ++pSince == 8192)
                    {
                        bs->files.fetch_add(pFiles, std::memory_order_relaxed);
                        bs->folders.fetch_add(pFolders, std::memory_order_relaxed);
                        bs->bytes.fetch_add(pBytes, std::memory_order_relaxed);
                        pFiles = pFolders = pBytes = pSince = 0;
                    }
                }
                else if (sh.type == kBtrfsDirIndexKey)
                {
                    if (sh.len < kBtrfsDirItemHdrLen) continue;
                    uint64_t locObjectid = fi_rd64(item);
                    uint8_t  locType     = item[8];
                    uint16_t nameLen     = fi_rd16(item + kBtrfsDirNameLenOff);
                    uint8_t  ftype       = item[kBtrfsDirTypeOff];
                    if (kBtrfsDirItemHdrLen + static_cast<uint32_t>(nameLen) > sh.len) continue;

                    FiBtrfsEdge e{};
                    e.parent   = sh.objectid;
                    e.child    = locObjectid;
                    e.nameOff  = static_cast<uint32_t>(nameArena.size());
                    e.nameLen  = nameLen;
                    e.isSubvol = (locType == kBtrfsRootItemKey) ? 1u : 0u;
                    e.isDir    = (ftype == kBtrfsFtDir || e.isSubvol) ? 1u : 0u;
                    nameArena.insert(nameArena.end(),
                                     reinterpret_cast<const char*>(item + kBtrfsDirItemHdrLen),
                                     reinterpret_cast<const char*>(item + kBtrfsDirItemHdrLen) + nameLen);
                    edges.push_back(e);
                }
            }

            // Steer past this inode's extents (see the header comment), else advance one
            // key in tree order.
            if (lastType >= kBtrfsExtentDataKey)
            {
                if (lastObj == UINT64_MAX) break;
                args->key.min_objectid = lastObj + 1;
                args->key.min_type     = 0;
                args->key.min_offset   = 0;
            }
            else
            {
                args->key.min_objectid = lastObj;
                args->key.min_type     = lastType;
                args->key.min_offset   = lastOff;
                if      (lastOff  != UINT64_MAX) { ++args->key.min_offset; }
                else if (lastType != UINT32_MAX) { ++args->key.min_type; args->key.min_offset = 0; }
                else if (lastObj  != UINT64_MAX) { ++args->key.min_objectid; args->key.min_type = 0; args->key.min_offset = 0; }
                else break;
            }
        }

        if (bs)
        {
            bs->files.fetch_add(pFiles, std::memory_order_relaxed);
            bs->folders.fetch_add(pFolders, std::memory_order_relaxed);
            bs->bytes.fetch_add(pBytes, std::memory_order_relaxed);
        }

        // INODE_ITEMs arrive in ascending objectid (tree order), so the lookup table is
        // sorted for free; the check costs one linear pass and guards the assumption.
        if (!std::is_sorted(inodes.begin(), inodes.end(),
                            [](const FiBtrfsInode& a, const FiBtrfsInode& b) { return a.ino < b.ino; }))
        {
            std::sort(inodes.begin(), inodes.end(),
                      [](const FiBtrfsInode& a, const FiBtrfsInode& b) { return a.ino < b.ino; });
        }
        auto findInode = [&inodes](uint64_t ino) -> const FiBtrfsInode*
        {
            auto it = std::lower_bound(inodes.begin(), inodes.end(), ino,
                [](const FiBtrfsInode& r, uint64_t v) { return r.ino < v; });
            return (it != inodes.end() && it->ino == ino) ? &*it : nullptr;
        };

        if (wantIno == kBtrfsFirstFreeObjId) wantNode = graftNode;

        // One node per directory entry, so a hardlinked file appears once per name -
        // the same model the walk produces, and the same one NTFS's $FILE_NAME implies.
        const size_t firstNode = impl.nodes.size();
        if (firstNode + edges.size() > 0xFFFFFFFFull) return false;

        std::vector<std::pair<uint64_t, uint32_t>> dirNode;   // (dir inode, node index)
        dirNode.reserve(edges.size() / 8 + 1);
        dirNode.push_back({ kBtrfsFirstFreeObjId, graftNode });

        for (const FiBtrfsEdge& e : edges)
        {
            uint32_t idx = static_cast<uint32_t>(impl.nodes.size());

            FileIndexImpl::Node n{};
            n.parent  = idx;                                  // provisional: self => excluded
            n.nameOff = static_cast<uint32_t>(impl.arena.size());
            n.nameLen = fi_appendUtf8(impl.arena, nameArena.data() + e.nameOff, e.nameLen);
            n.flags   = static_cast<uint8_t>(FileIndexImpl::kInUse
                      | (e.isDir ? FileIndexImpl::kDir : 0));
            if (!e.isDir)
            {
                const FiBtrfsInode* r = findInode(e.child);
                n.size  = r ? r->size  : 0;
                n.mtime = r ? r->mtime : 0;
            }
            if (impl.arena.size() > 0xFFFFFFFFull) return false;
            impl.nodes.push_back(n);

            if (e.isSubvol)             subvolOut.push_back({ e.child, idx });
            else if (e.isDir)           dirNode.push_back({ e.child, idx });

            if (wantIno && e.isDir && !e.isSubvol && e.child == wantIno) wantNode = idx;
        }

        std::sort(dirNode.begin(), dirNode.end());
        for (size_t i = 0; i < edges.size(); ++i)
        {
            auto it = std::lower_bound(dirNode.begin(), dirNode.end(),
                                       std::make_pair(edges[i].parent, uint32_t{ 0 }));
            if (it != dirNode.end() && it->first == edges[i].parent)
                impl.nodes[firstNode + i].parent = it->second;
        }

        return true;
    }

    static bool BuildFileIndexFromBtrfs(const std::wstring& root, FileIndexImpl& impl,
                                        BuildState* bs, unsigned threadCount, bool skipSystemPaths)
    {
        const std::string native = fi_wideToUtf8(fi_normPath(root));
        int fd = ::open(native.empty() ? "/" : native.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return false;
        FiFdGuard guard(fd);

        struct statfs sfs;
        if (::fstatfs(fd, &sfs) != 0) return false;
        if (static_cast<uint64_t>(sfs.f_type) != kBtrfsSuperMagic) return false;

        struct stat st;
        if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
        const uint64_t rootIno = static_cast<uint64_t>(st.st_ino);

        // Which subvolume are we in? INO_LOOKUP of the first free objectid reports the
        // tree id of the fd's own subvolume - the tree the requested root lives in.
        fi_btrfs_ino_lookup_args ino{};
        ino.treeid   = 0;
        ino.objectid = kBtrfsFirstFreeObjId;
        if (::ioctl(fd, FI_BTRFS_IOC_INO_LOOKUP, &ino) < 0) return false;
        const uint64_t rootTree = ino.treeid;

        if (bs)
        {
            bs->files.store(0, std::memory_order_relaxed);
            bs->folders.store(0, std::memory_order_relaxed);
            bs->bytes.store(0, std::memory_order_relaxed);
            // A B-tree scan gives no advance notion of how many inodes it will meet, so
            // there is nothing honest to project the totals from. Leaving the driver at
            // zero makes progress() report totals == counts until completion.
            bs->scanDone.store(0, std::memory_order_relaxed);
            bs->scanTotal.store(0, std::memory_order_relaxed);
        }

        // Node 0 is the subvolume's own root directory; every other node comes from a
        // directory entry.
        {
            FileIndexImpl::Node r{};
            r.parent = 0;
            r.flags  = static_cast<uint8_t>(FileIndexImpl::kInUse | FileIndexImpl::kDir);
            impl.nodes.push_back(r);
        }
        impl.rootIndex = 0;

        uint32_t wantNode = FileIndexImpl::kNone;
        std::vector<std::pair<uint64_t, uint32_t>> pending{ { rootTree, 0u } };

        for (size_t i = 0; i < pending.size(); ++i)
        {
            const uint64_t treeId    = pending[i].first;
            const uint32_t graftNode = pending[i].second;
            // Only the tree the caller's root lives in can contain that root.
            uint64_t want = (treeId == rootTree) ? rootIno : 0;
            if (!fi_btrfsScanTree(fd, treeId, graftNode, impl, pending, want, wantNode, bs))
                return false;
        }

        if (wantNode == FileIndexImpl::kNone) return false;   // root path not found in the tree
        impl.rootIndex = wantNode;
        impl.rootPath  = fi_normPath(root);
        impl.backend   = FileIndex::Backend::BtrfsTree;

        impl.finalize(std::max(1u, threadCount), skipSystemPaths);
        return impl.ok;
    }

    // Cheap probe: is 'root' on btrfs, and may we read its trees? The one-item search
    // is the only way to tell CAP_SYS_ADMIN from the lack of it without doing the work.
    static bool BtrfsTreeSearchAvailable(const std::wstring& root)
    {
        const std::string native = fi_wideToUtf8(fi_normPath(root));
        int fd = ::open(native.empty() ? "/" : native.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return false;
        FiFdGuard guard(fd);

        struct statfs sfs;
        if (::fstatfs(fd, &sfs) != 0) return false;
        if (static_cast<uint64_t>(sfs.f_type) != kBtrfsSuperMagic) return false;

        std::vector<uint8_t> argbuf(sizeof(fi_btrfs_search_args_v2) + 4096, 0);
        auto* args = reinterpret_cast<fi_btrfs_search_args_v2*>(argbuf.data());
        args->buf_size         = 4096;
        args->key.tree_id      = 0;                      // 0 => the fd's own subvolume
        args->key.max_objectid = UINT64_MAX;
        args->key.max_offset   = UINT64_MAX;
        args->key.max_transid  = UINT64_MAX;
        args->key.max_type     = UINT32_MAX;
        args->key.nr_items     = 1;
        return ::ioctl(fd, FI_BTRFS_IOC_TREE_SEARCH_V2, args) >= 0;
    }
#endif
#endif


    //==============================================================
    // FileIndex public API (cross-platform). The constructor tries the
    // platform's whole-volume backend where possible, then falls back to
    // the directory walk. Neither backend throws out of here.
    //==============================================================
    const wchar_t* FileIndex::backendName(Backend b)
    {
        switch (b)
        {
        case Backend::Walk:       return L"Directory walk";
        case Backend::WindowsMFT: return L"NTFS $MFT";
        case Backend::BtrfsTree:  return L"btrfs tree search";
        case Backend::None:       break;
        }
        return L"none";
    }

    // Shared body for both constructors. Runs either inline (sync) or on the worker
    // thread (async); it updates *mBuild throughout and publishes the terminal state
    // with a release store so an observer that sees 'complete' also sees the finished
    // index (nodes/hash/aggregates).
    void FileIndex::buildInto(const std::wstring& rootIn)
    {
        // A bare drive letter ("c:") is drive-*relative* to the process CWD, not the drive
        // root, in both CreateFileW (MFT PathToFRN) and directory_iterator. Normalize it to
        // the root ("c:\") so both backends index the same tree the caller means.
        std::wstring root = rootIn;
        if (root.size() == 2 && root[1] == L':') root += L'\\';

        BuildState*    bs      = mBuild.get();
        const unsigned threads = mOptions.threads ? mOptions.threads : defaultThreadCount();

        // The whole-volume backends read and parse the entire volume however small the
        // requested subtree is, so the caller can veto them when it knows the tree is
        // small enough that a walk finishes sooner.
        if (!mOptions.forceFilesystem)
        {
#ifdef _WIN64
            // Only applies to a local NTFS drive-letter volume with admin rights.
            const bool driveLetterRoot = root.size() >= 2 && root[1] == L':';
            if (driveLetterRoot)
            {
                try
                {
                    if (!BuildFileIndexFromMFT(root, *mImpl, bs, threads, mOptions.skipSystemPaths))
                        *mImpl = FileIndexImpl{};
                }
                catch (...)
                {
                    *mImpl = FileIndexImpl{};        // drop any partial state before falling back
                }
            }
#else
#ifdef __linux__
            try
            {
                if (!BuildFileIndexFromBtrfs(root, *mImpl, bs, threads, mOptions.skipSystemPaths))
                    *mImpl = FileIndexImpl{};
            }
            catch (...)
            {
                *mImpl = FileIndexImpl{};
            }
#endif
#endif
        }

        // A whole-volume backend that was stopped must not fall back to a walk.
        if (!mImpl->ok && !fi_stopped(bs))
        {
            try { mImpl->buildFromWalk(root, bs, threads, mOptions.skipSystemPaths); }
            catch (...) { *mImpl = FileIndexImpl{}; }
        }

        // Stopped part way: drop whatever was gathered. A stop that came too late to
        // matter leaves a finished index alone.
        const bool cancelled = !mImpl->ok && fi_stopped(bs);
        if (cancelled)
            *mImpl = FileIndexImpl{};

        if (bs)
        {
            // Pin the counts and totals to the exact rooted aggregates, so a completed
            // snapshot always agrees with total()/enumerate() regardless of backend.
            int64_t files = 0, folders = 0, bytes = 0;
            if (mImpl->ok && mImpl->rootIndex < mImpl->subCount.size())
            {
                files   = mImpl->subCount[mImpl->rootIndex];
                bytes   = mImpl->subBytes[mImpl->rootIndex];
                folders = mImpl->subFolders;
            }
            bs->files.store(files, std::memory_order_relaxed);
            bs->folders.store(folders, std::memory_order_relaxed);
            bs->bytes.store(bytes, std::memory_order_relaxed);

            bs->okFlag.store(mImpl->ok, std::memory_order_relaxed);
            bs->cancelledFlag.store(cancelled, std::memory_order_relaxed);
            bs->finished.store(true, std::memory_order_release);   // last: acquire-load pairs with this
        }
    }

    unsigned FileIndex::defaultThreadCount()
    {
        unsigned hw = std::thread::hardware_concurrency();
        if (hw == 0) hw = 1;
        // Hold back ~10% of the machine. A build that takes every core starves whatever
        // thread the caller is polling progress() from, which is the one thread that has
        // to stay responsive. Single-core machines have nothing to hold back.
        unsigned n = static_cast<unsigned>((static_cast<uint64_t>(hw) * 9) / 10);
        return n ? n : 1;
    }

    FileIndex::FileIndex(const std::wstring& root)
        : mImpl(std::make_unique<FileIndexImpl>())
        , mBuild(std::make_shared<BuildState>())
    {
        buildInto(root);
    }

    FileIndex::FileIndex(const std::wstring& root, bool async)
        : FileIndex(root, Options{ async })
    {
    }

    FileIndex::FileIndex(const std::wstring& root, const Options& options)
        : mImpl(std::make_unique<FileIndexImpl>())
        , mBuild(std::make_shared<BuildState>())
        , mOptions(options)
    {
        mBuild->extStop = options.cancel;
        if (!options.async)
        {
            buildInto(root);
            return;
        }
        // The worker captures 'this' and writes through mImpl/mBuild/mOptions; the
        // destructor and the move operations join before releasing/overwriting, so 'this'
        // stays valid.
        mThread = std::thread([this, root]() { buildInto(root); });
    }

    // Nothing can query an index once it is gone, so a build still running is stopped
    // rather than waited out.
    FileIndex::~FileIndex()
    {
        if (mThread.joinable())
        {
            cancel();
            mThread.join();
        }
    }

    FileIndex::FileIndex(FileIndex&& o) noexcept
        : mImpl(std::move(o.mImpl))
        , mBuild(std::move(o.mBuild))
        , mThread(std::move(o.mThread))
        , mOptions(o.mOptions)
    {
    }

    FileIndex& FileIndex::operator=(FileIndex&& o) noexcept
    {
        if (this != &o)
        {
            if (mThread.joinable())                   // stop our own build before dropping its state
            {
                cancel();
                mThread.join();
            }
            mImpl    = std::move(o.mImpl);
            mBuild   = std::move(o.mBuild);
            mThread  = std::move(o.mThread);
            mOptions = o.mOptions;
        }
        return *this;
    }

    FileIndex::Progress FileIndex::progress() const
    {
        Progress p;
        if (!mBuild) return p;

        p.complete  = mBuild->finished.load(std::memory_order_acquire);   // acquire: makes the finished build visible
        p.ok        = mBuild->okFlag.load(std::memory_order_relaxed);
        p.cancelled = mBuild->cancelledFlag.load(std::memory_order_relaxed);
        p.files    = mBuild->files.load(std::memory_order_relaxed);
        p.folders  = mBuild->folders.load(std::memory_order_relaxed);
        p.bytes    = mBuild->bytes.load(std::memory_order_relaxed);
        p.readMs       = mBuild->readMs.load(std::memory_order_relaxed);
        p.parseMs      = mBuild->parseMs.load(std::memory_order_relaxed);
        p.finishMs     = mBuild->finishMs.load(std::memory_order_relaxed);
        p.mftBytes     = mBuild->mftBytes.load(std::memory_order_relaxed);
        p.mftBytesRead = mBuild->mftBytesRead.load(std::memory_order_relaxed);

        // Totals: exact once complete (buildInto pinned the counts to the aggregates);
        // while building, project each count by how far the scan has progressed
        // (scanDone of an estimated scanTotal units), never reporting below the count.
        int64_t scanDone  = mBuild->scanDone.load(std::memory_order_relaxed);
        int64_t scanTotal = mBuild->scanTotal.load(std::memory_order_relaxed);
        if (p.complete || scanDone <= 0 || scanTotal <= scanDone)
        {
            p.totalFiles   = p.files;
            p.totalFolders = p.folders;
            p.totalBytes   = p.bytes;
        }
        else
        {
            double scale   = static_cast<double>(scanTotal) / static_cast<double>(scanDone);
            p.totalFiles   = (int64_t)((double)p.files   * scale);
            p.totalFolders = (int64_t)((double)p.folders * scale);
            p.totalBytes   = (int64_t)((double)p.bytes   * scale);
        }
        return p;
    }

    bool FileIndex::building() const
    {
        return mBuild && !mBuild->finished.load(std::memory_order_acquire);
    }

    void FileIndex::wait()
    {
        if (mThread.joinable()) mThread.join();
    }

    void FileIndex::cancel()
    {
        if (mBuild) mBuild->stop.store(true, std::memory_order_relaxed);
    }

    bool FileIndex::valid() const
    {
        return mImpl && mImpl->ok;
    }

    FileIndex::Backend FileIndex::backend() const
    {
        return mImpl ? mImpl->backend : Backend::None;
    }

    bool FileIndex::usedFastPath() const
    {
        Backend b = backend();
        return b == Backend::WindowsMFT || b == Backend::BtrfsTree;
    }

    bool FileIndex::fastPathAvailable(const std::wstring& root)
    {
#ifdef _WIN64
        return VolumeSupportsMFTScan(root);
#else
#ifdef __linux__
        return BtrfsTreeSearchAvailable(root);
#else
        (void)root;
        return false;
#endif
#endif
    }

    FileIndex::Aggregate FileIndex::total() const
    {
        Aggregate a;
        if (mImpl && mImpl->ok && mImpl->rootIndex < mImpl->subCount.size())
        {
            a.fileCount  = mImpl->subCount[mImpl->rootIndex];
            a.totalBytes = mImpl->subBytes[mImpl->rootIndex];
        }
        return a;
    }

    bool FileIndex::aggregate(const std::wstring& dirPath, Aggregate& out) const
    {
        if (!mImpl || !mImpl->ok) return false;
        uint32_t idx;
        if (!mImpl->queryNode(dirPath, idx)) return false;
        out.fileCount  = mImpl->subCount[idx];
        out.totalBytes = mImpl->subBytes[idx];
        return true;
    }

    bool FileIndex::find(const std::wstring& filePath, int64_t& sizeOut) const
    {
        if (!mImpl || !mImpl->ok) return false;
        uint32_t idx;
        if (!mImpl->queryNode(filePath, idx)) return false;
        if (mImpl->nodes[idx].flags & FileIndexImpl::kDir) return false;   // it's a directory
        sizeOut = mImpl->nodes[idx].size;
        return true;
    }

    bool FileIndex::find(const std::wstring& filePath, int64_t& sizeOut, FileTime& mtimeOut) const
    {
        if (!mImpl || !mImpl->ok) return false;
        uint32_t idx;
        if (!mImpl->queryNode(filePath, idx)) return false;
        const auto& n = mImpl->nodes[idx];
        if (n.flags & FileIndexImpl::kDir) return false;
        sizeOut  = n.size;
        mtimeOut = fi_fileTime(n.mtime);
        return true;
    }

    bool FileIndex::contains(const std::wstring& path) const
    {
        if (!mImpl || !mImpl->ok) return false;
        uint32_t idx;
        return mImpl->queryNode(path, idx);
    }

    std::vector<FileIndex::Entry> FileIndex::enumerate(const std::wstring& dirPath) const
    {
        std::vector<Entry> out;
        if (!mImpl || !mImpl->ok) return out;

        uint32_t idx;
        if (!mImpl->queryNode(dirPath, idx)) return out;
        if (idx + 1 >= mImpl->childOff.size()) return out;   // no adjacency (e.g. empty index)

        uint32_t begin = mImpl->childOff[idx];
        uint32_t end   = mImpl->childOff[idx + 1];
        out.reserve(end - begin);
        for (uint32_t k = begin; k < end; ++k)
        {
            uint32_t c = mImpl->childIdx[k];
            const auto& n = mImpl->nodes[c];
            bool isDir = (n.flags & FileIndexImpl::kDir) != 0;
            out.push_back(Entry{ std::wstring(mImpl->nameOf(c)), isDir, isDir ? 0 : n.size,
                                 isDir ? FileTime{} : fi_fileTime(n.mtime) });
        }
        return out;
    }

    //── std::filesystem-style iteration ─────────────────────────────
    std::wstring_view FileIndex::entry::name() const
    {
        size_t slash = mPath.find_last_of(kSep);
        std::wstring_view v(mPath);
        return slash == std::wstring::npos ? v : v.substr(slash + 1);
    }

    FileIndex::iterator::iterator(const FileIndexImpl* impl, uint32_t node, std::wstring dir, bool recursive)
        : mImpl(impl), mRecursive(recursive)
    {
        if (!mImpl || node + 1 >= mImpl->childOff.size()) { mImpl = nullptr; return; }
        uint32_t b = mImpl->childOff[node];
        uint32_t e = mImpl->childOff[node + 1];
        if (b >= e) { mImpl = nullptr; return; }           // empty directory => end
        mStack.push_back(Frame{ b, e, std::move(dir) });
        refresh();
    }

    void FileIndex::iterator::refresh()
    {
        const Frame& top = mStack.back();
        uint32_t c = mImpl->childIdx[top.cur];
        const auto& n = mImpl->nodes[c];
        mEntry.mIsDir = (n.flags & FileIndexImpl::kDir) != 0;
        mEntry.mSize  = mEntry.mIsDir ? 0 : n.size;
        mEntry.mMTime = mEntry.mIsDir ? FileTime{} : fi_fileTime(n.mtime);
        mEntry.mPath  = top.dir + kSep + std::wstring(mImpl->nameOf(c));
        mRecursionPending = mRecursive;                    // descend on next ++ (dirs only)
    }

    // Pop exhausted frames, advancing each parent past the child dir we finished.
    void FileIndex::iterator::ascend()
    {
        while (!mStack.empty() && mStack.back().cur >= mStack.back().end)
        {
            mStack.pop_back();
            if (!mStack.empty()) ++mStack.back().cur;
        }
        if (mStack.empty()) mImpl = nullptr;               // end
        else                refresh();
    }

    FileIndex::iterator& FileIndex::iterator::operator++()
    {
        if (!mImpl) return *this;

        Frame& top = mStack.back();
        if (mRecursive && mRecursionPending && mEntry.mIsDir)
        {
            uint32_t child = mImpl->childIdx[top.cur];     // descend into current directory
            mStack.push_back(Frame{ mImpl->childOff[child], mImpl->childOff[child + 1], mEntry.mPath });
        }
        else
        {
            ++top.cur;                                     // advance to next sibling
        }
        ascend();
        return *this;
    }

    void FileIndex::iterator::pop()
    {
        if (!mImpl) return;
        if (mStack.size() <= 1) { mStack.clear(); mImpl = nullptr; return; }
        mStack.pop_back();
        ++mStack.back().cur;
        ascend();
    }

    FileIndex::range FileIndex::iterate(const std::wstring& dirPath) const
    {
        range r;
        if (mImpl && mImpl->ok)
        {
            uint32_t idx;
            if (mImpl->queryNode(dirPath, idx))
                r.mBegin = iterator(mImpl.get(), idx, fi_normPath(dirPath), false);
        }
        return r;
    }

    FileIndex::range FileIndex::iterate_recursive(const std::wstring& dirPath) const
    {
        range r;
        if (mImpl && mImpl->ok)
        {
            uint32_t idx;
            if (mImpl->queryNode(dirPath, idx))
                r.mBegin = iterator(mImpl.get(), idx, fi_normPath(dirPath), true);
        }
        return r;
    }
}
