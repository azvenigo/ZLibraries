#include "CLI_WinElements.h"

#ifdef ENABLE_CLE

using namespace std;

namespace CLP
{
    WinBase::WinBase()
    {
        scrollBar = std::make_unique<ScrollBar>();
    }


    bool WinBase::Init(const Rect& r)
    {
        scrollBar->pParent = this;
        SetArea(r);
        SetVisible();
        mbDone = false;
        mbCanceled = false;
        mTopVisibleRow = 0;
        mClearAttrib = 0;
        return true;
    }

    void WinBase::SetArea(const Rect& r)
    {
        if (r != mArea)
        {
            mArea = r;
            mBuffer.resize((size_t)(r.w() * r.h()));
            Clear(mClearAttrib, mbGradient);
        }

        if (scrollBar->mbVisible)
        {
            Rect drawArea;
            GetInnerArea(drawArea);
            Rect sbArea(drawArea.r, drawArea.t, drawArea.r + 1, drawArea.b);    // drawArea is reduced by 1 for scrollbar
            scrollBar->Update(sbArea);
        }
    }

    std::wstring WinBase::GetSelectedText()
    {
        Rect inner;
        GetInnerArea(inner);
        wstring sSelected;
        if (mRowColSelection.Valid())
        {
            RowColSelection selection(mRowColSelection); // normalizes in constructor

            for (int64_t y = selection.start.y; y <= selection.end.y; y++)
            {
                for (int64_t x = inner.l; x < inner.r; x++)
                {
                    size_t index = (size_t)(y * mArea.w() + x);
                    if (selection.IsInside(x, y))
                    {
                        sSelected.push_back(mBuffer[index].c);
                    }
                }


                int64_t i = (int64_t)sSelected.length() - 1;
                while (i > 0 && sSelected[(size_t)i] == _T(' '))
                    i--;
                sSelected = sSelected.substr(0, (size_t)i + 1);
            }
        }
        else if (mRectSelection.Valid())
        {
            Rect clipped(mRectSelection);
            clipped.Normalize();
            clipped.ClipTo(inner);

            for (int64_t y = clipped.t; y < clipped.b; y++)
            {
                for (int64_t x = clipped.l; x < clipped.r; x++)
                {
                    size_t index = (size_t)(y * mArea.w() + x);
                    sSelected.push_back(mBuffer[index].c);
                }

                int64_t i = (int64_t)sSelected.length() - 1;
                while (i > 0 && sSelected[(size_t)i] == _T(' '))
                    i--;
                sSelected = sSelected.substr(0, (size_t)i + 1);
                sSelected += _T('\n');
            }
        }

        return sSelected;
    }


    int64_t WinBase::CoordToIndex(Point coord)
    {
        return (coord.y + mTopVisibleRow) * mArea.w() + coord.x;
    }

    Point WinBase::IndexToCoord(int64_t i)
    {
        return Point(i % mArea.w(), (i / mArea.w()) - mTopVisibleRow);
    }


    IndexSelection WinBase::FromRowColToIndexSelection(RowColSelection selection)
    {
        selection.Normalize();
        IndexSelection indexSelection;
        indexSelection.start = CoordToIndex(selection.start);
        indexSelection.end = CoordToIndex(selection.end);
        return indexSelection;
    }

    RowColSelection WinBase::FromIndexToRowColSelection(IndexSelection selection)
    {
        selection.Normalize();
        RowColSelection rowColSelection;
        rowColSelection.start = IndexToCoord(selection.start);
        rowColSelection.end = IndexToCoord(selection.end);

        return rowColSelection;
    }


