#include "ZFileLocal.h"
#include "FileHelpers.h"
#include "LoggingHelpers.h"
#include "DebugHelpers.h"
#include <algorithm>
#include <cstring>

#ifdef _WIN64
    #include <malloc.h>     // _aligned_malloc / _aligned_free
#else
    #include <fcntl.h>      // open, O_* flags
    #include <sys/stat.h>   // S_I* mode bits
    #include <unistd.h>     // close, read, write, lseek
#endif

using namespace std;
namespace fs = std::filesystem;

namespace ZFile
{
#ifdef _WIN64
    // Largest single ReadFile/WriteFile request. Caps the DWORD count parameter (which cannot express >4GB)
    // and keeps individual unbuffered transfers small enough that the kernel can always lock the user
    // buffer. A multiple of every plausible sector size, so it composes with the unbuffered alignment
    // rules.
    // Windows-only: the POSIX read/write paths pass the full count to the syscall and loop on short
    // transfers.
    static const int64_t kMaxIOChunk = 16 * 1024 * 1024;

    // Completion event for the calling thread's overlapped requests. A thread waits on one request at a
    // time, so one event per thread is enough. It must not be shared any wider, or one thread's completion
    // would release another thread's wait.
    static HANDLE ThreadIOEvent()
    {
        struct Holder
        {
            HANDLE mhEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // manual reset, initially clear
            ~Holder() { if (mhEvent) CloseHandle(mhEvent); }
        };

        thread_local Holder holder;
        return holder.mhEvent;
    }

    // One overlapped request at an explicit offset, waited to completion. The offset travels in the
    // request, so the handle's file pointer plays no part in it. Returns false with the cause in
    // GetLastError(). Reading at or past EOF is not a failure: it succeeds with nDone == 0.
    static bool TransferAt(HANDLE hFile, bool bWrite, uint8_t* pBuffer, DWORD nBytes, int64_t nOffset, DWORD& nDone)
    {
        nDone = 0;

        OVERLAPPED request = {};
        request.Offset = (DWORD)((uint64_t)nOffset & 0xFFFFFFFF);
        request.OffsetHigh = (DWORD)((uint64_t)nOffset >> 32);
        request.hEvent = ThreadIOEvent();
        if (!request.hEvent)
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return false;
        }

        const BOOL bFinished = bWrite ? WriteFile(hFile, pBuffer, nBytes, nullptr, &request)
                                      : ReadFile(hFile, pBuffer, nBytes, nullptr, &request);

        // FALSE with ERROR_IO_PENDING is the ordinary outcome: the request is under way. In both
        // cases GetOverlappedResult collects the result, waiting on the event if it needs to.
        if ((bFinished || GetLastError() == ERROR_IO_PENDING) && GetOverlappedResult(hFile, &request, &nDone, TRUE))
            return true;

        return !bWrite && GetLastError() == ERROR_HANDLE_EOF;
    }
