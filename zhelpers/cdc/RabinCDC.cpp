#include "RabinCDC.h"
#include <mutex>
#include <vector>
#include <algorithm>

namespace RabinImpl
{
    // A 64-bit Rabin-style polynomial used for table generation
    static constexpr uint64_t kPoly = 0x95AC9329AC4BC9B5ull;

    static uint64_t Degree(uint64_t x)
    {
        uint64_t d = 0;
        while (x >>= 1)
            ++d;
        return d;
    }

    static uint64_t ModPoly(uint64_t x, uint64_t poly)
    {
        const uint64_t polyDeg = Degree(poly);
        while (Degree(x) >= polyDeg)
        {
            const uint64_t shift = Degree(x) - polyDeg;
            x ^= (poly << shift);
        }
        return x;
    }

    // Multiply two polynomials over GF(2), reduced by poly.
    static uint64_t MulMod(uint64_t a, uint64_t b, uint64_t poly)
    {
        uint64_t result = 0;
        while (b)
        {
            if (b & 1)
                result ^= a;
            b >>= 1;
            a <<= 1;
            if (Degree(a) >= Degree(poly))
                a ^= poly;
        }
        return ModPoly(result, poly);
    }

    // Compute x^(8*n) mod poly, represented in GF(2).
    static uint64_t PowX8Mod(uint64_t n, uint64_t poly)
    {
        uint64_t result = 1;
        uint64_t base = 0x100ull; // x^8

        while (n)
        {
            if (n & 1)
                result = MulMod(result, base, poly);
            n >>= 1;
            if (n)
                base = MulMod(base, base, poly);
        }

        return result;
    }

    struct RabinTables
    {
        uint64_t modTable[256];
        std::vector<uint64_t> outTableByWindow;
        int64_t maxPreparedWindow;
        std::mutex mtx;

        RabinTables()
            : maxPreparedWindow(0)
        {
            InitModTable();
        }

        void InitModTable()
        {
            // Table for advancing fingerprint by one byte with incoming byte.
            for (uint32_t b = 0; b < 256; ++b)
            {
                uint64_t x = static_cast<uint64_t>(b);
                modTable[b] = ModPoly(x, kPoly);
            }
        }

        void EnsureWindowPrepared_NoLock(int64_t windowSize)
        {
            if (windowSize <= 0)
                windowSize = 1;

            if (windowSize <= maxPreparedWindow)
                return;

            std::vector<uint64_t> newTable(static_cast<size_t>(windowSize) * 256, 0);

            if (!outTableByWindow.empty())
            {
                for (int64_t w = 1; w <= maxPreparedWindow; ++w)
                {
                    std::copy(
                        outTableByWindow.begin() + static_cast<size_t>((w - 1) * 256),
                        outTableByWindow.begin() + static_cast<size_t>(w * 256),
                        newTable.begin() + static_cast<size_t>((w - 1) * 256));
                }
            }

            for (int64_t w = std::max<int64_t>(1, maxPreparedWindow + 1); w <= windowSize; ++w)
            {
                const uint64_t factor = PowX8Mod(static_cast<uint64_t>(w), kPoly);

                for (uint32_t b = 0; b < 256; ++b)
                {
                    // Contribution of outgoing byte after shifting by w bytes.
                    newTable[static_cast<size_t>((w - 1) * 256 + b)] =
                        MulMod(static_cast<uint64_t>(b), factor, kPoly);
                }
            }

            outTableByWindow.swap(newTable);
            maxPreparedWindow = windowSize;
        }

        const uint64_t* GetOutTableForWindow(int64_t windowSize)
        {
            std::lock_guard<std::mutex> lock(mtx);
            EnsureWindowPrepared_NoLock(windowSize);
            return &outTableByWindow[static_cast<size_t>((windowSize - 1) * 256)];
        }
    };

    static RabinTables& GetTables()
    {
        static RabinTables tables;
        return tables;
    }

    static uint64_t MakeMask(uint64_t avgSize)
    {
        if (avgSize <= 1)
            return 0;

        uint64_t bits = 0;
        uint64_t v = avgSize;
        while (v > 1)
        {
            ++bits;
            v >>= 1;
        }

        if (bits >= 64)
            return ~0ull;

        return (1ull << bits) - 1ull;
    }

    // Byte-wise Rabin rolling update: remove the outgoing byte's contribution, shift by 8 bits, add the
    // incoming byte, reduce
    static uint64_t RollByte(
        uint64_t fp,
        uint8_t outByte,
        uint8_t inByte,
        const uint64_t* outTable)
    {
        fp ^= outTable[outByte];
        fp = (fp << 8) ^ static_cast<uint64_t>(inByte);
        fp = ModPoly(fp, kPoly);
        return fp;
    }
}

void RabinSetDefaultParameters(RabinCDCParameters* parameters)
{
    if (parameters == nullptr)
        return;

    parameters->minSize = 65536;
    parameters->avgSize = 131072;
    parameters->maxSize = 262144;
    parameters->windowSize = 64;
}

void RabinWarmup(const RabinCDCParameters* params)
{
    if (params == nullptr)
        return;

    const int64_t windowSize = std::max<int64_t>(1, params->windowSize);
    RabinImpl::RabinTables& tables = RabinImpl::GetTables();
    (void)tables.GetOutTableForWindow(windowSize);
}

uint64_t Roll(const uint8_t* data, uint64_t len, const RabinCDCParameters* params)
{
    if (data == nullptr || params == nullptr || len == 0)
        return 0;

    const uint64_t minSize = static_cast<uint64_t>(std::max<int64_t>(0, params->minSize));
    const uint64_t avgSize = static_cast<uint64_t>(std::max<int64_t>(1, params->avgSize));
    const uint64_t maxSize = static_cast<uint64_t>(std::max<int64_t>(1, params->maxSize));
    const uint64_t windowSize = static_cast<uint64_t>(std::max<int64_t>(1, params->windowSize));

    if (len <= minSize)
        return len;

    const uint64_t searchLen = std::min<uint64_t>(len, maxSize);
    const uint64_t mask = RabinImpl::MakeMask(avgSize);

    RabinImpl::RabinTables& tables = RabinImpl::GetTables();
    const uint64_t* outTable = tables.GetOutTableForWindow(static_cast<int64_t>(windowSize));

    uint64_t fp = 0;
    uint64_t wpos = 0;

    if (windowSize <= 256)
    {
        uint8_t window[256] = {};

        // Prime through minSize bytes
        for (uint64_t i = 0; i < minSize; ++i)
        {
            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable);
        }

        // Traditional mask-based cut rule
        for (uint64_t i = minSize; i < searchLen; ++i)
        {
            if ((fp & mask) == 0)
                return i;

            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable);
        }
    }
    else
    {
        std::vector<uint8_t> window(static_cast<size_t>(windowSize), 0);

        for (uint64_t i = 0; i < minSize; ++i)
        {
            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable);
        }

        for (uint64_t i = minSize; i < searchLen; ++i)
        {
            if ((fp & mask) == 0)
                return i;

            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable);
        }
    }

    return searchLen;
}