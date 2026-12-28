#pragma once

#include "ZFile.h"
#include "ZFileRAM.h"
#include "mio/mmap.hpp"
#include <mutex>


namespace ZFile
{
    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileMMIO: a file on disk exposed as one contiguous span of memory through the OS's own mapping.
    // Preferred over ZFileLocal for roaming over a large file at random (a hex viewer, a byte-level diff),
    // because paging is left to the OS and no bytes are copied on the way in.
    //
    // GetBuffer() returns the mapping directly. ZFile::Open never produces one of these: construct it
    // explicitly when mapping is what you want.
    //
    // The mapping is read-only (mio::mmap_source); the Write overrides exist only to satisfy the interface.
    //
    // All entry points are serialized on mMutex, so one instance can be shared across threads.
    class ZFileMMIO : public ZFileRAMBase
    {
        friend class ZFileBase;
    public:
        ZFileMMIO();
        virtual ~ZFileMMIO();

        virtual std::error_code     OpenInternal(const ZPath& path, uint32_t flags);
        [[nodiscard]] virtual std::error_code Close();

        // Positional (random access)
        [[nodiscard]] virtual std::error_code Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);
        [[nodiscard]] virtual std::error_code Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten);

        // Stream style
        [[nodiscard]] virtual std::error_code Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead);
        [[nodiscard]] virtual std::error_code Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten);
        [[nodiscard]] virtual std::error_code SeekRead(int64_t offset);
        [[nodiscard]] virtual std::error_code SeekWrite(int64_t offset);

        // Accessors. The whole file, addressable, valid until Close().
        virtual uint8_t*            GetBuffer();

    protected:
        // Body assuming mMutex is already held; the public Reads are locking wrappers.
        std::error_code     ReadLocked(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);

        mio::mmap_source    ro_mmap;    // owns the mapping; read-only
        uint8_t*            mpBuffer;   // start of the mapped range, cached from ro_mmap
        std::mutex          mMutex;
    };

};//ZFile