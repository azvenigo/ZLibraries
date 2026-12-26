//////////////////////////////////////////////////////////////////////////////////////////////////
// LoggingHelpers: verbosity-gated output, and live progress display for long-running work.
//
//   LogStream (zout / zerr) buffers by line and hands complete lines to a sink, tagged with which of the
//   two streams it came from. Everything is widened to wchar_t on the way in, so narrow and wide can be
//   streamed into the same statement. SetWriteOutFn / SetWriteErrFn replace the sinks, which is how the
//   full-screen CLI redirects output into a window.
//
//   PROGRESS / PROGRESS_COUNT / LOG::Task show live progress, with the display, threading and cleanup
//   handled by the library. TaskTracker is the renderer behind it.
//
// For an on-disk record rather than terminal output, see FileLogger.h.
//////////////////////////////////////////////////////////////////////////////////////////////////
#pragma once
#include <stdint.h>
#include <string>
#include <cstring>
#include <sstream>
#include "DebugHelpers.h"
#include "StringHelpers.h"
#include "FormatHelpers.h"
#include <iostream>
#include <ostream>
#include <deque>
#include <vector>
#include <map>
#include <thread>
#include <mutex>
#include <atomic>
#include <memory>
#include <string_view>
#include <chrono>
#include <functional>

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#endif

using WriteOutFn = std::function<void(const std::wstring&)>;

namespace LOG
{
    // Logging verbosity levels
    // 0 - Silent
    // 1 - Default. Errors, Warnings, Results
    // 2 - Basic diagnostics
    // 3 - Full diagnostics

#define LVL_SILENT 0
#define LVL_DEFAULT 1

#define LVL_VERBOSE 2
#define LVL_VERY_VERBOSE 3

#define LVL_DEBUG_BASIC 2
#define LVL_DEBUG_FULL 3

#define VERBOSE_ON  (LOG::gnVerbosityLevel > LVL_DEFAULT)
#define DEBUG_ON    (LOG::gnDebugLevel > LVL_SILENT)


extern int64_t gnVerbosityLevel;    // app output verbosity
extern int64_t gnDebugLevel;        // app debug verbosity

// Wrap an output statement in the level it belongs to; below that level the statement is not
// executed at all, so building an expensive message costs nothing when it would be discarded.
// OUT_ERR always prints. OUT_ABORT prints and then asserts.

#define OUT_ALL(statement)          { if (LOG::gnVerbosityLevel > LVL_SILENT) { zout << statement;} }
#define OUT_VERBOSE(statement)      { if (LOG::gnVerbosityLevel > LVL_DEFAULT) { zout << statement;} }
#define OUT_LEVEL(lvl, statement)   { if (LOG::gnVerbosityLevel >= lvl) { zout << statement; } }



#define OUT_ERR(message)            { zerr << ANSI_RED _T("ERROR: ") ANSI_RESET << message << std::flush; }
#define OUT_ABORT(statement)        { statement; zerr << std::flush; ASSERT(false); }

#define OUT_DEBUG(statement)        { if (LOG::gnDebugLevel > LVL_SILENT) { zout << statement; } }
#define OUT_DEBUG_FULL(statement)   { if (LOG::gnDebugLevel >= LVL_DEBUG_FULL) { zout << statement; } }

// Which of the two process-wide streams a line came from. The default console sink maps these
// onto real stdout / stderr so errors survive a pipe or a '>' redirect of the results.
enum class Stream { Out, Err };

// The sinks every LogStream writes through. With neither installed, Out goes to std::cout and Err to
// std::cerr as UTF-8: narrow, so that an application mixing in its own std::cout loses nothing to a
// stream-orientation clash. Installing only an Out sink folds Err into it, for a caller redirecting into a
// single window. Passing an empty fn restores the default.
void SetWriteOutFn(WriteOutFn fn);
void SetWriteErrFn(WriteOutFn fn);
void Write(const std::wstring& text, Stream stream = Stream::Out);


#define OUT_HEX(statement)          std::hex << statement << std::dec

//////////////////////////////////////////////////////////////////////////////////////////
// LogStream - stream-style output that flushes a line at a time.
//
// Buffers until it sees a newline, then hands the completed line(s) to LOG::Write. Line
// granularity is what keeps interleaved output from concurrent writers readable, and what lets
// the progress display repaint without tearing a half-written line.
//
// Every overload widens to wchar_t, so narrow literals, wide literals and arbitrary streamable
// values can all be chained in one statement. Anything still buffered is flushed by the
// destructor, but an explicit std::flush or std::endl is the way to force it sooner.
class LogStream
{
public:
    explicit LogStream(Stream stream = Stream::Out) : m_stream(stream) {}

