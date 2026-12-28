#pragma once
#include "CLI_WinBase.h"
#include <chrono>

namespace CLP
{
#ifdef ENABLE_CLE
    class ScrollBar
    {
        friend class WinBase;
    public:
        ScrollBar();
        ~ScrollBar();
        void        Paint(tConsoleBuffer& backBuf);
        void        Update(Rect _area);
        void        Update(Rect _area, int64_t _min, int64_t _max, int64_t _cur);
        bool        OnMouse(MOUSE_EVENT_RECORD event);

        // Drives arrow/page repeat and thumb drag for whichever scrollbar is held.
        // Call once per main loop iteration; returns true while one is active so the
        // loop can keep its idle sleep short. Runs on the main thread, so no locking.
        static bool TickActive();
        static const uint64_t kTickSleepUs = 5000;

        bool        mbVisible = false;

    private:
        enum class Action { kNone, kLineUp, kLineDown, kPageUp, kPageDown, kDrag };

        void        Start(Action action);
        void        Stop();
        void        Tick();
        void        Fire(bool bClick = false);

        Action                                  mAction = Action::kNone;
        int64_t                                 mGrabOffset = 0;    // where on the thumb a drag took hold
        std::chrono::steady_clock::time_point   mNextFire;
        static ScrollBar*                       spActive;

        WinBase*            pParent = nullptr;

        Rect                rArea;
        int64_t             min;
        int64_t             max;
        int64_t             cur;

        int64_t             sbSize;
        int64_t             thumbSize;
        int64_t             trackSize;

        Rect                rThumb;
    };



    // WinInfo - read only window that closes on esc
    class WinInfo : public WinBase
    {
    public:
        virtual bool    Init(const Rect& r);
        void            Paint(tConsoleBuffer& backBuf);
        bool            OnKey(int keycode, wchar_t c);
        virtual void    SetText(const std::wstring _text);

        virtual void    UpdateCaptions();
        virtual void    SetTopLineVisible(int64_t _topLine);


        bool            bAutoScrollbar = true;

    protected:
        std::wstring    mText;
        Rect            mTextArea;
    };

    class WinTable : public WinInfo
    {
    public:
        virtual bool    Init(const Rect& r);
        void            Paint(tConsoleBuffer& backBuf);
        virtual void    SetVisible(bool bVisible = true);

        Table           mTable;

    protected:
        int64_t         mRenderedW = 0;
        int64_t         mRenderedH = 0;
    };



    class WinAnsiColor : public WinBase
    {
    public:
        void            SetText(const std::wstring& text) { mText = text; }
        void            Paint(tConsoleBuffer& backBuf);

    protected:
        std::wstring    mText;
    };


    class WinListbox : public WinBase
    {
    public:
        WinListbox() : mMinWidth(0), mMinHeight(0), mSelection(-1), mAnchorL(-1), mAnchorB(-1) {}
        virtual std::wstring    GetSelection();

        virtual void            SetEntries(Table& entries, std::wstring selectionSearch = {}, int64_t anchor_l = -1, int64_t anchor_b = -1);
        virtual void            Paint(tConsoleBuffer& backBuf);
        virtual bool            OnKey(int keycode, wchar_t c);
        virtual bool            OnMouse(MOUSE_EVENT_RECORD event);
        virtual void            SetTopLineVisible(int64_t _topLine);
        virtual void            SetSelection(std::wstring selectionSearch);

        int64_t                 FindBest(std::wstring sFind);    // the entry it names, else the first starting with it, else containing it, else the same for less of it; -1 for none

        virtual void            SizeWindowToEntries();
        virtual void            UpdateCaptions();

        int64_t                 mSearchCol = 0;
        int64_t                 mMinWidth;
        int64_t                 mMinHeight;
        bool                    mbClickChooses = false;    // a single click picks the entry, rather than a double click

    protected:
        Table                   mEntries;
        int64_t                 mSelection;
        int64_t                 mAnchorL;
        int64_t                 mAnchorB;
    };

    extern WinTable helpTableWin;

#endif // ENABLE_CLE

};  // namespace CLP

