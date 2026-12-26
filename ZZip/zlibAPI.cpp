// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#pragma warning(disable: 4820) // bytes padding added after data member
#include "zlib.h"
#include <iostream>
#include "zlibAPI.h"
#include "zhelpers/Crc32Fast.h"


const int32_t kDefaultDecompressBuffer  = 256 * 1024;   // 256KB Decompression Buffer
const int32_t kDefaultCompressBuffer    = 1024 * 1024;  // 1MB Compression Buffer

ZDecompressor::ZDecompressor()
{
    mInitialized = false;
    memset(&mZStream, 0, sizeof(mZStream));     // zeroed: zlib reads zalloc/zfree/opaque/next_in/avail_in
    mnOutputAvailable = 0;
    mTotalInputBytesProcessed = 0;
    mTotalOutputBytes = 0;
    mStatus = Z_OK;
    mbFinalPass = false;
}

ZDecompressor::~ZDecompressor()
{
    Shutdown();
}

// Can be called again to start another stream. The previous one is ended first: inflateInit2 on a live
// stream allocates fresh state and leaks the old.
int32_t ZDecompressor::Init()
{
    if (mInitialized)
        inflateEnd(&mZStream);      // harmless if it already ended at Z_STREAM_END

    memset(&mZStream, 0, sizeof(mZStream));
    mnOutputAvailable = 0;
    mTotalInputBytesProcessed = 0;
    mTotalOutputBytes = 0;
    mbFinalPass = false;

    mStatus = inflateInit2(&mZStream, -MAX_WBITS);
    mInitialized = (mStatus == Z_OK);
    if (!mInitialized)
        return mStatus;

    mOutputBuffer.resize(kDefaultDecompressBuffer);
    return mStatus;
}

int32_t ZDecompressor::Shutdown()
{
    if (mInitialized)
        inflateEnd(&mZStream);

    mOutputBuffer.clear();
    mOutputBuffer.shrink_to_fit();
    mnOutputAvailable = 0;
    mTotalInputBytesProcessed = 0;
    mTotalOutputBytes = 0;

    mInitialized = false;
    mbFinalPass = false;

    return Z_OK;
}


int32_t ZDecompressor::InitStream(uint8_t* pInputBuf, int32_t nLength)
{
    if (mStatus != Z_OK || pInputBuf == NULL || nLength < 0 || !mInitialized)
        return Z_ERRNO;

    mbFinalPass = false;
    mZStream.next_in = (uint8_t*)pInputBuf;
    mZStream.avail_in = (uInt)nLength;

    return Z_OK;
}

int32_t ZDecompressor::Decompress()
{
    if (!mInitialized)
    {
        mStatus = Z_ERRNO;
        return Z_ERRNO;
    }

    mnOutputAvailable = 0;

    if (mZStream.avail_in > 0 || mbFinalPass)
    {
        mZStream.next_out = mOutputBuffer.data();
        mZStream.avail_out = (uInt)mOutputBuffer.size();

        uint8_t* pNextOutBeforeInflate = mZStream.next_out;
        uint8_t* pNextInBeforeInflate = mZStream.next_in;

        mStatus = inflate(&mZStream, Z_SYNC_FLUSH);

        uint8_t* pNextOutAfterInflate = mZStream.next_out;
        uint8_t* pNextInAfterInflate = mZStream.next_in;

        int32_t bytesProcessed = (int32_t)(pNextInAfterInflate - pNextInBeforeInflate);
        int32_t bytesDecompressed = (int32_t)(pNextOutAfterInflate - pNextOutBeforeInflate);

        // Tracking
        mnOutputAvailable = (uint64_t) (pNextOutAfterInflate - pNextOutBeforeInflate);
        mTotalInputBytesProcessed += bytesProcessed;
        mTotalOutputBytes += bytesDecompressed;

        // Make sure we grab all the data if we've exhausted our input and output buffers (there may be more)
        if (mStatus == Z_OK && mZStream.avail_in == 0 && mZStream.avail_out == 0)
        {
            mbFinalPass = true;
        }

        if (mStatus == Z_STREAM_END)
        {
            inflateEnd(&mZStream);
            return Z_STREAM_END;
        }

        if (mStatus < 0)
        {
            if (mStatus != Z_BUF_ERROR)
                inflateEnd(&mZStream);
            else
                mStatus = Z_OK; // Z_BUF_ERROR is allowed: either more data is coming, or this error will be caught by other means
        }
    }

    return mStatus;
}