    bool WinBase::OnMouse(MOUSE_EVENT_RECORD event)
    {
        if (scrollBar->mbVisible && scrollBar->OnMouse(event))
        {
            // handled
            return true;
        }

        // caption buttons sit on the frame, outside of anything the derived windows handle
        if (event.dwEventFlags == 0 && event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED)
        {
            if (HandleCaptionButtonClick(Point(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t)))
                return true;
        }

        bool bALTHeld = GetKeyState(VK_MENU) & 0x8000;

        Rect inner;
        GetInnerArea(inner);

        Point local(event.dwMousePosition.X, event.dwMousePosition.Y);
        if (local.x < inner.l)
            local.x = inner.l;
        else if (local.x > inner.r)
            local.x = inner.r;
        if (local.y < inner.t)
            local.y = inner.t;
        else if (local.y > inner.b)
            local.y = inner.b;

        if (mbSelectionEnabled)
        {
            if (event.dwEventFlags == 0)
            {
                if (event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED)
                {
                    mbRectangularSelection = bALTHeld;
                    if (mbRectangularSelection)
                    {
                        mRowColSelection.Clear();
                        mRectSelection.l = local.x;
                        mRectSelection.t = local.y;
                    }
                    else
                    {
                        mRectSelection.Clear();
                        mRowColSelection.start = local;
                        mRowColSelection.end = local;
                    }

                    mbWindowInvalid = true;
                    gConsole.Invalidate();
                    mbMouseCapturing = true;
                    return true;
                }
                else if (event.dwButtonState == RIGHTMOST_BUTTON_PRESSED)
                {
                    if (mRowColSelection.Valid() || mRectSelection.Valid())
                    {
                        CopyTextToClipboard(GetSelectedText());
                        ClearSelection();
                    }
                    gConsole.Invalidate();
                }
                else if (event.dwButtonState == 0 && mbMouseCapturing)
                {
                    // left button up
                    if (mbRectangularSelection)
                    {
                        mRectSelection.r = local.x;
                        mRectSelection.b = local.y;
                        mRectSelection.Normalize();
                        mRectSelection.ClipTo(inner);
                        if (mRectSelection.l == mRectSelection.r && mRectSelection.t == mRectSelection.b)
                            ClearSelection();
                    }
                    else
                    {
                        mRowColSelection.end = local;
                        if (mRowColSelection.start.x == mRowColSelection.end.x && mRowColSelection.start.y == mRowColSelection.end.y)
                            ClearSelection();
                    }


                    mbWindowInvalid = true;
                    gConsole.Invalidate();
                    mbMouseCapturing = false;
                    return true;
                }

            }
            else if (event.dwEventFlags == DOUBLE_CLICK)
            {
                mRowColSelection.start = local;
                mRowColSelection.end = local;

                int64_t sindex = (mRowColSelection.start.y * mArea.w()) + mRowColSelection.start.x;
                int64_t eindex = sindex;
                while (mRowColSelection.start.x - 1 > inner.l && !IsBreakingChar(mBuffer[(size_t)sindex - 1].c))
                {
                    mRowColSelection.start.x--;
                    sindex--;
                }
                while (mRowColSelection.end.x + 1 < inner.r && !IsBreakingChar(mBuffer[(size_t)eindex + 1].c))
                {
                    mRowColSelection.end.x++;
                    eindex++;
                }

                mbWindowInvalid = true;
                gConsole.Invalidate();
                return true;
            }
            else if (event.dwEventFlags == MOUSE_MOVED)
            {
                // mouse moved
                if (mbMouseCapturing)
                {
                    if (mbRectangularSelection)
                    {
                        mRectSelection.r = local.x;
                        mRectSelection.b = local.y;
                    }
                    else
                    {
                        mRowColSelection.end = local;
                    }
                    mbWindowInvalid = true;
                    gConsole.Invalidate();
                }
            }
        }

        if (event.dwEventFlags == MOUSE_WHEELED)
        {
            int16_t wheelDelta = (int16_t)HIWORD(event.dwButtonState);
            if (wheelDelta < 0)
            {
                return OnKey(VK_DOWN, (wchar_t)(mArea.h() / 4));
            }
            else
            {
                return OnKey(VK_UP, (wchar_t)(mArea.h() / 4));
            }
        }

        return false;
    }