    ~LogStream()
    {
        Flush();
    }

    void AppendAndFlush(const std::wstring& data)
    {
        if (data.empty())
            return;

        const size_t lastNewlinePos = data.find_last_of(L'\n');
        if (lastNewlinePos == std::wstring::npos)
        {
            m_buffer += data;
            return;
        }

        if (!m_buffer.empty())
        {
            LOG::Write(m_buffer, m_stream);
            m_buffer.clear();
        }

        std::wstring to_flush = data.substr(0, lastNewlinePos + 1);
        LOG::Write(to_flush, m_stream);
        
        if (lastNewlinePos + 1 < data.size())
            m_buffer.assign(data.begin() + (int64_t)(lastNewlinePos + 1), data.end());
        else
            m_buffer.clear();
    }


    LogStream& operator<<(const std::string& data)
    {
        AppendAndFlush(SH::s2w(data));
        return *this;
    }

    LogStream& operator<<(const char* data)
    {
        AppendAndFlush(SH::s2w(std::string(data)));
        return *this;
    }

    // wide
    LogStream& operator<<(const std::wstring& data)
    {
        AppendAndFlush(data);
        return *this;
    }

    LogStream& operator<<(const wchar_t* data)
    {
        AppendAndFlush(std::wstring(data));
        return *this;
    }

    // everything else
    template<typename T>
    LogStream& operator<<(const T& value)
    {
        std::wostringstream oss;
        oss << value;
        AppendAndFlush(oss.str());
        return *this;
    }

    LogStream& operator<<(wchar_t ch)
    {
        m_buffer += ch;
        if (ch == L'\n')
            Flush();
        return *this;
    }

    LogStream& operator<<(char ch)
    {
        m_buffer += static_cast<wchar_t>(ch);
        if (ch == '\n')
            Flush();
        return *this;
    }

    // manipulators
    LogStream& operator<<(std::wostream& (*manip)(std::wostream&))
    {
        if (manip == static_cast<std::wostream & (*)(std::wostream&)>(std::endl<wchar_t>) ||
            manip == static_cast<std::wostream & (*)(std::wostream&)>(std::flush))
        {
            Flush();
        }
        return *this;
    }

