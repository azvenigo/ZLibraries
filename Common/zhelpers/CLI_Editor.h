#pragma once

#ifdef ENABLE_CLE

#include <string>
#include "CLI_Parser.h"
#include "CLI_Common.h"
#include "CLI_TextEdit.h"
#include <list>
#include <functional>
#include <memory>
#include <chrono>
#include "ZPath.h"
#include <assert.h>

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#endif

namespace CLP
{
    class RawEntryWin : public WinTextEdit
    {
    public:
        RawEntryWin() 
        {
            bMultiline = true;
        }
        bool OnKey(int keycode, wchar_t c);
        virtual bool OnMouse(MOUSE_EVENT_RECORD event);
        void Paint(tConsoleBuffer& backBuf);
        friend class CLI_Editor;
        bool GetParameterUnderIndex(int64_t index, int64_t& outStart, int64_t& outEnd, std::wstring& outParam, ParamDesc** ppPD = nullptr);
        // TAB: the list of what the parameter under the cursor could be, or the folder list for a path.
        // With bRefresh, the list already open follows the line being typed, and false means the
        // cursor is no longer on anything it has a list for.
        bool HandleParamContext(bool bRefresh = false);

        // While the list TAB opened is up, typing still edits the line, TAB fills in the entry
        // highlighted and ESC puts the selection back as it was before TAB.
        bool OnContextKey(int keycode, wchar_t c);
        void RefreshContext();      // that list follows the line after an edit, closing when there's nothing to list

        // the whole line replaced, with the cursor after the part that changed rather than at the end
        void ReplaceText(const std::wstring& sText);

        // [start, end) of the line replaced, undoably, with the cursor after what went in
        void ReplaceRange(int64_t start, int64_t end, const std::wstring& sText);

        bool            mbContextPopup = false;     // the list showing is the one TAB opened from the line
        IndexSelection  mSelectionBeforeContext;
    protected:
        virtual Point IndexToCoord(int64_t i);
        virtual int64_t CoordToIndex(Point coord);

        // Advance a layout cursor past one character. Paint(), IndexToCoord() and
        // CoordToIndex() all lay text out through this so they cannot drift apart:
        // '\n' breaks the row and occupies no cell, and a line reaching the right
        // edge of the window wraps onto the next row.
        void AdvanceLayout(wchar_t c, int64_t& col, int64_t& row);

        // Starting column of the first row (the visible ">appname" prompt).
        int64_t PromptWidth();
    };



    // The parameters of the command as a form: each documented one shows what the command line
    // gives it, or its default dimmed when the line doesn't. Clicking a row edits that value, and
    // the edit is written back into the command line, which stays the one source of truth.
    // Descriptions aren't listed here; the tooltip over the line explains the one being typed,
    // and its row here is tinted to match.
    class ParamListWin : public WinAnsiColor
    {
    public:
        void Paint(tConsoleBuffer& backBuf);

        virtual bool OnKey(int keycode, wchar_t c);
        virtual bool OnMouse(MOUSE_EVENT_RECORD event);

        void ClearHover();
        int64_t HoverRow() const { return mHoverRow; }

        int64_t mValueColL = 0;     // window local left edge and width of the value column as last painted
        int64_t mValueColW = 0;

    protected:
        int64_t mHoverRow = -1;     // form row under the mouse
        int64_t mScrollRow = 0;     // first form row shown
        int64_t mCommandsScroll = 0;    // lines of the commands list scrolled off the top, with nothing entered yet
        int64_t mLastFocusRow = -1; // scrolled into view when focus moves to it from the line
    };

    // Single line edit opened over a form row for a value that isn't from a fixed set
    class FieldEditWin : public WinTextEdit
    {
    public:
        friend class CLI_Editor;
        bool OnKey(int keycode, wchar_t c);
        virtual bool OnMouse(MOUSE_EVENT_RECORD event);     // right click pastes
    };