    void WinBase::ClearSelection()
    {
        mRowColSelection.Clear();
        mRectSelection.Clear();
        gConsole.Invalidate();
        mbWindowInvalid = true;
    }


    void WinBase::GetArea(Rect& r)
    {
        r = mArea;
    }

    void WinBase::GetInnerArea(Rect& r) const
    {
        r = Rect(0, 0, mArea.w(), mArea.h());

        if (enableFrame)
        {
            r.l++;
            r.t++;
            r.r--;
            r.b--;
        }
    }

    void WinBase::SetTopLineVisible(int64_t _topLine)
    {
        if (mTopVisibleRow != _topLine)
        {
            ASSERT(_topLine >= 0);

            mTopVisibleRow = _topLine;
            gConsole.Invalidate();
        }
    }



    void WinBase::DrawClippedAnsiText(const Rect& r, std::wstring ansitext, bool bWrap, const Rect* pClip)
    {

#ifdef _DEBUG
        validateAnsiSequences(ansitext);
#endif

        if (!pClip)
            pClip = &r;

        int64_t cursorX = r.l;
        int64_t cursorY = r.t;

        ZAttrib attrib(ANSI_DEFAULT);

        for (size_t i = 0; i < ansitext.length(); i++)
        {
            int64_t skiplength = attrib.FromAnsi(&ansitext[i]);
            if (skiplength > 0)
            {
                i += skiplength - 1;    // -1 so that the i++ above will be correct
            }
            else
            {
                wchar_t c = ansitext[i];
                if (c == _T('\n') && bWrap)
                {
                    cursorX = r.l;
                    cursorY++;
                }
                else
                {
                    DrawCharClipped(c, cursorX, cursorY, attrib, pClip);
                    cursorX++;
                }

                if (cursorY > r.b || cursorY > pClip->b) // off the bottom of the viewing area
                    break;
            }
        }
    }


    Rect WinBase::GetTextOuputRect(std::wstring text)
    {
        Rect area(0, 0, 0, 0);
        int64_t x = 0;
        int64_t y = 0;
        ZAttrib attrib;
        for (size_t i = 0; i < text.length(); i++)
        {
            int64_t skiplength = attrib.FromAnsi(&text[i]);
            if (skiplength > 0)
            {
                i += skiplength - 1;    // -1 so that the i++ above will be correct
            }
            else
            {
                uint32_t c = text[i];
                if (c == _T('\n') )
                {
                    x = 0;
                    y++;
                    area.b = std::max<int64_t>(area.b, y);
                }
                else
                {
                    x++;
                    area.r = std::max<int64_t>(area.r, x);
                }
            }
        }
        return area;
    }


    int64_t WinBase::GetTextOutputRows(const std::wstring& _text, int64_t w)
    {

        wstring text = StripAnsiSequencesW(_text);
        if (text.empty())
            return 0;

        int64_t rows = 1;
        int64_t x = 0;
        for (const auto& c : text)
        {
            if (c == _T('\n'))
            {
                rows++;
                x = 0;
            }
            else
            {
                x++;
                if (x > w)
                {
                    rows++;
                    x = 0;
                }
            }
        }

        return rows;
    }


    void WinBase::GetCaptionPosition(wstring& caption, WinBase::Position pos, int64_t& x, int64_t& y)
    {
        if (pos == Position::LT || pos == Position::LB) // Left
            x = 0;
        else if (pos == Position::CT || pos == Position::CB) // Center
            x = (mArea.w() - (int64_t)caption.length()) / 2;
        else
            x = mArea.w() - (int64_t)caption.length(); // Right

        if (pos == Position::LT || pos == Position::CT || pos == Position::RT)
            y = 0;
        else
            y = mArea.h() - 1;

        // a caption bar keeps its captions between the corners, which are still frame
        if (y == mArea.h() - 1 && bottomEdgeCol.ba)
            x = std::clamp<int64_t>(x, 1, std::max<int64_t>(1, mArea.w() - 1 - (int64_t)caption.length()));
    }

