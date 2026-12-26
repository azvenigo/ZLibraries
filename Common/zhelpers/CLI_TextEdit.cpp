#include "CLI_TextEdit.h"

using namespace std;


namespace CLP
{
#ifdef ENABLE_CLE

    bool WinTextEdit::OnMouse(MOUSE_EVENT_RECORD event)
    {
        Point localcoord(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t);

        if (event.dwEventFlags == 0)
        {
            if (event.dwButtonState == RIGHTMOST_BUTTON_PRESSED)
            {
                if (IsTextSelected()) // if text is selected, copy
                {
                    CopyTextToClipboard(GetSelectedText());
                    ClearSelection();
                }
                else    // else paste
                {
                    AddUndoEntry();
                    HandlePaste(GetTextFromClipboard());
                }

                gConsole.Invalidate();

                return true;
            }
            else if (event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED)
            {
                // left button down
                UpdateCursorPos(localcoord);

                mTextSelection.start = CoordToIndex(localcoord);
                mTextSelection.end = mTextSelection.start;
                gConsole.Invalidate();
                mbMouseCapturing = true;
                return true;
            }
            else if (event.dwButtonState == 0 && mbMouseCapturing)
            {
                // left button up
                mTextSelection.end = CoordToIndex(localcoord);

                if (mTextSelection.start == mTextSelection.end)
                {
                    ClearSelection();
                }

                gConsole.Invalidate();
                mbMouseCapturing = false;
                return true;
            }
        }
        else if (event.dwEventFlags == MOUSE_MOVED)
        {
            // mouse moved
            if (mbMouseCapturing && !(event.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED))
            {
                // let go somewhere else
                mbMouseCapturing = false;
                if (!IsTextSelected())
                    ClearSelection();
            }
            else if (mbMouseCapturing)
            {
                mTextSelection.end = CoordToIndex(localcoord);
                UpdateCursorPos(localcoord);
                gConsole.Invalidate();
            }
        }

        return false;
    }


    void WinTextEdit::UpdateFirstVisibleOffset()
    {
        if (!mbVisible)
            return;

        Rect drawArea;
        GetInnerArea(drawArea);

        Point drawAreaPos(mLocalCursorPos);
        drawAreaPos.x -= drawArea.l;
        drawAreaPos.y -= drawArea.t;


        if (bMultiline)
        {
            if (drawAreaPos.y < 0)
            {
                mTopVisibleRow = mTopVisibleRow + drawAreaPos.y;
                ASSERT(mTopVisibleRow >= 0);
                drawAreaPos.y = 0;
            }
            else if (mLocalCursorPos.y >= mArea.h())
            {
                mTopVisibleRow = mTopVisibleRow + drawAreaPos.y - mArea.h() + 1;
                ASSERT(mTopVisibleRow >= 0);
                drawAreaPos.y = mArea.h() - 1;
            }
        }
        else
        {
            // single line
            mTopVisibleRow = 0;
            drawAreaPos.y = 0;

            int64_t cursorIndex = CoordToIndex(mLocalCursorPos);
            if (cursorIndex < firstVisibleOffset)
            {
                firstVisibleOffset = std::clamp<int64_t>(cursorIndex, 0, (int64_t)mText.length());
                drawAreaPos.x = 0;
            }
            else if (cursorIndex >= firstVisibleOffset + drawArea.w())
            {
                firstVisibleOffset = std::clamp<int64_t>(cursorIndex - drawArea.w() + 1, 0, (int64_t)mText.length());
                drawAreaPos.x = drawArea.w() - 1;
            }
        }

        mLocalCursorPos = Point(drawAreaPos.x + drawArea.l, drawAreaPos.y + drawArea.t);
    }


    void WinTextEdit::UpdateCursorPos(Point localPos)
    {
        int64_t index = CoordToIndex(localPos);
        if (index > (int64_t)mText.length())
            index = (int64_t)mText.length();
        mLocalCursorPos = IndexToCoord(index);
        UpdateFirstVisibleOffset();

        Point global = LocalCursorToGlobal(mLocalCursorPos);
        gConsole.SetCursorPosition(global, true);
    }


    Point WinTextEdit::LocalCursorToGlobal(Point cursor)
    {
        return Point(cursor.x + mArea.l, cursor.y + mArea.t);
    }