    // A key drawn as a keycap followed by what it does. Lit marks the key that matters for what's
    // being edited; dim ones don't do anything right now (a popup has the keyboard).
    struct KeyChip
    {
        enum State { kNormal, kLit, kDim };

        std::wstring    key;
        std::wstring    label;
        int             keycode = 0;
        State           state = kNormal;
        Rect            hitArea = {};       // window local, as last painted
    };

    // The row along the top: the app and command on the left, the keys that work anywhere on the right
    class KeyBarWin : public WinBase
    {
    public:
        void Paint(tConsoleBuffer& backBuf);
        virtual bool OnMouse(MOUSE_EVENT_RECORD event);

        std::wstring            msLeft;     // ANSI
        std::vector<KeyChip>    mChips;
    };

    // Sits over the line just above the token being typed, its arrow pointing down at it: what
    // that field is, and what TAB can fill in from what's typed so far (the one TAB last filled
    // in highlighted). A click on one of those picks it. With none to choose from it's a note, which
    // takes no keys or clicks and has a dotted outline, with a brace over the parameter.
    class TooltipWin : public WinBase
    {
    public:
        void Paint(tConsoleBuffer& backBuf);
        virtual bool OnMouse(MOUSE_EVENT_RECORD event);

        struct Entry
        {
            std::wstring    sName;
            std::wstring    sDesc;
            int64_t         candidate = -1;     // which completion a click fills in; -1 for the "more" row
        };

        std::wstring            msCaption;  // on the top edge, as the popups have, when it's a list
        std::wstring            msTitle;    // ANSI; none for a list of names, which the caption covers
        std::vector<std::pair<std::wstring, ZAttrib>> mLines;  // wrapped to fit already
        std::vector<Entry>      mEntries;
        int64_t                 mCurrent = -1;  // the entry highlighted, which ENTER takes
        bool                    mbNote = false;
        int64_t                 mBraceL = 0;    // the note's brace, screen columns, in the row below it
        int64_t                 mBraceR = 0;
        ZAttrib                 mState;         // the note's outline and brace: whether what it's about is good

    protected:
        void PaintNote(tConsoleBuffer& backBuf);

    public:
        std::wstring            msHint;     // on the bottom edge, right
        int64_t                 mArrowX = 1;    // window local column of the arrow on the bottom edge
        int64_t                 mEntriesTop = 0;    // window local row of the first entry, as last painted
        int64_t                 mLitStart = -1;     // the token on the line it's about, left undimmed along with it;
        int64_t                 mLitEnd = -1;       // -1 when it's only a hint about what comes next, which dims nothing
    };

    struct Completion;      // what TAB can fill in at the cursor (CLI_Editor.cpp)

    // The popup list. A list the parameter form opens also gets a row along its bottom to type
    // into, which highlights the entry typed, else the first starting with it, else containing it.
    // Keys there: typing edits it, UP/DOWN move through the list, TAB or ENTER takes the entry
    // highlighted, ESC cancels.
    class ChoiceListWin : public WinListbox
    {
    public:
        void            EnableEntry(bool bEnable);  // before SetEntries, which sizes the window for it
        bool            HasEntry() const { return mbEntry; }
        virtual bool    OnKey(int keycode, wchar_t c);
        virtual bool    OnMouse(MOUSE_EVENT_RECORD event);
        virtual void    Paint(tConsoleBuffer& backBuf);
        virtual void    SizeWindowToEntries();
        virtual void    GetInnerArea(Rect& r) const;   // the list's rows, above the entry
        void            Paste(const std::wstring& sText);
        void            RefreshCursorPos() { mEntry.RefreshCursorPos(); }

    protected:
        void            OnEntryChanged();

        bool            mbEntry = false;
        WinTextEdit     mEntry;
    };

    // Picker for previously run command lines
    class HistoryWin : public WinListbox
    {
    public:
        HistoryWin();
        virtual bool OnKey(int keycode, wchar_t c);
        virtual std::wstring GetSelection();


