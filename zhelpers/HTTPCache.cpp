// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include "HTTPCache.h"
#include <algorithm>
#include <iostream>
#include <assert.h>
#include <cstring>
#include <atomic>
#include <thread>
#include "LoggingHelpers.h"

using namespace std;

atomic<int64_t> gnTotalCacheLinesReserved = 0;
atomic<int64_t> gnTotalBytesReserved = 0;
atomic<int64_t> gnTotalBytesSaved = 0;
atomic<int64_t> gnTotalBytesCopiedAcrossCacheLines = 0;
atomic<int64_t> gnTotalFailedLineReads = 0;

bool Intersect(tIntPair& pResult, const tIntPair& a, const tIntPair& b)
{
    if (b.first >= a.second || a.first >= b.second)
        return false;
    
    pResult.first = std::max<int64_t>(a.first, b.first);
    pResult.second = std::min<int64_t>(a.second, b.second);

    return true;
}

HTTPCacheLine::HTTPCacheLine()
{
    mbCommitted = false;
    mbFailed = false;
    mnBaseOffset = -1;
    mnBufferData = 0;
    memset(&mData[0], 0, kHTTPCacheLineSize);
    mUnfullfilledInterval = tIntPair(0, 0);
}

HTTPCacheLine::~HTTPCacheLine()
{
}



HTTPCache::HTTPCache()
{
}

HTTPCache::~HTTPCache()
{
}

// Runs entirely under mMutex, so looking a range up and reserving it really is one step: no
// second thread can reserve the same offset in between. Nothing in here waits on a fetch.
shared_ptr<HTTPCacheLine> HTTPCache::Reserve(int64_t nOffset)
{
    // Make room first: the oldest committed line goes, since a pending one is someone's fetch in flight.
    // When every line is pending there is no reservation, and the caller reads uncached.
    tOffsetToHTTPCacheLineMap::iterator evict_it = mOffsetToHTTPCacheLineMap.end();
    if (mOffsetToHTTPCacheLineMap.size() >= kMaxCacheLines)
    {
        for (auto it = mOffsetToHTTPCacheLineMap.begin(); it != mOffsetToHTTPCacheLineMap.end(); ++it)
        {
            // Keyed off mbCommitted, not mnBufferData > 0: a committed line can legitimately hold nothing
            // (a read at end of file), and would otherwise never be evicted
            if (it->second->mbCommitted.load(std::memory_order_acquire) &&
                (evict_it == mOffsetToHTTPCacheLineMap.end() || it->second->mFullfilledTime < evict_it->second->mFullfilledTime))
                evict_it = it;
        }

        if (evict_it == mOffsetToHTTPCacheLineMap.end())
            return nullptr;
    }

    shared_ptr<HTTPCacheLine> pNewItem = make_shared<HTTPCacheLine>();
    pNewItem->mnBaseOffset = nOffset;
    pNewItem->mRequestTime = std::chrono::system_clock::now();
    pNewItem->mUnfullfilledInterval = tIntPair(nOffset, nOffset + kHTTPCacheLineSize);

    // Copy whatever committed neighbors already hold. A committed line's data never changes, so reading it
    // under the cache lock is safe. A pending neighbor is skipped rather than waited on, which would stall
    // every other reader of this file behind that one fetch; its overlap is fetched again here.
    for (auto& mapPair : mOffsetToHTTPCacheLineMap)
    {
        const shared_ptr<HTTPCacheLine>& pExistingItem = mapPair.second;

        // Only what the line actually holds: the zero-filled remainder of a failed or short line would
        // later be served as file data.
        if (!pExistingItem->mbCommitted.load(std::memory_order_acquire) ||
            pExistingItem->mbFailed.load(std::memory_order_acquire))
            continue;

        tIntPair overlap;
        tIntPair existingItemAvailableInterval(pExistingItem->mnBaseOffset, pExistingItem->mnBaseOffset + pExistingItem->mnBufferData);

        // Look for overlapping data
        if (Intersect(overlap, existingItemAvailableInterval, pNewItem->mUnfullfilledInterval))
        {
            uint32_t nOffsetIntoNewBuffer = (uint32_t)(overlap.first - pNewItem->mnBaseOffset);
            uint32_t nOffsetIntoExistingBuffer = (uint32_t)(overlap.first - pExistingItem->mnBaseOffset);
            uint32_t nUsableData = (uint32_t)(overlap.second - overlap.first);

            // mUnfullfilledInterval is a single contiguous range, so only an overlap that touches its front
            // or back edge can be folded in. One strictly in the middle is left alone and fetched again
            // below.
            if (overlap.first == pNewItem->mUnfullfilledInterval.first)    // usable data for the beginning of the new buffer
            {
                memcpy(pNewItem->mData + nOffsetIntoNewBuffer, pExistingItem->mData + nOffsetIntoExistingBuffer, (size_t)nUsableData);
                pNewItem->mUnfullfilledInterval.first += nUsableData;
                gnTotalBytesCopiedAcrossCacheLines += nUsableData;
            }
            else if (overlap.second == pNewItem->mUnfullfilledInterval.second)    // usable data for the end of the new buffer
            {
                memcpy(pNewItem->mData + nOffsetIntoNewBuffer, pExistingItem->mData + nOffsetIntoExistingBuffer, (size_t)nUsableData);
                pNewItem->mUnfullfilledInterval.second -= nUsableData;
                gnTotalBytesCopiedAcrossCacheLines += nUsableData;
            }
        }

    }

    pNewItem->mnBufferData = (int32_t) kHTTPCacheLineSize- (int32_t) (pNewItem->mUnfullfilledInterval.second - pNewItem->mUnfullfilledInterval.first);

    if (evict_it != mOffsetToHTTPCacheLineMap.end())
        mOffsetToHTTPCacheLineMap.erase(evict_it);   // readers still holding it keep their shared_ptr

    mOffsetToHTTPCacheLineMap[nOffset] = pNewItem;

    gnTotalCacheLinesReserved++;
    gnTotalBytesReserved += kHTTPCacheLineSize;

    return pNewItem;
}