    void Flush()
    {
        if (!m_buffer.empty())
        {
            LOG::Write(m_buffer, m_stream);
            m_buffer.clear();
        }
    }

private:
    std::wstring m_buffer;
    Stream       m_stream = Stream::Out;
};

// The two process-wide streams, normally used through the zout / zerr macros.
LogStream& Out();
LogStream& Err();

#define zout LOG::Out()
#define zerr LOG::Err()

#define         US_SINCE_EPOCH (int64_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::microseconds(1))

std::wstring    buildDateTime();    // formatted date and time of when this app was built


// ── ProgressMode ─────────────────────────────────────────────────────────────
//
//  Bar     – current/total both known.
//            Line 1:  Name · Status  ▓▓▓▓▓ 47% ░░░░░
//            Line 2:    done / total  rate  ETA  elapsed
//
//  Counter – no known maximum; accumulating total from multiple threads.
//            Line 1:  Name · Status          1,204,892 bytes
//            Line 2:    rate  elapsed
//            (no bar, no pct, no ETA — all unknowable without a total)
//
enum class ProgressMode { Bar, Counter };

// One tracked task. Identity is task_name - Update() keyed by the same name replaces the entry
// rather than adding another, which is what lets a worker thread report repeatedly without
// coordinating with anyone.
//
// start_time is set by the constructor and deliberately preserved across updates, so elapsed
// and rate stay meaningful for the life of the task.
//
// The show_* flags and col_*_override strings tune one task's rendering without touching the
// tracker's defaults; an empty override string means "inherit".
struct TaskProgress
{
    TaskProgress(const std::wstring& _task_name = {},
        const std::wstring& _task_status = {},
        int64_t _current_units = 0,
        int64_t _total_units = 0,
        const std::wstring& _unit_name = {},
        ProgressMode _mode = ProgressMode::Bar)
        : task_name(_task_name)
        , task_status(_task_status)
        , start_time(US_SINCE_EPOCH)
        , current_units(_current_units)
        , total_units(_total_units)
        , unit_name(_unit_name)
        , mode(_mode)
    {
    }

    std::wstring    task_name;
    std::wstring    task_status;
    std::wstring    detail_text;

    int64_t         start_time = 0;
    int64_t         current_units = 0;
    int64_t         total_units = 0;
    std::wstring    unit_name;
    ProgressMode    mode = ProgressMode::Bar;

    int32_t         display_order = 0;

    bool            show_elapsed = true;
    bool            show_rate = true;
    bool            show_eta = true;
    bool            show_counts = true;     // Bar: "done 1.2 GB / 4.0 GB"

    // Units per second to show as the rate and to drive the ETA. Negative means use the average
    // since start_time. The live display feeds a smoothed recent rate here so the ETA follows
    // speed changes instead of averaging them away.
    double          rate_override = -1.0;

    // 0xRRGGBB tint for the task's name and its bar fill in the compact rendering. 0 means use
    // the tracker's defaults, so pure black isn't available.
    uint32_t        color = 0;

    // Rendering options.
    bool            show_status = true;
    bool            show_percent = true;
    bool            show_percent_inside_bar = true;
    bool            show_counter_value = true;

    // Optional per-task colors. Empty means use TaskTracker defaults.
    std::wstring    col_task_name_override;
    std::wstring    col_task_status_override;
    std::wstring    col_meta_label_override;
    std::wstring    col_meta_value_override;
};

//////////////////////////////////////////////////////////////////////////////////////////
// TaskTracker - renders a set of tasks for the live progress display.
//
// Tasks are keyed by name: Update() with a name already present replaces that entry, keeping its
// start_time. Update and Clear take map_mutex, so it can be filled from any thread.
//
// Non-copyable: it owns a mutex.
class TaskTracker
{
public:
    TaskTracker() {}
    TaskTracker(const TaskTracker&) = delete;
    const TaskTracker& operator=(const TaskTracker&) = delete;

    // Insert or update a task.  On first insert the ctor's start_time is kept;
    // subsequent calls update all fields while preserving start_time.
    void Update(const TaskProgress& tp)
    {
        std::lock_guard<std::mutex> lock(map_mutex);
        auto it = task_name_to_progress_map.find(tp.task_name);
        if (it == task_name_to_progress_map.end())
        {
            task_name_to_progress_map[tp.task_name] = tp;
        }
        else
        {
            int64_t saved = it->second.start_time;
            it->second = tp;
            it->second.start_time = saved;
        }
    }

    void Clear()
    {
        std::lock_guard<std::mutex> lock(map_mutex);
        task_name_to_progress_map.clear();
    }

    // Borderless, two lines per task - what the live progress footer draws:
    //   name · status ▓▓▓▓▓▓▓▓▓▓ 47%             (bar drawn in background color)
    //     141 / 300 items   12 items/s   ETA 13s   elapsed 1.2s
    std::wstring ToCompactString(int64_t width) const;