        bool UpdateEntries(std::wstring selectionSearch = {}, int64_t anchor_l = -1, int64_t anchor_b = -1);
    };

    // Picker for a path parameter. It keeps one size while moving through folders rather than
    // fitting each folder's contents, with the drives (or / and home) down the left and the
    // folder's contents on the right. Below them a row says what ENTER will do, and the bottom
    // row is the path itself, which has the keyboard.
    //
    // The list follows the path as it's typed or pasted: it shows the folder the path names, with
    // the first entry starting with the rest selected and the ones that don't dimmed.
    // Keys: typing edits the path, UP/DOWN (and PGUP/PGDN) move through the list, putting the
    // entry into the path, TAB completes the name being typed and cycles through the others it
    // could be (SHIFT+TAB backwards) but never opens a folder, CTRL+BACKSPACE goes up a folder.
    // ENTER opens a folder named in the path, and chooses the folder being shown (the path ends
    // in a separator), a file, or a new name; CTRL+ENTER chooses a named folder without opening it.
    // Mouse: a click selects, a double click opens a folder or chooses a file, a click on a drive opens it.
    class FolderList : public WinBase
    {
    public:
        // origin_l is where it opens, origin_b is unused since it sits above the command line.
        // A name only partly typed stays as typed with its first match selected; bComplete fills that
        // in, as TAB does, so the next TAB goes on through the rest.
        // _bNew lets a path that doesn't exist yet be chosen, for something about to be written.
        bool            Scan(ZPath path, int64_t origin_l, int64_t origin_b, bool _bFiles = true, bool _bFolders = true, bool _bNew = false, bool bComplete = false);
        std::wstring    FindClosestParentPath(std::wstring sPath);    // given a path that may not exist, the nearest parent that does
        virtual bool    OnKey(int keycode, wchar_t c);
        virtual bool    OnMouse(MOUSE_EVENT_RECORD event);
        void            Paint(tConsoleBuffer& backBuf);
        virtual void    SetTopLineVisible(int64_t _topLine);   // scrolls the folder pane
        void            ClearHover();
        void            Paste(const std::wstring& sText);       // CTRL+V and SHIFT+INSERT, which arrive as hotkeys
        void            RefreshCursorPos() { mEntry.RefreshCursorPos(); }
        bool            Scanning() const { return mpScan != nullptr; }
        void            UpdateScan();           // takes in a listing once its thread is done; called every pass of the editor's loop

        // takes the chosen path in place of the command line; Scan() clears it
        std::function<void(const std::wstring&)> mOnChoose;
        std::wstring    msLabel;                // what the path is for, drawn ahead of it; Scan() sets it to "Path"

        static int64_t  BottomEdge();           // the row below the list, which popups lining up with it share

    protected:
        struct Entry
        {
            std::wstring    name;               // without a trailing separator
            bool            bFolder = false;
            bool            bParent = false;    // ".."
            int64_t         size = -1;          // files only
        };

        struct Place
        {
            std::wstring    label;
            std::filesystem::path path;
        };

        // what the path typed so far names
        struct Target
        {
            std::filesystem::path   folder;         // the folder it's in, or the nearest one that exists
            std::wstring            sFolderText;    // the path up to and including its last separator, as typed
            std::wstring            sName;          // the rest, empty when the path is a folder ending in a separator
            std::filesystem::path   full;           // the whole path, absolute
            bool                    bFolderExists = true;
            bool                    bIsFolder = false;  // the whole path is an existing folder
            bool                    bIsFile = false;    // ...or an existing file
        };

        // A folder is listed on a thread of its own, so one holding tens of thousands of entries (or
        // on a slow share) shows "Scanning..." rather than a frozen screen. Most are done within
        // OpenFolder's short wait and show at once.
        struct ScanJob;
        static void     ListFolder(std::shared_ptr<ScanJob> pJob);     // runs on the scan's thread
        void            ApplyScan();                                    // the finished listing into mEntries

