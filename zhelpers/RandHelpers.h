#pragma once
#include <random>
#include <chrono>
#include <mutex>
#include "DebugHelpers.h"
#include <vector>


//////////////////////////////////////////////////////////////////////////////////////////////////
// RandHelpers
// Purpose: convenience wrappers over <random>, sharing one generator across the process.
//
// Every call locks gRandGeneratorMutex, so these are safe from any thread - but that also makes
// them a contention point. Code drawing large quantities of random data in a tight loop should
// hold its own thread-local engine rather than hammering these.
//
// Ranges are inclusive of both bounds, matching std::uniform_int_distribution.
//
// Intended for test data, sampling and jitter. NOT cryptographically secure - the engine is a
// default_random_engine, and it is not seeded from a secure source.
//////////////////////////////////////////////////////////////////////////////////////////////////
namespace RAND
{
    extern std::default_random_engine    gRandGenerator;
    extern std::exponential_distribution<double> gExponentialDouble;
    extern std::mutex                    gRandGeneratorMutex;

    inline int64_t getRandI64(int64_t min, int64_t max)
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        return std::uniform_int_distribution<int64_t>(min, max)(gRandGenerator);
    }
    // A multiple of alignment somewhere in [min, max]. Handy for generating plausible file
    // offsets. Note the bounds are tightened inward to whole multiples, so a range narrower
    // than one alignment step can end up with an empty interval.
    inline int64_t getRandAligned(int64_t min, int64_t max, int64_t alignment)
    {
        int64_t alignedMin = (min + alignment - 1) / alignment;  // ceil
        int64_t alignedMax = max / alignment;                     // floor
        return RAND::getRandI64(alignedMin, alignedMax) * alignment;
    }
    inline uint64_t getRandU64(uint64_t min, uint64_t max)
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        return std::uniform_int_distribution<uint64_t>(min, max)(gRandGenerator);
    }
    inline bool getRandBool()
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        return std::bernoulli_distribution(0.5)(gRandGenerator);
    }
    inline double getRandDouble(double min, double max)
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        return std::uniform_real_distribution<double>(min, max)(gRandGenerator);
    }
    // Exponentially distributed - clusters near min with a long tail toward max. Better than a
    // uniform draw for simulating things like file sizes or inter-arrival times. Note the tail
    // is not clamped, so a result can exceed max.
    inline double getRandExpDouble(double min, double max)
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        return min + (gExponentialDouble(gRandGenerator) * (max - min));
    }

    // True 'percent' of the time, where percent is 0-100 (not 0-1).
    inline bool getRandPercent(double percent)
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        return std::uniform_real_distribution<double>(0.0, 100.0)(gRandGenerator) < percent;
    }
    
    inline std::wstring getRandString(const std::vector<std::wstring> strings)
    {
        const std::lock_guard<std::mutex> lock(gRandGeneratorMutex);
        if (strings.empty())
            return {};

        uint64_t index = std::uniform_int_distribution<uint64_t>(0, static_cast<uint64_t>(strings.size() - 1)) (gRandGenerator);
        return strings[static_cast<size_t>(index)];
    }

#define RAND_I64(min, max)              RAND::getRandI64(min, max)
#define RAND_ALIGNED(min, max, align)   RAND::getRandAligned(min, max, align)

#define RAND_U64(min, max)              RAND::getRandU64(min, max)
#define RAND_BOOL                       RAND::getRandBool()
#define RAND_DOUBLE(min, max)           RAND::getRandDouble(min, max)
#define RAND_EXP(min, max)              RAND::getRandExpDouble(min, max)
#define RAND_PERCENT(p)                 RAND::getRandPercent(p)
}