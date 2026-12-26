#pragma once

#include <cstdint>

namespace CLP
{
    enum class BinarySelectionPane
    {
        kNone,
        kHex,
        kAscii
    };

    struct BinaryCellHit
    {
        int64_t offset = -1;
        BinarySelectionPane pane = BinarySelectionPane::kNone;

        bool Valid() const { return offset >= 0 && pane != BinarySelectionPane::kNone; }
    };

    constexpr int64_t BinaryHexWidth(int64_t columns)
    {
        return columns > 0 ? 1 + columns * 3 + (columns - 1) / 4 : 0;
    }

    constexpr int64_t BinaryHexDigitX(int64_t dataStartX, int64_t column)
    {
        return dataStartX + 1 + column * 3 + column / 4;
    }

    constexpr int64_t BinaryAsciiX(int64_t dataStartX, int64_t columns, int64_t column)
    {
        return dataStartX + BinaryHexWidth(columns) + 1 + column;
    }

    inline BinaryCellHit HitTestBinaryCell(
        int64_t x,
        int64_t visibleRow,
        int64_t topVisibleRow,
        int64_t dataStartX,
        int64_t columns,
        int64_t fileSize)
    {
        if (visibleRow < 0 || topVisibleRow < 0 || columns <= 0 || fileSize <= 0)
            return {};

        const int64_t rowOffset = (topVisibleRow + visibleRow) * columns;
        if (rowOffset >= fileSize)
            return {};

        const int64_t asciiStart = BinaryAsciiX(dataStartX, columns, 0);
        if (x >= asciiStart && x < asciiStart + columns)
        {
            const int64_t column = x - asciiStart;
            const int64_t offset = rowOffset + column;
            return offset < fileSize ? BinaryCellHit{ offset, BinarySelectionPane::kAscii } : BinaryCellHit{};
        }

        for (int64_t column = 0; column < columns; ++column)
        {
            const int64_t digitX = BinaryHexDigitX(dataStartX, column);
            if (x == digitX || x == digitX + 1)
            {
                const int64_t offset = rowOffset + column;
                return offset < fileSize ? BinaryCellHit{ offset, BinarySelectionPane::kHex } : BinaryCellHit{};
            }
        }

        return {};
    }
}
