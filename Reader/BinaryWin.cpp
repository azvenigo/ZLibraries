#include "BinaryWin.h"
#include "zhelpers/file/ZFile.h"
#include "zhelpers/file/ZFileMMIO.h"

#ifndef _WIN64
    #include <sys/select.h>
    #include <unistd.h>
#endif

using namespace std;

namespace CLP
{
    namespace
    {
        wchar_t ByteToPreviewChar(uint8_t c)
        {
            if (SH::isVisibleAscii((char)c))
                return (wchar_t)c;

            switch (c)
            {
            case 0:    return L'␀';
            case '\r': return L'␍';
            case '\n': return L'␊';
            case '\t': return L'␉';
            case ' ':  return L' ';
            default:   return L'░';
            }
        }
    }

    void BinaryWin::UpdateFind(bool bForce)
    {
        if (findBytesEntryWin.mbVisible && !bForce)
            return;

        // skip if not being forced or the find window is visible
        if (!bForce && findBytesEntryWin.GetText() == sCurFindBytes)
            return;

        sCurFindBytes = findBytesEntryWin.GetText();
        if (curFindOffset >= 0 && !sCurFindBytes.empty())  // found?
            SetViewOffset(curFindOffset);

        mbWindowInvalid = true;
    }

    void BinaryWin::UpdateColumnCount(bool bForce)
    {
        int64_t visible_off_before = mTopVisibleRow * drawColumns;

        int64_t cols = SH::ToInt(columnSelectionWin.GetSelection());
        if (bForce || cols != drawColumns )
        {
            if (cols >= 2 && cols <= mArea.w())
                drawColumns = cols;
            gConsole.Invalidate();
            mbWindowInvalid = true;
        }

        int64_t endOffset = mpFile->GetFileSize();
        int64_t rows = (endOffset + drawColumns - 1) / drawColumns;
        mTextArea.l = 0;
        mTextArea.t = 0;
        mTextArea.r = mArea.w();
        mTextArea.b = rows;

        SetTopLineVisible(visible_off_before / drawColumns);

    }


    bool BinaryWin::SetFile(ZFile::tZFilePtr pFile)
    {
        if (!pFile)
            return false;

        mpFile = pFile;
        mSelectionAnchor = -1;
        mSelectionEnd = -1;
        mSelectionPane = BinarySelectionPane::kNone;
        mbMouseCapturing = false;

        UpdateColumnCount(true);

        return true;
    }

    void BinaryWin::SetViewOffset(int64_t offset)
    {
        Rect drawArea;
        GetInnerArea(drawArea);

        int64_t endOffset = mpFile->GetFileSize();
        int64_t rows = (endOffset + drawColumns - 1) / drawColumns;

        int64_t lastViewableRow = (rows - drawArea.h());
        if (lastViewableRow < 0)
            lastViewableRow = 0;

        int64_t topVisible = offset / drawColumns;

        if (offset < 0)
            topVisible = 0;
        else if (offset/drawColumns > lastViewableRow)
            topVisible = lastViewableRow;
        else
            topVisible = offset/drawColumns;

        if (mTopVisibleRow != topVisible)
        {
            SetTopLineVisible(topVisible);
            mbWindowInvalid = true;
            gConsole.Invalidate();
        }
    }


    void BinaryWin::DrawToScreen()
    {
        // clear back buffer
        Paint(gConsole.BackBuffer());

        if (findBytesEntryWin.mbVisible)
            findBytesEntryWin.Paint(gConsole.BackBuffer());
        else if (columnSelectionWin.mbVisible)
            columnSelectionWin.Paint(gConsole.BackBuffer());
        if (helpTableWin.mbVisible)
            helpTableWin.Paint(gConsole.BackBuffer());

        gConsole.Render();
    }


    BinaryWin::BinaryWin() : WinInfo()
    {
        curFindOffset = -1;
    }

    BinaryWin::~BinaryWin()
    {
        if (mWorker.joinable())
            mWorker.join();
    }


