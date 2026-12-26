#pragma once
#include "ZFile.h"
#include "ZRam.h"
#include <mutex>

namespace ZFile
{
    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileRAMBase: backends whose entire contents are resident and contiguous in memory (ZFileRAM and
    // ZFileMMIO). GetBuffer() hands out that memory directly, so a caller can point a parser or a diff at
    // the bytes instead of copying them out through Read(). Callers that need this take a tZFileRAMBasePtr
    // rather than a plain tZFilePtr.
    class ZFileRAMBase : public ZFileBase
    {
    public:
        virtual uint8_t* GetBuffer() = 0;
    };

    typedef std::shared_ptr<class ZFileRAMBase> tZFileRAMBasePtr;


    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileRAM: a file that only lives in memory, for content with no path behind it: data read from a
    // pipe, a decompressed or synthesized blob, or a scratch buffer being built up by writes. Writing past
    // the end grows the buffer.
    //
    // The buffer is over-allocated to kAllocUnit granularity so that append-style writes don't reallocate
    // on every call, and aligned to kBufferAlignment so the same memory can be handed to unbuffered I/O.
    // There is no OpenInternal work to do: construct it, or fill it from another ZFile with From().
    class ZFileRAM : public ZFileRAMBase
    {
        friend class ZFileBase;
    public:
        ZFileRAM(int64_t initialSize = 0);
        virtual ~ZFileRAM() {}

        [[nodiscard]] virtual std::error_code From(const tZFilePtr fromFile);   // reads another ZFile's contents into memory
        [[nodiscard]] virtual std::error_code Close();

        // Positional (random access)
        [[nodiscard]] virtual std::error_code Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);
        [[nodiscard]] virtual std::error_code Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten);

        // Stream style
        [[nodiscard]] virtual std::error_code Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead);
        [[nodiscard]] virtual std::error_code Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten);
        [[nodiscard]] virtual std::error_code SeekRead(int64_t offset);
        [[nodiscard]] virtual std::error_code SeekWrite(int64_t offset);

        // Accessors. Size comes from the buffer itself rather than mnFileSize, since writes grow it.
        // Both take mMutex: a concurrent Write can reallocate the buffer, which would otherwise
        // hand back a size or a pointer that is already stale.
        virtual int64_t             GetFileSize();
        virtual uint8_t*            GetBuffer();

    protected:
        // Allocation policy: pad growth to kAllocUnit so appends amortize, and align the block to
        // kBufferAlignment so it stays usable for unbuffered I/O.
        static const int64_t        kBufferAlignment    = 4 * 1024;
        static const int64_t        kAllocUnit          = 16 * 1024;
        static int64_t              RoundToAllocUnit(int64_t n) { return ((n + kAllocUnit - 1) / kAllocUnit) * kAllocUnit; }

        virtual std::error_code     OpenInternal(const ZPath& /*path*/, uint32_t /*flags*/) { return {}; }   // nothing to open

        // Bodies assuming mMutex is already held; the public Read/Write are locking wrappers.
        std::error_code             ReadLocked(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);
        std::error_code             WriteLocked(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten);

        ZRam::aligned_vector<uint8_t, kBufferAlignment>    mBuffer;
        mutable std::mutex      mMutex;     // serializes every read/write/seek on this instance
    };
}; //ZFile