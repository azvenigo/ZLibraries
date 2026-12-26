#include "zhelpers/CLI_Common.h"
#include "zhelpers/CLI_TextEdit.h"
#include "zhelpers/file/ZFile.h"
#include "BinarySelection.h"

namespace CLP
{
    typedef std::vector<uint8_t> tBytes;

    class BinaryWin : public WinInfo
    {
    public:

        enum ExitCode
        {
            kError = -1,
            kOK = 0,
            kShowText = 1,
            kPrevFile = 2,
            kNextFile = 3
        };

        BinaryWin();
        ~BinaryWin();

        ExitCode            Execute();

        void                SetVisible(bool bVisible = true);

        void                UpdateCaptions();
        bool                OnKey(int keycode, wchar_t c);
        bool                OnMouse(MOUSE_EVENT_RECORD event);
        void                Paint(tConsoleBuffer& backBuf);

        bool                SetFile(ZFile::tZFilePtr pFile);

        void                SetViewOffset(int64_t offset);
    protected:

        int64_t             FindBytes(const tBytes& bytes, int64_t direction = 1);
        void                FindNext(int64_t direction = 1);
        const uint8_t*      FindInRange(const uint8_t* pStart, const uint8_t* pEnd, const uint8_t* pPattern, int64_t patSize);
        void                StartCountAsync(const uint8_t* data, int64_t dataSize, std::vector<uint8_t> needle);
        void                CountSequence(const uint8_t* data, int64_t dataSize, const std::vector<uint8_t>& needle);

        BinaryCellHit       HitTestByte(const Point& pt) const;
        int64_t             DataStartXForVisibleRow(int64_t visibleRow) const;
        bool                HasByteSelection() const;
        void                ClearByteSelection();
        void                ApplyByteSelectionHighlight();
        std::wstring        GetSelectedByteText(BinarySelectionPane pane);

        void                Update();
        bool                UpdateFromConsoleSize(bool bForce = false);
        bool                ShowColumnSelectionListbox();


        void                DrawToScreen();

        void                UpdateFind(bool bForce = false);

        void                UpdateColumnCount(bool bForce = false);



        bool                bQuit = false;
        int64_t             drawColumns = 16;

        bool                bShowLineNumbers = true;
        int64_t             renderedTopVisibleLine = -1;
        bool                highlight = false;

        ZFile::tZFilePtr    mpFile;

        std::wstring        sCurFindBytes;  // text entered hex or decimal bytes

        int64_t             curFindOffset;

        int64_t                 mSelectionAnchor = -1;
        int64_t                 mSelectionEnd = -1;
        BinarySelectionPane     mSelectionPane = BinarySelectionPane::kNone;

        // count matches
        std::thread             mWorker;
        std::atomic<int64_t>    mCountResult;
        std::atomic<bool>       mCountDone;
        std::atomic<bool>       mCounting;

        WinTextEdit findBytesEntryWin;
        WinListbox  columnSelectionWin;
    };
};
