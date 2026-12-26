#pragma once
#include "zhelpers/CLI_Common.h"
#include "zhelpers/CLI_TextEdit.h"
#include "zhelpers/file/ZFile.h"

namespace CLP
{
    class DiffWin : public WinInfo
    {
    public:
        enum ExitCode { kError = -1, kOK = 0 };

        DiffWin() : WinInfo() {}

        ExitCode    Execute();
        bool        SetFiles(ZFile::tZFilePtr pFileLeft, ZFile::tZFilePtr pFileRight);

        void        UpdateCaptions();
        bool        OnKey(int keycode, wchar_t c);
        bool        OnMouse(MOUSE_EVENT_RECORD event);
        void        Paint(tConsoleBuffer& backBuf);

    protected:
        enum class DiffType { kEqual, kLeftOnly, kRightOnly, kChanged };

        struct AlignedRow
        {
            DiffType        type         = DiffType::kEqual;
            int64_t         leftLineNum  = -1;    // 1-based line num or byte offset; -1 = padding
            int64_t         rightLineNum = -1;
            std::wstring    leftText;
            std::wstring    rightText;
        };

        // Binary diff result as byte ranges, independent of bytes-per-row
        struct BinSegment
        {
            bool            bEqual = false;
            int64_t         lStart = 0, lEnd = 0;
            int64_t         rStart = 0, rEnd = 0;
        };

        void        ComputeTextDiff();
        void        ComputeBinaryDiff();
        void        AddBinSegment(bool bEqual, int64_t lS, int64_t lE, int64_t rS, int64_t rE);
        void        DiffRange(int64_t lS, int64_t lE, int64_t rS, int64_t rE, int level);   // trims, then DiffCore
        void        DiffCore(int64_t lS, int64_t lE, int64_t rS, int64_t rE, int level);
        bool        DiffChunks(int64_t lS, int64_t lE, int64_t rS, int64_t rE, int level);
        void        LayoutBinaryRows();         // row index over mBinSegments at mDrawCols (rows are built on demand)

        // Row access for both modes: text rows are stored, binary rows are formatted when asked for
        int64_t     RowCount() const;
        AlignedRow  GetRow(int64_t row) const;
        DiffType    RangeType(int64_t r0, int64_t r1) const;   // most significant diff type in [r0, r1)

        std::wstring ColorBinText(const AlignedRow& ar, int64_t row, bool bLeft, const std::wstring& baseBg) const;
        void        FitBinaryColsToWidth();     // picks mDrawCols for the pane width, relayouts if changed
        int64_t     GutterWidth() const { return mbTextMode ? 5 : 10; }   // line num, or "0x%08x" offset
        void        DrawToScreen();
        void        Update();
        bool        UpdateFromConsoleSize(bool bForce = false);
        void        NavigateDiff(int64_t direction);
        void        PaintFileMap(int64_t mapL, int64_t mapR, int64_t mapT, int64_t mapB);
        int64_t     PaneWidth() const;

        ZFile::tZFilePtr            mpFileLeft;
        ZFile::tZFilePtr            mpFileRight;

        std::vector<AlignedRow>     mAlignedRows;   // text mode only
        std::vector<int64_t>        mDiffStarts;    // row indices where diff blocks begin
        int64_t                     mCurDiff    = -1;
        int64_t                     mRenderedTopVisibleRow = -1;   // detects scrolls made outside OnKey/OnMouse (e.g. thumb drag)

        bool                        mbTextMode  = true;
        int64_t                     mDrawCols   = 8;    // bytes per row in binary mode; fit to pane width
        std::vector<BinSegment>     mBinSegments;
        std::vector<int64_t>        mSegFirstRow;   // first row of each segment, plus total row count at the end
        const uint8_t*              mBufL       = nullptr;   // mapped file buffers (binary mode)
        const uint8_t*              mBufR       = nullptr;
        int64_t                     mSelRow     = -1;   // binary mode: selected byte, shown on both sides
        int64_t                     mSelCol     = -1;

        int64_t                     mEqualCount     = 0;
        int64_t                     mChangedCount   = 0;
        int64_t                     mLeftOnlyCount  = 0;
        int64_t                     mRightOnlyCount = 0;
    };
}