    BinaryWin::ExitCode BinaryWin::Execute()
    {
        // BinaryWin owns byte-based selection; WinBase's screen-cell selection
        // would include addresses and spacing that do not represent file data.
        mbSelectionEnabled = false;
        if (!gConsole.Init())
        {
            cout << "Failed to initialize.....aborting\n";
            return ExitCode::kError;
        }


        // Main loop to read input events
#ifdef _WIN64
        INPUT_RECORD inputRecord[128];
#endif


        ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
        // Clear the raw command buffer and param buffers

        UpdateFromConsoleSize(true);

        ZAttrib kReaderBG(0xFF000000FFff00ff);

        Clear(kReaderBG, false);
        SetEnableFrame(true, kAttribDialogBorder);
        bAutoScrollbar = true;

        Update();

        // for longer and longer idles when the application has no activity
        const uint64_t kIdleInc = 5000;
        const uint64_t kIdleMin = 100;
        const uint64_t kIdleMax = 250000; // 250ms

        uint64_t idleSleep = kIdleMin;

        while (!mbDone)
        {
            gConsole.SetCursorVisible(findBytesEntryWin.mbVisible);

#ifdef _WIN64
            gConsole.SetEnableHotkeyHooks(findBytesEntryWin.mbVisible);
#endif
            if (UpdateFromConsoleSize())
            {
                UpdateColumnCount(true);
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
                        if (findBytesEntryWin.mbVisible)
                        {
                            findBytesEntryWin.AddUndoEntry();
                            findBytesEntryWin.HandlePaste(GetTextFromClipboard());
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
                    return ExitCode::kError;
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
                            return BinaryWin::kPrevFile;
                        else if (keycode == VK_RIGHT)
                            return BinaryWin::kNextFile;
                        else if ((keycode == 'h' || keycode == 'H') && bCTRLHeld)
                            return BinaryWin::kShowText;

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
                                    return BinaryWin::kPrevFile;
                                else if (ev.keycode == VK_RIGHT)
                                    return BinaryWin::kNextFile;
                                else if (ev.keycode == 'H' && bCTRLHeld)
                                    return BinaryWin::kShowText;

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

        return ExitCode::kOK;
    }



    void BinaryWin::SetVisible(bool bVisible)
    {
        if (mbVisible != bVisible)
        {
            mbWindowInvalid = true;
        }

        mbVisible = bVisible;
    }

    void BinaryWin::CountSequence(const uint8_t* data, int64_t dataSize, const std::vector<uint8_t>& pattern)
    {
        mCountDone = false;
        mCountResult = 0;
        if (!data || pattern.empty() || dataSize < (int64_t)pattern.size())
        {
            mCounting = false;
            mCountDone = true;
            return;
        }

        mCounting = true;

        const uint8_t* pPos = data;
        const uint8_t* pLastPossible = data + dataSize - pattern.size();

        while (pPos <= pLastPossible)
        {
            const uint8_t* pFound = FindInRange(pPos, pLastPossible, (const uint8_t*)&pattern[0], (int64_t)pattern.size());
            if (pFound == nullptr)
                break;

            ++mCountResult;

            // Move past this match
            pPos = pFound + pattern.size();
        }

        mCountDone = true;
        mCounting = false;
    }

    int64_t BinaryWin::DataStartXForVisibleRow(int64_t visibleRow) const
    {
        Rect drawArea;
        GetInnerArea(drawArea);

        int64_t x = drawArea.l;
        if (bShowLineNumbers)
        {
            const int64_t rowOffset = (mTopVisibleRow + visibleRow) * drawColumns;
            x += (int64_t)SH::ToHexString((uint32_t)rowOffset).length() + 1;
        }
        return x;
    }

    BinaryCellHit BinaryWin::HitTestByte(const Point& pt) const
    {
        if (!mpFile)
            return {};

        Rect drawArea;
        GetInnerArea(drawArea);
        if (!drawArea.IsInside(pt.x, pt.y))
            return {};

        const int64_t visibleRow = pt.y - drawArea.t;
        return HitTestBinaryCell(
            pt.x,
            visibleRow,
            mTopVisibleRow,
            DataStartXForVisibleRow(visibleRow),
            drawColumns,
            mpFile->GetFileSize());
    }

    bool BinaryWin::HasByteSelection() const
    {
        return mSelectionAnchor >= 0 && mSelectionEnd >= 0 && mSelectionPane != BinarySelectionPane::kNone;
    }

    void BinaryWin::ClearByteSelection()
    {
        mSelectionAnchor = -1;
        mSelectionEnd = -1;
        mSelectionPane = BinarySelectionPane::kNone;
        mbMouseCapturing = false;
        mbWindowInvalid = true;
        gConsole.Invalidate();
    }

    std::wstring BinaryWin::GetSelectedByteText(BinarySelectionPane pane)
    {
        if (!HasByteSelection() || !mpFile)
            return {};

        const int64_t first = std::min(mSelectionAnchor, mSelectionEnd);
        const int64_t last = std::max(mSelectionAnchor, mSelectionEnd);
        const int64_t count = last - first + 1;
        std::vector<uint8_t> bytes((size_t)count);
        int64_t bytesRead = 0;
        if (mpFile->Read(first, count, bytes.data(), bytesRead) || bytesRead != count)
            return {};

        std::wstring selected;
        if (pane == BinarySelectionPane::kAscii)
        {
            selected.reserve((size_t)count);
            for (uint8_t byte : bytes)
                selected.push_back(ByteToPreviewChar(byte));
        }
        else
        {
            static constexpr wchar_t digits[] = L"0123456789ABCDEF";
            selected.reserve((size_t)(count * 3 - 1));
            for (size_t i = 0; i < bytes.size(); ++i)
            {
                if (i > 0)
                    selected.push_back(L' ');
                selected.push_back(digits[bytes[i] >> 4]);
                selected.push_back(digits[bytes[i] & 0x0f]);
            }
        }
        return selected;
    }

    void BinaryWin::ApplyByteSelectionHighlight()
    {
        if (!HasByteSelection() || !mpFile)
            return;

        Rect drawArea;
        GetInnerArea(drawArea);
        const int64_t first = std::max(
            std::min(mSelectionAnchor, mSelectionEnd),
            mTopVisibleRow * drawColumns);
        const int64_t visibleEnd = (mTopVisibleRow + drawArea.h()) * drawColumns - 1;
        const int64_t last = std::min(
            std::max(mSelectionAnchor, mSelectionEnd),
            std::min(visibleEnd, mpFile->GetFileSize() - 1));

        int64_t cachedVisibleRow = -1; // visibleRow is always >= 0 here since `first` is clamped to mTopVisibleRow
        int64_t cachedDataStart = 0;
        for (int64_t offset = first; offset <= last; ++offset)
        {
            const int64_t absoluteRow = offset / drawColumns;
            const int64_t visibleRow = absoluteRow - mTopVisibleRow;
            const int64_t column = offset % drawColumns;
            const int64_t y = drawArea.t + visibleRow;
            if (visibleRow != cachedVisibleRow)
            {
                cachedDataStart = DataStartXForVisibleRow(visibleRow);
                cachedVisibleRow = visibleRow;
            }
            const int64_t dataStart = cachedDataStart;
            const int64_t hexX = BinaryHexDigitX(dataStart, column);
            const int64_t asciiX = BinaryAsciiX(dataStart, drawColumns, column);

            if (drawArea.IsInside(hexX, y))
                mBuffer[(size_t)(y * mArea.w() + hexX)].attrib = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
            if (drawArea.IsInside(hexX + 1, y))
                mBuffer[(size_t)(y * mArea.w() + hexX + 1)].attrib = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
            if (drawArea.IsInside(asciiX, y))
                mBuffer[(size_t)(y * mArea.w() + asciiX)].attrib = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
        }
    }


    void BinaryWin::StartCountAsync(const uint8_t* data, int64_t dataSize, std::vector<uint8_t> needle)
    {
        if (mCounting.exchange(true))
            return; // already running

        mCountDone = false;
        mCountResult = 0;

        // Clean up previous thread if needed
        if (mWorker.joinable())
            mWorker.join();

        mWorker = std::thread([=, this]()
            {
                CountSequence(data, dataSize, needle);
                mbWindowInvalid = true;
                UpdateCaptions();
                gConsole.Invalidate();
            });
    }

    // Horspool implementation of finding pattern in binary data
    const uint8_t* BinaryWin::FindInRange(const uint8_t* pStart, const uint8_t* pEnd, const uint8_t* pPattern, int64_t patSize)
    {
        int64_t skip[256];
        for (int64_t i = 0; i < 256; ++i)
            skip[i] = patSize;

        if (pStart < pEnd)
        {
            // forward search
            int64_t dataSize = pEnd - pStart;

            if (patSize == 0 || dataSize < patSize)
                return nullptr;

            for (int64_t i = 0; i + 1 < patSize; ++i)
                skip[pPattern[i]] = patSize - 1 - i;

            int64_t i = 0;
            while (i <= dataSize - patSize)
            {
                uint8_t last = pStart[i + patSize - 1];
                if (last == pPattern[patSize - 1] &&
                    memcmp(pStart + i, pPattern, (size_t)patSize - 1) == 0)
                {
                    return pStart + i;
                }
                i += skip[last];
            }
        }
        else
        {
            // backward search
            int64_t dataSize = pStart - pEnd;

            // Build skip table using pattern[1..m-1]
            for (int64_t i = 1; i < patSize; ++i)
            {
                skip[pPattern[i]] = i;
            }

            // Start at the last possible aligned position
            int64_t i = dataSize - patSize;

            while (i >= 0)
            {
                uint8_t first = pEnd[i];

                if (first == pPattern[0] &&
                    memcmp(pEnd + i + 1, pPattern + 1, (size_t)patSize - 1) == 0)
                {
                    return pEnd + i;
                }

                i -= skip[first];
            }
        }

        return nullptr;
    }

    int64_t BinaryWin::FindBytes(const tBytes& bytes, int64_t direction)
    {
        if (!mpFile || bytes.empty())
            return -1;

        Rect drawArea;
        GetInnerArea(drawArea);

        int64_t viewOffset = mTopVisibleRow * drawColumns;
        int64_t endViewOffset = (mTopVisibleRow + drawArea.h()) * drawColumns;

        int64_t searchOffset = curFindOffset;

        if (searchOffset < viewOffset)
            searchOffset = viewOffset;
        else if (searchOffset > endViewOffset)
            searchOffset = endViewOffset;


        uint8_t* pStartFile = dynamic_cast<ZFile::ZFileMMIO*> (mpFile.get())->GetBuffer();
        uint8_t* pEndFile = pStartFile + mpFile->GetFileSize();
        uint8_t* pWalker = pStartFile + searchOffset;
        const uint8_t* pPattern = &bytes[0];
        int64_t patternSize = (int64_t)bytes.size();


        if (direction > 0)
        {
            if (pWalker < pEndFile - patternSize)
            {
                // Search from cursor → end
                if (const uint8_t* pt = FindInRange(pWalker+1, pEndFile, pPattern, patternSize); pt != nullptr)
                {
                    return pt - pStartFile;
                }
            }

            // Wrap: beginning → cursor
            if (const uint8_t* pt = FindInRange(pStartFile, pWalker+patternSize, pPattern, patternSize); pt != nullptr)
            {
                return pt - pStartFile;
            }

            return -1;
        }
        else // Backward
        {
            if (pWalker > pStartFile)
            {
                // Search backward from (start-1) → beginning
                if (const uint8_t* pt = FindInRange(pWalker - 1, pStartFile, pPattern, patternSize); pt != nullptr)
                {
                    return pt - pStartFile;
                }
            }

            // Wrap: search from end → just before original start
            if (const uint8_t* pt = FindInRange(pEndFile - bytes.size() - 1, pWalker, pPattern, patternSize); pt != nullptr)
            {
                return pt - pStartFile;
            }
        }

        return -1;
    }

    void BinaryWin::Update()
    {
        UpdateFind();
        UpdateColumnCount();

        Rect drawArea;
        GetInnerArea(drawArea);

        if (mTopVisibleRow != renderedTopVisibleLine)
        {
            renderedTopVisibleLine = mTopVisibleRow;
            mbWindowInvalid = true;
        }

        if (!mbVisible || !mbWindowInvalid)
            return;

        UpdateCaptions();
    }

    void BinaryWin::UpdateCaptions()
    {
        Rect drawArea;
        GetInnerArea(drawArea);


        wstring sLineNumbersCaption;
        if (bShowLineNumbers)
            sLineNumbersCaption = L"[CTRL-L:Address ON]";
        else
            sLineNumbersCaption = L"[CTRL-L:Address OFF]";


        positionCaption[WinBase::Position::LB] = L"[CTRL-H:Text View][CTRL-F:Find]" + sLineNumbersCaption + L"[SHIFT-C:Columns]";

        if (findBytesEntryWin.mbVisible)
        {
            findBytesEntryWin.positionCaption[WinBase::Position::LT] = L"Find:";
            positionCaption[WinBase::Position::LB].clear();
            positionCaption[WinBase::Position::RB].clear();
        }

        if (highlight)
        {
            if (mCounting)
                positionCaption[WinBase::Position::RB] = L"Counting matches... Cursor Offset: " + SH::ToHexString((uint64_t)curFindOffset);
            else if (curFindOffset >= 0)
                positionCaption[WinBase::Position::RB] = L"Match count:" + SH::FromIntW(mCountResult) + L" Offset: " + SH::ToHexString((uint64_t)curFindOffset);
        }
        else
        {
            if (curFindOffset >= 0)
                positionCaption[WinBase::Position::RB] = L"Cursor Offset: " + SH::ToHexString((uint64_t)curFindOffset);
        }
    }

    bool BinaryWin::OnMouse(MOUSE_EVENT_RECORD event)
    {
        Point localcoord(event.dwMousePosition.X, event.dwMousePosition.Y);
        localcoord.x -= (SHORT)mArea.l;
        localcoord.y -= (SHORT)mArea.t;

        if (findBytesEntryWin.IsOver(localcoord.x, localcoord.y))
        {
            return findBytesEntryWin.OnMouse(event);
        }
        else if (columnSelectionWin.IsOver(localcoord.x, localcoord.y))
        {
            return columnSelectionWin.OnMouse(event);
        }
        else if (helpTableWin.IsOver(localcoord.x, localcoord.y))
        {
            return helpTableWin.OnMouse(event);
        }

        if (event.dwEventFlags == MOUSE_WHEELED)
        {
            int32_t wheelDelta = (short)HIWORD(event.dwButtonState);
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
        else if (event.dwEventFlags == MOUSE_MOVED && mbMouseCapturing)
        {
            BinaryCellHit hit = HitTestByte(localcoord);
            if (hit.Valid())
                mSelectionEnd = hit.offset;
            mbWindowInvalid = true;
            gConsole.Invalidate();
            return true;
        }
        else if (event.dwEventFlags == 0)
        {
            if (event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED)
            {
                BinaryCellHit hit = HitTestByte(localcoord);
                if (!hit.Valid())
                {
                    if (HasByteSelection())
                        ClearByteSelection();
                    return WinBase::OnMouse(event);
                }

                mSelectionAnchor = hit.offset;
                mSelectionEnd = hit.offset;
                mSelectionPane = hit.pane;
                mbMouseCapturing = true;
                curFindOffset = hit.offset;
                highlight = false;
                UpdateCaptions();
                mbWindowInvalid = true;
                gConsole.Invalidate();
                return true;
            }
            else if (event.dwButtonState == RIGHTMOST_BUTTON_PRESSED && HasByteSelection())
            {
                std::wstring selected = GetSelectedByteText(mSelectionPane);
                if (!selected.empty())
                    CopyTextToClipboard(selected);
                ClearByteSelection();
                return true;
            }
            else if (event.dwButtonState == 0 && mbMouseCapturing)
            {
                BinaryCellHit hit = HitTestByte(localcoord);
                if (hit.Valid())
                    mSelectionEnd = hit.offset;
                mbMouseCapturing = false;
                mbWindowInvalid = true;
                gConsole.Invalidate();
                return true;
            }
        }


        return WinBase::OnMouse(event);
    }

    bool BinaryWin::OnKey(int keycode, wchar_t c)
    {
        bool bHandled = false;
        Rect drawArea;
        GetInnerArea(drawArea);

        bool bCTRLHeld = GetKeyState(VK_CONTROL) & 0x8000;
        bool bShiftHeld = GetKeyState(VK_SHIFT) & 0x8000;

        gConsole.Invalidate();

        if (findBytesEntryWin.mbVisible && !bHandled)
            bHandled = findBytesEntryWin.OnKey(keycode, c);
        if (helpTableWin.mbVisible && !bHandled)
            bHandled = helpTableWin.OnKey(keycode, c);
        if (columnSelectionWin.mbVisible && !bHandled)
            bHandled = columnSelectionWin.OnKey(keycode, c);

        if (findBytesEntryWin.mbVisible)
        {
            if (findBytesEntryWin.mbDone)
            {
                findBytesEntryWin.SetVisible(false);
                findBytesEntryWin.mbDone = false;
                int direction = bShiftHeld ? -1 : 1;
                FindNext(direction);
                uint8_t* pStartFile = dynamic_cast<ZFile::ZFileMMIO*> (mpFile.get())->GetBuffer();

                StartCountAsync(pStartFile, mpFile->GetFileSize(), SH::FromByteString(sCurFindBytes));

                mbWindowInvalid = true;
            }

            if (findBytesEntryWin.mbCanceled)
            {
                findBytesEntryWin.SetVisible(false);
                findBytesEntryWin.mbCanceled = false;
                findBytesEntryWin.mbDone = false;
                mbWindowInvalid = true;
            }
        }

        if (columnSelectionWin.mbDone || columnSelectionWin.mbCanceled)
        {
            columnSelectionWin.SetVisible(false);
            columnSelectionWin.mbDone = false;
            columnSelectionWin.mbCanceled = false;
            mbWindowInvalid = true;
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
                SetTopLineVisible(mpFile->GetFileSize() / drawColumns);
                mbWindowInvalid = true;
                bHandled = true;
            }
            else if (keycode == 'c' || keycode == 'C')
            {
                if (bShiftHeld)
                {
                    ShowColumnSelectionListbox();
                }
            }
            else if (keycode == 'f' || keycode == 'F')
            {
                if (bCTRLHeld)
                {
                    if (!findBytesEntryWin.mbVisible)
                    {
                        findBytesEntryWin.Clear(ZAttrib(0xff222244ffffffff));
                        findBytesEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + 2, mArea.l + mArea.w() - 11, mArea.t + 5));
                        findBytesEntryWin.SetEnableFrame(true, kAttribDialogBorder);
                        findBytesEntryWin.SetVisible();

                        // Byte search always expects hexadecimal input, even when
                        // the selection originated in the preview pane.
                        wstring sSelection = GetSelectedByteText(BinarySelectionPane::kHex);
                        if (!sSelection.empty())
                        {
                            ClearByteSelection();
                            findBytesEntryWin.SetText(sSelection);
                            FindNext();
                        }

                        mbWindowInvalid = true;
                    }
                    bHandled = true;
                }
            }
            // '/' opens find — alias for Ctrl-F (VS Code intercepts Ctrl-F)
            else if (c == L'/' && !bCTRLHeld && !bShiftHeld && !findBytesEntryWin.mbVisible)
            {
                findBytesEntryWin.Clear(ZAttrib(0xff222244ffffffff));
                findBytesEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + 2, mArea.l + mArea.w() - 11, mArea.t + 5));
                findBytesEntryWin.SetEnableFrame(true, kAttribDialogBorder);
                findBytesEntryWin.SetVisible();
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
                if (findBytesEntryWin.mbVisible || highlight)
                {
                    findBytesEntryWin.SetVisible(false);
                    highlight = false;
                    UpdateCaptions();
                    mbWindowInvalid = true;
                    gConsole.Invalidate();
                    return true;
                }

                if (columnSelectionWin.mbVisible)
                {
                    columnSelectionWin.SetVisible(false);
                    columnSelectionWin.mbDone = false;
                    columnSelectionWin.mbCanceled = false;
                    mbWindowInvalid = true;
                    gConsole.Invalidate();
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
                int direction = bShiftHeld ? -1 : 1;
                FindNext(direction);
            }
        }

        Update();
        return bHandled;
    }