    // One uncolored line per task, for when the compact form won't fit.
    std::wstring ToPlainString(int64_t width) const;

    // Pad/truncate s so its *visible* width equals target_width.
    // If pad_right==true, pad on the right (left-aligned); else pad on left.
    static std::wstring FitTo(const std::wstring& s, int64_t target_width, bool pad_right = true);

    // Format microseconds adaptively: "12us" / "312ms" / "1.35s" / "1m 2.50s" / "1:05 12.8s" (see SH::FormatFriendlyElapsedAdaptiveW)
    static std::wstring FormatElapsed(int64_t us);


    // Format a rate value with thousand-separators.
    static std::wstring FormatRate(double rate, const std::wstring& unit);

    // Bar drawn with background colors and no brackets, so overlay text sits on the bar itself.
    // The overlay is drawn black or white, whichever reads against the half it falls on.
    std::wstring RenderBarBg(double fraction, int64_t bar_width, uint32_t filledRGB, uint32_t emptyRGB, const std::wstring& overlayText = {}) const;

    std::vector<std::wstring> RenderTaskPlain(const TaskProgress& tp, int64_t inner_width) const;
    std::vector<std::wstring> RenderTaskCompact(const TaskProgress& tp, int64_t width) const;


    // colors
    std::wstring col_task_name          = SH::to_wide(ANSI_WHITE);
    std::wstring col_task_status        = SH::to_wide(ANSI_CYAN);
    std::wstring col_pct_text           = SH::to_wide(ANSI_WHITE);    // percent when drawn outside the bar
    std::wstring col_meta_label         = SH::to_wide(ANSI_GRAY);
    std::wstring col_meta_value         = SH::to_wide(ANSI_YELLOW);

    // Bar backgrounds (0xRRGGBB). A task's own color replaces the filled one.
    uint32_t     rgb_bar_filled         = 0x2E7D32;
    uint32_t     rgb_bar_empty          = 0x3A3A3A;


    private:

        std::wstring Col(const std::wstring& color, const std::wstring& text) const
        {
            return color.empty() ? text : color + text + SH::to_wide(ANSI_RESET);
        }

        std::map<std::wstring, TaskProgress> task_name_to_progress_map;
        mutable std::mutex map_mutex;
    };


//////////////////////////////////////////////////////////////////////////////////////////
// Live progress with no setup.
//
//   PROGRESS(L"hashing", nDone, nTotal, L"bytes");      // call it every iteration; that's all
//   PROGRESS_COUNT(L"retries", 1, L"times");            // accumulating counter, summed across threads
//
//   LOG::Task task(L"copying", nTotal, L"bytes");       // scoped, for work shared between threads
//   task += nBytes;                                     // from any thread
//   task.Status(L"verifying");
//
// Everything feeds one process-wide registry. A background thread starts with the first task
// and repaints the live set about ten times a second as a footer below normal output; zout /
// zerr lines written meanwhile scroll above it instead of tearing it. Updates are relaxed atomic
// stores, so reporting from every iteration of a hot loop costs next to nothing and needs no
// rate limiting.
//
// A task ends - leaving a one-line summary in the scrollback - when:
//   - PROGRESS reports completed >= total,
//   - its LOG::Task is destroyed or Finish()ed,
//   - nobody has reported it for a while. That covers a loop that broke out early, and the
//     common "report i, then do chunk i" loop that never reports the final value: a task that
//     goes idle within one step of its total is treated as complete rather than stopped.
// Counters from PROGRESS_COUNT stay while any bar is live and leave once everything goes quiet.
//
// The footer draws only on a terminal - stdout if it is one, otherwise stderr, otherwise nowhere
// (a fully redirected run gets neither footer nor summaries). While the footer is up, a partial
// line written without a newline is held until its newline arrives.
//
// Identity: PROGRESS tracks one task per call site per thread, restarting when the name changes
// or completed goes backwards (the same function run again for the next file). Same-named tasks
// from different threads are shown separately. PROGRESS_COUNT is keyed by name alone.
namespace ProgressDetail
{
    struct Entry
    {
        std::wstring            name;
        std::wstring            unit;
        int64_t                 id = 0;
        int64_t                 start_time = 0;
        bool                    scoped = false;         // owned by a LOG::Task, so never timed out
        bool                    counter = false;        // from PROGRESS_COUNT