#endif

    ZFileLocal::ZFileLocal() : ZFileBase(), mbOwnsFileHandle(false), mbParallel(false), mnParallelSize(0)
    {
    #ifdef _WIN64
        mSectorSize = 4 * 1024;
        mhFile = INVALID_HANDLE_VALUE;
        mpSectorScratch = nullptr;
    #else
        mhFile = DEFAULT_HANDLE;
    #endif
    }

    int64_t ZFileLocal::GetAlignmentRequirement() const
    {
    #ifdef _WIN64
        if (IsSet(kUnbuffered) && mSectorSize > 0)
            return (int64_t)mSectorSize;
    #endif
        return 1;
    }

    ZFileLocal::~ZFileLocal()
    {
        (void)ZFileLocal::Close();    // nothing to report a close failure to from a destructor
    }

    error_code ZFileLocal::OpenInternal(const ZPath& path, uint32_t flags)
    {
        // Re-opening an open instance would otherwise leak the handle/scratch. A failure closing the
        // previous file is not this open's result.
        (void)ZFileLocal::Close();

        mLastError.clear();
        mOpenFlags = flags;
        mPath = FH::CanonicalizeW(path.ToWString());


        bool bFileExists = FH::Exists(mPath);
        if (!bFileExists && !IsSet(kWrite))    // trying to open a file to read that doesn't exist
            return make_error_code(errc::no_such_file_or_directory);

    #ifdef _WIN64
        DWORD desiredAccess = GENERIC_READ;
        DWORD creationDisposition = OPEN_EXISTING;
        DWORD shareMode = FILE_SHARE_READ;
        DWORD createFlags = FILE_ATTRIBUTE_NORMAL/*| FILE_FLAG_SEQUENTIAL_SCAN*/;

        if (IsSet(kWrite))
        {
            desiredAccess |= GENERIC_WRITE;

            if (bFileExists)
            {
                if (IsSet(kTrunc))
                    creationDisposition = TRUNCATE_EXISTING;
                else
                    creationDisposition = OPEN_EXISTING;
            }
            else
                creationDisposition = CREATE_NEW;
        }

        if (IsSet(kUnbuffered))
        {
            createFlags = FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN;

            ZPath rootPath = mPath.Root();

            DWORD sectorSize = 0;
            if (GetDiskFreeSpaceW(rootPath.ToWString().c_str(), NULL, &sectorSize, NULL, NULL) && sectorSize > 0)
            {
                mSectorSize = sectorSize;
            }
            else
            {
                OUT_DEBUG(L"NOTE: Could not get sector size for:" << mPath.ToString() << L" assuming:" << mSectorSize << L"\n");
            }

            // Scratch for the final partial sector of a read that ends mid-sector. Unbuffered I/O
            // transfers whole sectors, so that tail cannot land directly in a caller buffer sized
            // to the exact byte count requested.
            mpSectorScratch = (uint8_t*)_aligned_malloc(mSectorSize, mSectorSize);
            if (!mpSectorScratch)
            {
                mLastError = make_error_code(errc::not_enough_memory);
                return mLastError;
            }
        }

        // kParallel needs an overlapped handle. On an ordinary one the kernel itself runs requests one at a
        // time.
        if (IsSet(kParallel) && !IsSet(kUnbuffered))
            createFlags |= FILE_FLAG_OVERLAPPED;

        mhFile = CreateFileW(mPath.ToWString().c_str(), desiredAccess, shareMode, nullptr, creationDisposition, createFlags, 0);
        if (mhFile == INVALID_HANDLE_VALUE)
        {
            mLastError = ZError::LastSystemError();
            zout << L"ERROR: Could not open file:" << mPath.ToString() << L"\n";
            zout << L"CreateFile() called with desiredAccess:" << std::hex << desiredAccess << L" shareMode:" << shareMode << L" creationDisposition:" << creationDisposition << L" createFlags: " << createFlags << L" returned with:" << mLastError.message() << std::dec << L"\n";

            return mLastError;
        }
    #else

        const std::string nativePath = mPath.ToNativeStringA();
        if (IsSet(kWrite))
        {
            if (!bFileExists || IsSet(kTrunc))   // file exists, open truncate
            {
                mhFile = open(nativePath.c_str(), O_RDWR | O_TRUNC | O_CREAT, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
                mnWriteOffset = 0;
            }
            else
            {
                mhFile = open(nativePath.c_str(), O_RDWR);
                mnWriteOffset = (int64_t)fs::file_size(mPath.ToFSPath());
            }
        }
        else
        {
            mhFile = open(nativePath.c_str(), O_RDONLY);
        }

        if (mhFile == DEFAULT_HANDLE)
        {
            mLastError = ZError::LastSystemError();
            return mLastError;
        }

    #endif

        mbOwnsFileHandle = true;
        mnFileSize = (int64_t)fs::file_size(mPath.ToFSPath());

        // Not alongside kUnbuffered: that path stages data through one scratch sector per instance,
        // which concurrent transfers would overwrite under each other.
        mbParallel = IsSet(kParallel) && !IsSet(kUnbuffered);
        mnParallelSize = mnFileSize;

        if (IsSet(kWrite))
            mnWriteOffset = mnFileSize;

        return {};
    }


    // Adopts an already-open OS handle. mPath is left empty: a bare handle carries no path that can be
    // recovered portably. mbOwnsFileHandle stays false, so Close() leaves the handle open for the caller,
    // who stays responsible for it.
    error_code ZFileLocal::OpenInternal(file_handle_t hFile, uint32_t flags)
    {
        if (hFile == DEFAULT_HANDLE)
            return make_error_code(errc::invalid_argument);

        (void)ZFileLocal::Close();    // adopting into an open instance would otherwise leak; the previous file's close result isn't this call's business

        mLastError.clear();
        mOpenFlags = flags;
        mhFile = hFile;
        mbOwnsFileHandle = false;

    #ifdef _WIN64
        LARGE_INTEGER fileSize;
        if (!GetFileSizeEx(hFile, &fileSize))
        {
            mLastError = ZError::LastSystemError();
            return mLastError;
        }
        mnFileSize = (int64_t)fileSize.QuadPart;
    #else
        struct stat fileStat;
        if (fstat(hFile, &fileStat) == -1)
        {
            mLastError = ZError::LastSystemError();
            return mLastError;
        }
        mnFileSize = (int64_t)fileStat.st_size;
    #endif

        if (IsSet(kWrite))
            mnWriteOffset = mnFileSize;

        return {};
    }


    // Reports a failed close: on a buffered write handle that is where a deferred flush error surfaces. The
    // handle is released either way, since a failed close is not retryable and leaving mhFile set would
    // invite a double close.
    error_code ZFileLocal::Close()
    {
        std::unique_lock<mutex> lock(mMutex);

        error_code ec;

    #ifdef _WIN64
        if (mhFile != DEFAULT_HANDLE && mbOwnsFileHandle && !CloseHandle(mhFile))
            ec = ZError::LastSystemError();
        mhFile = DEFAULT_HANDLE;

        if (mpSectorScratch)
        {
            _aligned_free(mpSectorScratch);
            mpSectorScratch = nullptr;
        }
    #else
        if (mhFile != DEFAULT_HANDLE && mbOwnsFileHandle && close(mhFile) != 0)
            ec = ZError::LastSystemError();
        mhFile = DEFAULT_HANDLE;
    #endif
        mbOwnsFileHandle = false;
        mbParallel = false;
        mLastError = ec;

        return ec;
    }


#ifdef _WIN64
    // Unbuffered I/O transfers whole sectors. Those go straight into the caller's buffer with no copy. Only
    // a request that ends mid-sector (legal solely when it runs to EOF) needs the final sector staged
    // through mpSectorScratch.
    error_code ZFileLocal::ReadUnbuffered(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        const bool bRunsToEOF = (nOffset + nBytes >= mnFileSize);

        if ((((uint64_t)pDestination) % mSectorSize) != 0 ||
            (nOffset % mSectorSize) != 0 ||
            (!bRunsToEOF && (nBytes % mSectorSize) != 0))
        {
            mLastError = ZError::eFile::Misaligned;
            zerr << L"Unbuffered reads require a sector-aligned buffer and offset, and a sector-aligned size except when reading to EOF. Sector size:" << mSectorSize << L"\n";
            return mLastError;
        }

        const int64_t nWholeSectors = (nBytes / mSectorSize) * mSectorSize;
        const int64_t nRemainder    = nBytes - nWholeSectors;
        int64_t       nTotal        = 0;

        while (nTotal < nWholeSectors)
        {
            const DWORD nChunk = (DWORD)std::min<int64_t>(nWholeSectors - nTotal, kMaxIOChunk);

            DWORD nRead = 0;
            if (!ReadFile(mhFile, pDestination + nTotal, nChunk, &nRead, nullptr))
            {
                mLastError = ZError::LastSystemError();
                zout << L"Failed to read:" << nBytes << L" bytes at offset:" << nOffset << L" Reason:" << mLastError.message() << L"\n";
                return mLastError;
            }

            nTotal += nRead;
            if (nRead < nChunk)     // EOF inside the aligned span
            {
                nBytesRead = nTotal;
                mnReadOffset = nOffset + nTotal;

                if (nBytesRead != nBytes)
                    return ZError::eFile::EndOfFile;

                return {};
            }
        }

        if (nRemainder > 0)
        {
            ASSERT(mpSectorScratch);
            if (!mpSectorScratch)
            {
                mLastError = ZError::eFile::Unknown;
                return mLastError;
            }

            DWORD nTailRead = 0;
            if (!ReadFile(mhFile, mpSectorScratch, mSectorSize, &nTailRead, nullptr))
            {
                mLastError = ZError::LastSystemError();
                zout << L"Failed to read tail sector at offset:" << (nOffset + nTotal) << L" Reason:" << mLastError.message() << L"\n";
                return mLastError;
            }

            const int64_t nCopy = std::min<int64_t>(nRemainder, (int64_t)nTailRead);
            memcpy(pDestination + nTotal, mpSectorScratch, (size_t)nCopy);
            nTotal += nCopy;
        }

        nBytesRead   = nTotal;
        mnReadOffset = nOffset + nTotal;
        if (nBytesRead != nBytes)
            return ZError::eFile::EndOfFile;

        return {};
    }
#endif

    // Reads until nBytes have arrived or the file runs out. Running out is not an error here; the count
    // says how far it got.
    error_code ZFileLocal::ParallelRead(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead) const
    {
        nBytesRead = 0;

        while (nBytesRead < nBytes)
        {
    #ifdef _WIN64
            const DWORD nChunk = (DWORD)std::min<int64_t>(nBytes - nBytesRead, kMaxIOChunk);

            DWORD nRead = 0;
            if (!TransferAt(mhFile, false, pDestination + nBytesRead, nChunk, nOffset + nBytesRead, nRead))
                return ZError::LastSystemError();
    #else
            const ssize_t nRead = pread(mhFile, pDestination + nBytesRead, (size_t)(nBytes - nBytesRead), (off_t)(nOffset + nBytesRead));
            if (nRead < 0)
            {
                if (errno == EINTR)
                    continue;

                return ZError::LastSystemError();
            }
    #endif

            if (nRead == 0)     // EOF
                break;

            nBytesRead += nRead;
        }

        return {};
    }

    // Writes all of nBytes or fails. nBytesWritten is kept current throughout, so after a failure
    // it still says how much made it to the file.
    error_code ZFileLocal::ParallelWrite(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten) const
    {
        nBytesWritten = 0;

        while (nBytesWritten < nBytes)
        {
    #ifdef _WIN64
            const DWORD nChunk = (DWORD)std::min<int64_t>(nBytes - nBytesWritten, kMaxIOChunk);

            DWORD nWritten = 0;
            if (!TransferAt(mhFile, true, pSource + nBytesWritten, nChunk, nOffset + nBytesWritten, nWritten))
                return ZError::LastSystemError();
    #else
            const ssize_t nWritten = pwrite(mhFile, pSource + nBytesWritten, (size_t)(nBytes - nBytesWritten), (off_t)(nOffset + nBytesWritten));
            if (nWritten < 0)
            {
                if (errno == EINTR)
                    continue;

                return ZError::LastSystemError();
            }
    #endif

            if (nWritten == 0)      // accepted nothing and reported no error: fail rather than spin
                return std::make_error_code(std::errc::io_error);

            nBytesWritten += nWritten;
        }

        return {};
    }

    // Called after a parallel write that reached nEnd. A write landing inside the size already known, the
    // usual case, costs one atomic load. Only a write that extends the file goes on to take the mutex,
    // because mnFileSize is never written without it.
    void ZFileLocal::NoteParallelWrite(int64_t nEnd, bool bHoldingMutex)
    {
        int64_t nKnown = mnParallelSize.load();
        while (nEnd > nKnown && !mnParallelSize.compare_exchange_weak(nKnown, nEnd))
        {
            // nKnown was refreshed by the failed exchange; go round again
        }

        if (nEnd <= nKnown)
            return;     // inside the known size, or another writer has already carried it further

        std::unique_lock<mutex> lock(mMutex, std::defer_lock);
        if (!bHoldingMutex)
            lock.lock();

        if (nEnd > mnFileSize)
            mnFileSize = nEnd;
    }

    error_code ZFileLocal::ReadLocked(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        mLastError.clear();
        if (nBytes == 0)
            return {};

        if (nBytes < 0 || nOffset < 0 || nOffset >= mnFileSize || !pDestination)
        {
            mLastError = std::make_error_code(std::errc::invalid_argument);
            return mLastError;
        }

        if (mbParallel)
        {
            // The handle has no file pointer to seek, so even this serialized path issues the positional
            // request, and the read cursor follows it
            mLastError = ParallelRead(nOffset, nBytes, pDestination, nBytesRead);
            if (!mLastError)
                mnReadOffset = nOffset + nBytesRead;

            return mLastError;
        }

        mLastError = SeekReadLocked(nOffset);
        if (mLastError)    // seek rejected or failed: don't read at the wrong place
            return mLastError;

    #ifdef _WIN64
        if (IsSet(kUnbuffered) && mSectorSize > 0)
            return ReadUnbuffered(nOffset, nBytes, pDestination, nBytesRead);

        int64_t nTotal = 0;
        while (nTotal < nBytes)
        {
            const DWORD nChunk = (DWORD)std::min<int64_t>(nBytes - nTotal, kMaxIOChunk);

            DWORD nRead = 0;
            if (!ReadFile(mhFile, pDestination + nTotal, nChunk, &nRead, nullptr))
            {
                mLastError = ZError::LastSystemError();
                zout << L"Failed to read:" << nBytes << L" bytes at offset:" << nOffset << L" Reason:" << mLastError.message() << L"\n";
                return mLastError;
            }

            nTotal += nRead;
            if (nRead < nChunk)     // short read means EOF on a synchronous file handle
                break;
        }
    #else
        int64_t nTotal = 0;
        while (nTotal < nBytes)
        {
            const ssize_t nRead = read(mhFile, pDestination + nTotal, (size_t)(nBytes - nTotal));
            if (nRead < 0)
            {
                if (errno == EINTR)
                    continue;

                mLastError = ZError::LastSystemError();
                zout << L"Failed to read:" << nBytes << L" bytes reason:" << mLastError.message() << L"\n";
                return mLastError;
            }

            if (nRead == 0)         // EOF
                break;

            nTotal += nRead;
        }
    #endif

        nBytesRead   = nTotal;
        mnReadOffset = nOffset + nTotal;
        return mLastError;
    }

    // The four public entry points take mMutex and hand off to the *Locked bodies. Reading the stream
    // cursor has to happen under the same lock as the transfer it feeds, or a concurrent call moves the
    // file pointer out from under this one.
    //
    // The two positional calls skip all of that on a kParallel file. They take no lock, move no cursor and
    // leave mLastError alone, applying the same argument checks as the locked bodies so that both modes
    // agree on what is an error.
    error_code ZFileLocal::Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        if (mbParallel)
        {
            nBytesRead = 0;
            if (nBytes == 0)
                return {};

            if (nBytes < 0 || nOffset < 0 || nOffset >= mnParallelSize.load() || !pDestination)
                return std::make_error_code(std::errc::invalid_argument);

            return ParallelRead(nOffset, nBytes, pDestination, nBytesRead);
        }

        std::unique_lock<mutex> lock(mMutex);
        return ReadLocked(nOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileLocal::Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead)
    {
        std::unique_lock<mutex> lock(mMutex);
        return ReadLocked(mnReadOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileLocal::Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten)
    {
        // ZFILE_SEEK_END is an append, and where the end is depends on every other writer, so that one
        // stays serialized
        if (mbParallel && nOffset != ZFILE_SEEK_END)
        {
            nBytesWritten = 0;
            if (nBytes == 0)
                return {};

            if (nBytes < 0 || nOffset < 0 || !pSource)
                return std::make_error_code(std::errc::invalid_argument);

            const error_code ec = ParallelWrite(nOffset, nBytes, pSource, nBytesWritten);
            if (nBytesWritten > 0)
                NoteParallelWrite(nOffset + nBytesWritten, false);

            return ec;
        }

        std::unique_lock<mutex> lock(mMutex);
        return WriteLocked(nOffset, nBytes, pSource, nBytesWritten);
    }

    error_code ZFileLocal::Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten)
    {
        std::unique_lock<mutex> lock(mMutex);
        return WriteLocked(mnWriteOffset, nBytes, pSource, nBytesWritten);
    }


    error_code ZFileLocal::WriteLocked(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten)
    {
        mLastError.clear();
        if (nBytes == 0)
            return {};

        nBytesWritten = 0;

        // On a parallel file an unlocked writer may have extended the file and not yet folded that into
        // mnFileSize; mnParallelSize is always at least as current
        const int64_t nEndOfFile = mbParallel ? mnParallelSize.load() : mnFileSize;
        const int64_t nStart = (nOffset == ZFILE_SEEK_END) ? nEndOfFile : nOffset;

        if (nBytes < 0 || nStart < 0 || !pSource)
        {
            mLastError = std::make_error_code(std::errc::invalid_argument);
            return mLastError;
        }

        if (mbParallel)
        {
            mLastError = ParallelWrite(nStart, nBytes, pSource, nBytesWritten);
            if (nBytesWritten > 0)
                NoteParallelWrite(nStart + nBytesWritten, true);

            if (!mLastError)
                mnWriteOffset = nStart + nBytesWritten;

            return mLastError;
        }

        mLastError = SeekWriteLocked(nStart);
        if (mLastError)
            return mLastError;

        int64_t nTotal = 0;

    #ifdef _WIN64
        while (nTotal < nBytes)
        {
            const DWORD nChunk = (DWORD)std::min<int64_t>(nBytes - nTotal, kMaxIOChunk);

            DWORD nWritten = 0;
            if (!WriteFile(mhFile, pSource + nTotal, nChunk, &nWritten, nullptr) || nWritten == 0)
            {
                mLastError = ZError::LastSystemError();
                zout << L"Failed to write:" << nBytes << L" bytes at offset:" << nStart << L" Reason:" << mLastError.message() << L"\n";
                return mLastError;
            }

            nTotal += nWritten;
        }
    #else
        while (nTotal < nBytes)
        {
            const ssize_t nWritten = write(mhFile, pSource + nTotal, (size_t)(nBytes - nTotal));
            if (nWritten < 0)
            {
                if (errno == EINTR)
                    continue;
                
                mLastError = ZError::LastSystemError();
                zout << L"Failed to write:" << nBytes << L" bytes reason:" << mLastError.message() << L"\n";
                return mLastError;
            }

            if (nWritten == 0)      // no progress: fail rather than spin
            {
                mLastError = ZError::LastSystemError();
                return mLastError;
            }

            nTotal += nWritten;
        }
    #endif

        nBytesWritten = nTotal;
        mnWriteOffset = nStart + nTotal;

        // If we're writing past the end of the current file size we need to know what the new file size is
        if (mnWriteOffset > mnFileSize)
        {
            mnFileSize = mnWriteOffset;
        }

        mLastError.clear();
        return mLastError;
    }

    error_code ZFileLocal::SeekRead(int64_t offset)
    {
        std::unique_lock<mutex> lock(mMutex);
        return SeekReadLocked(offset);
    }

    error_code ZFileLocal::SeekWrite(int64_t offset)
    {
        std::unique_lock<mutex> lock(mMutex);
        return SeekWriteLocked(offset);
    }

    error_code ZFileLocal::SeekReadLocked(int64_t offset)
    {
        if (offset < 0 || offset > mnFileSize)
        {
            ASSERT(false);
            mLastError = std::make_error_code(std::errc::invalid_argument);
            return mLastError;
        }

        if (MoveFilePointer(offset))
            return mLastError;

        mnReadOffset = offset;

        mLastError.clear();
        return mLastError;
    }

    error_code ZFileLocal::SeekWriteLocked(int64_t offset)
    {
        // No upper bound: seeking past EOF is legal for a write and extends the file
        if (offset < 0)
        {
            ASSERT(false);
            mLastError = std::make_error_code(std::errc::invalid_argument);
            return mLastError;
        }

        if (MoveFilePointer(offset))
            return mLastError;

        mnWriteOffset = offset;

        mLastError.clear();
        return mLastError;
    }

    // The OS side of a seek, shared by both cursors. On failure the reason is left in mLastError
    // as well as returned.
    error_code ZFileLocal::MoveFilePointer(int64_t offset)
    {
        // A parallel file is only ever addressed by explicit offset, so its cursors live entirely
        // in mnReadOffset / mnWriteOffset and there is nothing to tell the OS.
        if (mbParallel)
            return {};

    #ifdef _WIN64
        LARGE_INTEGER bigInt;
        bigInt.QuadPart = offset;
        const bool bMoved = SetFilePointerEx(mhFile, bigInt, nullptr, FILE_BEGIN) != FALSE;
    #else
        const bool bMoved = lseek(mhFile, offset, SEEK_SET) != -1;
    #endif

        if (!bMoved)
        {
            mLastError = ZError::LastSystemError();
            zout << L"Failed to seek to:" << offset << L" error:" << mLastError.message() << L"\n";
            return mLastError;
        }

        return {};
    }

};//ZFile