    void BinaryWin::FindNext(int64_t direction)
    {
        wstring sFind = findBytesEntryWin.GetText();
        tBytes findBytes = SH::FromByteString(sFind);

        int64_t next = FindBytes(findBytes, direction);

        if (next >= 0)  // found?
        {
            highlight = true;
            curFindOffset = next;

            int64_t findRow = curFindOffset / drawColumns;

            Rect drawArea;
            GetInnerArea(drawArea);

            int64_t lastViewableRow = (mTopVisibleRow + drawArea.h());
            if (lastViewableRow < 0)
                lastViewableRow = 0;

            if (findRow < mTopVisibleRow+1)
            {
                SetTopLineVisible(findRow - 1);
            }
            else if (findRow > lastViewableRow-2)
            {
                SetTopLineVisible(findRow - drawArea.h() + 2);
            }
            mbWindowInvalid = true;
        }
        else
        {
            highlight = false;
        }

        UpdateFind();
    }


    void BinToTextLine(uint8_t* pBuf, uint32_t nBytes, wstring& sHex, wstring& sAscii, uint8_t* pHighlightStart = nullptr, uint8_t* pHighlightEnd = nullptr)
    {
        wchar_t byteToAscii[] = { _T('0'), _T('1'), _T('2'), _T('3'), _T('4'), _T('5'), _T('6'), _T('7'), _T('8'), _T('9'), _T('A'), _T('B'), _T('C'), _T('D'), _T('E'), _T('F') };

        wstring sHighlight = Style::ANSI_HIGHLIGHT;

        uint8_t* pWalker = pBuf;
        uint32_t nBytesOnLine = 0;
        while (pWalker < pBuf + nBytes)
        {
            if (nBytesOnLine % 4 == 0)  // extra space every 4 bytes
            {
                sHex.append(1, L' ');
            }

            bool bHighlight = (pWalker >= pHighlightStart && pWalker < pHighlightEnd);


            uint8_t c = *pWalker;
            if (bHighlight)
                sHex += sHighlight + wstring(1, byteToAscii[c >> 4]) + wstring(1, byteToAscii[c & 0x0F]) + Style::Default.col();
            else
                sHex += wstring(1, byteToAscii[c >> 4]) + wstring(1, byteToAscii[c & 0x0F]);

            sHex.append(1, L' ');

            // Accumulate visible ascii characters or a placeholder glyph for non-printable bytes
            wchar_t draw_c = ByteToPreviewChar(c);
            if (bHighlight)
                sAscii += sHighlight + wstring(1, draw_c) + Style::Default.col();
            else
                sAscii += draw_c;


            nBytesOnLine++;
            pWalker++;
        }
    }