        std::atomic<int64_t>    current{ 0 };
        std::atomic<int64_t>    total{ 0 };             // 0 = no known total, shown as a counter
        std::atomic<int64_t>    step{ 0 };              // last increment PROGRESS saw, for the near-complete test
        std::atomic<bool>       finished{ false };      // owner says done
        std::atomic<bool>       owner_gone{ false };    // the reporting thread has exited
        std::atomic<bool>       removed{ false };       // dropped by the display; reporters re-register
        std::atomic<uint32_t>   color{ 0 };             // 0xRRGGBB, 0 = default

        std::mutex              text_mutex;             // guards status / detail
        std::wstring            status;
        std::wstring            detail;

        // Display thread only.
        int64_t                 seen_units = -1;
        int64_t                 last_change = 0;
        int64_t                 max_gap = 0;
        int64_t                 sample_time = 0;
        int64_t                 sample_units = 0;
        double                  recent_rate = -1.0;
    };
    using EntryPtr = std::shared_ptr<Entry>;

    EntryPtr Register(std::wstring_view name, int64_t total, std::wstring_view unit, bool scoped);
    EntryPtr FindCounter(std::wstring_view name, std::wstring_view unit);

    // Called by LOG::Write. True once the display thread exists; from then on output is routed
    // around the footer.
    bool DisplayStarted();
    void WriteAroundFooter(const std::wstring& text, Stream stream);

    // State behind one PROGRESS call site on one thread.
    class Site
    {
    public:
        ~Site()
        {
            if (m_entry)
                m_entry->owner_gone.store(true, std::memory_order_relaxed);
        }

        void Report(std::wstring_view name, int64_t completed, int64_t total, std::wstring_view unit, uint32_t color = 0)
        {
            Entry* e = m_entry.get();
            if (!e || completed < m_last || name != e->name ||
                (e->removed.load(std::memory_order_relaxed) && !e->finished.load(std::memory_order_relaxed)))
            {
                if (e)
                    e->owner_gone.store(true, std::memory_order_relaxed);
                m_entry = Register(name, total, unit, false);
                m_last = completed;
                m_total = total;
                e = m_entry.get();
            }
            else if (total != m_total)
            {
                m_total = total;
                e->total.store(total, std::memory_order_relaxed);
            }

            e->color.store(color, std::memory_order_relaxed);
            e->step.store(completed - m_last, std::memory_order_relaxed);
            e->current.store(completed, std::memory_order_relaxed);
            m_last = completed;

            if (total > 0 && completed >= total)
                e->finished.store(true, std::memory_order_relaxed);
        }

    private:
        EntryPtr    m_entry;
        int64_t     m_last = 0;
        int64_t     m_total = 0;
    };

    // State behind one PROGRESS_COUNT call site on one thread. The entry itself is shared by name.
    class CounterSite
    {
    public:
        void Add(std::wstring_view name, int64_t n, std::wstring_view unit, uint32_t color = 0)
        {
            Entry* e = m_entry.get();
            if (!e || name != e->name || e->removed.load(std::memory_order_relaxed))
            {
                m_entry = FindCounter(name, unit);
                e = m_entry.get();
            }

            // shared by name, so a site that gives no color leaves another site's in place
            if (color)
                e->color.store(color, std::memory_order_relaxed);
            e->current.fetch_add(n, std::memory_order_relaxed);
        }

