#pragma once
#include "ZFile.h"
#include <atomic>
#include <mutex>

namespace ZFile
{
    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileLocal: a file on disk, read and written through the platform's native handle (HANDLE on Windows,
    // a descriptor elsewhere). ZFile::Open returns this for any path that isn't a URL.
    //
    // Opening kUnbuffered bypasses the OS cache, which is worth it when streaming a large file once, but
    // the OS then requires sector-aligned buffers, offsets and lengths (see GetAlignmentRequirement). The
    // one exception is the length of a read that runs to EOF: its tail goes through a one-sector scratch
    // buffer.
    //
    // All entry points are serialized on mMutex, so one instance can be shared across threads.
    //
    // Opening kParallel takes the positional Read/Write out from under that mutex, for a pool of workers
    // each filling its own region of one output file. Those calls go to the OS as independent positional
    // requests (overlapped I/O on Windows, pread/pwrite elsewhere) that carry their own offset and never
    // consult the OS file pointer. The stream-style calls still serialize; on such a file they are routed
    // through the same positional requests, with the cursors kept purely in this object.
    class ZFileLocal : public ZFileBase
    {
        friend class ZFileBase;
    public:
        ZFileLocal();
        ~ZFileLocal();

        virtual std::error_code OpenInternal(const ZPath& path, uint32_t flags);
        [[nodiscard]] std::error_code OpenInternal(file_handle_t hFile, uint32_t flags);   // adopts an already-open handle; caller retains ownership
        [[nodiscard]] virtual std::error_code Close();

        // Positional (random access)
        [[nodiscard]] virtual std::error_code Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);
        [[nodiscard]] virtual std::error_code Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten);

        // Stream style
        [[nodiscard]] virtual std::error_code Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead);
        [[nodiscard]] virtual std::error_code Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten);
        [[nodiscard]] virtual std::error_code SeekRead(int64_t offset);
        [[nodiscard]] virtual std::error_code SeekWrite(int64_t offset);

        // Required alignment for pDestination, nOffset and nBytes. 1 unless the file was opened
        // kUnbuffered, in which case it is the source drive's sector size. nBytes may be unaligned
        // only when the read runs to EOF.
        int64_t         GetAlignmentRequirement() const;

    protected:
#ifdef _WIN64
        // Sector-aligned path taken when kUnbuffered is set. Reads the partial sector at the end of the
        // file through mpSectorScratch.
        std::error_code ReadUnbuffered(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);
#endif

        // Bodies of the four transfer/seek operations, all assuming mMutex is already held. The public
        // entry points are locking wrappers around these. mMutex is not recursive, so a locked caller must
        // use these and never a public method.
        std::error_code ReadLocked(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);
        std::error_code WriteLocked(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten);
        std::error_code SeekReadLocked(int64_t offset);
        std::error_code SeekWriteLocked(int64_t offset);
        std::error_code MoveFilePointer(int64_t offset);    // the OS half of a seek. Does nothing on a kParallel file, which has no pointer to move

        // The kParallel transfers. Each is a plain positional request touching no member but the handle,
        // which makes it safe for several to be in flight at once. Neither needs mMutex; the *Locked bodies
        // use them too when the file is parallel.
        std::error_code ParallelRead(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead) const;
        std::error_code ParallelWrite(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten) const;
        void            NoteParallelWrite(int64_t nEnd, bool bHoldingMutex);   // grows the recorded size if a write ran past it

        std::mutex      mMutex;             // serializes every read/write/seek on this instance
        bool            mbOwnsFileHandle;   // false when adopted via the handle-based OpenInternal: Close() must not close a handle it doesn't own
        bool            mbParallel;         // kParallel is in effect for this open

        // File size as the parallel writers know it. They cannot read mnFileSize, which belongs to
        // whoever holds mMutex, so they track the furthest byte written here and only take the
        // mutex on the occasions a write actually extends the file. Meaningful only when mbParallel.
        std::atomic<int64_t> mnParallelSize;

        // Native handle and the alignment state that goes with it. mhFile is DEFAULT_HANDLE when closed.
#ifdef _WIN64
        DWORD           mSectorSize;
        file_handle_t   mhFile;
        uint8_t*        mpSectorScratch;    // one sector, sector-aligned. Only allocated when kUnbuffered
#else
        file_handle_t   mhFile;
#endif
    };

};//ZFile