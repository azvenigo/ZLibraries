#include "ReaderWin.h"

#ifndef _WIN64
    #include <sys/select.h>
    #include <unistd.h>
#endif

using namespace std;

namespace CLP
{
    int64_t ReaderWin::CalculateWordsThatFitInWidth(int64_t nLineWidth, const wchar_t* pChars, int64_t nNumChars) const
    {
        const wchar_t* pEnd = pChars + nLineWidth;
        if (pEnd > pChars + nNumChars)
            pEnd = pChars + nNumChars;

        // Find first nextline if one exists between start and linewidth
        for (const wchar_t* pFind = pChars; pFind < pChars + nLineWidth && pFind < pEnd; pFind++)
        {
            if (*pFind == L'\r' || *pFind == L'\n')
            {
                pFind++;    // skip

                // If nextchar is combo \r\n or \n\r, skip the second too
                if (pFind < pEnd && (*pFind == L'\r' || *pFind == L'\n'))
                    pFind++;

                return pFind - pChars;
            }
        }

        // No line breaks. If the text fits in nLineWidth, return all of it.
        if (nNumChars < nLineWidth)
            return nNumChars;

        // No line breaks: find the last breaking char
        const wchar_t* pFind = pChars + nLineWidth;
        while (pFind > pChars && !IsBreakingChar(*pFind))
            pFind--;

        if (pFind == pChars)        // no breaking chars found: return a whole line
            return nLineWidth;

        return pFind - pChars + 1;    // include breaking char
    }

    Rect ReaderWin::GetTextOuputRect(std::wstring)
    {
        return mTextArea;   // this is computed when computing lines
    }


    tRowPairList ReaderWin::ComputeLines()
    {
        Rect drawArea;
        GetInnerArea(drawArea);

        mTextArea = CLP::Rect(0, 0, 0, 0);

        ASSERT(drawArea.w() > 0);

        Style style;
        style.wrapping = Style::CHAR_WRAP;

        if (!mpFile || mpFile->GetFileSize() == 0)
            return {};

        uint8_t* pStartFile = mpFile->GetBuffer();
        int64_t size = mpFile->GetFileSize();

        

        // if text fits in width or there's no wrapping just return a single entry
        if (style.wrapping == Style::NO_WRAP)
        {
            string s;
            SH::BinaryDataToUTF8(pStartFile, size, s);
            return { {1, SH::s2w(s) } };
        }

        tRowPairList computed_rows;
        // estimate size from filesize

        int64_t row_num = 1;
        if (style.wrapping == Style::CHAR_WRAP)
        {
            // A character is one byte, or for UTF-16 two. An odd last byte of UTF-16 is left out.
            const int64_t unit = (mEncoding == k8Bit) ? 1 : 2;
            const int64_t count = size / unit;

            auto charAt = [&](int64_t n) -> wchar_t
            {
                const uint8_t* p = pStartFile + n * unit;
                if (mEncoding == kUtf16LE)
                    return (wchar_t)(p[0] | (p[1] << 8));
                if (mEncoding == kUtf16BE)
                    return (wchar_t)((p[0] << 8) | p[1]);
                return (wchar_t)p[0];
            };

            // 8-bit text shows its visible ASCII. UTF-16 shows everything but control characters, the
            // byte order mark and surrogates (a cell holds one 16-bit character).
            auto shown = [&](wchar_t c) -> bool
            {
                if (mEncoding == k8Bit)
                    return SH::isVisibleAscii(SH::w2s(c));

                return c >= 32 && c != 127 && c != 0xFEFF && !(c >= 0xD800 && c <= 0xDFFF);
            };

            int64_t i = 0;
            wstring sLine;
            while (i < count)
            {
                wchar_t c = charAt(i);
                if (c == L'\n' || c == L'\r')
                {
                    computed_rows.push_back({ row_num++, sLine });
                    mTextArea.r = std::max<int64_t>(mTextArea.r, (int64_t)sLine.length());
                    sLine.clear();

                    if (i + 1 < count && charAt(i + 1) == L'\n')
                        i++;
                }
                else if ((int64_t)sLine.length() >= drawArea.w())
                {
                    computed_rows.push_back({ row_num++, sLine });
                    mTextArea.r = std::max<int64_t>(mTextArea.r, (int64_t)sLine.length());
                    sLine.clear();
                    
                    if (shown(c))
                        sLine += c;
                }
                else
                {
                    if (shown(c))
                        sLine += c;
                }
                i++;
            }

            if (!sLine.empty())
            {
                computed_rows.push_back({ row_num++, sLine });
                mTextArea.r = std::max<int64_t>(mTextArea.r, (int64_t)sLine.length());
            }
        }
        else
        {
            ASSERT(style.wrapping == Style::WORD_WRAP);
            int64_t start = 0;
            int64_t end = 0;
            do
            {
                end = start + CalculateWordsThatFitInWidth(drawArea.w(), (wchar_t*)&pStartFile[start], size - start);
                string sLine((char*)&pStartFile[start], (size_t)(end - start));
                computed_rows.push_back({ row_num++, SH::s2w(sLine) });
                mTextArea.r = std::max<int64_t>(mTextArea.r, (int64_t)sLine.length());

                start = end;
                if (start < size && (pStartFile[start] == '\r' || pStartFile[start] == '\n'))
                    start++;

            } while (end < size);
        }

        mTextArea.b = (int64_t)computed_rows.size();
        return computed_rows;
    }


