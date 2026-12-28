#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <future>
#include <thread>
#include <vector>
#include "fastcdc.h"    // for chunk / tChunkVector / SHA::ComputeHash

struct GoogleCDCParameters
{
    int64_t minSize;
    int64_t avgSize;
    int64_t maxSize;
};

void GoogleSetDefaultParameters(GoogleCDCParameters* parameters);

// Returns the next chunk length starting at data[0], limited by len and params.
uint64_t GoogleSubdivide(const uint8_t* data, uint64_t len, const GoogleCDCParameters* params);

inline void GoogleHashNPush(tChunkVector& vec, const uint8_t* data, int64_t start, int64_t len, bool bHash)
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

inline bool GoogleChunkStartLess(const chunk& c, int64_t v)
{
    return c.start < v;
}

inline bool GoogleChunkLess(const chunk& a, const chunk& b)
{
    return a.start < b.start;
}

inline tChunkVector::iterator GoogleFindChunkBeforeOrAt(tChunkVector& cuts, int64_t pos)
{
    if (cuts.empty())
        return cuts.end();

    auto it = std::lower_bound(cuts.begin(), cuts.end(), pos, GoogleChunkStartLess);

    if (it == cuts.end())
        return std::prev(cuts.end());

    if (it->start == pos)
        return it;

    if (it == cuts.begin())
        return it;

    return std::prev(it);
}

inline tChunkVector::const_iterator GoogleFindChunkBeforeOrAt(const tChunkVector& cuts, int64_t pos)
{
    if (cuts.empty())
        return cuts.end();

    auto it = std::lower_bound(cuts.begin(), cuts.end(), pos, GoogleChunkStartLess);

    if (it == cuts.end())
        return std::prev(cuts.end());

    if (it->start == pos)
        return it;

    if (it == cuts.begin())
        return it;

    return std::prev(it);
}

inline void ValidateGoogleChunkVector(const tChunkVector& cuts, int64_t totalLen)
{
#ifndef NDEBUG
    if (cuts.empty())
        return;

    assert(std::is_sorted(cuts.begin(), cuts.end(), GoogleChunkLess));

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

inline tChunkVector GoogleProcessSegmentWithOverlap(
    const uint8_t* data,
    int64_t totalLen,
    const GoogleCDCParameters* params,
    int64_t segStart,
    int64_t segEnd,
    bool bHash)
{
    // Gear CDC has no rolling window to warm up, but segments still overlap so that local segment ends
    // don't force artificial boundaries
    const int64_t leftOverlap = params->maxSize;
    const int64_t rightOverlap = params->maxSize;

    const int64_t workerStart = std::max<int64_t>(0, segStart - leftOverlap);
    const int64_t workerEnd = std::min<int64_t>(totalLen, segEnd + rightOverlap);

    tChunkVector out;
    int64_t pos = workerStart;

    while (pos < workerEnd)
    {
        uint64_t cut = GoogleSubdivide(data + pos, static_cast<uint64_t>(workerEnd - pos), params);
        if (cut == 0)
            cut = 1;

        const int64_t len = static_cast<int64_t>(cut);
        const int64_t nextPos = pos + len;

        if (pos >= segStart && pos < segEnd)
        {
            GoogleHashNPush(out, data + pos, pos, len, bHash);
        }

        pos = nextPos;
    }

    return out;
}

inline void GoogleStitchBoundaries(
    const uint8_t* data,
    int64_t totalLen,
    const GoogleCDCParameters* params,
    const std::vector<std::pair<int64_t, int64_t>>& segments,
    tChunkVector& cuts,
    bool bHash)
{
    if (cuts.empty())
        return;

    std::sort(cuts.begin(), cuts.end(), GoogleChunkLess);

    const int64_t stitchBack = params->maxSize;
    int64_t coveredTo = 0;

    for (size_t s = 1; s < segments.size(); ++s)
    {
        const int64_t seam = segments[s].first;
        if (seam <= coveredTo)
            continue;

        const int64_t anchorSearchPos = std::max<int64_t>(0, seam - stitchBack);
        auto anchorIt = GoogleFindChunkBeforeOrAt(cuts, anchorSearchPos);
        if (anchorIt == cuts.end())
            continue;

        const int64_t scanFrom = anchorIt->start;

        tChunkVector stitched;
        int64_t pos = scanFrom;
        int consecutiveMatches = 0;

        while (pos < totalLen)
        {
            uint64_t cut = GoogleSubdivide(data + pos, static_cast<uint64_t>(totalLen - pos), params);
            if (cut == 0)
                cut = 1;

            const int64_t len = static_cast<int64_t>(cut);
            GoogleHashNPush(stitched, data + pos, pos, len, bHash);
            pos += len;

            if (pos > seam)
            {
                const chunk& lastProduced = stitched.back();

                auto it = std::lower_bound(
                    cuts.begin(), cuts.end(),
                    lastProduced.start,
                    GoogleChunkStartLess);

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

        auto eraseBegin = std::lower_bound(cuts.begin(), cuts.end(), scanFrom, GoogleChunkStartLess);
        auto eraseEnd = std::lower_bound(cuts.begin(), cuts.end(), pos, GoogleChunkStartLess);

        cuts.erase(eraseBegin, eraseEnd);

        auto insertIt = std::lower_bound(cuts.begin(), cuts.end(), scanFrom, GoogleChunkStartLess);
        cuts.insert(insertIt, stitched.begin(), stitched.end());

        coveredTo = pos;
    }

    std::sort(cuts.begin(), cuts.end(), GoogleChunkLess);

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
                uint64_t cut = GoogleSubdivide(data + expect, static_cast<uint64_t>(totalLen - expect), params);
                if (cut == 0)
                    cut = 1;

                const int64_t len = static_cast<int64_t>(cut);
                GoogleHashNPush(repaired, data + expect, expect, len, bHash);
                expect += len;
            }
        }

        cuts.swap(repaired);
    }
}