bool HTTPCache::CheckOrReserve(int64_t nOffset, int32_t nBytes, shared_ptr<HTTPCacheLine>& pCacheLine)
{
    std::lock_guard<mutex> lock(mMutex);

    // If the byte range can be satisfied, return the appropriate cache line
    for (const auto& mapPair : mOffsetToHTTPCacheLineMap)
    {
        const shared_ptr<HTTPCacheLine>& pItem = mapPair.second;

        if (nOffset >= pItem->mnBaseOffset && nOffset+nBytes <= pItem->mnBaseOffset + kHTTPCacheLineSize)
        {
            pCacheLine = pItem;
            return false;   // not new
        }
    }

    // Create a new cache line for the request, copy whatever content can be and return
    pCacheLine = Reserve(nOffset);
    return true;
}

void HTTPCache::Abandon(const shared_ptr<HTTPCacheLine>& pCacheLine, const std::error_code& ec)
{
    {
        std::lock_guard<mutex> lock(mMutex);

        // Only if the map still holds this very line: eviction may already have removed it
        auto it = mOffsetToHTTPCacheLineMap.find(pCacheLine->mnBaseOffset);
        if (it != mOffsetToHTTPCacheLineMap.end() && it->second == pCacheLine)
            mOffsetToHTTPCacheLineMap.erase(it);
    }

    // Failure details before mbCommitted: a waiter that sees the commit must also see why
    pCacheLine->mFailure = ec;
    pCacheLine->mbFailed.store(true, std::memory_order_release);
    pCacheLine->mFullfilledTime = std::chrono::system_clock::now();
    pCacheLine->mbCommitted.store(true, std::memory_order_release);
}

bool HTTPCacheLine::Get(int64_t nOffset, int32_t nBytes, uint8_t* pDestination)
{
    if (nOffset >= mnBaseOffset && nOffset + nBytes <= mnBaseOffset + kHTTPCacheLineSize)
    {
        // if mnBufferData is 0 then this data is pending. Wait until it is fulfilled
        const int64_t kSleepTimeOut = 60 * 1000;   // 60 seconds
        while (!mbCommitted.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            chrono::time_point<chrono::system_clock> now = std::chrono::system_clock::now();
            std::chrono::milliseconds elapsed = std::chrono::duration_cast<std::chrono::milliseconds> (now - mRequestTime);

            if (elapsed.count() > kSleepTimeOut)
            {
                zout << "TIMEOUT waiting on cache data!\n";
                return false;
            }
        }

        // The fetch this reader was waiting on failed; the caller reports or retries it (mFailure)
        if (mbFailed.load(std::memory_order_acquire))
        {
            gnTotalFailedLineReads++;
            return false;
        }

        // The check above only guarantees that this line's reserved window covers the request. Near the end
        // of the file the fetch is shorter, so mnBufferData may cover less: catch that rather than return
        // the zero-initialized tail of mData.
        if (nOffset + nBytes > mnBaseOffset + mnBufferData)
        {
            zout << "Fatal Error! This cache line does not contain the requested bytes (past committed length)!\n";
            return false;
        }

        // Retrieve the requested byte range
        uint32_t nIndexIntoCacheLine = (uint32_t) (nOffset - mnBaseOffset);
        memcpy(pDestination, mData + nIndexIntoCacheLine, (size_t)nBytes);
        gnTotalBytesSaved += nBytes;
        return true;
    }

    zout << "Fatal Error! This cache line does not and will not contain the requested bytes!\n";
    return false;
}

bool HTTPCacheLine::Commit(int32_t nBytes)
{
    mFullfilledTime = std::chrono::system_clock::now();
    mUnfullfilledInterval.first = 0;
    mUnfullfilledInterval.second = 0;
    mnBufferData += nBytes;

#ifdef _DEBUG
    assert(mnBufferData <= kHTTPCacheLineSize);
#endif
    mbCommitted.store(true, std::memory_order_release);

    return true;
}
