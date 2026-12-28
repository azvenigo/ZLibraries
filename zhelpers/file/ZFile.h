// MIT License
// Copyright 2025-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#pragma once

#include <string>
#include <memory>
#include <vector>
#include "ZPath.h"
#include "ZError.h"


#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#endif

// Native OS file handle. Typed rather than a bare macro so that assigning DEFAULT_HANDLE to a
// handle compiles on Windows, where HANDLE is a pointer type and -1 would need an explicit cast.
#ifdef _WIN64
    using file_handle_t = HANDLE;
    const file_handle_t DEFAULT_HANDLE = INVALID_HANDLE_VALUE;
#else
    using file_handle_t = int;
    constexpr file_handle_t DEFAULT_HANDLE = -1;
#endif


const static int64_t ZFILE_NO_SEEK = -1;    // reserved; no backend currently reads it
const static int64_t ZFILE_SEEK_END = -2;   // as an nOffset to the positional Read/Write, means "measured from EOF"

//////////////////////////////////////////////////////////////////////////////////////////
// ZFile: one interface over the several places a byte range can come from: a file on disk, a memory
// mapping, a plain RAM buffer, or an HTTP range request.
//
// Backends (all derive from ZFileBase):
//   ZFileLocal  handle-based disk I/O, optionally unbuffered/sector-aligned
//   ZFileMMIO   memory-mapped file, whole contents addressable
//   ZFileRAM    resizable in-memory buffer, for synthesized or piped content
//   ZFileHTTP   remote file over range requests, with local block caching
//
// ZFileMMIO and ZFileRAM additionally expose GetBuffer() through ZFileRAMBase, for callers that need the
// whole file addressable at once.
//
// Errors are reported by return value as std::error_code (see ZError.h); nothing here throws.
//////////////////////////////////////////////////////////////////////////////////////////
namespace ZFile
{
    typedef std::shared_ptr<class ZFileBase> tZFilePtr;

    enum eOpenFlags : uint32_t
    {
        kRead           = 1,
        kWrite          = 1 << 1,   // 2
        kTrunc          = 1 << 2,   // 4
        kUnbuffered     = 1 << 3,   // 8   bypass the OS cache. Imposes sector alignment, see ZFileLocal::GetAlignmentRequirement

        // 16  For one file worked on by several threads at once. The positional Read/Write run concurrently
        // instead of queueing behind each other. In exchange they leave the stream cursors alone and do not
        // record into LastError(), so the returned error_code is all a caller gets. Close must not be
        // called while transfers are still in flight.
        // Only ZFileLocal acts on it, and not in combination with kUnbuffered or on an adopted handle;
        // elsewhere the flag is ignored and I/O is serialized as normal.
        kParallel       = 1 << 4,
    };

    // Factory construction. Picks the backend from the path: HTTP URLs get ZFileHTTP (when built with
    // ENABLE_HTTP), everything else gets ZFileLocal. Construct ZFileMMIO and ZFileRAM directly.
    std::error_code Open(const ZPath& path, tZFilePtr& pFile, uint32_t flags = eOpenFlags::kRead);

    // Factory over an already-open OS handle. The handle is adopted, not owned: closing (or destroying) the
    // returned ZFile leaves it open, and the caller stays responsible for closing it.
    std::error_code Open(file_handle_t hFile, tZFilePtr& pFile, uint32_t flags = eOpenFlags::kRead);

    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileBase: the interface every backend implements. Held by tZFilePtr and non-copyable, so that a
    // backend's handle or mapping has exactly one owner.
    //
    // Two ways to move bytes, and a backend must support both:
    //   - positional: the caller supplies the absolute offset, nothing is remembered
    //   - stream: reads and writes advance an internal cursor moved by SeekRead/SeekWrite. The read and
    //     write cursors are independent, so a caller can append while scanning.
    class ZFileBase
    {
        friend std::error_code ZFile::Open(const ZPath& path, tZFilePtr& pFile, uint32_t flags);
    public:

        ZFileBase(const ZFileBase&) = delete;
        ZFileBase& operator=(const ZFileBase&) = delete;

        virtual             ~ZFileBase() {};

        [[nodiscard]] virtual std::error_code Close() = 0;

        // Positional (random access): absolute nOffset, no cursor involved. nOffset may be
        // ZFILE_SEEK_END to measure back from the end of the file.
        [[nodiscard]] virtual std::error_code Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead) = 0;
        [[nodiscard]] virtual std::error_code Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten) = 0;

        // Whole file in one operation. Prefer it over GetFileSize()+Read() wherever the whole file is
        // wanted: ZFileHTTP turns it into a single unranged GET, which is one round trip instead of two and
        // bypasses the read cache.
        [[nodiscard]] virtual std::error_code ReadWholeFile(std::vector<uint8_t>& outData);

        // Stream style: picks up at the current cursor and advances it by the byte count moved
        [[nodiscard]] virtual std::error_code Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead) = 0;
        [[nodiscard]] virtual std::error_code Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten) = 0;
        [[nodiscard]] virtual std::error_code SeekRead(int64_t offset) = 0;
        [[nodiscard]] virtual std::error_code SeekWrite(int64_t offset) = 0;

        // GetFileSize is not const: ZFileHTTP resolves an unknown size lazily, and the first call there can
        // issue a HEAD and fill in mnFileSize.
        virtual ZPath           GetPath() const { return mPath; }
        virtual int64_t         GetFileSize() { return mnFileSize; }
        virtual std::error_code LastError() const { return mLastError; }   // error from the most recent operation, if any

    protected:
        ZFileBase();

        // Backends implement their actual open here. Protected so that construction goes through the
        // ZFile::Open factory, a friend.
        virtual std::error_code OpenInternal(const ZPath& path, uint32_t flags) = 0;
        bool                    IsSet(uint32_t flag) const { return (mOpenFlags & flag) != 0; }   // test one of eOpenFlags

        // State established at open
        ZPath                   mPath;
        uint32_t                mOpenFlags;
        int64_t		            mnFileSize;
        std::error_code         mLastError;

        // Independent stream cursors, moved by SeekRead / SeekWrite
        int64_t                 mnReadOffset;
        int64_t                 mnWriteOffset;
    };
};