    void WinTextEdit::FindNextBreak(int nDir)
    {
        int index = (int)CoordToIndex(mLocalCursorPos);

        if (nDir > 0)
        {
            index++;
            if (index < (int64_t)mText.length())
            {
                if (iswalnum(mText[(size_t)index]))   // index is on an alphanumeric
                {
                    while (index < (int64_t)mText.length() && iswalnum(mText[(size_t)index]))   // while an alphanumeric character, skip
                        index++;
                }

                while (index < (int64_t)mText.length() && iswblank(mText[(size_t)index]))    // while whitespace, skip
                    index++;
            }
        }
        else
        {
            index--;
            if (index > 0)
            {
                if (iswalnum(mText[(size_t)index]))   // index is on an alphanumeric
                {
                    while (index > 0 && iswalnum(mText[(size_t)index - 1]))   // while an alphanumeric character, skip
                        index--;
                }
                else
                {
                    while (index > 0 && iswblank(mText[(size_t)index - 1]))    // while whitespace, skip
                        index--;

                    while (index > 0 && iswalnum(mText[(size_t)index - 1]))   // while an alphanumeric character, skip
                        index--;
                }
            }
        }

        if (index < 0)
            index = 0;
        if (index > (int)mText.length())
            index = (int)mText.length();

        UpdateCursorPos(IndexToCoord(index));
    }

    wstring WinTextEdit::GetSelectedText()
    {
        if (!IsTextSelected())
            return {};

        IndexSelection selection(mTextSelection);   // copy to normalize
        selection.Normalize();

        return mText.substr((size_t)selection.start, (size_t)(selection.end - selection.start));
    }

    void WinTextEdit::AddUndoEntry()
    {
        undoEntry entry(mText, CoordToIndex(mLocalCursorPos), mTextSelection);
        mUndoEntryList.emplace_back(std::move(entry));
    }

    void WinTextEdit::Undo()
    {
        if (mUndoEntryList.empty())
            return;

        undoEntry entry(*mUndoEntryList.rbegin());
        mUndoEntryList.pop_back();

        SetText(entry.text);
        mTextSelection = entry.selection;
        UpdateCursorPos(IndexToCoord(entry.cursorindex));
    }

    WinTextEdit::~WinTextEdit()
    {
#ifdef _WIN64
        gConsole.SetEnableHotkeyHooks(false);
#endif
    }

    void WinTextEdit::SetText(const std::wstring& text)
    {
        mText = text;
        mTextArea = GetTextOuputRect(mText);
        UpdateCursorPos(IndexToCoord((int64_t)text.size()));
    }

    void WinTextEdit::SetVisible(bool bVisible)
    {
        mbDone = false;
        mbCanceled = false;
        mbVisible = bVisible;

#ifdef _WIN64
        gConsole.SetEnableHotkeyHooks(mbVisible);
#endif

        UpdateCursorPos(IndexToCoord((int64_t)mText.size()));
    }

    void WinTextEdit::SetArea(const Rect& r)
    {
        if (r != mArea)
        {
            // the cursor stays on its character, wherever the new width puts that
            int64_t index = CoordToIndex(mLocalCursorPos);
            WinBase::SetArea(r);
            mTextArea = GetTextOuputRect(mText);
            mTopVisibleRow = 0;
            UpdateCursorPos(IndexToCoord(index));
            return;
        }
        UpdateCursorPos(mLocalCursorPos);
    }

    void WinTextEdit::Paint(tConsoleBuffer& backBuf)
    {
        // Update display
        if (!mbVisible)
            return;

        WinBase::BasePaint();

        Rect drawArea;
        GetInnerArea(drawArea);


        Point cursor(drawArea.l, (drawArea.t - mTopVisibleRow));

        std::vector<ZAttrib> attribs;
        attribs.resize(mText.size());


        for (size_t textindex = 0; textindex < mText.length(); textindex++)
        {
            attribs[textindex] = ANSI_DEFAULT;
        }

        for (size_t textindex = 0; textindex < mText.length(); textindex++)
        {
            if (mTextSelection.IsInside((int64_t)textindex))
                attribs[textindex] = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
        }

        if (bMultiline)
        {
            for (size_t textindex = 0; textindex < mText.size(); textindex++)
            {
                wchar_t c = mText[textindex];
                if (c == _T('\n') && bMultiline)
                {

                    cursor.x = 0;
                    cursor.y++;
                }
                else
                {
                    DrawCharClipped(c, cursor.x, cursor.y, attribs[textindex], &drawArea);
                    cursor.x++;
                }
            }
        }
        else
        {
            for (int64_t drawindex = 0; drawindex < drawArea.w() && drawindex + firstVisibleOffset < (int64_t)mText.length(); drawindex++)
            {
                int64_t textindex = drawindex + firstVisibleOffset;
                wchar_t c = mText[(size_t)textindex];
                DrawCharClipped(c, drawArea.l + drawindex, drawArea.t, attribs[(size_t)textindex], &drawArea);

            }

        }


        WinBase::RenderToBackBuf(backBuf);
    }