        void            Layout();
        void            OpenFolder(const std::filesystem::path& path);
        void            ShowFolder(const std::filesystem::path& path, const std::wstring& sSelectName = {});    // opens it and puts it in the path
        void            GoUp();
        // What ENTER does with the path typed, worked out in one place so the key, the row saying
        // what it will do and the caption button can't disagree. bChooseNow is CTRL+ENTER.
        struct EnterPlan
        {
            enum Action { kNone, kUp, kOpen, kChoose } action = kNone;
            std::filesystem::path   path;
            bool                    bFolder = false;
            bool                    bNew = false;
            std::wstring            sWhyNot;        // for kNone
        };
        EnterPlan       PlanEnter(bool bChooseNow);

        void            Activate();                     // a double click on an entry: a folder opens, a file is chosen
        void            Enter(bool bChooseNow);         // ENTER, or CTRL+ENTER to choose a folder rather than open it
        void            Choose(const std::wstring& sPath, bool bFolder);
        void            Close();
        void            MoveSelection(int64_t delta);
        void            Complete(bool bBackwards);      // TAB
        void            EnsureSelectionVisible();
        void            UpdateCaptions();
        std::wstring    PreviewText();
        int64_t         CurrentPlace() const;      // the place holding the folder shown, -1 if none
        int64_t         DrivePaneWidth() const;    // including its separator column
        int64_t         FolderRows() const;
        bool            HitTest(Point local, bool& bPlace, int64_t& index) const;

        Target          ParseEntry();
        bool            Matches(const Entry& entry, const std::wstring& sPrefix) const;
        void            SetEntryText(const std::wstring& sText);   // replaces the path, cursor at its end, without following it
        void            OnEntryChanged();                           // the list follows the path
        void            SelectFromEntry(const Target& target);      // selects what the name being typed names
        void            SelectionToEntry();                         // the path takes the selected entry's name

        std::filesystem::path   mPath;
        std::vector<Entry>      mEntries;
        std::vector<Place>      mPlaces;
        std::wstring            msError;                // the folder couldn't be listed
        std::shared_ptr<ScanJob> mpScan;                // the listing still going, null once it's in mEntries
        size_t                  mnScanShown = 0;        // how many entries "Scanning..." last showed
        std::chrono::steady_clock::time_point mScanShownTime;
        int64_t                 mSelection = 0;         // -1 when nothing matches the name being typed
        int64_t                 mHoverRow = -1;
        bool                    mbHoverPlace = false;
        int64_t                 mAnchorL = 0;
        bool                    mbFilesSelectable = true;
        bool                    mbFoldersSelectable = true;
        bool                    mbNewSelectable = false;

        WinTextEdit             mEntry;                 // the path, drawn into the bottom row
        std::wstring            msMatch;                // the name being typed, which entries not starting with are dimmed
        bool                    mbCycling = false;      // TAB is going through the entries starting with msMatch
    };

    class CLI_Editor
    {
    public:
        friend class ParamListWin;
        friend class RawEntryWin;
        friend class KeyBarWin;
        friend class TooltipWin;
        CLI_Editor();

        Response        Edit(int argc, wchar_t* argv[], std::wstring& outEditedCommandLine);
        Response        Edit(const std::wstring& sCommandLine, std::wstring& outEditedCommandLine);

        void            SetConfiguredCLP(CLI_Parser* pCLP);

        void            DismissList();      // something was picked, so the tooltip stays down until that token is edited


    private:
        bool            OnKey(int keycode, wchar_t c);
        bool            OnMouse(MOUSE_EVENT_RECORD event);

        std::wstring    GetMode();      // first positional entry
        tEnteredParams  GetPositionalEntries();
        tEnteredParams  GetNamedEntries();

        bool            UpdateFromConsoleSize(bool bForce = false);
        void            DrawToScreen();
        void            ShowHelp();


