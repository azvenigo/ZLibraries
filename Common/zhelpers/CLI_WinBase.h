#pragma once
#include "CLI_Common.h"

namespace CLP
{
#ifdef ENABLE_CLE
    class WinBase
    {
    public:
        enum Position : uint8_t
        {
            LT = 0,
            CT = 1,
            RT = 2,

            LB = 3,
            CB = 4,
            RB = 5,

            MAX_POSITIONS = 6
        };

        WinBase();
        virtual ~WinBase() = default;

        virtual bool    Init(const Rect& r);
        void            SetEnableFrame(bool enable, ZAttrib col = kAttribDialogBorder);
        void            SetEnableSelection(bool bEnable = true);
        void            Clear(ZAttrib attrib = 0, bool bGradient = false);


        void            Fill(wchar_t c, const Rect& r, ZAttrib attrib);
        void            Fill(const Rect& r, ZAttrib attrib, bool bGradient = false);
        void            Fill(ZAttrib attrib, bool bGradient = false);

        void            DrawCharClipped(wchar_t c, int64_t x, int64_t y, ZAttrib attrib = {}, const Rect* pClip = nullptr);
        void            DrawCharClipped(wchar_t c, int64_t offset, ZAttrib attrib = {});

        void            DrawClippedText(const Rect& r, std::wstring text, ZAttrib attributes = WHITE_ON_BLACK, bool bWrap = true, const Rect* pClip = nullptr);
        void            DrawClippedAnsiText(const Rect& r, std::wstring ansitext, bool bWrap = true, const Rect* pClip = nullptr);
        int64_t         DrawFixedColumnStrings(int64_t x, int64_t y, tWStringArray& strings, std::vector<int64_t>& colWidths, int64_t padding, tAttribArray attribs, const Rect* pClip = nullptr); // returns rows drawn

        virtual Rect    GetTextOuputRect(std::wstring text);
        int64_t         GetTextOutputRows(const std::wstring& text, int64_t w); // returns required number of rows for a given width

        void            GetCaptionPosition(std::wstring& caption, Position pos, int64_t& x, int64_t& y);

        virtual void    BasePaint();
        virtual void    RenderToBackBuf(tConsoleBuffer& backBuf);

        virtual bool    OnKey(int /*keycode*/, wchar_t /*c*/) { return false; }
        virtual bool    OnMouse(MOUSE_EVENT_RECORD event);

        virtual void    SetVisible(bool bVisible = true) { mbVisible = bVisible; }
        virtual void    SetArea(const Rect& r);
        bool            IsOver(int64_t x, int64_t y) { return mbVisible && mArea.IsInside(x, y); }
        void            GetArea(Rect& r);
        virtual void    GetInnerArea(Rect& r) const;  // adjusted for frame


        virtual void    SetTopLineVisible(int64_t _topLine);
        virtual int64_t GetTopLineVisible() const { return mTopVisibleRow; }

        bool            mbDone = false;
        bool            mbCanceled = false;
        bool            mbVisible = false;
        tConsoleBuffer  mBuffer;

        void            ClearCaptions();

        // A clickable label drawn into one of the frame captions. Clicking one dispatches the
        // key it advertises, so the mouse and the keyboard reach OnKey() the same way and a
        // window only has to implement the action once.
        struct CaptionButton
        {
            std::wstring    label;              // as drawn, for example "[DEL-Delete]"
            int             keycode = 0;
            wchar_t         ch = 0;
            Rect            hitArea = {};       // window local, recomputed by BasePaint()
        };

        void            SetCaptionButtons(Position pos, const std::vector<CaptionButton>& buttons);  // replaces that position's caption
        void            ClearCaptionButtons();
        bool            HandleCaptionButtonClick(Point localCoord);   // true if a button was hit and its key dispatched

        std::wstring    positionCaption[Position::MAX_POSITIONS];
        ZAttrib         captionCol[Position::MAX_POSITIONS] = {};     // a caption's own text color; unset, it takes the frame's
        ZAttrib         bottomEdgeCol = {};     // the bottom edge between the corners, when it's a caption bar rather than frame


        std::unique_ptr<class ScrollBar>    scrollBar;
        ZAttrib                             frameCol = Style::ANSI_BORDER;
        ZAttrib                             mClearAttrib = 0;

    protected:
        void            ClearSelection();
        std::wstring    GetSelectedText();

        virtual int64_t CoordToIndex(Point coord);
        virtual Point   IndexToCoord(int64_t i);

        IndexSelection  FromRowColToIndexSelection(RowColSelection selection);
        RowColSelection FromIndexToRowColSelection(IndexSelection selection);


        bool            enableFrame = true;
        bool            mbGradient = false;
        bool            mbWindowInvalid = true;

        Rect            mArea;

        int64_t         mTopVisibleRow = 0;

        bool            mbMouseCapturing = false;
        bool            mbSelectionEnabled = false;
        bool            mbRectangularSelection = false;

        std::vector<CaptionButton> positionButtons[Position::MAX_POSITIONS];

    private:
        RowColSelection mRowColSelection;
        Rect            mRectSelection;
    };
#endif // ENABLE_CLE
};  // namespace CLP