    int64_t CountSubstringCI(const wstring& text, const wstring& substring)
    {
        if (substring.empty())
            return 0;

        int64_t count = 0;
        int64_t pos = 0;

        while (true)
        {
            pos = SH::Find(text, substring, false, pos);
            if (pos == (int64_t)std::wstring::npos)
                break;

            ++count;
            pos += (int64_t)substring.size();   // move past this match (non-overlapping)
        }

        return count;
    }

    void ReaderWin::UpdateFind(bool bForce)
    {
        if (!bForce && findTextEntryWin.GetText() == sCurFindText)
            return;

        if (findTextEntryWin.GetText() != sCurFindText)
        {
            sCurFindText = findTextEntryWin.GetText();

            nCurFindCount = 0;
            for (const auto& row : rows)
            {
                nCurFindCount += CountSubstringCI(row.second, sCurFindText);
            }
        }

        if (!cursorColRow.Valid())
            cursorColRow = FindText(sCurFindText);

        mbWindowInvalid = true;
    }


    void ReaderWin::UpdateFiltered(bool bForce)
    {
        if (!bForce && filterTextEntryWin.GetText() == sCurFilterText)
            return;

        sCurFilterText = filterTextEntryWin.GetText();
        mbWindowInvalid = true;

        filteredRows.clear();
        if (sCurFilterText.empty())
        {
            filteredRows = rows;
            return;
        }

        for (const auto& row : rows)
        {
            if (SH::Contains(row.second, sCurFilterText, false))
                filteredRows.push_back(row);
        }
    }

    int64_t ReaderWin::GetFilteredCount()
    {
        if (mbWindowInvalid)
            UpdateFiltered();

        return (int64_t)filteredRows.size();
    }


    bool ReaderWin::SetFile(ZFile::tZFileRAMBasePtr pFile, bool _piped)
    {
        if (!pFile)
            return false;

        mpFile = pFile;
        is_piped = _piped;

        rows = ComputeLines();
        if (sCurFilterText.empty())
            filteredRows = rows;
        UpdateFiltered(true);
        gConsole.Invalidate();
        mbWindowInvalid = true;
        Update();

        return true;
    }

    void ReaderWin::DrawToScreen()
    {
        // clear back buffer
        Paint(gConsole.BackBuffer());

        if (filterTextEntryWin.mbVisible)
            filterTextEntryWin.Paint(gConsole.BackBuffer());
        if (findTextEntryWin.mbVisible)
            findTextEntryWin.Paint(gConsole.BackBuffer());
        if (helpTableWin.mbVisible)
            helpTableWin.Paint(gConsole.BackBuffer());

        gConsole.Render();
    }