bool ZDecompressor::HasMoreOutput()
{
    if (!mInitialized)
        return false;

    // If there is more input data but no more output buffer
    if (mZStream.avail_in > 0)
        return true;

    // if there is no more data coming in, the
    return mStatus == Z_OK && mnOutputAvailable > 0;
}

bool ZDecompressor::NeedsMoreInput()
{
    if (!mInitialized)
        return false;

    return mStatus == Z_OK;
}

ZCompressor::ZCompressor()
{
    mbInitted = false;
    mStatus = Z_OK;
    memset(&mZStream, 0, sizeof(mZStream));     // zeroed: zlib reads zalloc/zfree/opaque/next_in/avail_in
    mnOutputAvailable = 0;

    mTotalInputBytesProcessed = 0;
    mTotalOutputBytes = 0;
}

ZCompressor::~ZCompressor()
{
    Shutdown();
}

int32_t ZCompressor::Init(int nCompressionLevel)
{
    if (!mbInitted)
    {
        memset(&mZStream, 0, sizeof(mZStream));
        mStatus = deflateInit2(&mZStream, nCompressionLevel, Z_DEFLATED, -MAX_WBITS, 9, Z_DEFAULT_STRATEGY);
        if (mStatus != Z_OK)
            return mStatus;

        mbInitted = true;
        mnOutputAvailable = 0;
        mTotalInputBytesProcessed = 0;
        mTotalOutputBytes = 0;

        mOutputBuffer.resize(kDefaultCompressBuffer);
    }

    return mStatus;
}

int32_t ZCompressor::Shutdown()
{
    if (mbInitted)
        deflateEnd(&mZStream);

    mOutputBuffer.clear();
    mOutputBuffer.shrink_to_fit();
    mnOutputAvailable = 0;
    mTotalInputBytesProcessed = 0;
    mTotalOutputBytes = 0;

    mbInitted = false;

    return Z_OK;
}

int32_t ZCompressor::InitStream(uint8_t* sourceStream, int32_t sourceLength)
{
    if (mStatus != Z_OK || sourceStream == NULL || sourceLength < 0)
        return Z_ERRNO;

    if (!mbInitted)
    {
        int32_t result  = Init();
        if (result != Z_OK)
            return result;
    }

    mZStream.next_in = (uint8_t*) sourceStream;
    mZStream.avail_in = (uInt)sourceLength;

    return Z_OK;
}

int32_t ZCompressor::Compress(bool bFinalBlock)
{
    if (!mbInitted)
    {
        mStatus = Z_ERRNO;
        return Z_ERRNO;
    }

    mnOutputAvailable = 0;

    if (mZStream.avail_in > 0)
    {
        mZStream.next_out = mOutputBuffer.data();
        mZStream.avail_out = (uInt)mOutputBuffer.size();

        uint8_t* pNextOutBeforeDeflate = mZStream.next_out;
        uint8_t* pNextInBeforeDeflate = mZStream.next_in;

        if (bFinalBlock)
            mStatus = deflate(&mZStream, Z_FINISH);
        else
            mStatus = deflate(&mZStream, Z_SYNC_FLUSH);

        uint8_t* pNextOutAfterDeflate = mZStream.next_out;
        uint8_t* pNextInAfterDeflate = mZStream.next_in;

        int32_t bytesProcessed = (int32_t)(pNextInAfterDeflate - pNextInBeforeDeflate);
        int32_t bytesCompressed = (int32_t)(pNextOutAfterDeflate - pNextOutBeforeDeflate);

        // Tracking
        mnOutputAvailable = (uint64_t)bytesCompressed;
        mTotalInputBytesProcessed += bytesProcessed;
        mTotalOutputBytes += bytesCompressed;
    }

    return mStatus;
}


bool ZCompressor::HasMoreOutput()
{
    if (!mbInitted)
        return false;

    // If there is more input data but no more output buffer
    if (mZStream.avail_in > 0)
        return true;

    // if there is no more data coming in
    return mStatus == Z_OK && mnOutputAvailable > 0;
}

bool ZCompressor::NeedsMoreInput()
{
    if (!mbInitted)
        return false;

    return mStatus == Z_OK;
}
