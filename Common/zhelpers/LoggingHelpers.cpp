#include "LoggingHelpers.h"
#include "FormatHelpers.h"
#include "StringHelpers.h"
#include <chrono>
#include <format>
#include <iomanip>
#include "DebugHelpers.h"
#include <charconv>
#include <cmath>
#include <set>
#include <algorithm>
#include <condition_variable>
#include <ctime>
#if defined(_WIN64)
    #include <io.h>

    // The PE header of the module this file is linked into. The linker defines the symbol.
    extern "C" IMAGE_DOS_HEADER __ImageBase;
#elif !defined(ZCLI_STREAM_ONLY)
    #include <unistd.h>
    #include <sys/ioctl.h>
#endif

using namespace std;

namespace LOG
{
    int64_t gnVerbosityLevel    = LVL_DEFAULT;
    int64_t gnDebugLevel        = LVL_SILENT;

    LogStream& Out() 
    { 
        thread_local LogStream s; 
        return s; 
    }

    LogStream& Err()
    {
        thread_local LogStream s(Stream::Err);
        return s;
    }

    // Both sinks are empty until something installs one; empty means "use the console default",
    // which is what lets Write() tell an installed redirect apart from no redirect at all.
    WriteOutFn& GetWriteOutFn()
    {
        static WriteOutFn instance;
        return instance;
    }

    WriteOutFn& GetWriteErrFn()
    {
        static WriteOutFn instance;
        return instance;
    }

    void SetWriteOutFn(WriteOutFn fn)
    {
        GetWriteOutFn() = std::move(fn);
    }

    void SetWriteErrFn(WriteOutFn fn)
    {
        GetWriteErrFn() = std::move(fn);
    }

    // The no-sink fallback. Writing std::wcout / std::wcerr would fix the stdio stream's orientation to
    // wide, after which any narrow std::cout / std::cerr output is silently discarded, or the other way
    // around. Callers mix the two, so convert to UTF-8 and write narrow.
    //
    // Not installed as a default WriteOutFn: Write() uses an empty sink to decide whether to fold Err into
    // an installed Out sink.
    static void DefaultWrite(const std::wstring& text, Stream stream)
    {
        if (stream == Stream::Err)
            std::cerr << SH::w2s(text) << std::flush;
        else
            std::cout << SH::w2s(text) << std::flush;
    }

    // Write straight to the sinks. The progress display paints its footer through this, and
    // LOG::Write routes around that footer before landing here.
    static void RawWrite(const std::wstring& text, Stream stream)
    {
        if (stream == Stream::Err)
        {
            // An Err sink wins. Failing that, fall back to an installed Out sink rather than to
            // the console: a caller that redirected output into a window (the full-screen CLI) has
            // no second place to put errors, and writing past its sink would corrupt the display.
            const WriteOutFn& errFn = GetWriteErrFn();
            if (errFn)
            {
                errFn(text);
                return;
            }

            const WriteOutFn& outFn = GetWriteOutFn();
            if (outFn)
            {
                outFn(text);
                return;
            }

            DefaultWrite(text, Stream::Err);
            return;
        }

        const WriteOutFn& fn = GetWriteOutFn();
        if (fn)
        {
            fn(text);
            return;
        }

        DefaultWrite(text, Stream::Out);
    }

    void Write(const std::wstring& text, Stream stream)
    {
        if (ProgressDetail::DisplayStarted())
            ProgressDetail::WriteAroundFooter(text, stream);
        else
            RawWrite(text, stream);
    }

    // When the executable was linked, or 0 where the platform keeps no record of it.
    static std::time_t LinkTime()
    {
#if defined(_WIN64)
        const uint8_t* pImage = reinterpret_cast<const uint8_t*>(&__ImageBase);
        const IMAGE_NT_HEADERS* pHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(pImage + __ImageBase.e_lfanew);
        return (std::time_t)pHeaders->FileHeader.TimeDateStamp;
#else
        return 0;
#endif
    }

    std::wstring buildDateTime()
    {
        static const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 5048)  // use of __DATE__/__TIME__ may result in non-deterministic output - intended here
#endif
        const char* date = __DATE__;  // "Apr 12 2026", or "Aug  2 2026" - single digit days are space padded
        const char* time = __TIME__;  // "14:32:01"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

        // Skip the padding before parsing. std::from_chars does not consume leading whitespace:
        // given " 2" it fails, leaves val untouched, and a single-digit day comes out as 0.
        auto parse = [](const char* p, int len) {
            while (len > 0 && *p == ' ')
            {
                ++p;
                --len;
            }

            int val = 0;
            std::from_chars(p, p + len, val);
            return val;
            };

        char mon[4] = { date[0], date[1], date[2], 0 };
        int month = ((int)(strstr(months, mon) - months) / 3);
        int day = parse(date + 4, 2);
        int year = parse(date + 7, 4);

