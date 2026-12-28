#include "CLI_WinElements.h"

using namespace std;


namespace CLP
{
#ifdef ENABLE_CLE

#ifdef ENABLE_ANSI_OUT
    #define SCROLLBAR_TRACK_TOP     L'▲'
    #define SCROLLBAR_TRACK_CENTER  L'│'
    #define SCROLLBAR_TRACK_BOTTOM  L'▼'
    #define SCROLLBAR_THUMB         L'▓'
#else
    #define SCROLLBAR_TRACK_TOP     L'|'
    #define SCROLLBAR_TRACK_CENTER  L'|'
    #define SCROLLBAR_TRACK_BOTTOM  L'|'
    #define SCROLLBAR_THUMB         L'#'
#endif



    ScrollBar::ScrollBar()
    {
        min = 0;
        max = 0;
        cur = 0;
        sbSize = 0;
        thumbSize = 0;
        trackSize = 0;
    }

    ScrollBar* ScrollBar::spActive = nullptr;

    static const std::chrono::milliseconds kRepeatInitialDelay(250);
    static const std::chrono::milliseconds kRepeatDelay(50);

    ScrollBar::~ScrollBar()
    {
        Stop();
    }

    bool ScrollBar::TickActive()
    {
        if (!spActive)
            return false;

        spActive->Tick();
        return spActive != nullptr;
    }

    void ScrollBar::Start(Action action)
    {
        if (spActive && spActive != this)
            spActive->Stop();

        spActive = this;
        mAction = action;

        // Act immediately on the click, then pause before auto-repeating
        if (action != Action::kDrag)
            Fire(true);
        mNextFire = std::chrono::steady_clock::now() + kRepeatInitialDelay;
    }

    void ScrollBar::Stop()
    {
        mAction = Action::kNone;
        if (spActive == this)
            spActive = nullptr;
    }

    void ScrollBar::Tick()
    {
        if (!pParent || !pParent->mbVisible || (GetKeyState(VK_LBUTTON) & 0x8000) == 0)
        {
            Stop();
            return;
        }

        if (mAction == Action::kDrag)
        {
            Fire();
            return;
        }

        auto now = std::chrono::steady_clock::now();
        if (now < mNextFire)
            return;

        mNextFire = now + kRepeatDelay;
        Fire();
    }

    void ScrollBar::Fire(bool bClick)
    {
        Rect rParent;
        pParent->GetArea(rParent);
        Point mouse(gConsole.lastMousePos.x - rParent.l, gConsole.lastMousePos.y - rParent.t);
        bool bHorizontal = (rArea.r - rArea.l) > (rArea.b - rArea.t);

        switch (mAction)
        {
        case Action::kLineUp:
            pParent->OnKey(VK_UP, 0);
            break;
        case Action::kLineDown:
            pParent->OnKey(VK_DOWN, 0);
            break;
        case Action::kPageUp:
            // Keep paging only until the thumb reaches the mouse (the click itself always pages)
            if (bClick || (bHorizontal ? mouse.x < rThumb.l : mouse.y < rThumb.t))
                pParent->OnKey(VK_PRIOR, 0);
            break;
        case Action::kPageDown:
            if (bClick || (bHorizontal ? mouse.x >= rThumb.r : mouse.y >= rThumb.b))
                pParent->OnKey(VK_NEXT, 0);
            break;
        case Action::kDrag:
        {
            // the thumb follows the mouse, held where it was grabbed: Update's mapping in reverse,
            // in the scrollbar's own track rather than the whole window
            if (trackSize <= 0 || max <= min)
                break;

            int64_t trackStart = (bHorizontal ? rArea.l : rArea.t) + 1;    // past the arrow
            int64_t thumbStart = (bHorizontal ? mouse.x : mouse.y) - mGrabOffset;
            double frac = std::clamp((double)(thumbStart - trackStart) / (double)trackSize, 0.0, 1.0);
            pParent->SetTopLineVisible(min + (int64_t)(frac * (double)(max - min) + 0.5));
            break;
        }
        case Action::kNone:
            break;
        }
    }

    void ScrollBar::Update(Rect _area)
    {
        Update(_area, min, max, cur);
    }

