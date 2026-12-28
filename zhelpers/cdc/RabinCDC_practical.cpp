#include "RabinCDC.h"
#include <mutex>

namespace RabinImpl
{
    static constexpr uint64_t kPoly = 0x3DA3358B4DC173ull;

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
            for (uint32_t b = 0; b < 256; ++b)
            {
                uint64_t x = static_cast<uint64_t>(b);
                for (int i = 0; i < 8; ++i)
                {
                    if (x & 1)
                        x = (x >> 1) ^ kPoly;
                    else
                        x >>= 1;
                }
                modTable[b] = x;
            }
        }

        static uint64_t Advance8(uint64_t x)
        {
            for (int i = 0; i < 8; ++i)
            {
                if (x & 1)
                    x = (x >> 1) ^ kPoly;
                else
                    x >>= 1;
            }
            return x;
        }

        void EnsureWindowPrepared_NoLock(int64_t windowSize)
        {
            if (windowSize <= 0)
                windowSize = 1;

            if (windowSize <= maxPreparedWindow)
                return;

            std::vector<uint64_t> newTable(static_cast<size_t>(windowSize) * 256);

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
                for (uint32_t b = 0; b < 256; ++b)
                {
                    uint64_t x = static_cast<uint64_t>(b);
                    for (int64_t i = 0; i < w; ++i)
                        x = Advance8(x);

                    newTable[static_cast<size_t>((w - 1) * 256 + b)] = x;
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

    static uint64_t RollByte(
        uint64_t fp,
        uint8_t outByte,
        uint8_t inByte,
        const uint64_t* outTable,
        const uint64_t* modTable)
    {
        fp ^= outTable[outByte];
        fp = (fp >> 8) ^ modTable[(fp ^ inByte) & 0xFF];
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
    const uint64_t* modTable = tables.modTable;

    uint64_t fp = 0;
    uint64_t wpos = 0;

    if (windowSize <= 256)
    {
        uint8_t window[256] = {};

        for (uint64_t i = 0; i < minSize; ++i)
        {
            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable, modTable);
        }

        for (uint64_t i = minSize; i < searchLen; ++i)
        {
            if ((fp & mask) == 0)
                return i;

            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable, modTable);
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

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable, modTable);
        }

        for (uint64_t i = minSize; i < searchLen; ++i)
        {
            if ((fp & mask) == 0)
                return i;

            const uint8_t inByte = data[i];
            const uint8_t outByte = window[wpos];
            window[wpos] = inByte;
            wpos = (wpos + 1) % windowSize;

            fp = RabinImpl::RollByte(fp, outByte, inByte, outTable, modTable);
        }
    }

    return searchLen;
}