    ReaderWin::ExitCode ReaderWin::Execute()
    {
        mbSelectionEnabled = true;
        if (!gConsole.Init())
        {
            cout << "Failed to initialize.....aborting\n";
            return ReaderWin::kError;
        }


        // Main loop to read input events
#ifdef _WIN64
        INPUT_RECORD inputRecord[128];
#endif


        ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
        // Clear the raw command buffer and param buffers

        filterTextEntryWin.SetText(sCurFilterText);


        Init(Rect(0, 0, gConsole.Width(), gConsole.Height()));

        UpdateFromConsoleSize();

        ZAttrib kReaderBG(0xFF000000FFff00ff);

        Clear(kReaderBG, false);
        SetEnableFrame(true, kAttribDialogBorder);
        bAutoScrollbar = true;

        rows = ComputeLines();
        if (sCurFilterText.empty())
            filteredRows = rows;
        UpdateFiltered(true);
        Update();

        // for longer and longer idles when the application has no activity
        const uint64_t kIdleInc = 5000;
        const uint64_t kIdleMin = 100;
        const uint64_t kIdleMax = 250000; // 250ms

        uint64_t idleSleep = kIdleMin;

        while (!mbDone)
        {
            gConsole.SetCursorVisible(filterTextEntryWin.mbVisible || findTextEntryWin.mbVisible);
#ifdef _WIN64
            gConsole.SetEnableHotkeyHooks(filterTextEntryWin.mbVisible || findTextEntryWin.mbVisible); 
#endif

            if (gConsole.Update())
            {
                UpdateFromConsoleSize();
                rows = ComputeLines(); // recompute rows
                UpdateFiltered(true);
                UpdateFind(true);
                UpdateCaptions();
            }


            bool bScrolling = ScrollBar::TickActive();
            if (gConsole.Invalid())
            {
                DrawToScreen();
                Update();
                idleSleep = kIdleMin;
            }
            else
            {
                idleSleep += kIdleInc;
            }

            if (bScrolling && idleSleep > ScrollBar::kTickSleepUs)
                idleSleep = ScrollBar::kTickSleepUs;

#ifdef _WIN64
            // Check for hotkey events
            MSG msg;
            if (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
            {
                idleSleep = kIdleMin;
                if (msg.message == WM_HOTKEY)
                {
                    if (msg.wParam == CTRL_V_HOTKEY || msg.wParam == SHIFT_INSERT_HOTKEY)
                    {
                        if (filterTextEntryWin.mbVisible)
                        {
                            filterTextEntryWin.AddUndoEntry();
                            filterTextEntryWin.HandlePaste(GetTextFromClipboard());
                        }
                        else if (findTextEntryWin.mbVisible)
                        {
                            findTextEntryWin.AddUndoEntry();
                            findTextEntryWin.HandlePaste(GetTextFromClipboard());
                        }
                    }
                }
                else
                {
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
            }

            DWORD peeked = 0;
            if (PeekConsoleInput(gConsole.InputHandle(), inputRecord, 128, &peeked) && peeked > 0)
            {
                idleSleep = kIdleMin;

                DWORD readCount = 0;
                if (!ReadConsoleInput(gConsole.InputHandle(), inputRecord, peeked, &readCount))
                {
                    cerr << "Failed to read console input." << endl;
                    return ReaderWin::kError;
                }

                for (DWORD i = 0; i < readCount; i++)
                {
                    const INPUT_RECORD& ir = inputRecord[i];
                    if (ir.EventType == MOUSE_EVENT)
                    {
                        const MOUSE_EVENT_RECORD& event = ir.Event.MouseEvent;
                        OnMouse(event);
                        gConsole.OnMouse(Point((int64_t)event.dwMousePosition.X, (int64_t)event.dwMousePosition.Y));
                    }
                    else if (ir.EventType == KEY_EVENT && ir.Event.KeyEvent.bKeyDown)
                    {
                        int keycode = ir.Event.KeyEvent.wVirtualKeyCode;
                        wchar_t c = ir.Event.KeyEvent.uChar.UnicodeChar;

                        bool bCTRLHeld = GetKeyState(VK_CONTROL) & 0x8000;
                        if (keycode == VK_LEFT)        
                            return ReaderWin::kPrevFile;
                        else if (keycode == VK_RIGHT)  
                            return ReaderWin::kNextFile;
                        else if ((keycode == 'h' || keycode == 'H') && bCTRLHeld)
                            return ReaderWin::kShowHex;

                        OnKey(keycode, c);
                    }
                    else if (ir.EventType == FOCUS_EVENT)
                    {
                        gConsole.SetConsoleHasFocus(ir.Event.FocusEvent.bSetFocus != 0);
                    }
                }
            }
#else
            // Linux: use select() with timeout, then parse ANSI/SGR input
            {
                struct timeval tv;
                tv.tv_sec  = 0;
                tv.tv_usec = (long)idleSleep;
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(STDIN_FILENO, &fds);
                int ready = select(STDIN_FILENO + 1, &fds, nullptr, nullptr, &tv);
                if (ready > 0)
                {
                    idleSleep = kIdleMin;
                    uint8_t rawBuf[256];
                    ssize_t n = read(STDIN_FILENO, rawBuf, sizeof(rawBuf));

                    if (n > 0)
                    {
                        // Lone-ESC detection: wait 50ms for more bytes
                        if (n == 1 && rawBuf[0] == 0x1b)
                        {
                            struct timeval tv2 = { 0, 50000 };
                            fd_set fds2;
                            FD_ZERO(&fds2);
                            FD_SET(STDIN_FILENO, &fds2);
                            if (select(STDIN_FILENO + 1, &fds2, nullptr, nullptr, &tv2) > 0)
                                n += read(STDIN_FILENO, rawBuf + 1, sizeof(rawBuf) - 1);
                            else
                            {
                                OnKey(VK_ESCAPE, 0x1b);
                                n = 0;
                            }
                        }

                        size_t offset = 0;
                        while (offset < (size_t)n)
                        {
                            LinuxEvent ev;
                            size_t consumed = ParseLinuxBytes(rawBuf + offset, (size_t)n - offset, ev);
                            if (consumed == 0) break;
                            offset += consumed;

                            if (ev.type == LinuxEvent::Mouse)
                            {
                                OnMouse(ev.mouse);
                                gConsole.OnMouse(Point((int64_t)ev.mouse.dwMousePosition.X, (int64_t)ev.mouse.dwMousePosition.Y));
                            }
                            else if (ev.type == LinuxEvent::Key)
                            {
                                bool bCTRLHeld = GetKeyState(VK_CONTROL) & 0x8000;
                                if (ev.keycode == VK_LEFT)
                                    return ReaderWin::kPrevFile;
                                else if (ev.keycode == VK_RIGHT)
                                    return ReaderWin::kNextFile;
                                else if (ev.keycode == 'H' && bCTRLHeld)
                                    return ReaderWin::kShowHex;

                                if (ev.keycode != 0)
                                    OnKey(ev.keycode, ev.ch);
                                else if (ev.ch >= 32)
                                    OnKey(0, ev.ch);
                            }
                        }
                    }
                }
                else
                {
                    idleSleep += kIdleInc;
                }
            }
#endif

            if (idleSleep < kIdleMin)
                idleSleep = kIdleMin;
            if (idleSleep > kIdleMax)
                idleSleep = kIdleMax;

            std::this_thread::sleep_for(std::chrono::microseconds(idleSleep));

        }

        gConsole.Shutdown();

        if (is_piped)
        {
            // Only the most recent 32k of longer piped content is printed
            if (mText.length() < 32 * 1024)
            {
                zout << mText;
            }
            else
            {
                zout << "Clipped to last 32k of piped input\n";
                zout << mText.substr(mText.length() - (32 * 1024));
            }
        }
        return ReaderWin::kOK;
    }



    void ReaderWin::SetVisible(bool bVisible)
    {
        if (mbVisible != bVisible)
        {
            mbWindowInvalid = true;

            // if log window is visible, hook CTRL-S for saving (otherwise it is a suspend command to a console app)
            HookCTRL_S(bVisible);
        }

        mbVisible = bVisible;
    }

    void ReaderWin::HookCTRL_S(bool bHook)
    {
        if (bHook == bCTRL_S_Hooked)
            return;

#ifdef _WIN64
        if (bHook)
        {
            if (!RegisterHotKey(nullptr, CTRL_S_HOTKEY, MOD_CONTROL, 'S'))
            {
                std::cerr << "Error registering hotkey:" << GetLastError() << std::endl;
                return;
            }
            bCTRL_S_Hooked = true;
        }
        else
        {
            UnregisterHotKey(nullptr, CTRL_S_HOTKEY);
            bCTRL_S_Hooked = false;
        }
#else
        bCTRL_S_Hooked = bHook;
#endif
    }

    template <typename It>
    Point FindInRange(It begin, It end, const std::wstring& sText)
    {
        for (auto it = begin; it != end; ++it)
        {
            const int64_t row_num = it->first;
            const std::wstring& s = it->second;

            int64_t found = SH::Find(s, sText, false);
            if (found != (int64_t)std::wstring::npos)
            {
                return Point(found, row_num);
            }
        }
        return {};
    }

    Point ReaderWin::FindText(const std::wstring& sText, int direction)
    {
        if (sText.empty() || filteredRows.empty())
            return {};

        Point findPt(cursorColRow);
        if (!findPt.Valid())
            findPt = Point(0, mTopVisibleRow);

        // Locate starting iterator based on row
        auto startIt = filteredRows.begin();
        int64_t rowIndex = 0;

        while (rowIndex < findPt.y && startIt != filteredRows.end())
        {
            ++rowIndex;
            ++startIt;
        }

        if (direction > 0)
        {
            // Search from cursor → end
            if (auto pt = FindInRange(startIt, filteredRows.end(), sText); pt.Valid())
                return pt;

            // Wrap: beginning → cursor
            return FindInRange(filteredRows.begin(), startIt, sText);
        }
        else // Backward
        {
            auto prevIt = startIt;

            if (prevIt != filteredRows.begin())
                --prevIt;
            else
                prevIt = filteredRows.end();   // wrap case: start from last element

            auto rstart = std::make_reverse_iterator(prevIt);
            auto rend = filteredRows.rend();

            // Search backward from (start-1) → beginning
            if (auto pt = FindInRange(rstart, rend, sText); pt.Valid())
                return pt;

            // Wrap: search from end → just before original start
            auto rwrapEnd = std::make_reverse_iterator(startIt);
            return FindInRange(filteredRows.rbegin(), rwrapEnd, sText);
        }
    }


    void ReaderWin::Update()
    {
        UpdateFiltered();
        UpdateFind();

        Rect drawArea;
        GetInnerArea(drawArea);
        int64_t filteredCount = GetFilteredCount();
        if (mTopVisibleRow > filteredCount - drawArea.h())
            SetTopLineVisible(filteredCount - drawArea.h());
        if (mTopVisibleRow < 0)
            SetTopLineVisible(0);


        if (viewTopLine != mTopVisibleRow)
        {
            viewTopLine = mTopVisibleRow;
            mbWindowInvalid = true;
        }

        if (!mbVisible || !mbWindowInvalid)
            return;

        UpdateCaptions();
    }

    void ReaderWin::UpdateCaptions()
    {
        Rect drawArea;
        GetInnerArea(drawArea);

        int64_t entryCount = GetFilteredCount();
        int64_t viewing = mTopVisibleRow + 1;
        if (viewing > entryCount)
            viewing = entryCount;
        int64_t bottom = mTopVisibleRow + drawArea.h();
        if (entryCount < drawArea.h())
            bottom = entryCount;


        wstring sHighlightCaption;
        if (sCurFilterText.empty())
        {
            if (bShowLineNumbers)
                positionCaption[WinBase::Position::RB] = L"Total Lines (" + to_wstring(entryCount) + L")";
            else
                positionCaption[WinBase::Position::RB] = L"Total Lines (" + to_wstring(viewing) + L"-" + to_wstring(bottom) + L"/" + to_wstring(entryCount) + L")";
        }
        else
        {
            positionCaption[WinBase::Position::RB] = L"Filtered: " + sCurFilterText + L" (" + to_wstring(viewing) + L"-" + to_wstring(bottom) + L"/" + to_wstring(entryCount) + L")";
        }

        wstring sLineNumbersCaption;
        if (bShowLineNumbers)
            sLineNumbersCaption = L"[CTRL-L:Line numbers ON]";
        else
            sLineNumbersCaption = L"[CTRL-L:Line numbers OFF]";


        if (!sCurFindText.empty())
            positionCaption[WinBase::Position::LB] = L"Found: " + std::to_wstring(nCurFindCount) + L" instances of " + sCurFindText + L" ";
        else
            positionCaption[WinBase::Position::LB] = L"[CTRL-H:Hex View][CTRL-F:Find][SHIFT-F:Filter]" + sHighlightCaption + sLineNumbersCaption;

        if (filterTextEntryWin.mbVisible)
        {
            filterTextEntryWin.positionCaption[WinBase::Position::LT] = L"Filter:";
            filterTextEntryWin.positionCaption[WinBase::Position::RB] = L"[ESC-Clear Filter][ENTER-Set Filter]";
            positionCaption[WinBase::Position::LB].clear();
        }
        if (findTextEntryWin.mbVisible)
        {
            findTextEntryWin.positionCaption[WinBase::Position::LT] = L"Find:";
            findTextEntryWin.positionCaption[WinBase::Position::RB] = L"[ESC-Done][ENTER/F3-Find Next]";
            positionCaption[WinBase::Position::LB].clear();
        }
    }

    bool ReaderWin::OnMouse(MOUSE_EVENT_RECORD event)
    {
        COORD localcoord = event.dwMousePosition;
        localcoord.X -= (SHORT)mArea.l;
        localcoord.Y -= (SHORT)mArea.t;

        if (helpTableWin.mbVisible && helpTableWin.IsOver(localcoord.X, localcoord.Y))
        {
            return helpTableWin.OnMouse(event);
        }
        if (findTextEntryWin.mbVisible && findTextEntryWin.IsOver(localcoord.X, localcoord.Y))
        {
            return findTextEntryWin.OnMouse(event);
        }
        if (filterTextEntryWin.mbVisible && filterTextEntryWin.IsOver(localcoord.X, localcoord.Y))
        {
            return filterTextEntryWin.OnMouse(event);
        }



        if (event.dwEventFlags == MOUSE_WHEELED)
        {
            int64_t wheelDelta = (short)HIWORD(event.dwButtonState);
            if (wheelDelta < 0)
            {
                SetTopLineVisible(mTopVisibleRow + mArea.h() / 4);
            }
            else
            {
                SetTopLineVisible(mTopVisibleRow - mArea.h() / 4);
            }
            mbWindowInvalid = true;
            gConsole.Invalidate();

            Update();
            return true;
        }

        return WinBase::OnMouse(event);
    }

    bool ReaderWin::OnKey(int keycode, wchar_t c)
    {
        bool bHandled = false;
        Rect drawArea;
        GetInnerArea(drawArea);

        bool bCTRLHeld = GetKeyState(VK_CONTROL) & 0x8000;
        bool bShiftHeld = GetKeyState(VK_SHIFT) & 0x8000;
        int64_t entryCount = GetFilteredCount();

        gConsole.Invalidate();

        if (filterTextEntryWin.mbVisible && !bHandled)
            bHandled = filterTextEntryWin.OnKey(keycode, c);
        if (findTextEntryWin.mbVisible && !bHandled)
            bHandled = findTextEntryWin.OnKey(keycode, c);
        if (helpTableWin.mbVisible && !bHandled)
            bHandled = helpTableWin.OnKey(keycode, c);

        if (filterTextEntryWin.mbVisible)
        {
            if (filterTextEntryWin.mbCanceled)
                filterTextEntryWin.SetText(L"");

            if (filterTextEntryWin.mbCanceled || filterTextEntryWin.mbDone)
            {
                filterTextEntryWin.SetVisible(false);
                filterTextEntryWin.mbCanceled = false;
                filterTextEntryWin.mbDone = false;
                mbWindowInvalid = true;
            }
        }

        if (findTextEntryWin.mbVisible)
        {
            if (findTextEntryWin.mbCanceled || findTextEntryWin.mbDone)
            {
                if (findTextEntryWin.mbCanceled)
                    findTextEntryWin.SetText({});

                UpdateFind(true);
                findTextEntryWin.SetVisible(false);
                findTextEntryWin.mbCanceled = false;
                findTextEntryWin.mbDone = false;
                mbWindowInvalid = true;
            }
        }

        if (helpTableWin.mbCanceled || helpTableWin.mbDone)
        {
            helpTableWin.SetVisible(false);
            helpTableWin.mbCanceled = false;
            helpTableWin.mbDone = false;
            mbWindowInvalid = true;
        }

        if (!bHandled)
        {
            if (keycode == VK_UP)
            {
                SetTopLineVisible(mTopVisibleRow - 1);
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == VK_DOWN)
            {
                SetTopLineVisible(mTopVisibleRow + 1);
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == VK_HOME)
            {
                SetTopLineVisible(0);
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == VK_PRIOR)
            {
                SetTopLineVisible(mTopVisibleRow - drawArea.h());
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == VK_NEXT)
            {
                SetTopLineVisible(mTopVisibleRow + drawArea.h());
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == VK_END)
            {
                SetTopLineVisible(entryCount - drawArea.h());
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == 'f' || keycode == 'F')
            {
                if (bShiftHeld)
                {
                    if (!filterTextEntryWin.mbVisible)
                    {
                        filterTextEntryWin.Clear(ZAttrib(0xff999944ffffffff));
                        filterTextEntryWin.SetArea(Rect(mArea.l + 11, mArea.t+1, mArea.l + mArea.w() - 11, mArea.t+4));
                        filterTextEntryWin.SetEnableFrame(true, kAttribDialogBorder);
                        filterTextEntryWin.SetVisible();
                        mbWindowInvalid = true;
                    }
                    bHandled = true;
                }
                else if (bCTRLHeld)
                {
                    if (!findTextEntryWin.mbVisible)
                    {
                        findTextEntryWin.Clear(ZAttrib(0xff666699ffffffff));
                        findTextEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + mArea.h() - 3, mArea.l + mArea.w() - 11, mArea.t + mArea.h()));
                        findTextEntryWin.SetEnableFrame(true, kAttribDialogBorder);
                        findTextEntryWin.SetVisible();
                        mbWindowInvalid = true;
                    }
                    bHandled = true;
                }
            }
            // '/' opens find — alias for Ctrl-F (VS Code intercepts Ctrl-F)
            else if (c == L'/' && !bCTRLHeld && !bShiftHeld &&
                     !findTextEntryWin.mbVisible && !filterTextEntryWin.mbVisible)
            {
                findTextEntryWin.Clear(ZAttrib(0xff666699ffffffff));
                findTextEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + mArea.h() - 3, mArea.l + mArea.w() - 11, mArea.t + mArea.h()));
                findTextEntryWin.SetEnableFrame(true, kAttribDialogBorder);
                findTextEntryWin.SetVisible();
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == 'h' || keycode == 'H')
            {
                if (bCTRLHeld)
                {
                    highlight = !highlight;
                    mbWindowInvalid = true;
                }
            }
            else if (keycode == 'l' || keycode == 'L')
            {
                if (bCTRLHeld)
                {
                    bShowLineNumbers = !bShowLineNumbers;
                    mbWindowInvalid = true;
                }
            }
            else if (keycode == VK_ESCAPE)
            {
                if (!sCurFindText.empty())
                {
                    // clear search
                    findTextEntryWin.SetText({});
                    sCurFindText.clear();
                    UpdateFind(true);
                    UpdateCaptions();
                    return true;
                }

                mbDone = true;
                mbVisible = false;
                return true;
            }
            else if (keycode == VK_F2)
            {
                ShowEnvVars();
                return true;
            }
            else if (keycode == VK_F3)
            {
                wstring sFind = findTextEntryWin.GetText();

                int direction = bShiftHeld ? -1 : 1;

                cursorColRow = FindText(sFind, direction);
                if (cursorColRow.Valid() && cursorColRow.y < mTopVisibleRow)
                {
                    mTopVisibleRow = cursorColRow.y;
                }
                else if (cursorColRow.Valid() && cursorColRow.y > (mTopVisibleRow + drawArea.h()))
                {
                    mTopVisibleRow = cursorColRow.y - drawArea.h();
                }
                mbWindowInvalid = true;
            }
        }

        Update();
        return bHandled;
    }

    void ReaderWin::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible || !mbWindowInvalid)
            return;

        WinBase::BasePaint();


        int64_t filteredCount = GetFilteredCount();

        Rect drawArea;
        GetInnerArea(drawArea);

        tRowPairList::iterator it = filteredRows.begin();
        int64_t startrow = 0;
        while (startrow < mTopVisibleRow && it != filteredRows.end())
        {
            startrow++;
            it++;
        }

        wstring sFindText = findTextEntryWin.GetText();

        size_t longestLineNum = to_wstring(filteredRows.size()).length();

        int64_t drawrow = drawArea.t;
        int64_t endrow = drawArea.b;
        while (drawrow < endrow && it != filteredRows.end())
        {
            if (drawrow < mArea.h() - 1 && it != filteredRows.end())
            {
                int64_t row_num = (*it).first;
                wstring s = (*it).second;


                if (!sFindText.empty())
                {

                    if (row_num == cursorColRow.y)
                    {
                        size_t i = 0;
                        size_t filtLen = sFindText.length();
                        size_t colLen = wstring(ANSI_BLACK ANSI_BG_YELLOW).length();
                        while (i < s.length())
                        {
                            if (SH::Compare(s.substr(i, filtLen), sFindText, false))
                            {
                                s.insert(i + filtLen, ANSI_RESET);
                                s.insert(i, ANSI_BLACK ANSI_BG_YELLOW);
                                i += filtLen + colLen * 2;
                            }
                            i++;
                        }
                    }
                    else  if (highlight)
                    {
                        size_t i = 0;
                        size_t filtLen = sFindText.length();
                        size_t colLen = wstring(ANSI_YELLOW).length();
                        while (i < s.length())
                        {
                            if (SH::Compare(s.substr(i, filtLen), sFindText, false))
                            {
                                s.insert(i + filtLen, ANSI_RESET);
                                s.insert(i, ANSI_YELLOW);
                                i += filtLen + colLen * 2;
                            }
                            i++;
                        }
                    }
                }

                int64_t x = drawArea.l;
                if (bShowLineNumbers)
                {
                    wstring sNum(to_wstring(row_num));
                    DrawClippedAnsiText(Rect(x, drawrow, drawArea.r, drawrow + 1), Style::Subsection.col() + to_wstring(row_num) + ANSI_RESET, false, &drawArea);
                    x += longestLineNum + 1;
                }
                DrawClippedAnsiText(Rect(x, drawrow, drawArea.r, drawrow + 1), s, false, &drawArea);
                drawrow++;
                it++;
            }
        }

        if (filteredCount > drawArea.h())
        {
            Rect sb(drawArea.r, drawArea.t, drawArea.r + 1, drawArea.b);    // drawArea is reduced by 1 for scrollbar
            scrollBar->Update(sb, 0, filteredCount - drawArea.h(), mTopVisibleRow);
            scrollBar->mbVisible = true;
        }
        else
            scrollBar->mbVisible = false;

        WinBase::RenderToBackBuf(backBuf);
        gConsole.Invalidate();
        mbWindowInvalid = false;
    }


    bool ReaderWin::UpdateFromConsoleSize()
    {
        mbWindowInvalid = true;

        int64_t w = gConsole.Width();
        int64_t h = gConsole.Height();


        if (w < 1)
            w = 1;
        if (h < 8)
            h = 8;


        Rect viewRect(0, 0, w, h);
        SetArea(viewRect);

        helpTableWin.Clear(kAttribHelpBG, true);
        helpTableWin.SetArea(viewRect);
        helpTableWin.SetEnableFrame(true, kAttribDialogBorder);
        helpTableWin.bAutoScrollbar = true;


        if (filterTextEntryWin.mbVisible)
            filterTextEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + 1, mArea.l + mArea.w() - 11, mArea.t + 4));
        if (findTextEntryWin.mbVisible)
            findTextEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + mArea.h() - 3, mArea.l + mArea.w() - 11, mArea.t + mArea.h()));

        Update();
        return true;
    }
};