    bool WinTextEdit::OnKey(int keycode, wchar_t c)
    {
        bool bCTRLHeld = GetKeyState(VK_CONTROL) & 0x8000;
        bool bSHIFTHeld = GetKeyState(VK_SHIFT) & 0x8000;


        if (bSHIFTHeld && !IsTextSelected())    // where a selection would start from
        {
            mTextSelection.Set(CoordToIndex(mLocalCursorPos), CoordToIndex(mLocalCursorPos));
        }

        bool bHandled = false;
        do
        {
            switch (keycode)
            {
            case VK_RETURN:
                mbDone = true;
                return true;
            case VK_ESCAPE:
            {
                if (IsTextSelected())
                {
                    ClearSelection();
                }
                else
                {
                    mbCanceled = true;
                }
                bHandled = true;
            }
            break;
            case VK_HOME:
            {
                UpdateCursorPos(IndexToCoord(0));
                UpdateSelection();
                bHandled = true;
            }
            break;
            case VK_END:
            {
                UpdateCursorPos(IndexToCoord((int64_t)mText.size()));
                UpdateSelection();
                bHandled = true;
            }
            break;
            case VK_UP:
            {
                if (bMultiline)
                {
                    if (mLocalCursorPos.y + mTopVisibleRow > 0)
                    {
                        mLocalCursorPos.y--;
                        UpdateCursorPos(mLocalCursorPos);
                    }
                    else
                    {
                        UpdateCursorPos(Point(mLocalCursorPos.x, mLocalCursorPos.y - 1));
                    }
                    UpdateSelection();
                    bHandled = true;
                }
            }
            break;
            case VK_DOWN:
            {
                if (bMultiline)
                {
                    UpdateCursorPos(Point(mLocalCursorPos.x, mLocalCursorPos.y + 1));
                    UpdateSelection();
                    bHandled = true;
                }
            }
            break;
            case VK_LEFT:
            {
                // Move cursor left
                int64_t index = CoordToIndex(mLocalCursorPos);
                if (index > 0)
                {
                    if (bCTRLHeld)
                        FindNextBreak(-1);
                    else
                        UpdateCursorPos(IndexToCoord(index - 1));
                }
                UpdateSelection();
                bHandled = true;
            }
            break;
            case VK_RIGHT:
            {
                if (bCTRLHeld)
                {
                    FindNextBreak(1);
                }
                else
                {
                    // Move cursor right
                    int64_t index = CoordToIndex(mLocalCursorPos);
                    if (index < (int64_t)mText.size())
                    {
                        UpdateCursorPos(IndexToCoord(index + 1));
                    }

                }
                UpdateSelection();
                bHandled = true;
            }
            break;
            case VK_BACK:
            {
                if (IsTextSelected())
                {
                    AddUndoEntry();
                    DeleteSelection();
                }
                else
                {
                    // Delete character before cursor
                    int64_t index = CoordToIndex(mLocalCursorPos);
                    ClearSelection();
                    if (index > 0)
                    {
                        AddUndoEntry();
                        mText.erase((size_t)index - 1, 1);
                        UpdateCursorPos(IndexToCoord(index - 1));
                    }
                }
                bHandled = true;
            }
            break;
            case VK_DELETE:
            {
                if (IsTextSelected())
                {
                    AddUndoEntry();
                    if (bSHIFTHeld) // SHIFT-DELETE is cut
                    {
                        CopyTextToClipboard(GetSelectedText());
                    }

                    DeleteSelection();
                }
                else
                {
                    // Delete character at cursor
                    int64_t index = CoordToIndex(mLocalCursorPos);
                    if (index < (int64_t)(mText.size()))
                    {
                        AddUndoEntry();
                        mText.erase((size_t)index, 1);
                    }
                }
                ClearSelection();
                bHandled = true;
            }
            break;
            case 0x58:
            {
                if (bCTRLHeld)  // CTRL-X is cut
                {
                    if (IsTextSelected())
                    {
                        AddUndoEntry();
                        CopyTextToClipboard(GetSelectedText());
                        DeleteSelection();
                    }

                    bHandled = true;
                }
                break;
            }
            case 0x41:
            {
                if (bCTRLHeld)  // CTRL-A
                {
                    mTextSelection.Set(0, (int64_t)mText.length());
                    bHandled = true;
                    break;
                }
            }
            break;
            case VK_INSERT:
            case 0x43:
            {
                if (bCTRLHeld)  // CTRL-C or CTRL-INSERT
                {
                    // handle copy
                    if (IsTextSelected())
                        CopyTextToClipboard(GetSelectedText());
                    bHandled = true;
                    break;
                }
                if (keycode == VK_INSERT && bSHIFTHeld)  // SHIFT-INSERT is paste
                {
                    AddUndoEntry();
                    HandlePaste(GetTextFromClipboard());
                    bHandled = true;
                    break;
                }
            }
            break;
            case 0x5a:          // CTRL-Z
            {
                if (bCTRLHeld)
                {
                    Undo();
                    bHandled = true;
                    break;
                }
            }
            }
        } while (0); // for breaking

        // nothing handled above....regular text entry
        if (!bHandled && c >= 32)
        {
            AddUndoEntry();
            DeleteSelection();

            // Insert character at cursor position
            int64_t index = CoordToIndex(mLocalCursorPos);
            mText.insert((size_t)index, 1, c);
            mLocalCursorPos.x++;
            UpdateCursorPos(IndexToCoord(index + 1));
            bHandled = true;
        }

        return bHandled;
    }

