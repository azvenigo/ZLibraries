#include "ZFileMMIO.h"
#include "DebugHelpers.h"
#include "FileHelpers.h"
#include <cstring>      // memcpy

using namespace std;

namespace ZFile
{
    ZFileMMIO::ZFileMMIO() : mpBuffer(nullptr)
    {
    }

    ZFileMMIO::~ZFileMMIO()
    {
        (void)Close();    // nothing to report an unmap failure to from a destructor
    }


    error_code ZFileMMIO::Close()
    {
        std::unique_lock<mutex> lock(mMutex);

        ro_mmap.unmap();
        mpBuffer = nullptr;
        mnFileSize = 0;
        mLastError.clear();
        return mLastError;
    }

    error_code ZFileMMIO::ReadLocked(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        mLastError.clear();
        if (nBytes == 0)
            return {};

        ASSERT(pDestination);
        if (nBytes < 0 || nOffset < 0 || nOffset >= mnFileSize || !pDestination)
        {
            mLastError = make_error_code(errc::invalid_argument);
            return mLastError;
        }

        memcpy(pDestination, mpBuffer + nOffset, (size_t)nBytes);
        mnReadOffset = nOffset + nBytes;
        nBytesRead = nBytes;

        return mLastError;
    }

    error_code ZFileMMIO::Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten)
    {
        std::unique_lock<mutex> lock(mMutex);

        (void)nOffset;
        (void)nBytes;
        (void)nBytesWritten;
        (void)pSource;

        ASSERT(false);
        mLastError = make_error_code(errc::not_supported);
        return mLastError;
    }

    error_code ZFileMMIO::Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        std::unique_lock<mutex> lock(mMutex);
        return ReadLocked(nOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileMMIO::Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead)
    {
        std::unique_lock<mutex> lock(mMutex);
        return ReadLocked(mnReadOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileMMIO::Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten)
    {
        std::unique_lock<mutex> lock(mMutex);

        (void)nBytes;
        (void)pSource;
        (void)nBytesWritten;
        ASSERT(false);

        mLastError = make_error_code(errc::not_supported);
        return mLastError;
    }

    error_code ZFileMMIO::SeekRead(int64_t offset)
    {
        std::unique_lock<mutex> lock(mMutex);

        if (offset < 0 || offset > mnFileSize)
        {
            ASSERT(false);
            mLastError = make_error_code(errc::invalid_argument);
            return mLastError;
        }

        mnReadOffset = offset;

        mLastError.clear();
        return mLastError;
    }

    error_code ZFileMMIO::SeekWrite(int64_t offset)
    {
        std::unique_lock<mutex> lock(mMutex);

        (void)offset;
        ASSERT(false);
        mLastError = make_error_code(errc::not_supported);
        return mLastError;
    }

    uint8_t* ZFileMMIO::GetBuffer()
    {
        std::unique_lock<mutex> lock(mMutex);
        ASSERT(mpBuffer);
        return mpBuffer;
    }

    error_code ZFileMMIO::OpenInternal(const ZPath& path, uint32_t flags)
    {
        if ((flags&eOpenFlags::kWrite) != 0)
        {
            ASSERT(false);
            mLastError = make_error_code(errc::not_supported);
            return mLastError;
        }

        error_code error;
        mOpenFlags = flags;
        mPath = FH::CanonicalizeW(path.ToWString());

        // mio expects a narrow (UTF-8) path on POSIX; wide paths only work on Windows
        ro_mmap.map(mPath.ToString(), mLastError);
        if (mLastError)
        {
            return mLastError;
        }

        mnFileSize = (int64_t)ro_mmap.size();
        mpBuffer = (uint8_t*)ro_mmap.data();

        mLastError.clear();
        return mLastError;
    }

};//ZFile