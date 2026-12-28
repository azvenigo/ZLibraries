#pragma once
#include "CLI_Common.h"
#include "CLI_WinElements.h"

namespace CLP
{
#ifdef ENABLE_CLE
    class WinTextEdit : public WinBase
    {
        struct undoEntry
        {
            undoEntry(const std::wstring& _text = {}, int64_t _cursorindex = -1, IndexSelection _selection = {}) :
                text(_text), cursorindex(_cursorindex), selection(_selection) {}

            std::wstring     text;
            int64_t         cursorindex = -1;
            IndexSelection  selection;
        };
        typedef std::list<undoEntry> tUndoEntryList;

    public:
        WinTextEdit() : bMultiline(false) {}
        ~WinTextEdit();

        void SetText(const std::wstring& text);

        virtual void SetVisible(bool bVisible = true);

        void Paint(tConsoleBuffer& backBuf);

        std::wstring GetText() { return mText; }

        void FindNextBreak(int nDir);
        void UpdateCursorPos(Point localPos);
        void RefreshCursorPos() { UpdateCursorPos(mLocalCursorPos); }   // re-places the console cursor after a repaint
        void UpdateFirstVisibleOffset();

        bool IsTextSelected() { return mTextSelection.Valid() && mTextSelection.start != mTextSelection.end; }

        void SetArea(const Rect& r);

        virtual bool OnKey(int keycode, wchar_t c);
        virtual bool OnMouse(MOUSE_EVENT_RECORD event);


        void HandlePaste(std::wstring text);


        void UpdateSelection();
        void DeleteSelection();
        void ClearSelection();
        std::wstring GetSelectedText();

        void AddUndoEntry();
        void Undo();

        tUndoEntryList mUndoEntryList;

        bool    bMultiline;
    protected:

        virtual int64_t CoordToIndex(Point coord);
        virtual Point   IndexToCoord(int64_t i);

        virtual Point   LocalCursorToGlobal(Point cursor);


        std::wstring     mText;
        Rect             mTextArea;
        IndexSelection mTextSelection;

        Point mLocalCursorPos;
        int64_t firstVisibleOffset = 0;


    };
#endif // ENABLE_CLE
};  // namespace CLP

