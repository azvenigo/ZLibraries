#include "zhelpers/CLI_Common.h"
#include "zhelpers/CLI_TextEdit.h"
#include "zhelpers/file/ZFile.h"

namespace CLP
{
    typedef std::pair<int64_t, std::wstring> tRowPair;
    typedef std::list<tRowPair> tRowPairList;

    class ReaderWin : public WinInfo
    {
    public:

        enum ExitCode
        {
            kError = -1,
            kOK = 0,
            kShowHex = 1,
            kPrevFile = 2,
            kNextFile = 3
        };

        // How the bytes of the file are read as text
        enum Encoding
        {
            k8Bit,
            kUtf16LE,
            kUtf16BE
        };


        ReaderWin() : WinInfo() {}

        ExitCode        Execute();

        void            SetVisible(bool bVisible = true);

        void            UpdateCaptions();
        bool            OnKey(int keycode, wchar_t c);
        bool            OnMouse(MOUSE_EVENT_RECORD event);
        void            Paint(tConsoleBuffer& backBuf);

        bool            SetFile(ZFile::tZFileRAMBasePtr pFile, bool bPiped = false);
        void            SetEncoding(Encoding encoding) { mEncoding = encoding; }    // before SetFile

        void            SetFilter(std::wstring filter) { sCurFilterText = filter; mbWindowInvalid = true; }

    protected:

        Point           FindText(const std::wstring& sText, int direction = 1);

        bool            bCTRL_S_Hooked = false;
        void            Update();
        bool            UpdateFromConsoleSize();
        tRowPairList    ComputeLines();
        int64_t         CalculateWordsThatFitInWidth(int64_t nLineWidth, const wchar_t* pChars, int64_t nNumChars) const;
        virtual Rect    GetTextOuputRect(std::wstring text);

        void            DrawToScreen();

        void            UpdateFind(bool bForce = false);
        void            UpdateFiltered(bool bForce = false);
        int64_t         GetFilteredCount();


        bool            bQuit = false;
        bool            bShowLineNumbers = true;
        int64_t         viewTopLine = -1;
        bool            highlight = true;
        void            HookCTRL_S(bool bHook = true);

        ZFile::tZFileRAMBasePtr    mpFile;
        bool        is_piped = false;
        Encoding    mEncoding = k8Bit;

        std::wstring sCurFindText;
        int64_t      nCurFindCount; // number of instances of search text

        std::wstring sCurFilterText;
        tRowPairList rows;
        tRowPairList filteredRows;

        Point cursorColRow;

        WinTextEdit findTextEntryWin;
        WinTextEdit filterTextEntryWin;
    };
};