    void WinBase::BasePaint()
    {
        // Update display
        if (!mbVisible)
            return;

        Clear(mClearAttrib, mbGradient);

        ZAttrib bottomColor = ANSI_BORDER;
        if (mbGradient)
        {
            double factor = pow(0.96, mArea.h());
            bottomColor.br = (uint8_t)(bottomColor.br * factor);
            bottomColor.bg = (uint8_t)(bottomColor.bg * factor);
            bottomColor.bb = (uint8_t)(bottomColor.bb * factor);
        }

        // Fill 
        Fill(Rect(0, 0, mArea.w(), mArea.h()), mClearAttrib, mbGradient);

        if (enableFrame)
        {
            Fill(Rect(0, 0, mArea.w(), 1), frameCol);                  // top
            Fill(Rect(0, 0, 1, mArea.h()), frameCol);                 // left
            Fill(Rect(0, mArea.h() - 1, mArea.w(), mArea.h()), frameCol);  // bottom
            if (bottomEdgeCol.ba)
                Fill(Rect(1, mArea.h() - 1, mArea.w() - 1, mArea.h()), bottomEdgeCol);
            Fill(Rect(mArea.w() - 1, 0, mArea.w(), mArea.h()), frameCol);   // right  

            // draw all captions
            for (uint8_t pos = 0; pos < Position::MAX_POSITIONS; pos++)
            {
                wstring caption = positionCaption[pos];
                if (!caption.empty())
                {
                    ASSERT(frameCol.a != 0);
                    ASSERT(frameCol.FG() != frameCol.BG());
                    int64_t x = 0;
                    int64_t y = 0;
                    GetCaptionPosition(caption, Position(pos), x, y);
                    DrawClippedText(Rect(x, y, mArea.w(), mArea.h()), caption, captionCol[pos].a ? captionCol[pos] : ZAttrib(frameCol.FG()), false);

                    // the caption was composed from these labels in order, so walking them the
                    // same way puts each hit area exactly under the text that was just drawn
                    int64_t buttonX = x;
                    for (auto& button : positionButtons[pos])
                    {
                        button.hitArea = Rect(buttonX, y, buttonX + (int64_t)button.label.length(), y + 1);
                        buttonX += (int64_t)button.label.length() + 1;   // + the space between labels
                    }
                }
            }
        }
    }


    void WinBase::RenderToBackBuf(tConsoleBuffer& backBuf)
    {
        int64_t dr = gConsole.Width();
        int64_t db = gConsole.Height();

        scrollBar->Paint(backBuf);

        if (mbSelectionEnabled)
        {
            Rect inner;
            GetInnerArea(inner);

            if (mRowColSelection.Valid())
            {
                RowColSelection selection(mRowColSelection);    // normalizes in constructor
                int64_t startX = selection.start.x;
                int64_t startY = selection.start.y;
                int64_t endX = selection.end.x;
                int64_t endY = selection.end.y;

                // clip
                if (startY < inner.t)
                    startY = inner.t;
                if (endY > inner.b)
                    endY = inner.b;
                if (startX < inner.l)
                    startX = inner.l;
                if (endX > inner.r)
                    endX = inner.r;

                int64_t startIndex = (startY * mArea.w()) + startX;
                int64_t endIndex = (endY * mArea.w()) + endX;
                if (startIndex > endIndex)
                    std::swap(startIndex, endIndex);

                for (int64_t index = startIndex; index <= endIndex; index++)
                {
                    int64_t dy = (index / mArea.w());
                    int64_t dx = index % mArea.w();
                    if (dx >= inner.l && dx < inner.r && dy >= inner.t && dy < inner.b)
                    {
                        mBuffer[(size_t)index].attrib = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
                    }
                }
            }
            else if (mRectSelection.Valid())
            {
                Rect clipped(mRectSelection);
                clipped.Normalize();
                clipped.ClipTo(inner);

                for (int64_t y = clipped.t; y < clipped.b; y++)
                {
                    for (int64_t x = clipped.l; x < clipped.r; x++)
                    {
                        int64_t index = (y * mArea.w()) + x;
                        mBuffer[(size_t)index].attrib = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
                    }
                }
            }
        }





        for (int64_t sy = 0; sy < mArea.h(); sy++)
        {
            int64_t dy = sy + mArea.t;
            if (dy >= 0 && dy < db) // clip top and bottom
            {
                for (int64_t sx = 0; sx < mArea.w(); sx++)
                {
                    int64_t dx = sx + mArea.l;
                    if (dx >= 0 && dx < dr)
                    {
                        int64_t sindex = (sy * mArea.w()) + sx;
                        int64_t dindex = (dy * dr) + dx;
                        backBuf[(size_t)dindex] = mBuffer[(size_t)sindex];
                    }
                }
            }
        }


        mbWindowInvalid = false;
    }