    void BinaryWin::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible || !mbWindowInvalid)
            return;

        WinBase::BasePaint();

        Rect drawArea;
        GetInnerArea(drawArea);

       int64_t drawOffset = mTopVisibleRow * drawColumns;
       int64_t endOffset = mpFile->GetFileSize();

       int64_t rows = (endOffset + drawColumns - 1) / drawColumns;

       std::vector<uint8_t> bytes((size_t)(drawColumns * drawArea.h()));
       int64_t nBytesToRead = drawColumns * drawArea.h();
       if (drawOffset + nBytesToRead > endOffset)
           nBytesToRead = endOffset - drawOffset;

       if (nBytesToRead <= 0)
           return;

       int64_t nBytesRead;
       error_code ec = mpFile->Read(drawOffset, nBytesToRead, &bytes[0], nBytesRead);
       if (ec)
       {
           ASSERT(false);
           return;
       }

       int64_t buffOffset = 0;

       uint8_t* pHighlightStart = nullptr;
       uint8_t* pHighlightEnd = nullptr;
       if (highlight && curFindOffset >= drawOffset && curFindOffset < drawOffset+ nBytesToRead)
       {
           tBytes findBytes = SH::FromByteString(sCurFindBytes);

           int64_t viewOffset = mTopVisibleRow * drawColumns;
           pHighlightStart = &bytes[(size_t)(curFindOffset - viewOffset)];
           pHighlightEnd = pHighlightStart + findBytes.size();
           if (pHighlightEnd > &bytes[bytes.size() - 1])
               pHighlightEnd = &bytes[bytes.size() - 1];
       }



        int64_t drawrow = drawArea.t;
        int64_t endrow = drawArea.b;
        while (drawrow < endrow && drawOffset < endOffset && buffOffset < nBytesRead)
        {
            int64_t l = drawArea.l;
            if (bShowLineNumbers)
            {
                wstring sAddressLabel = SH::ToHexString((uint32_t)drawOffset);
                DrawClippedAnsiText(Rect(l, drawrow, drawArea.r, drawrow + 1), Style::Subsection.col() + sAddressLabel + Style::Default.col(), false, &drawArea);
                l += sAddressLabel.length() + 1;
            }

            int64_t bytesToDraw = drawColumns;
            if (drawOffset + bytesToDraw > mpFile->GetFileSize())
                bytesToDraw = mpFile->GetFileSize() - drawOffset;

            wstring sHex;
            wstring sAscii;
            BinToTextLine(&bytes[(size_t)buffOffset], (uint32_t)bytesToDraw, sHex, sAscii, pHighlightStart, pHighlightEnd);

            const int64_t hexWidth = 1+ drawColumns * 3 + (drawColumns - 1) / 4;
            const int64_t asciiWidth = drawColumns;

            sHex = std::format(L"{:<{}}", sHex, hexWidth);
            sAscii = std::format(L"{:<{}}", sAscii, asciiWidth);



            DrawClippedAnsiText(Rect(l, drawrow, drawArea.r, drawrow + 1), sHex + Style::Default.col() + L" " + sAscii, false, &drawArea);


            drawrow++;
            buffOffset += bytesToDraw;
            drawOffset += bytesToDraw;
        }

        if (drawArea.h() < rows) 
        {
            Rect sb(drawArea.r, drawArea.t, drawArea.r + 1, drawArea.b);    // drawArea is reduced by 1 for scrollbar
            scrollBar->Update(sb, 0, rows - drawArea.h(), mTopVisibleRow);
            scrollBar->mbVisible = true;
        }
        else
            scrollBar->mbVisible = false;

        ApplyByteSelectionHighlight();
        WinBase::RenderToBackBuf(backBuf);
        gConsole.Invalidate();
        mbWindowInvalid = false;
    }


    bool BinaryWin::UpdateFromConsoleSize(bool bForce)
    {
        if (gConsole.Update(bForce))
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


            if (findBytesEntryWin.mbVisible)
                findBytesEntryWin.SetArea(Rect(mArea.l + 11, mArea.t + 2, mArea.l + mArea.w() - 11, mArea.t + 5));

            Update();
            return true;
        }

        return false;
    }

    bool BinaryWin::ShowColumnSelectionListbox()
    {
        if (!columnSelectionWin.mbVisible)
        {
            int64_t anchor_l = 36;
            int64_t anchor_b = mArea.t + mArea.h() - 1;

            columnSelectionWin.Clear(ZAttrib(0xffffffff, 0xff222244), true);
            columnSelectionWin.SetEnableFrame(true, ZAttrib(BLACK, GOLD));
            columnSelectionWin.SetVisible();


            Style right(Style::RIGHT);

            Table entries;
            entries.AddRow(right, { L"4" });
            entries.AddRow(right, { L"8" });
            entries.AddRow(right, { L"16" });
            entries.AddRow(right, { L"32" });
            entries.AddRow(right, { L"64" });

            wstring sCurRowCount = SH::FromInt(drawColumns);
            columnSelectionWin.SetEntries(entries, sCurRowCount, anchor_l, anchor_b);

            mbWindowInvalid = true;
        }
        return true;
    }
};
