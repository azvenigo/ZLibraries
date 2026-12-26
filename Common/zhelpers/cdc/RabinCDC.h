#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <future>
#include <thread>
#include <vector>
#include "fastcdc.h"    // for chunk / tChunkVector / SHA::ComputeHash

struct RabinCDCParameters
{
    int64_t minSize;
    int64_t avgSize;
    int64_t maxSize;
    int64_t windowSize;
};

void RabinSetDefaultParameters(RabinCDCParameters* parameters);

// Returns the next chunk length starting at data[0], limited by len and params.
uint64_t Roll(const uint8_t* data, uint64_t len, const RabinCDCParameters* params);

// Optional warmup so the rolling tables are prepared before worker threads start.
void RabinWarmup(const RabinCDCParameters* params);

inline void RabinHashNPush(tChunkVector& vec, const uint8_t* data, int64_t start, int64_t len, bool bHash)
{
    if (len <= 0)
        return;

    chunk c;
    c.start = start;
    c.length = len;
    if (bHash)
        c.hash = SHA::ComputeHash(data, static_cast<size_t>(len));
    vec.emplace_back(std::move(c));
}

inline bool ChunkStartLess(const chunk& c, int64_t v)
{
    return c.start < v;
}

inline bool ChunkLess(const chunk& a, const chunk& b)
{
    return a.start < b.start;
}

inline tChunkVector::iterator FindChunkBeforeOrAt(tChunkVector& cuts, int64_t pos)
{
    if (cuts.empty())
        return cuts.end();

    auto it = std::lower_bound(cuts.begin(), cuts.end(), pos, ChunkStartLess);

    if (it == cuts.end())
        return std::prev(cuts.end());

    if (it->start == pos)
        return it;

    if (it == cuts.begin())
        return it;

    return std::prev(it);
}

inline tChunkVector::const_iterator FindChunkBeforeOrAt(const tChunkVector& cuts, int64_t pos)
{
    if (cuts.empty())
        return cuts.end();

    auto it = std::lower_bound(cuts.begin(), cuts.end(), pos, ChunkStartLess);

    if (it == cuts.end())
        return std::prev(cuts.end());

    if (it->start == pos)
        return it;

    if (it == cuts.begin())
        return it;

    return std::prev(it);
}

inline void ValidateChunkVector(const tChunkVector& cuts, int64_t totalLen)
{
#ifndef NDEBUG
    if (cuts.empty())
        return;

    assert(std::is_sorted(cuts.begin(), cuts.end(), ChunkLess));

    int64_t pos = 0;
    for (size_t i = 0; i < cuts.size(); ++i)
    {
        assert(cuts[i].start == pos);
        assert(cuts[i].length > 0);
        pos += cuts[i].length;
    }
    assert(pos == totalLen);
#else
    (void)cuts;
    (void)totalLen;
#endif
}

inline tChunkVector RabinProcessSegmentWithOverlap(
    const uint8_t* data,
    int64_t totalLen,
    const RabinCDCParameters* params,
    int64_t segStart,
    int64_t segEnd,
    bool bHash)
{
    const int64_t leftOverlap = params->maxSize + params->windowSize;
    const int64_t rightOverlap = params->maxSize;

    const int64_t workerStart = std::max<int64_t>(0, segStart - leftOverlap);
    const int64_t workerEnd = std::min<int64_t>(totalLen, segEnd + rightOverlap);

    tChunkVector out;
    int64_t pos = workerStart;

    while (pos < workerEnd)
    {
        uint64_t cut = Roll(data + pos, static_cast<uint64_t>(workerEnd - pos), params);
        if (cut == 0)
            cut = 1;

        const int64_t len = static_cast<int64_t>(cut);
        const int64_t nextPos = pos + len;

        if (pos >= segStart && pos < segEnd)
        {
            RabinHashNPush(out, data + pos, pos, len, bHash);
        }

        pos = nextPos;
    }

    return out;
}