    void WinBase::Clear(ZAttrib attrib, bool bGradient)
    {
        mClearAttrib = attrib;
        mbGradient = bGradient;
        for (size_t i = 0; i < mBuffer.size(); i++)
        {
            mBuffer[i].c = _T(' ');
            mBuffer[i].attrib = mClearAttrib;
        }
    }

    void WinBase::SetEnableFrame(bool enable, ZAttrib col)
    {
        enableFrame = enable;
        frameCol = col;
    }

    void WinBase::SetEnableSelection(bool bEnable)
    {
        mbSelectionEnabled = bEnable;
    }


    void WinBase::ClearCaptions()
    {
        for (uint8_t pos = 0; pos < WinBase::Position::MAX_POSITIONS; pos++)
            positionCaption[pos].clear();

        ClearCaptionButtons();
    }

    void WinBase::ClearCaptionButtons()
    {
        for (uint8_t pos = 0; pos < WinBase::Position::MAX_POSITIONS; pos++)
            positionButtons[pos].clear();
    }

    void WinBase::SetCaptionButtons(Position pos, const std::vector<CaptionButton>& buttons)
    {
        positionButtons[pos] = buttons;

        // the caption is the labels joined by a space; BasePaint() lays the hit areas out to match
        wstring caption;
        for (const auto& button : positionButtons[pos])
        {
            if (!caption.empty())
                caption += L" ";
            caption += button.label;
        }

        positionCaption[pos] = caption;
    }

    bool WinBase::HandleCaptionButtonClick(Point localCoord)
    {
        if (!enableFrame)
            return false;

        for (uint8_t pos = 0; pos < WinBase::Position::MAX_POSITIONS; pos++)
        {
            for (const auto& button : positionButtons[pos])
            {
                if (button.keycode == 0 && button.ch == 0)
                    continue;       // a label rather than a button

                if (button.hitArea.Valid() && button.hitArea.IsInside(localCoord.x, localCoord.y))
                    return OnKey(button.keycode, button.ch);
            }
        }

        return false;
    }

    void WinBase::Fill(wchar_t c, const Rect& r, ZAttrib attrib)
    {
        for (int64_t y = r.t; y < r.b; y++)
        {
            for (int64_t x = r.l; x < r.r; x++)
            {
                size_t offset = (size_t)(y * mArea.w() + x);
                mBuffer[offset].c = c;
                mBuffer[offset].attrib = attrib;
            }
        }
    }


    void WinBase::Fill(const Rect& r, ZAttrib attrib, bool bGradient)
    {
        for (int64_t y = r.t; y < r.b; y++)
        {
            if (bGradient)
            {
                attrib.br = (uint8_t)(attrib.br * 0.96);
                attrib.bg = (uint8_t)(attrib.bg * 0.96);
                attrib.bb = (uint8_t)(attrib.bb * 0.96);
            }
            for (int64_t x = r.l; x < r.r; x++)
            {
                size_t offset = (size_t)(y * mArea.w() + x);
                mBuffer[offset].attrib = attrib;
            }
        }
    }