        // __DATE__ / __TIME__ are when this file was last compiled, which an incremental build leaves
        // behind, so the link time wins when there is one. It has to be sane, though: a reproducible build
        // (/Brepro) writes a hash into that field, and a hash will not land between the compile and now.
        std::tm stamp{};
        stamp.tm_year = year - 1900;
        stamp.tm_mon = month;
        stamp.tm_mday = day;
        stamp.tm_hour = parse(time + 0, 2);
        stamp.tm_min = parse(time + 3, 2);
        stamp.tm_sec = parse(time + 6, 2);
        stamp.tm_isdst = -1;

        const std::time_t compiled = std::mktime(&stamp);
        const std::time_t linked = LinkTime();
        const std::time_t kDay = 24 * 60 * 60;
        const bool useLinked = linked >= compiled && linked <= std::time(nullptr) + kDay;

        return SH::FormatTimePointW((int64_t)(useLinked ? linked : compiled) * 1000000, true);
    }


    std::wstring TaskTracker::FitTo(const std::wstring& s, int64_t target_width, bool pad_right)
    {
        int64_t vlen = VisLength(s);
        if (vlen == target_width) 
            return s;
        if (vlen > target_width)
            return AnsiSubstring(s, target_width);

        // Pad
        std::wstring pad((size_t)(target_width - vlen), L' ');
        return pad_right ? s + pad : pad + s;
    }

    
    std::wstring TaskTracker::FormatElapsed(int64_t us)
    {
        return SH::FormatFriendlyElapsedAdaptiveW(us);
    }


    static bool IsByteUnit(const std::wstring& unit)
    {
        return unit == L"bytes" || unit == L"byte" || unit == L"B" || unit == L"b";
    }

    // An amount in the task's unit: "1.25 GB" for bytes, "12,345 mice" otherwise.
    static std::wstring FormatAmount(int64_t units, const std::wstring& unit)
    {
        if (IsByteUnit(unit))
            return SH::FormatFriendlyBytesW(units);

        std::wstring result = SH::with_commas_w(units);
        if (!unit.empty())
            result += L" " + unit;
        return result;
    }

    // 24-bit color escapes from 0xRRGGBB
    static std::wstring FgRGB(uint32_t rgb)
    {
        return std::format(L"\x1b[38;2;{};{};{}m", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    }

    static std::wstring BgRGB(uint32_t rgb)
    {
        return std::format(L"\x1b[48;2;{};{};{}m", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    }

    static bool IsLight(uint32_t rgb)
    {
        return 0.299 * ((rgb >> 16) & 0xFF) + 0.587 * ((rgb >> 8) & 0xFF) + 0.114 * (rgb & 0xFF) > 150.0;
    }

    // Rate for display and ETA: the override when the caller supplied one, else the average.
    static double TaskRate(const TaskProgress& tp, int64_t elapsedUs)
    {
        if (tp.rate_override >= 0.0)
            return tp.rate_override;
        if (elapsedUs <= 0)
            return 0.0;
        return static_cast<double>(tp.current_units) * 1000000.0 / static_cast<double>(elapsedUs);
    }

    std::wstring TaskTracker::FormatRate(double rate, const std::wstring& unit)
    {
        if (rate < 0.0)
            rate = 0.0;

        if (IsByteUnit(unit))
        {
            return SH::FormatFriendlyBytesW(static_cast<int64_t>(rate + 0.5)) + L"/s";
        }

        std::wstring result = SH::with_commas_w(static_cast<int64_t>(rate + 0.5));

        if (!unit.empty())
            result += L" " + unit + L"/s";
        else
            result += L"/s";

        return result;
    }

    std::wstring TaskTracker::RenderBarBg(double fraction, int64_t bar_width, uint32_t filledRGB, uint32_t emptyRGB, const std::wstring& overlayText) const
    {
        fraction = std::clamp(fraction, 0.0, 1.0);

        if (bar_width < 1)
            bar_width = 1;

        const int64_t filled = static_cast<int64_t>((static_cast<double>(bar_width) * fraction) + 0.5);

        const int64_t overlayWidth = (int64_t)overlayText.length();
        const bool hasOverlay = overlayWidth > 0 && overlayWidth <= bar_width;
        const int64_t overlayStart = hasOverlay ? ((bar_width - overlayWidth) / 2) : -1;

        const std::wstring filledStyle = BgRGB(filledRGB) + FgRGB(IsLight(filledRGB) ? 0x000000 : 0xFFFFFF);
        const std::wstring emptyStyle = BgRGB(emptyRGB) + FgRGB(IsLight(emptyRGB) ? 0x000000 : 0xFFFFFF);

        std::wstring out;
        int run = -1;   // style currently in effect: 1 filled, 0 empty
        for (int64_t i = 0; i < bar_width; ++i)
        {
            const int isFilled = i < filled ? 1 : 0;
            if (isFilled != run)
            {
                out += isFilled ? filledStyle : emptyStyle;
                run = isFilled;
            }

            if (hasOverlay && i >= overlayStart && i < overlayStart + overlayWidth)
                out += overlayText[(size_t)(i - overlayStart)];
            else
                out += L' ';
        }

        out += SH::to_wide(ANSI_RESET);
        return out;
    }

    std::vector<std::wstring> TaskTracker::RenderTaskPlain(const TaskProgress& tp, int64_t inner_width) const
    {
        auto MaybeFit = [&](const std::wstring& s)
            {
                return inner_width > 0 ? FitTo(s, inner_width) : s;
            };

        auto AppendSegment = [](std::wstring& out, const std::wstring& seg)
            {
                if (seg.empty())
                    return;

                if (!out.empty())
                    out += L" | ";

                out += seg;
            };

        auto FlattenDetailText = [&]()
            {
                std::wstring out;

                size_t lineStart = 0;
                while (lineStart < tp.detail_text.length())
                {
                    size_t lineEnd = tp.detail_text.find(L'\n', lineStart);
                    if (lineEnd == std::wstring::npos)
                        lineEnd = tp.detail_text.length();

                    const std::wstring detailLine =
                        tp.detail_text.substr(lineStart, lineEnd - lineStart);

                    AppendSegment(out, detailLine);

                    if (lineEnd == tp.detail_text.length())
                        break;

                    lineStart = lineEnd + 1;
                }

                return out;
            };

        const int64_t now = US_SINCE_EPOCH;
        const int64_t elapsedUs = std::max<int64_t>(0, now - tp.start_time);

        std::wstring line = tp.task_name;

        if (tp.show_status && !tp.task_status.empty())
            line += L" · " + tp.task_status;

        if (tp.mode == ProgressMode::Bar)
        {
            const double fraction =
                tp.total_units > 0
                ? std::clamp(static_cast<double>(tp.current_units) / static_cast<double>(tp.total_units), 0.0, 1.0)
                : 0.0;

            const int64_t percent = static_cast<int64_t>((fraction * 100.0) + 0.5);

            line += L" ";
            line += std::to_wstring(percent);
            line += L"%";

            if (tp.show_counts && tp.total_units > 0)
                line += L" (" + FormatAmount(tp.current_units, tp.unit_name) + L" / " + FormatAmount(tp.total_units, tp.unit_name) + L")";
        }
        else if (tp.show_counter_value)
        {
            line += L" ";
            line += SH::with_commas_w(tp.current_units);

            if (!tp.unit_name.empty())
            {
                line += L" ";
                line += tp.unit_name;
            }
        }

        std::wstring detail = FlattenDetailText();
        if (!detail.empty())
        {
            line += L" | ";
            line += detail;
        }

        std::vector<std::wstring> meta;

        if (tp.show_elapsed)
            meta.push_back(L"elapsed " + FormatElapsed(elapsedUs));

        const double rate = TaskRate(tp, elapsedUs);

        if (tp.show_rate && elapsedUs > 0)
            meta.push_back(L"rate " + FormatRate(rate, tp.unit_name));

        if (tp.show_eta && tp.total_units > 0 && tp.current_units > 0 && tp.current_units < tp.total_units && rate > 0.0)
        {
            const int64_t remainingUnits = std::max<int64_t>(0, tp.total_units - tp.current_units);
            const int64_t etaUs = static_cast<int64_t>(static_cast<double>(remainingUnits) * 1000000.0 / rate);
            meta.push_back(L"ETA " + FormatElapsed(etaUs));
        }

        for (const auto& seg : meta)
        {
            line += L" | ";
            line += seg;
        }

        return { MaybeFit(line) };
    }

    std::vector<std::wstring> TaskTracker::RenderTaskCompact(const TaskProgress& tp, int64_t width) const
    {
        auto PickColor = [](const std::wstring& overrideColor, const std::wstring& fallbackColor) -> const std::wstring&
            {
                return overrideColor.empty() ? fallbackColor : overrideColor;
            };

        const std::wstring taskNameColor = tp.color ? FgRGB(tp.color) : PickColor(tp.col_task_name_override, col_task_name);
        const std::wstring& taskStatusColor = PickColor(tp.col_task_status_override, col_task_status);
        const std::wstring& metaLabelColor = PickColor(tp.col_meta_label_override, col_meta_label);
        const std::wstring& metaValueColor = PickColor(tp.col_meta_value_override, col_meta_value);

        const int64_t now = US_SINCE_EPOCH;
        const int64_t elapsedUs = std::max<int64_t>(0, now - tp.start_time);
        const double rate = TaskRate(tp, elapsedUs);

        std::wstring label = Col(taskNameColor, tp.task_name);
        if (tp.show_status && !tp.task_status.empty())
            label += L" " + Col(taskStatusColor, L"· " + tp.task_status);

        // Line 1 says what it is and how far along; line 2 carries the numbers.
        std::wstring line1;
        std::vector<std::wstring> segs;

        if (tp.mode == ProgressMode::Bar)
        {
            const double fraction =
                tp.total_units > 0
                ? std::clamp(static_cast<double>(tp.current_units) / static_cast<double>(tp.total_units), 0.0, 1.0)
                : 0.0;

            const std::wstring pctText = std::to_wstring(static_cast<int64_t>((fraction * 100.0) + 0.5)) + L"%";

            // The label gets at most a third of the line so the bar always has room.
            const int64_t labelWidth = std::min<int64_t>(VisLength(label), std::max<int64_t>(8, width / 3));
            const int64_t outsidePercentWidth = (tp.show_percent && !tp.show_percent_inside_bar) ? 5 : 0;
            const int64_t barWidth = std::max<int64_t>(1, width - labelWidth - 1 - outsidePercentWidth);

            // a truncated label can lose its trailing reset
            line1 = FitTo(label, labelWidth) + SH::to_wide(ANSI_RESET) + L" ";
            line1 += RenderBarBg(fraction, barWidth, tp.color ? tp.color : rgb_bar_filled, rgb_bar_empty, (tp.show_percent && tp.show_percent_inside_bar) ? pctText : std::wstring());

            if (outsidePercentWidth > 0)
                line1 += L" " + Col(col_pct_text, FitTo(pctText, 4, false));

            if (tp.show_counts && tp.total_units > 0)
                segs.push_back(Col(metaValueColor, FormatAmount(tp.current_units, tp.unit_name) + L" / " + FormatAmount(tp.total_units, tp.unit_name)));
        }
        else
        {
            line1 = label;
            if (tp.show_counter_value)
            {
                const std::wstring value = FormatAmount(tp.current_units, tp.unit_name);
                const int64_t spaces = std::max<int64_t>(2, width - VisLength(label) - VisLength(value));
                line1 += std::wstring((size_t)spaces, L' ') + Col(metaValueColor, value);
            }
        }

        if (tp.show_rate && elapsedUs > 0)
            segs.push_back(Col(metaValueColor, FormatRate(rate, tp.unit_name)));

        if (tp.mode == ProgressMode::Bar && tp.show_eta && tp.total_units > 0 && tp.current_units > 0 && tp.current_units < tp.total_units && rate > 0.0)
        {
            const int64_t remainingUnits = std::max<int64_t>(0, tp.total_units - tp.current_units);
            const int64_t etaUs = static_cast<int64_t>(static_cast<double>(remainingUnits) * 1000000.0 / rate);
            segs.push_back(Col(metaLabelColor, L"ETA ") + Col(metaValueColor, FormatElapsed(etaUs)));
        }

        if (tp.show_elapsed)
            segs.push_back(Col(metaLabelColor, L"elapsed ") + Col(metaValueColor, FormatElapsed(elapsedUs)));

        // detail text is flattened onto the end of line 2
        size_t lineStart = 0;
        while (lineStart < tp.detail_text.length())
        {
            size_t lineEnd = tp.detail_text.find(L'\n', lineStart);
            if (lineEnd == std::wstring::npos)
                lineEnd = tp.detail_text.length();

            if (lineEnd > lineStart)
                segs.push_back(Col(metaLabelColor, tp.detail_text.substr(lineStart, lineEnd - lineStart)));

            lineStart = lineEnd + 1;
        }

        std::wstring line2 = L"  ";
        for (size_t i = 0; i < segs.size(); i++)
        {
            if (i > 0)
                line2 += L"   ";
            line2 += segs[i];
        }

        return { FitTo(line1, width), FitTo(line2, width) };
    }

    std::wstring TaskTracker::ToCompactString(int64_t width) const
    {
        if (width < 20) width = 20;

        std::lock_guard<std::mutex> lock(map_mutex);

        std::vector<const TaskProgress*> tasks;
        for (auto& [name, tp] : task_name_to_progress_map)
            tasks.push_back(&tp);

        std::sort(tasks.begin(), tasks.end(),
            [](const TaskProgress* a, const TaskProgress* b)
            {
                if (a->display_order != b->display_order)
                    return a->display_order < b->display_order;

                return a->task_name < b->task_name;
            });

        std::wstring out;
        for (const TaskProgress* tp : tasks)
        {
            for (const auto& line : RenderTaskCompact(*tp, width))
                out += line + L"\n";
        }

        return out;
    }

    std::wstring TaskTracker::ToPlainString(int64_t width) const
    {
        std::lock_guard<std::mutex> lock(map_mutex);

        std::vector<std::wstring> lines;

        for (const auto& [taskName, task] : task_name_to_progress_map)
        {
            std::vector<std::wstring> taskLines = RenderTaskPlain(task, width);

            for (const auto& line : taskLines)
                lines.push_back(line);
        }

        std::wstring out;

        for (const auto& line : lines)
        {
            out += line;
            out += L"\n";
        }

        return out;
    }


    //////////////////////////////////////////////////////////////////////////////////////////
    // Progress display - the registry behind PROGRESS / PROGRESS_COUNT / LOG::Task, and the
    // thread that paints it as a footer.
    //
    // The footer is painted with relative cursor movement: after a paint the cursor sits at the
    // end of the footer's last line, so the next paint (or a log line) returns to its top with
    // "\r" plus "up N-1" and overwrites from there. That needs no knowledge of absolute screen
    // position, which is what lets it coexist with ordinary scrolling output.
    namespace ProgressDetail
    {
        static std::atomic<bool>    gDisplayStarted{ false };
        static std::atomic<bool>    gEnabled{ true };
        static std::atomic<bool>    gStyled{ true };
        static std::atomic<bool>    gFullScreen{ false };
        static std::atomic<int64_t> gRefreshMS{ 100 };

        static const int64_t kStaleUs           = 5000000;  // unreported this long -> ended
        static const int64_t kNearDoneUs        = 300000;   // idle this long within one step of total -> complete
        static const int64_t kMinSummaryUs      = 1000000;  // shorter tasks leave no summary line
        static const double  kRateTimeConstantS = 2.0;      // smoothing for the displayed rate / ETA

        static size_t Index(Stream s) { return s == Stream::Err ? 1 : 0; }

        // Rendered block -> lines, dropping the trailing newline's empty tail.
        static std::vector<std::wstring> SplitLines(const std::wstring& s)
        {
            std::vector<std::wstring> lines;
            size_t start = 0;
            while (start < s.length())
            {
                size_t end = s.find(L'\n', start);
                if (end == std::wstring::npos)
                    end = s.length();
                lines.push_back(s.substr(start, end - start));
                start = end + 1;
            }
            return lines;
        }

        static bool IsTTY(Stream s)
        {
#if defined(ZCLI_STREAM_ONLY)
            (void)s;
            return false;
#elif defined(_WIN64)
            return _isatty(_fileno(s == Stream::Err ? stderr : stdout)) != 0;
#else
            return isatty(fileno(s == Stream::Err ? stderr : stdout)) != 0;
#endif
        }

        // Visible size of the terminal behind s; false if it can't be read.
        static bool TerminalSize(Stream s, int64_t& w, int64_t& h)
        {
#if defined(ZCLI_STREAM_ONLY)
            (void)s; (void)w; (void)h;
            return false;
#elif defined(_WIN64)
            CONSOLE_SCREEN_BUFFER_INFO csbi;
            if (!GetConsoleScreenBufferInfo(GetStdHandle(s == Stream::Err ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE), &csbi))
                return false;
            w = csbi.srWindow.Right - csbi.srWindow.Left + 1;
            h = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
            return true;
#else
            winsize ws{};
            if (ioctl(fileno(s == Stream::Err ? stderr : stdout), TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0)
                return false;
            w = ws.ws_col;
            h = ws.ws_row;
            return true;
#endif
        }

        // The footer is all escape sequences, so the handle must interpret them. The console layer
        // does this when it's linked in; this covers applications that don't use it.
        static void PrepareTerminal(Stream s)
        {
#if defined(_WIN64) && !defined(ZCLI_STREAM_ONLY)
            HANDLE h = GetStdHandle(s == Stream::Err ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
            DWORD mode = 0;
            if (GetConsoleMode(h, &mode))
                SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
            SetConsoleOutputCP(CP_UTF8);
#else
            (void)s;
#endif
        }

        class Display
        {
        public:
            static Display& Get()
            {
                static Display instance;
                return instance;
            }

            ~Display()
            {
                {
                    std::lock_guard<std::mutex> lock(mRegMutex);
                    mbQuit = true;
                }
                mCV.notify_all();
                if (mThread.joinable())
                    mThread.join();

                // Anything written during the rest of static destruction goes straight to the sinks.
                gDisplayStarted = false;
            }

            EntryPtr Add(std::wstring_view name, int64_t total, std::wstring_view unit, bool scoped, bool counter)
            {
                std::lock_guard<std::mutex> lock(mRegMutex);
                return AddLocked(name, total, unit, scoped, counter);
            }

            EntryPtr FindCounter(std::wstring_view name, std::wstring_view unit)
            {
                std::lock_guard<std::mutex> lock(mRegMutex);
                for (const EntryPtr& e : mEntries)
                {
                    if (e->counter && !e->removed && e->name == name)
                        return e;
                }
                return AddLocked(name, 0, unit, false, true);
            }

            void WriteAround(const std::wstring& text, Stream stream)
            {
                std::lock_guard<std::mutex> lock(mOutMutex);
                if (mFooterLines == 0 || !mTTY[Index(stream)])
                {
                    RawWrite(text, stream);
                    return;
                }

                // Only whole lines go out while the footer is up - a partial line would be painted
                // over by the next repaint.
                std::wstring& pending = mPending[Index(stream)];
                pending += text;
                const size_t lastNewline = pending.find_last_of(L'\n');
                if (lastNewline == std::wstring::npos)
                    return;

                const std::wstring complete = pending.substr(0, lastNewline + 1);
                pending.erase(0, lastNewline + 1);

                const std::wstring erase = MoveToFooterTop() + L"\x1b[J";
                if (stream == mFooterStream)
                {
                    RawWrite(erase + complete + mFrame, stream);
                }
                else
                {
                    RawWrite(erase, mFooterStream);
                    RawWrite(complete, stream);
                    RawWrite(mFrame, mFooterStream);
                }
            }

            TaskTracker mRenderer;

        private:
            Display()
            {
                // Construct the sink holders first so they are destroyed after this - the display
                // thread's final paint at exit still writes through them.
                GetWriteOutFn();
                GetWriteErrFn();
            }

            EntryPtr AddLocked(std::wstring_view name, int64_t total, std::wstring_view unit, bool scoped, bool counter)
            {
                EntryPtr e = std::make_shared<Entry>();
                e->name = name;
                e->unit = unit;
                e->scoped = scoped;
                e->counter = counter;
                e->total = total;
                e->start_time = US_SINCE_EPOCH;
                e->id = ++mNextID;
                mEntries.push_back(e);

                if (!mThread.joinable())
                {
                    mTTY[0] = IsTTY(Stream::Out);
                    mTTY[1] = IsTTY(Stream::Err);
                    mbHasFooter = mTTY[0] || mTTY[1];
                    mFooterStream = mTTY[0] ? Stream::Out : Stream::Err;
                    if (mbHasFooter)
                        PrepareTerminal(mFooterStream);

                    gDisplayStarted = true;
                    mThread = std::thread([this] { Run(); });
                }

                mCV.notify_all();
                return e;
            }

            void Run()
            {
                std::unique_lock<std::mutex> lock(mRegMutex);
                while (!mbQuit)
                {
                    if (mEntries.empty())
                        mCV.wait(lock, [this] { return mbQuit || !mEntries.empty(); });
                    else
                        mCV.wait_for(lock, std::chrono::milliseconds(std::max<int64_t>(10, gRefreshMS.load())), [this] { return mbQuit; });

                    if (mbQuit)
                        break;

                    lock.unlock();
                    Tick(false);
                    lock.lock();
                }
                lock.unlock();

                // Exit with tasks still live: end them all so their summaries land and the footer
                // is taken down.
                Tick(true);
            }

            // Track when the count last moved and a smoothed recent rate.
            static void Sample(Entry& e, int64_t now, int64_t cur)
            {
                if (e.seen_units < 0)
                {
                    e.seen_units = cur;
                    e.last_change = now;
                    e.sample_time = e.start_time;
                    e.sample_units = 0;
                }
                else if (cur != e.seen_units)
                {
                    e.max_gap = std::max(e.max_gap, now - e.last_change);
                    e.last_change = now;
                    e.seen_units = cur;
                }

                const double dt = static_cast<double>(now - e.sample_time) / 1000000.0;
                if (dt >= 0.05)
                {
                    const double inst = static_cast<double>(cur - e.sample_units) / dt;
                    if (e.recent_rate < 0.0)
                        e.recent_rate = inst;
                    else
                        e.recent_rate += (1.0 - std::exp(-dt / kRateTimeConstantS)) * (inst - e.recent_rate);

                    e.sample_time = now;
                    e.sample_units = cur;
                }
            }

            std::wstring Summary(const Entry& e, int64_t cur, int64_t total, bool complete, int64_t elapsedUs) const
            {
                const std::wstring elapsed = TaskTracker::FormatElapsed(elapsedUs);
                const double seconds = std::max(0.000001, static_cast<double>(elapsedUs) / 1000000.0);

                const uint32_t color = e.color.load(std::memory_order_relaxed);
                const std::wstring name = color ? FgRGB(color) + e.name + SH::to_wide(ANSI_RESET) : e.name;

                if (total <= 0)
                {
                    return SH::to_wide(ANSI_CYAN) + L"∑ " + SH::to_wide(ANSI_RESET) + name + L"  " + FormatAmount(cur, e.unit)
                        + L" in " + elapsed + L" (" + TaskTracker::FormatRate(static_cast<double>(cur) / seconds, e.unit) + L")";
                }

                if (complete)
                {
                    return SH::to_wide(ANSI_GREEN) + L"✓ " + SH::to_wide(ANSI_RESET) + name + L"  " + FormatAmount(total, e.unit)
                        + L" in " + elapsed + L" (" + TaskTracker::FormatRate(static_cast<double>(total) / seconds, e.unit) + L")";
                }

                const int64_t percent = (int64_t)(100.0 * static_cast<double>(cur) / static_cast<double>(total));
                return SH::to_wide(ANSI_YELLOW) + L"■ " + SH::to_wide(ANSI_RESET) + name + L"  stopped at " + std::to_wstring(percent)
                    + L"% (" + FormatAmount(cur, e.unit) + L" / " + FormatAmount(total, e.unit) + L") after " + elapsed;
            }

            void Tick(bool final)
            {
                const int64_t now = US_SINCE_EPOCH;
                std::vector<TaskProgress> live;
                std::vector<std::wstring> summaries;

                {
                    std::lock_guard<std::mutex> lock(mRegMutex);

                    auto End = [&](size_t i, int64_t cur, int64_t total, bool complete)
                        {
                            Entry& e = *mEntries[i];
                            const int64_t elapsedUs = now - e.start_time;
                            if (elapsedUs >= kMinSummaryUs)
                                summaries.push_back(Summary(e, cur, total, complete, elapsedUs));
                            e.removed = true;
                            mEntries[i].reset();
                        };

                    // Bars and scoped tasks first - whether any are left decides whether idle
                    // counters stay.
                    bool anyTaskLive = false;
                    for (size_t i = 0; i < mEntries.size(); i++)
                    {
                        Entry& e = *mEntries[i];
                        if (e.counter)
                            continue;

                        const int64_t cur = e.current;
                        const int64_t total = e.total;
                        Sample(e, now, cur);

                        const bool reached = total > 0 && cur >= total;
                        if (final || e.finished)
                        {
                            End(i, cur, total, reached);
                            continue;
                        }

                        if (!e.scoped)
                        {
                            const int64_t idleUs = now - e.last_change;
                            const bool nearDone = total > 0 && cur + std::max<int64_t>(0, e.step) >= total;
                            if (e.owner_gone || idleUs > std::max(kStaleUs, 4 * e.max_gap) ||
                                (nearDone && idleUs > std::max(kNearDoneUs, 3 * e.max_gap)))
                            {
                                End(i, cur, total, nearDone);
                                continue;
                            }
                        }

                        anyTaskLive = true;
                    }

                    for (size_t i = 0; i < mEntries.size(); i++)
                    {
                        if (!mEntries[i] || !mEntries[i]->counter)
                            continue;

                        Entry& e = *mEntries[i];
                        const int64_t cur = e.current;
                        Sample(e, now, cur);

                        if (final || (!anyTaskLive && now - e.last_change > kStaleUs))
                            End(i, cur, 0, false);
                    }

                    mEntries.erase(std::remove(mEntries.begin(), mEntries.end(), nullptr), mEntries.end());

                    // Snapshot what's left. Names must be unique to the renderer, which keys on them.
                    std::set<std::wstring> names;
                    for (const EntryPtr& p : mEntries)
                    {
                        Entry& e = *p;
                        const int64_t cur = e.current;
                        const int64_t total = e.total;

                        std::wstring name = e.name;
                        for (int n = 2; names.count(name); n++)
                            name = e.name + L" (" + std::to_wstring(n) + L")";
                        names.insert(name);

                        TaskProgress tp(name, {}, cur, total > 0 ? total : cur, e.unit, total > 0 ? ProgressMode::Bar : ProgressMode::Counter);
                        {
                            std::lock_guard<std::mutex> textLock(e.text_mutex);
                            tp.task_status = e.status;
                            tp.detail_text = e.detail;
                        }
                        tp.start_time = e.start_time;
                        tp.display_order = (int32_t)e.id;
                        tp.rate_override = e.recent_rate;
                        tp.color = e.color.load(std::memory_order_relaxed);
                        live.push_back(std::move(tp));
                    }
                }

                Paint(live, summaries);
            }

            std::wstring MoveToFooterTop() const
            {
                if (mFooterLines == 0)
                    return {};
                if (mFooterLines == 1)
                    return L"\r";
                return L"\r\x1b[" + std::to_wstring(mFooterLines - 1) + L"A";
            }

            void FlushPending()
            {
                for (size_t i = 0; i < 2; i++)
                {
                    if (!mPending[i].empty())
                    {
                        RawWrite(mPending[i], i == 0 ? Stream::Out : Stream::Err);
                        mPending[i].clear();
                    }
                }
            }

            void Paint(const std::vector<TaskProgress>& live, const std::vector<std::wstring>& summaries)
            {
                std::lock_guard<std::mutex> lock(mOutMutex);

                // No terminal, or the screen belongs to someone else: nothing is shown, summaries
                // included.
                if (!mbHasFooter || !gEnabled || !gStyled || gFullScreen)
                {
                    if (mFooterLines > 0)
                    {
                        RawWrite(MoveToFooterTop() + L"\x1b[J", mFooterStream);
                        mFooterLines = 0;
                        mFrame.clear();
                        FlushPending();
                    }
                    return;
                }

                if (live.empty() && summaries.empty() && mFooterLines == 0)
                    return;

                std::vector<std::wstring> lines;
                if (!live.empty())
                {
                    int64_t w = 80;
                    int64_t h = 25;
                    TerminalSize(mFooterStream, w, h);

                    // One column short of the edge, so a full-width line can't trigger an
                    // auto-wrap and throw off the line count.
                    const int64_t width = std::max<int64_t>(20, w - 1);
                    const size_t maxLines = (size_t)std::max<int64_t>(1, h - 2);

                    mRenderer.Clear();
                    for (const TaskProgress& tp : live)
                        mRenderer.Update(tp);

                    lines = SplitLines(mRenderer.ToCompactString(width));
                    if (lines.size() > maxLines)
                    {
                        lines = SplitLines(mRenderer.ToPlainString(width));
                        if (lines.size() > maxLines)
                            lines.resize(maxLines);
                    }
                }

                std::wstring frame;
                for (size_t i = 0; i < lines.size(); i++)
                {
                    frame += lines[i] + L"\x1b[K";
                    if (i + 1 < lines.size())
                        frame += L"\n";
                }

                std::wstring out = MoveToFooterTop();
                for (const std::wstring& s : summaries)
                    out += s + L"\x1b[K\n";
                out += frame + L"\x1b[J";

                RawWrite(out, mFooterStream);

                mFrame = frame;
                mFooterLines = (int64_t)lines.size();
                if (mFooterLines == 0)
                    FlushPending();
            }

            // Registry - guarded by mRegMutex.
            std::mutex                  mRegMutex;
            std::condition_variable     mCV;
            std::vector<EntryPtr>       mEntries;
            int64_t                     mNextID = 0;
            bool                        mbQuit = false;
            std::thread                 mThread;

            // Terminal state, fixed when the thread starts.
            bool                        mTTY[2] = { false, false };
            bool                        mbHasFooter = false;
            Stream                      mFooterStream = Stream::Out;

            // Footer state - guarded by mOutMutex.
            std::mutex                  mOutMutex;
            int64_t                     mFooterLines = 0;
            std::wstring                mFrame;
            std::wstring                mPending[2];
        };

        EntryPtr Register(std::wstring_view name, int64_t total, std::wstring_view unit, bool scoped)
        {
            return Display::Get().Add(name, total, unit, scoped, false);
        }

        EntryPtr FindCounter(std::wstring_view name, std::wstring_view unit)
        {
            return Display::Get().FindCounter(name, unit);
        }

        bool DisplayStarted()
        {
            return gDisplayStarted.load(std::memory_order_relaxed);
        }

        void WriteAroundFooter(const std::wstring& text, Stream stream)
        {
            Display::Get().WriteAround(text, stream);
        }
    }

    namespace Progress
    {
        void SetEnabled(bool enabled)       { ProgressDetail::gEnabled = enabled; }
        void SetStyled(bool styled)         { ProgressDetail::gStyled = styled; }
        void SetFullScreen(bool fullScreen) { ProgressDetail::gFullScreen = fullScreen; }
        void SetRefreshMS(int64_t ms)       { ProgressDetail::gRefreshMS = ms; }
        TaskTracker& Renderer()             { return ProgressDetail::Display::Get().mRenderer; }
    }

} // namespace LOG



void DumpMemoryToCout(uint8_t* pBuf, uint32_t nBytes, uint64_t nBaseMemoryOffset, uint32_t nColumns)
{
    if (nColumns == 0)
        nColumns = 32;

    for (uint32_t nRow = 0; nRow < nBytes; nRow += nColumns)
        zout << L"\n" << SH::ToHexString((uint64_t)(nBaseMemoryOffset + nRow)) << L": " << HexDumpRow(pBuf + nRow, (std::min)(nColumns, nBytes - nRow), nColumns);

    if (nBytes > 0)
        zout << L"\n";
}

std::wstring HexDumpRow(const uint8_t* pRow, uint32_t nBytes, uint32_t nColumns, const std::vector<bool>& highlight, const std::wstring& sHighlightCol, const std::wstring& sBaseCol)
{
    static const wchar_t kHexDigits[] = L"0123456789ABCDEF";

    std::wstring sHex;
    std::wstring sAscii;
    for (uint32_t i = 0; i < nColumns; i++)
    {
        if (i > 0 && i % 4 == 0)  // extra space every 4 bytes
            sHex += L' ';

        if (i >= nBytes)
        {
            // pad the missing bytes so the ascii column lines up with full rows
            sHex += L"   ";
            sAscii += L' ';
            continue;
        }

        uint8_t c = pRow[i];
        std::wstring sByteHex{ kHexDigits[c >> 4], kHexDigits[c & 0x0F] };

        // Visible ascii characters (33-126), or a '.' for the rest: bytes 128-255 would be arbitrary code
        // points in the wide string, which a wcout-based sink fails on outright.
        std::wstring sByteAscii(1, (c > L' ' && c < 127) ? (wchar_t)c : L'.');

        if (i < highlight.size() && highlight[i])
        {
            // the reset drops the base color too, so pick it back up
            sByteHex = sHighlightCol + sByteHex + ANSI_RESET_W + sBaseCol;
            sByteAscii = sHighlightCol + sByteAscii + ANSI_RESET_W + sBaseCol;
        }

        sHex += sByteHex + L" ";
        sAscii += sByteAscii;
    }

    std::wstring sRow = sBaseCol + sHex + L" |" + sAscii + L"|";
    if (!sBaseCol.empty())
        sRow += ANSI_RESET_W;
    return sRow;
}

std::wstring HexDumpMarkerRow(const std::vector<bool>& mark, uint32_t nColumns, wchar_t cMark)
{
    // same column layout as HexDumpRow, with the '|' around the ascii replaced by spaces
    std::wstring sHex;
    std::wstring sAscii;
    for (uint32_t i = 0; i < nColumns; i++)
    {
        if (i > 0 && i % 4 == 0)
            sHex += L' ';

        bool bMark = i < mark.size() && mark[i];
        sHex += bMark ? std::wstring{ cMark, cMark, L' ' } : std::wstring(L"   ");
        sAscii += bMark ? cMark : L' ';
    }

    std::wstring sRow = sHex + L"  " + sAscii;
    sRow.erase(sRow.find_last_not_of(L' ') + 1);
    return sRow;
}