inline void RabinStitchBoundaries(
    const uint8_t* data,
    int64_t totalLen,
    const RabinCDCParameters* params,
    const std::vector<std::pair<int64_t, int64_t>>& segments,
    tChunkVector& cuts,
    bool bHash)
{
    if (cuts.empty())
        return;

    std::sort(cuts.begin(), cuts.end(), ChunkLess);

    const int64_t stitchBack = params->maxSize + params->windowSize;
    int64_t coveredTo = 0;

    for (size_t s = 1; s < segments.size(); ++s)
    {
        const int64_t seam = segments[s].first;
        if (seam <= coveredTo)
            continue;

        const int64_t anchorSearchPos = std::max<int64_t>(0, seam - stitchBack);
        auto anchorIt = FindChunkBeforeOrAt(cuts, anchorSearchPos);
        if (anchorIt == cuts.end())
            continue;

        const int64_t scanFrom = anchorIt->start;

        tChunkVector stitched;
        int64_t pos = scanFrom;
        int consecutiveMatches = 0;

        while (pos < totalLen)
        {
            uint64_t cut = Roll(data + pos, static_cast<uint64_t>(totalLen - pos), params);
            if (cut == 0)
                cut = 1;

            const int64_t len = static_cast<int64_t>(cut);
            RabinHashNPush(stitched, data + pos, pos, len, bHash);
            pos += len;

            if (pos > seam)
            {
                const chunk& lastProduced = stitched.back();

                auto it = std::lower_bound(
                    cuts.begin(), cuts.end(),
                    lastProduced.start,
                    ChunkStartLess);

                if (it != cuts.end() &&
                    it->start == lastProduced.start &&
                    it->length == lastProduced.length)
                {
                    ++consecutiveMatches;
                    if (consecutiveMatches >= 2)
                        break;
                }
                else
                {
                    consecutiveMatches = 0;
                }
            }
        }

        auto eraseBegin = std::lower_bound(cuts.begin(), cuts.end(), scanFrom, ChunkStartLess);
        auto eraseEnd = std::lower_bound(cuts.begin(), cuts.end(), pos, ChunkStartLess);

        cuts.erase(eraseBegin, eraseEnd);

        auto insertIt = std::lower_bound(cuts.begin(), cuts.end(), scanFrom, ChunkStartLess);
        cuts.insert(insertIt, stitched.begin(), stitched.end());

        coveredTo = pos;
    }

    std::sort(cuts.begin(), cuts.end(), ChunkLess);

    cuts.erase(
        std::unique(cuts.begin(), cuts.end(),
            [](const chunk& a, const chunk& b)
            {
                return a.start == b.start && a.length == b.length;
            }),
        cuts.end());

    if (!cuts.empty())
    {
        tChunkVector repaired;
        repaired.reserve(cuts.size());

        int64_t expect = 0;
        size_t i = 0;

        while (expect < totalLen)
        {
            while (i < cuts.size() && cuts[i].start < expect)
                ++i;

            if (i < cuts.size() && cuts[i].start == expect && cuts[i].length > 0)
            {
                repaired.push_back(cuts[i]);
                expect += cuts[i].length;
                ++i;
            }
            else
            {
                uint64_t cut = Roll(data + expect, static_cast<uint64_t>(totalLen - expect), params);
                if (cut == 0)
                    cut = 1;

                const int64_t len = static_cast<int64_t>(cut);
                RabinHashNPush(repaired, data + expect, expect, len, bHash);
                expect += len;
            }
        }

        cuts.swap(repaired);
    }
}

inline tChunkVector SerialRabin(
    const uint8_t* data,
    int64_t totalLen,
    const RabinCDCParameters* params,
    bool bHash)
{
    tChunkVector serial;
    if (data == nullptr || params == nullptr || totalLen <= 0)
        return serial;

    RabinWarmup(params);

    int64_t pos = 0;
    while (pos < totalLen)
    {
        uint64_t cut = Roll(data + pos, static_cast<uint64_t>(totalLen - pos), params);
        if (cut == 0)
            cut = 1;

        const int64_t len = static_cast<int64_t>(cut);
        RabinHashNPush(serial, data + pos, pos, len, bHash);
        pos += len;
    }

    ValidateChunkVector(serial, totalLen);
    return serial;
}

inline tChunkVector ParallelRabin(
    const uint8_t* data,
    int64_t totalLen,
    const RabinCDCParameters* params,
    int64_t numThreads,
    bool bHash)
{
    tChunkVector emptyResult;
    if (data == nullptr || params == nullptr || totalLen <= 0)
        return emptyResult;

    RabinWarmup(params);

    if (numThreads <= 0)
        numThreads = static_cast<int64_t>(std::thread::hardware_concurrency());

    if (numThreads <= 0)
        numThreads = 1;

    const int64_t maxUsefulThreads = std::max<int64_t>(1, totalLen / std::max<int64_t>(1, params->maxSize));
    numThreads = std::min<int64_t>(numThreads, maxUsefulThreads);
    numThreads = std::max<int64_t>(1, numThreads);

    if (numThreads == 1 || totalLen <= params->maxSize * 2)
    {
        return SerialRabin(data, totalLen, params, bHash);
    }

    const int64_t segSize = (totalLen + numThreads - 1) / numThreads;

    std::vector<std::pair<int64_t, int64_t>> segments;
    segments.reserve(static_cast<size_t>(numThreads));

    for (int64_t i = 0; i < numThreads; ++i)
    {
        const int64_t start = i * segSize;
        if (start >= totalLen)
            break;

        const int64_t end = std::min<int64_t>(start + segSize, totalLen);
        segments.emplace_back(start, end);
    }

    std::vector<std::future<tChunkVector>> futures;
    futures.reserve(segments.size());

    for (const auto& seg : segments)
    {
        const int64_t segStart = seg.first;
        const int64_t segEnd = seg.second;

        futures.emplace_back(std::async(
            std::launch::async,
            [data, totalLen, params, segStart, segEnd, bHash]()
            {
                return RabinProcessSegmentWithOverlap(
                    data, totalLen, params, segStart, segEnd, bHash);
            }));
    }

    tChunkVector finalCuts;
    for (auto& f : futures)
    {
        tChunkVector segCuts = f.get();
        finalCuts.insert(finalCuts.end(), segCuts.begin(), segCuts.end());
    }

    std::sort(finalCuts.begin(), finalCuts.end(), ChunkLess);

    finalCuts.erase(
        std::unique(finalCuts.begin(), finalCuts.end(),
            [](const chunk& a, const chunk& b)
            {
                return a.start == b.start && a.length == b.length;
            }),
        finalCuts.end());

    RabinStitchBoundaries(data, totalLen, params, segments, finalCuts, bHash);

    ValidateChunkVector(finalCuts, totalLen);
    return finalCuts;
}

inline bool CompareChunkVectors(const tChunkVector& a, const tChunkVector& b)
{
    if (a.size() != b.size())
        return false;

    for (size_t i = 0; i < a.size(); ++i)
    {
        if (a[i].start != b[i].start || a[i].length != b[i].length)
            return false;
    }

    return true;
}