    void ScrollBar::Update(Rect _area, int64_t _min, int64_t _max, int64_t _cur)
    {

        if (_min > _max)
            return;

        rArea = _area;
        min = _min;
        max = _max;
        cur = _cur;

        Rect rThumbArea;

        bool bHorizontal = (rArea.r - rArea.l) > (rArea.b - rArea.t);

        if (bHorizontal)
            rThumbArea = Rect(rArea.l + 1, rArea.t, rArea.r - 1, rArea.b);
        else
            rThumbArea = Rect(rArea.l, rArea.t + 1, rArea.r, rArea.b - 1);

        sbSize = bHorizontal ? rThumbArea.w() : rThumbArea.h();
        if (sbSize <= 2)
            return;


        // Total content size = max scroll position + window size + 1
        // If max scroll is 30 and window shows 48 lines, total content is 30 + 48 + 1 = 79
        int64_t totalContentSize = max + sbSize + 1;  // 30 + 48 + 1 = 79

        // Thumb size = (visible_content / total_content) * scrollbar_size
        thumbSize = (sbSize * sbSize) / totalContentSize;  // (48 * 48) / 79 ≈ 29
        thumbSize = std::clamp<int64_t>(thumbSize, 1, sbSize - 1);


        trackSize = sbSize - thumbSize;  // 48 - 29 = 19

        // Position: cur ranges from 0 to 30, so normalize by dividing by 30
        double fNormalizedValue = (double)(cur - min) / (double)(max - min);  // 14/30 ≈ 0.467
        fNormalizedValue = std::clamp(fNormalizedValue, 0.0, 1.0);


        if (bHorizontal)
        {
            rThumb.l = rThumbArea.l + (int64_t)(fNormalizedValue * (double)trackSize);
            rThumb.r = rThumb.l + thumbSize;
            rThumb.t = rThumbArea.t;
            rThumb.b = rThumbArea.b;
        }
        else
        {
            rThumb.t = rThumbArea.t + (int64_t)(fNormalizedValue * (double)trackSize);  // 0 + (0.467 * 19) ≈ 8
            rThumb.b = rThumb.t + thumbSize;  // 8 + 29 = 37
            rThumb.l = rThumbArea.l;
            rThumb.r = rThumbArea.r;
        }

    }

    bool ScrollBar::OnMouse(MOUSE_EVENT_RECORD event)
    {
        if ((event.dwEventFlags == 0 && event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED) || event.dwEventFlags == DOUBLE_CLICK)
        {
            ASSERT(pParent);
            Rect rParent;
            pParent->GetArea(rParent);
            Point localcoord(event.dwMousePosition.X - rParent.l, event.dwMousePosition.Y - rParent.t);

            bool bHorizontal = (rArea.r - rArea.l) > (rArea.b - rArea.t);

            Point scrollUp;
            Point scrollDown;
            Rect rPageUp;
            Rect rPageDown;

            scrollUp = Point(rArea.l, rArea.t);
            scrollDown = Point(rArea.r - 1, rArea.b - 1);

            if (bHorizontal)
            {
                rPageUp = Rect(scrollUp.x, rArea.t, rThumb.l, rArea.b);
                rPageDown = Rect(rThumb.r, rArea.t, scrollDown.x, rArea.b);
            }
            else
            {
                rPageUp = Rect(rThumb.l, scrollUp.y, rThumb.r, rThumb.t);
                rPageDown = Rect(rThumb.l, rThumb.b, rThumb.r, scrollDown.y);
            }

            if (localcoord == scrollUp)  // left or top arrow
            {
                Start(Action::kLineUp);
                return true;
            }
            else if (localcoord == scrollDown) // right or bottom arrow
            {
                Start(Action::kLineDown);
                return true;
            }
            else if (rPageUp.IsInside(localcoord.x, localcoord.y))
            {
                Start(Action::kPageUp);
                return true;
            }
            else if (rPageDown.IsInside(localcoord.x, localcoord.y))
            {
                Start(Action::kPageDown);
                return true;
            }
            else if (rThumb.IsInside(localcoord.x, localcoord.y))
            {
                mGrabOffset = bHorizontal ? localcoord.x - rThumb.l : localcoord.y - rThumb.t;
                Start(Action::kDrag);
                return true;
            }
        }

        return false;
    }


    void ScrollBar::Paint(tConsoleBuffer& /*backBuf*/)
    {
        if (!mbVisible)
            return;

        ASSERT(pParent);


        uint32_t fg = pParent->frameCol.FG();
        uint32_t bg = pParent->frameCol.BG();

        int64_t scrollRange = max - min + 1;
        if (scrollRange <= 1)
        {
            pParent->Fill(rArea, bg, false);
            return;
        }


        Rect trackRect(rArea);

        pParent->DrawCharClipped(SCROLLBAR_TRACK_TOP, trackRect.l, trackRect.t, pParent->frameCol);
        pParent->DrawCharClipped(SCROLLBAR_TRACK_BOTTOM, trackRect.l, trackRect.b - 1, pParent->frameCol);
        trackRect.t++;
        trackRect.b--;

        pParent->Fill(SCROLLBAR_TRACK_CENTER, trackRect, pParent->frameCol);
        if (trackSize <= 0)
        {
            pParent->Fill(rArea, fg, false);
            return;
        }

        pParent->Fill(SCROLLBAR_THUMB, rThumb, pParent->frameCol);
    }

#endif // ENABLE_CLE

};  // CLP