    int64_t WinTextEdit::CoordToIndex(Point coord)
    {
        Rect drawArea;
        GetInnerArea(drawArea);

        Point drawAreaCoord(coord.x - drawArea.l, coord.y - drawArea.t);

        int64_t i = 0;
        if (bMultiline)
        {
            i = (drawAreaCoord.y + mTopVisibleRow) * mArea.w() + drawAreaCoord.x;
        }
        else
        {
            i = firstVisibleOffset + drawAreaCoord.x;
        }

        return std::clamp<int64_t>(i, 0, (int64_t)mText.size());
    }

    Point WinTextEdit::IndexToCoord(int64_t i)
    {
        if (i > (int64_t)mText.size())
            i = (int64_t)mText.size();

        Rect drawArea;
        GetInnerArea(drawArea);

        Point coord;
        if (bMultiline)
        {
            coord.x = (i % mArea.w());
            coord.y = (i / mArea.w()) - mTopVisibleRow;
        }
        else
        {
            coord.x = i - firstVisibleOffset;
            coord.y = 0;
        }

        return Point(drawArea.l + coord.x, drawArea.t + coord.y);
    }

    void WinTextEdit::HandlePaste(wstring text)
    {
        DeleteSelection();  // delete any selection if needed
        int64_t curindex = CoordToIndex(mLocalCursorPos);

        if (!bMultiline)    // for single line edit, paste should only take first line
        {
            size_t newline = text.find(L'\n');
            if (newline == wstring::npos)
                newline = text.find(L'\r');
            if (newline != wstring::npos)
                text = text.substr(0, newline);
        }


        mText.insert((size_t)curindex, text);
        curindex += (int64_t)text.length();
        UpdateCursorPos(IndexToCoord(curindex));
        gConsole.Invalidate();
    }

    void WinTextEdit::DeleteSelection()
    {
        if (!IsTextSelected())
        {
            mTextSelection.Clear();
            return;
        }

        mTextSelection.Normalize();  // ok not to copy here since it's being cleared below
        int64_t selectedChars = mTextSelection.end - mTextSelection.start;

        mText.erase((size_t)mTextSelection.start, (size_t)selectedChars);

        int64_t curindex = CoordToIndex(mLocalCursorPos);
        if (curindex > mTextSelection.start)
            curindex -= (curindex - mTextSelection.start);
        UpdateCursorPos(IndexToCoord(curindex));

        ClearSelection();
    }

    void WinTextEdit::ClearSelection()
    {
        mTextSelection.Clear();
        UpdateCursorPos(mLocalCursorPos);
    }

    void WinTextEdit::UpdateSelection()
    {
        if (!(GetKeyState(VK_SHIFT) & 0x8000))
        {
            ClearSelection();
        }
        else
        {
            if (!mTextSelection.Valid())
                mTextSelection.start = CoordToIndex(mLocalCursorPos);
            mTextSelection.end = CoordToIndex(mLocalCursorPos);
        }
    }


#else  // !ENABLE_CLE

#endif // ENABLE_CLE
};  // CLP