    private:
        EntryPtr    m_entry;
    };
}

// A scoped task. Construct with total 0 for a counter with no known end; SetTotal can supply one
// later. Every member is safe to call from any thread. Destruction (or Finish) ends the task and
// writes its summary - "stopped at 47%" if it never reached its total.
class Task
{
public:
    Task(std::wstring_view name, int64_t total = 0, std::wstring_view unit = {}, uint32_t color = 0)
        : m_entry(ProgressDetail::Register(name, total, unit, true)) { SetColor(color); }
    ~Task() { Finish(); }

    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;

    Task& operator+=(int64_t n)         { m_entry->current.fetch_add(n, std::memory_order_relaxed); return *this; }
    void Set(int64_t current)           { m_entry->current.store(current, std::memory_order_relaxed); }
    void SetTotal(int64_t total)        { m_entry->total.store(total, std::memory_order_relaxed); }
    int64_t Current() const             { return m_entry->current.load(std::memory_order_relaxed); }
    void SetColor(uint32_t rgb)         { m_entry->color.store(rgb, std::memory_order_relaxed); }   // 0xRRGGBB, 0 = default

    void Status(const std::wstring& status)
    {
        std::lock_guard<std::mutex> lock(m_entry->text_mutex);
        m_entry->status = status;
    }

    void Detail(const std::wstring& detail)
    {
        std::lock_guard<std::mutex> lock(m_entry->text_mutex);
        m_entry->detail = detail;
    }

    void Finish()                       { m_entry->finished.store(true, std::memory_order_relaxed); }

private:
    ProgressDetail::EntryPtr m_entry;
};

// Display control. The console layer drives SetStyled / SetFullScreen; applications normally
// touch none of this.
namespace Progress
{
    void            SetEnabled(bool enabled);       // false hides the footer; tasks are still tracked
    void            SetStyled(bool styled);         // false when escapes would be stripped (--bare)
    void            SetFullScreen(bool fullScreen); // true while a full-screen UI owns the screen
    void            SetRefreshMS(int64_t ms);       // repaint interval, default 100

    // The renderer behind the footer, for colors and show_* style tweaks. Adjust it before the
    // first task starts - the display thread reads it without further locking.
    TaskTracker&    Renderer();
}

};


// Both take an optional trailing 0xRRGGBB color: PROGRESS(L"hashing", i, n, L"bytes", 0x1E88E5)
#define PROGRESS(name, completed, total, unit, ...) \
    do { thread_local LOG::ProgressDetail::Site zprogress_site_; zprogress_site_.Report((name), (int64_t)(completed), (int64_t)(total), (unit), ##__VA_ARGS__); } while (0)

#define PROGRESS_COUNT(name, n, unit, ...) \
    do { thread_local LOG::ProgressDetail::CounterSite zprogress_count_site_; zprogress_count_site_.Add((name), (int64_t)(n), (unit), ##__VA_ARGS__); } while (0)




void DumpMemoryToCout(uint8_t* pBuf, uint32_t nBytes, uint64_t nBaseMemoryOffset = 0, uint32_t nColumns = 32);

// One row of the DumpMemoryToCout layout minus the offset: "XX XX XX XX  XX ...  |ascii|", padded
// out to nColumns so a short final row lines up. Bytes whose 'highlight' entry is set are wrapped in
// sHighlightCol, hex and ascii both. A non-empty sBaseCol colors the rest of the row.
std::wstring HexDumpRow(const uint8_t* pRow, uint32_t nBytes, uint32_t nColumns, const std::vector<bool>& highlight = {}, const std::wstring& sHighlightCol = ANSI_RED_W, const std::wstring& sBaseCol = {});

// A line that puts cMark under each hex pair and ascii char of a HexDumpRow whose 'mark' entry is
// set, for pointing at bytes where color won't survive (output redirected to a file).
std::wstring HexDumpMarkerRow(const std::vector<bool>& mark, uint32_t nColumns, wchar_t cMark = L'^');