inline tChunkVector SerialGoogleCDC(
    const uint8_t* data,
    int64_t totalLen,
    const GoogleCDCParameters* params,
    bool bHash)
{
    tChunkVector serial;
    if (data == nullptr || params == nullptr || totalLen <= 0)
        return serial;

    int64_t pos = 0;
    while (pos < totalLen)
    {
        uint64_t cut = GoogleSubdivide(data + pos, static_cast<uint64_t>(totalLen - pos), params);
        if (cut == 0)
            cut = 1;

        const int64_t len = static_cast<int64_t>(cut);
        GoogleHashNPush(serial, data + pos, pos, len, bHash);
        pos += len;
    }

    ValidateGoogleChunkVector(serial, totalLen);
    return serial;
}

inline tChunkVector ParallelGoogleCDC(
    const uint8_t* data,
    int64_t totalLen,
    const GoogleCDCParameters* params,
    int64_t numThreads,
    bool bHash)
{
    tChunkVector emptyResult;
    if (data == nullptr || params == nullptr || totalLen <= 0)
        return emptyResult;

    if (numThreads <= 0)
        numThreads = static_cast<int64_t>(std::thread::hardware_concurrency());

    if (numThreads <= 0)
        numThreads = 1;

    const int64_t maxUsefulThreads = std::max<int64_t>(1, totalLen / std::max<int64_t>(1, params->maxSize));
    numThreads = std::min<int64_t>(numThreads, maxUsefulThreads);
    numThreads = std::max<int64_t>(1, numThreads);

    if (numThreads == 1 || totalLen <= params->maxSize * 2)
    {
        return SerialGoogleCDC(data, totalLen, params, bHash);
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
                return GoogleProcessSegmentWithOverlap(
                    data, totalLen, params, segStart, segEnd, bHash);
            }));
    }

    tChunkVector finalCuts;
    for (auto& f : futures)
    {
        tChunkVector segCuts = f.get();
        finalCuts.insert(finalCuts.end(), segCuts.begin(), segCuts.end());
    }

    std::sort(finalCuts.begin(), finalCuts.end(), GoogleChunkLess);

    finalCuts.erase(
        std::unique(finalCuts.begin(), finalCuts.end(),
            [](const chunk& a, const chunk& b)
            {
                return a.start == b.start && a.length == b.length;
            }),
        finalCuts.end());

    GoogleStitchBoundaries(data, totalLen, params, segments, finalCuts, bHash);

    ValidateGoogleChunkVector(finalCuts, totalLen);
    return finalCuts;
}

inline bool CompareGoogleChunkVectors(const tChunkVector& a, const tChunkVector& b)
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