    void WinBase::Fill(ZAttrib attrib, bool bGradient)
    {
        return Fill(Rect(0, 0, mArea.w(), mArea.h()), attrib, bGradient);
    }

    void WinBase::DrawCharClipped(wchar_t c, int64_t x, int64_t y, ZAttrib attrib, const Rect* pClip)
    {
        if (pClip)
        {
            if (x < pClip->l || y < pClip->t || x >= pClip->r || y >= pClip->b)
                return;
        }

        if (attrib.FG() == attrib.BG())  // would be invisible
        {
            // invert fg
            attrib.r = (uint8_t)(~attrib.r);
            attrib.g = (uint8_t)(~attrib.g);
            attrib.b = (uint8_t)(~attrib.b);
        }

        int64_t offset = y * mArea.w() + x;
        DrawCharClipped(c, offset, attrib);
    }

    void WinBase::DrawCharClipped(wchar_t c, int64_t offset, ZAttrib attrib)
    {
        if (offset >= 0 && offset < (int64_t)mBuffer.size())    // clip
        {
            mBuffer[(size_t)offset].c = c;
            if (GET_BA(attrib) > 0)
                mBuffer[(size_t)offset].attrib = attrib;
            else
                mBuffer[(size_t)offset].attrib.SetFG(attrib.FG());  // if background is transparent, only set FG color
        }
    }



    int64_t WinBase::DrawFixedColumnStrings(int64_t x, int64_t y, tWStringArray& strings, vector<int64_t>& colWidths, int64_t padding, tAttribArray attribs, const Rect* pClip)
    {
        ASSERT(strings.size() == colWidths.size() && colWidths.size() == attribs.size());

        // compute how many rows is required to draw all strings in the fixed columns
        int64_t rowsRequired = 0;
        for (size_t i = 0; i < strings.size(); i++)
        {
            rowsRequired = std::max<int64_t>(rowsRequired, GetTextOutputRows(strings[i], colWidths[i]));
        }

        // If we have a background color for the row, use the clipping rect to fill it in
        if (pClip)
        {
            Rect rowArea(pClip->l, y, pClip->r, y + rowsRequired);
            if (rowArea.b > pClip->b)
                rowArea.b = pClip->b;

            if (attribs[0].ba > 0)
                Fill(rowArea, attribs[0]);
        }

        for (size_t i = 0; i < strings.size(); i++)
        {
            DrawClippedText(Rect(x, y, x + colWidths[i], mArea.h()), strings[i], attribs[i], true, pClip);
            x += colWidths[i] + padding;
        }

        return rowsRequired;
    }



    void WinBase::DrawClippedText(const Rect& r, std::wstring text, ZAttrib attributes, bool bWrap, const Rect* pClip)
    {
        Point cursor(r.l, r.t);
        for (size_t textindex = 0; textindex < text.size(); textindex++)
        {
            wchar_t c = text[textindex];
            if (c == _T('\n') && bWrap)
            {
                cursor.x = r.l;
                cursor.y++;
            }
            else
            {
                DrawCharClipped(c, cursor.x, cursor.y, attributes, pClip);

                int32_t charWidth = SH::CodepointWidth(c);
                if (charWidth > 1 && cursor.x + 1 < r.r)
                {
                    // Set continuation cell to transparent/empty
                    DrawCharClipped(0, cursor.x + 1, cursor.y, attributes, pClip);
                }
                cursor.x += charWidth;
            }

            if (cursor.x >= r.r)
            {
                if (bWrap)
                {
                    cursor.x = r.l;
                    cursor.y++;
                }
                else
                    break;
            }
        }
    }
};  // CLP

#endif // ENABLE_CLE