        void            UpdateParams();        // parse mText and break into parameter fields
        void            ParseLine();           // reparses the command line now, for an edit whose follow-on needs the new entries

        // Applies whatever the history picker and the name prompt have been asked to do. Kept out
        // of OnKey so that a caption button click takes effect on the same frame a keypress would.
        void            UpdateModalWindows();

        std::wstring    mLastParsedText;

        // The parameter form
        void            BuildFormRows();                        // a row for every documented parameter of the command, plus anything unrecognized on the line
        void            OnFormClick(size_t row);                // opens the popup, folder list or field edit for that row, or toggles a bool
        void            ApplyFormValue(const std::wstring& sValue, bool bTyped = false);  // writes the value being edited into the command line
        void            CloseFormEdit();
        void            OpenChoicePopup(const std::wstring& sCaption, const tWStringList& choices, const std::wstring& sCurrent, int64_t x, int64_t y);
        void            OpenFieldEdit(const std::wstring& sCaption, const std::wstring& sValue, int64_t x, int64_t y, bool bWide);
        static std::wstring ParamName(const ParamDesc* pDesc);     // "SOURCE", or "-port:" for a named one
        void            OpenPathPicker(const std::wstring& sLabel, const std::wstring& sCurrent, int64_t x, bool bFiles, bool bFolders, bool bNew, std::function<void(const std::wstring&)> onChoose);

        // The parser's own "--" flags, offered from a context menu since they apply to any command. TAB
        // on a "--" being typed opens it too, passing that token so choosing a flag completes it.
        void            ShowCLPMenu(int64_t x, int64_t y, const std::wstring& sTyped = {}, int64_t typedStart = -1);
        void            EditCLPSetting(const std::wstring& sFlag, int64_t x, int64_t y);

        // F3: the editor's own settings, the theme and whether the tooltip pops up on its own
        void            ShowConfig(const std::wstring& sSelect = L"Theme");
        void            ShowThemes();           // the theme list, which previews each theme as the selection moves onto it
        void            ApplyTheme(const std::wstring& sName);
        void            ApplyColors();          // the windows take their colors from the current scheme

        // F4 browses for a json file to load onto the line, F5 asks where to save the line's settings. Neither runs the line.
        void            OpenConfigLoad();
        void            OpenConfigSave();
        std::wstring    ConfigStartPath();
        void            RunConfigFile(const std::wstring& sPath, bool bSave);


        // What's in focus: its form row highlighted and its token on the line tinted
        void            ComputeFocus();
        void            Layout();
        void            UpdateKeyBar();
        bool            LineIsMissingSomething();   // ENTER stays put when it is
        int             GetLineState(std::wstring& sWhy);   // a LineState, and if it won't run, what's in the way
        static std::wstring TypeSummary(const ParamDesc* pDesc);   // "path · must exist", "one of 3", ...

        // TAB completes in place: a "-" name, a "--" flag, the command or a value from a fixed set.
        // Several candidates fill in as far as they agree, then TAB goes through them (SHIFT+TAB
        // back). The tooltip over the token says what it is and lists them.
        bool            ReadCompletion(Completion& c);
        bool            CompleteAtCursor(bool bBackwards, bool bStep = false);  // false for what TAB does otherwise (paths, %vars%); bStep goes straight to the next candidate, as UP/DOWN do
        void            ClickCandidate(int64_t candidate);
        void            AcceptCandidate();      // ENTER while the tooltip lists candidates
        void            BuildTooltip();

        // Processing of registered CLP
        tWStringList    GetCLPModes();
        tWStringList    GetCLPNamedParamsForMode(const std::wstring& sMode);
        CLP::ParamDesc* GetParamDesc(const std::wstring& sMode, std::wstring& paramName);
        CLP::ParamDesc* GetParamDesc(const std::wstring& sMode, int64_t position);
    };


};  // namespace CLP

#endif // ENABLE_CLE
