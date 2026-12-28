// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#pragma once
#include <stdint.h>
#include <atomic>
#include <map>
#include <mutex>
#include <memory>
#include <chrono>
#include <system_error>

//////////////////////////////////////////////////////////////////////////////////////////////////
// HTTPCache: the block cache behind ZFileHTTP, so that seeking around a remote file does not fetch the same
// bytes twice.
//
// A line is a kHTTPCacheLineSize window starting wherever the read that missed started, not at an aligned
// boundary, so lines can overlap; a new line copies what committed neighbors already hold. A read consults
// the cache first; on a miss the caller gets a freshly reserved line to fill from the network. Lookup and
// reservation are one atomic step (CheckOrReserve), which stops two threads from issuing the same range
// request: the second gets the existing line and waits on it.
//////////////////////////////////////////////////////////////////////////////////////////////////

const uint32_t kHTTPCacheLineSize = 64 * 1024;  // granularity of a range request
const uint32_t kMaxCacheLines = 64;             // ceiling on resident lines (~4 MB at the size above)
typedef std::pair<int64_t, int64_t> tIntPair;

// Process-wide diagnostics, defined in HTTPCache.cpp
extern std::atomic<int64_t> gnTotalFailedLineReads;   // reads that found the line they wanted had failed (usually after waiting on its fetch)
typedef std::chrono::time_point<std::chrono::system_clock> tSysClock;

// One fixed-size window of the remote file. A line exists before its contents do: it is created
// at reservation, filled by whoever reserved it, then either Commit()ed or, if the fetch failed,
// handed to HTTPCache::Abandon(). Readers arriving in between block in Get() until one of those
// lands.
class HTTPCacheLine
{
public:
    HTTPCacheLine();
    ~HTTPCacheLine();

    bool Get(int64_t nOffset, int32_t nBytes, uint8_t* pDestination);   // retrieves the byte range requested. may block until data is fulfilled. false if the fetch failed (see mbFailed)
    bool Commit(int32_t nBytes);                                        // Commits nBytes and releases the reservation for this cache line

    std::atomic<bool> mbCommitted;      // false until the fetch completes or is abandoned; what Get() waits on
    std::atomic<bool> mbFailed;         // the fetch was abandoned: the line holds no file data. Set before mbCommitted
    std::error_code mFailure;           // why, for readers that were waiting on it. Written before mbCommitted
    int64_t     mnBaseOffset;           // file offset this line starts at
    int32_t     mnBufferData;           // once committed, valid bytes from the start of mData (< line size at end of file)
    uint8_t     mData[kHTTPCacheLineSize];

    // Timing, for diagnostics and for spotting a reservation whose fetch never completed
    tSysClock   mRequestTime;
    tSysClock   mFullfilledTime;
    tIntPair    mUnfullfilledInterval;  // lower and upper bounds of data that needs to be fulfilled
};

typedef std::map< int64_t, std::shared_ptr<HTTPCacheLine> > tOffsetToHTTPCacheLineMap;


// The set of resident lines, keyed by base offset. Lines are shared_ptr so a reader can keep
// working with one after the cache has evicted it.
class HTTPCache
{
public:
    HTTPCache();
    ~HTTPCache();

    // The single entry point. Returns true when the
    // caller now owns a new reservation and must fetch and Commit() it; false when the range is
    // already cached or already being fetched by someone else, in which case pCacheLine can be
    // read (Get() will block if the fetch is still outstanding). True with a null pCacheLine means
    // every line is mid-fetch and none could be evicted: read the range uncached.
    bool CheckOrReserve(int64_t nOffset, int32_t nBytes, std::shared_ptr<HTTPCacheLine>& pCacheLine);      // atomically checks if a byte range can be satisfied, if not reserves a new range for being filled. Returns true if it's a new reservation that has to be fulfilled

    // The other half of a reservation: the fetch failed. Takes the line out of the cache, so the
    // next read of that range reserves and fetches it afresh instead of finding a line with no data
    // in it, and wakes anyone waiting on it with mbFailed set and ec in mFailure.
    void Abandon(const std::shared_ptr<HTTPCacheLine>& pCacheLine, const std::error_code& ec);

protected:
    // Caller (CheckOrReserve) holds mMutex throughout. Never waits on another line's fetch, so the
    // lock is only ever held for map work and a few memcpys. nullptr when the cache is full of
    // pending lines.
    std::shared_ptr<HTTPCacheLine> Reserve(int64_t nOffset);

    tOffsetToHTTPCacheLineMap mOffsetToHTTPCacheLineMap;

    std::mutex mMutex;      // guards the map; never held during a network fetch or while waiting on one
};
