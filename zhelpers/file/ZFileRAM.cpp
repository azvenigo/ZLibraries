#include "ZFileRAM.h"
#include "DebugHelpers.h"
#include "LoggingHelpers.h"

using namespace std;

namespace ZFile
{
    ZFileRAM::ZFileRAM(int64_t initialSize)
    {
        mnReadOffset = 0;
        mnWriteOffset = 0;
        if (initialSize > 0)
            mBuffer.reserve((size_t)RoundToAllocUnit(initialSize));
    }

    error_code ZFileRAM::From(const tZFilePtr fromFile)
    {
        std::unique_lock<mutex> lock(mMutex);
        ASSERT(fromFile);

        mnReadOffset = 0;
        mnWriteOffset = 0;
        int64_t fromSize = fromFile->GetFileSize();

        // A remote file whose size could not be determined reports 0 here (ZFileHTTP::GetFileSize clamps
        // its "unknown" sentinel). Zero bytes is also a legitimate empty file, so the two are told apart by
        // asking the source: if it is sitting on an error, that error is the answer.
        if (fromSize == 0)
        {
            mBuffer.clear();
            mLastError = fromFile->LastError();
            return mLastError;
        }

        mBuffer.resize((size_t)fromSize);

        int64_t nBytesRead = 0;
        mLastError = fromFile->Read((int64_t)0, fromSize, mBuffer.data(), nBytesRead);
        return mLastError;
    }


    error_code ZFileRAM::Close()
    {
        std::unique_lock<mutex> lock(mMutex);
        mBuffer.clear();
        mBuffer.shrink_to_fit();
        mnReadOffset = 0;
        mnWriteOffset = 0;

        mLastError.clear();
        return mLastError;
    }

    int64_t ZFileRAM::GetFileSize()
    {
        std::unique_lock<mutex> lock(mMutex);
        return (int64_t)mBuffer.size();
    }

    uint8_t* ZFileRAM::GetBuffer()
    {
        std::unique_lock<mutex> lock(mMutex);
        return mBuffer.data();
    }

    error_code ZFileRAM::ReadLocked(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        ASSERT(pDestination);
        if (nOffset < 0  || nBytes < 0 || nOffset >= (int64_t)mBuffer.size())
        {
            nBytesRead = 0;
            mLastError = make_error_code(errc::invalid_argument);
            return mLastError;
        }

        nBytes = std::min<int64_t>(nBytes, (int64_t)mBuffer.size() - nOffset);   // clip at end 

        memcpy(pDestination, mBuffer.data() + nOffset, (size_t)nBytes);
        nBytesRead = nBytes;
        mnReadOffset = nOffset+nBytes;

        mLastError.clear();
        return mLastError;
    }

    error_code ZFileRAM::WriteLocked(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten)
    {
        ASSERT(pSource);
        if (nOffset < 0 || nBytes < 0)
        {
            nBytesWritten = 0;
            mLastError = make_error_code(errc::invalid_argument);
            return mLastError;
        }

        if (nOffset + nBytes > (int64_t)mBuffer.size())
        {
            // resize() grows the allocation geometrically, so a bare request for the needed size still
            // amortizes reallocation across many writes
            mBuffer.resize((size_t)(nOffset + nBytes));
        }

        memcpy(mBuffer.data() + nOffset, pSource, (size_t)nBytes);
        nBytesWritten = nBytes;
        mnWriteOffset = nOffset + nBytes;

        mLastError.clear();
        return mLastError;
    }

    // Public entry points: take mMutex, then delegate. The stream cursor must be read under the
    // same lock as the transfer it feeds.
    error_code ZFileRAM::Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        std::unique_lock<mutex> lock(mMutex);
        return ReadLocked(nOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileRAM::Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten)
    {
        std::unique_lock<mutex> lock(mMutex);
        return WriteLocked(nOffset, nBytes, pSource, nBytesWritten);
    }

    error_code ZFileRAM::Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead)
    {
        std::unique_lock<mutex> lock(mMutex);
        return ReadLocked(mnReadOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileRAM::Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten)
    {
        std::unique_lock<mutex> lock(mMutex);
        return WriteLocked(mnWriteOffset, nBytes, pSource, nBytesWritten);
    }

    error_code ZFileRAM::SeekRead(int64_t offset)
    {
        std::unique_lock<mutex> lock(mMutex);

        if (offset < 0 || offset > (int64_t)mBuffer.size())
        {
            ASSERT(false);
            mLastError = make_error_code(errc::invalid_argument);
            return mLastError;
        }

        mnReadOffset = offset;

        mLastError.clear();
        return mLastError;

    }

    error_code ZFileRAM::SeekWrite(int64_t offset)
    {
        std::unique_lock<mutex> lock(mMutex);

        if (offset < 0)
        {
            ASSERT(false);
            mLastError = make_error_code(errc::invalid_argument);
            return mLastError;
        }
           
        mnWriteOffset = offset;

        mLastError.clear();
        return mLastError;
    }
};