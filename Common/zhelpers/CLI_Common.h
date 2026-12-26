#pragma once

#include <string>
#include <wctype.h>
#include "DebugHelpers.h"
#include "LoggingHelpers.h"
#include "FormatHelpers.h"
#include "Table.h"
#include "StringHelpers.h"
#include <list>
#include <chrono>
#include <cctype>
#include <functional>
#include <mutex>
#include "ZFile.h"
#include "ZFileRAM.h"

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#else
    // Linux / non-Windows console compatibility

    #define HANDLE int
    #define INVALID_HANDLE_VALUE -1
    
    typedef short          SHORT;
    typedef unsigned int   DWORD;
    typedef unsigned short WORD;

    struct COORD { SHORT X; SHORT Y; };

    struct MOUSE_EVENT_RECORD
    {
        COORD dwMousePosition;
        DWORD dwButtonState;
        DWORD dwControlKeyState;
        DWORD dwEventFlags;
    };

    // Mouse button state bits
    #define FROM_LEFT_1ST_BUTTON_PRESSED  0x0001u
    #define RIGHTMOST_BUTTON_PRESSED      0x0002u
    #define FROM_LEFT_2ND_BUTTON_PRESSED  0x0004u

    // Mouse event flags
    #define MOUSE_MOVED    0x0001u
    #define DOUBLE_CLICK   0x0002u
    #define MOUSE_WHEELED  0x0004u

    // Virtual key codes (matching Windows values)
    #define VK_LBUTTON  0x01
    #define VK_RBUTTON  0x02
    #define VK_BACK     0x08
    #define VK_TAB      0x09
    #define VK_RETURN   0x0D
    #define VK_SHIFT    0x10
    #define VK_CONTROL  0x11
    #define VK_MENU     0x12   // Alt
    #define VK_ESCAPE   0x1B
    #define VK_PRIOR    0x21   // Page Up
    #define VK_NEXT     0x22   // Page Down
    #define VK_END      0x23
    #define VK_HOME     0x24
    #define VK_LEFT     0x25
    #define VK_UP       0x26
    #define VK_RIGHT    0x27
    #define VK_DOWN     0x28
    #define VK_INSERT   0x2D
    #define VK_DELETE   0x2E
    #define VK_F1       0x70
    #define VK_F2       0x71
    #define VK_F3       0x72
    #define VK_F4       0x73
    #define VK_F5       0x74
    #define VK_F6       0x75
    #define VK_F7       0x76
    #define VK_F8       0x77
    #define VK_F9       0x78
    #define VK_F10      0x79
    #define VK_F11      0x7A
    #define VK_F12      0x7B
    #define VK_F13      0x7C
    #define VK_F14      0x7D
    #define VK_F15      0x7E
    #define VK_F16      0x7F
    #define VK_F17      0x80
    #define VK_F18      0x81
    #define VK_F19      0x82
    #define VK_F20      0x83
    #define VK_F21      0x84
    #define VK_F22      0x85
    #define VK_F23      0x86
    #define VK_F24      0x87

    #ifndef HIWORD
    #define HIWORD(x) ((unsigned short)(((unsigned int)(x) >> 16) & 0xFFFFu))
    #endif

    // Modifier state set by the Linux input parser; read by GetKeyState()
    extern bool g_linux_ctrl_held;
    extern bool g_linux_shift_held;
    extern bool g_linux_alt_held;
    extern bool g_linux_lbutton_held;

    SHORT GetKeyState(int vk);

    struct LinuxEvent
    {
        enum Type { None, Key, Mouse } type = None;
        int     keycode = 0;
        wchar_t ch      = 0;
        MOUSE_EVENT_RECORD mouse = {};
    };

    bool   ParseSGRMouse(const uint8_t* buf, size_t n, size_t& consumed, MOUSE_EVENT_RECORD& out);
    size_t ParseLinuxBytes(const uint8_t* buf, size_t n, LinuxEvent& ev);
#endif

namespace CLP
{
    inline int64_t GetUSSinceEpoch()
    {
        return std::chrono::system_clock::now().time_since_epoch() / std::chrono::microseconds(1);
    }

    tWStringList GetWideArgs();
    std::wstring GetExecutablePath();

    inline bool IsBreakingChar(wchar_t c)
    {
        return c == L';' || c == L'.' || iswspace(c) != 0;
    }


    const int CTRL_V_HOTKEY = 1;
    const int SHIFT_INSERT_HOTKEY = 2;
    const int CTRL_S_HOTKEY = 3;



    class Response
    {
    public:
        enum : int32_t
        {
            kErrorShowHelp  = -4,
            kErrorConfig    = -3,
            kErrorInput     = -2,
            kError          = -1,


            kOK             = 0,
            kCanceled       = 1,
            kShowHelp       = 2,
            kShowCLPHelp    = 3,
            kShowEdit       = 4,
#ifdef ENABLE_COMMAND_HISTORY
            kShowHistory    = 5
#endif
        };



        Response(int32_t _state = kOK, const std::wstring _details = {})
        {
            details = _details;
            state = _state;
        }

        const Response& operator +=(const Response& rhs)
        {
            if (rhs.state < 0)      // if absorbing an error state
                state = rhs.state;

            AddDetails(rhs.details);
            return *this;
        }

        void AddDetails(const std::wstring& sLine)
        {
            if (!details.empty())
                details += L"\n";
            details += sLine; // Accumulate details
        }

        std::string DetailsA()      { return SH::w2s(details); }
        std::wstring DetailsW()     { return details; }

#ifdef _UNICODE
        inline std::wstring Details() { return DetailsW(); }
#else
        inline std::string Details() { return DetailsA(); }
#endif
        std::wstring details;
        int32_t state = kOK;
    };

    struct ZChar
    {
        ZChar(wchar_t _c = 0, const ZAttrib& _attrib = {})
        {
            c = _c;
            attrib = _attrib;
        }

        ZChar(const ZChar& rhs)
        {
            c = rhs.c;
            attrib = rhs.attrib;
        }

        bool operator ==(const ZChar& rhs) const { return c == rhs.c && attrib == rhs.attrib; }
        bool operator !=(const ZChar& rhs) const { return c != rhs.c || attrib != rhs.attrib; }
        void operator =(const ZChar& rhs) { c = rhs.c; attrib = rhs.attrib; }

        wchar_t c;
        ZAttrib attrib;
    };

    typedef std::list<std::wstring> tWStringList;
    typedef std::vector<ZAttrib> tAttribArray;
    typedef std::vector<ZChar> tConsoleBuffer;


    // Styles
    extern ZAttrib kAttribFolderListBG;
    extern ZAttrib kAttribListBoxBG;
    extern ZAttrib kAttribListBoxEntry;
    extern ZAttrib kAttribListBoxSelectedEntry;
    extern ZAttrib kAttribListBoxBorder;
    extern ZAttrib kAttribParamListBG;
    extern ZAttrib kAttribTopInfoBG;
    extern ZAttrib kAttribHelpBG;

    extern ZAttrib kAttribDialogBorder;

    void UpdateAttributesFromConsoleScheme();

    typedef std::vector<ZAttrib> tAttribArray;
    typedef std::vector<ZChar> tConsoleBuffer;


#define UNDEF -1
    struct Rect
    {
        Rect(int64_t _l = UNDEF, int64_t _t = UNDEF, int64_t _r = UNDEF, int64_t _b = UNDEF)
        {
            l = _l;
            t = _t;
            r = _r;
            b = _b;
        };

        Rect(const Rect& rhs)
        {
            *this = rhs;
        }

        void operator =(const Rect& rhs) 
        { 
            l = rhs.l;
            t = rhs.t;
            r = rhs.r;
            b = rhs.b;
        }

        bool operator ==(const Rect& rhs) const 
        { 
            return l == rhs.l && t == rhs.t && r == rhs.r && b == rhs.b;
        }

        bool operator !=(const Rect& rhs) const
        {
            return l != rhs.l || t != rhs.t || r != rhs.r || b != rhs.b;
        }


        void Clear()
        {
            l = UNDEF;
            t = UNDEF;
            r = UNDEF;
            b = UNDEF;
        };

        bool Valid() const
        {
            return l != UNDEF && t != UNDEF && r != UNDEF && b != UNDEF;
        }

        void Normalize()
        {
            if (l > r)
                std::swap(l, r);
            if (t > b)
                std::swap(t, b);
        }

        bool ClipTo(const Rect& clipping)
        {
            if (l < clipping.l)
                l = clipping.l;
            if (r > clipping.r)
                r = clipping.r;
            if (t < clipping.t)
                t = clipping.t;
            if (b > clipping.b)
                b = clipping.b;

            return r > l && b > t;  // true if clipped has area
        }

        bool IsInside(int64_t x, int64_t y) const
        {
            return (x >= l && x < r && y >= t && y < b);
        };


        int64_t w() const { return r - l; }
        int64_t h() const { return b - t; }

        void offset(int64_t dx, int64_t dy)
        {
            l += dx;
            r += dx;
            t += dy;
            b += dy;
        }

        int64_t l;
        int64_t t;
        int64_t r;
        int64_t b;
    };

    struct Point
    {
        Point(int64_t _x = UNDEF, int64_t _y = UNDEF) : x(_x), y(_y) {}
        Point(const Point& rhs) : x(rhs.x), y(rhs.y) {}

        void operator =(const Point& rhs) { x = rhs.x; y = rhs.y; }
        bool operator ==(const Point& rhs) const { return x == rhs.x && y == rhs.y; }

        void Clear()
        {
            x = UNDEF;
            y = UNDEF;
        }

        bool Valid() const
        {
            return x != UNDEF && y != UNDEF;
        }


        int64_t x;
        int64_t y;
    };

    class IndexSelection
    {
    public:
        IndexSelection(int64_t _start = UNDEF, int64_t _end = UNDEF) { Set(_start, _end); }
        IndexSelection(const IndexSelection& rhs) { *this = rhs; }
        void operator =(const IndexSelection& rhs) { Set(rhs.start, rhs.end); }
        bool operator ==(const IndexSelection& rhs) const { return start == rhs.start && end == rhs.end; }

        void Set(int64_t _start, int64_t _end)
        {
            start = _start;
            end = _end;
            Normalize();
        };

        void Clear()
        {
            start = UNDEF;
            end = UNDEF;
        }

        bool Valid() const
        {
            return start != UNDEF && end != UNDEF;
        }

        void Normalize()
        {
            if (start > end)
                std::swap(start, end);
        }

        bool IsInside(int64_t index) const
        {
            if (start < end)
                return (index >= start && index < end);

            return (index >= end && index < start); // if not normalized
        };

        int64_t start;
        int64_t end;
    };

    class RowColSelection
    {
    public:
        RowColSelection(const RowColSelection& rhs)
        {
            start = rhs.start;
            end = rhs.end;        
        }

        RowColSelection(int64_t _startX = UNDEF, int64_t _startY = UNDEF, int64_t _endX = UNDEF, int64_t _endY = UNDEF) 
        { 
            Set(_startX, _startY, _endX, _endY); 
        }
        
        RowColSelection(const Point& _start, const Point& _end)
        {
            start = _start;
            end = _end;

            Normalize();
        }

        bool operator ==(const RowColSelection& rhs) const { return start == rhs.start && end == rhs.end; }
        void operator =(const RowColSelection& rhs) { start = rhs.start; end = rhs.end; }

        void Set(int64_t _startX, int64_t _startY, int64_t _endX, int64_t _endY)
        {
            start.x = _startX;
            start.y = _startY;
            end.x = _endX;
            end.y = _endY;

            Normalize();
        }

        void Clear()
        {
            start.Clear();
            end.Clear();
        }

        bool Valid() const
        {
            return start.Valid() && end.Valid();
        };

        void Normalize()
        {
            if (start.y > end.y)
            {
                std::swap(start.y, end.y);
            }
            else if (start.y == end.y)
            {
                if (start.x > end.x)
                    std::swap(start.x, end.x);
            }
        }

        bool IsInside(int64_t x, int64_t y)
        {
            RowColSelection selection(*this);   // normalizes if necessary

            if (y < selection.start.y || y > selection.end.y)
                return false;

            if (selection.start.y == selection.end.y && y == selection.start.y)
                return x >= selection.start.x && x <= selection.end.x;

            if (y == selection.start.y)           // top line, anything after and including start.x
                return x >= selection.start.x;

            if (y == end.y)
                return x <= selection.end.x;       // last line, anything before end.x

            // otherwise it's an inclusive row
            return true;
        };

        Point start;
        Point end;

    };

#ifdef ENABLE_CLE
    void ShowEnvVars();
#endif

    std::wstring GetTextFromClipboard();
    bool CopyTextToClipboard(const std::wstring& text);

    std::wstring ExpandEnvVars(const std::wstring& s); // replaces any %var% with environment variables 
    typedef std::pair<std::wstring, std::wstring> tKeyVal;
    typedef std::list<tKeyVal> tKeyValList;
    tKeyValList GetEnvVars();


    class NativeConsole
    {
    public:
        NativeConsole();
        ~NativeConsole() { Shutdown(); }

        bool Init();
        bool Shutdown();

        bool GetInitted() const { return mbInitted; }

        // for console output or fallback
        void WriteOut(const std::wstring& text);
        void WriteOut(const std::string& text);

        // WriteOut onto stderr, so diagnostics survive a pipe or a '>' of the results. Stylized only when
        // stderr is a terminal.
        void WriteErr(const std::wstring& text);
        void WriteErr(const std::string& text);


        int64_t Width();
        int64_t Height();

        bool                            ConsoleHasFocus();
        bool                            Invalid() const { return mbScreenInvalid; }
        HANDLE                          InputHandle() const { return mhInput; }
        inline tConsoleBuffer& BackBuffer() { return mBackBuffer; }
        Rect                            Screen() const { return screenInfo; }
        bool                            ScreenChanged() const;

        void                            OnMouse(Point coord);
        void                            SetCursorVisible(bool bVisible = true);
        void                            SetCursorPosition(Point coord, bool bForce);

        // stderr follows, but only back on if it is a terminal: escape sequences don't belong in a captured
        // error log.
        void                            SetStylizedOut(bool bEnabled = true) { mbStylizedOut = bEnabled; mbStylizedErr = bEnabled && mbErrIsTTY; LOG::Progress::SetStyled(bEnabled); }
        bool                            GetStylizedOut() const { return mbStylizedOut; }

        void                            SetConsoleHasFocus(bool bHas = true) { mbConsoleHasFocus = bHas; }


        bool                            Update(bool bForce = false);   // returns true if anything like dimensions or focus have changed
        void                            ClearNativeConsole();

        bool                            Render();

        void                            Invalidate() { mbScreenInvalid = true; }
        void                            Flip();

        Point                           lastCursorPos;
        Point                           lastMousePos;


        ZFile::tZFileRAMBasePtr         GetPipedInput() const { return mPipedInput; }
        bool                            ReadPipe();

#ifdef _WIN64
        void                            SetEnableHotkeyHooks(bool bEnable = true);  // whether to hook copy/paste hotkeys while console has focus
#endif

    private:

        bool                            UpdateScreenInfo();

        // Full-screen, the display is repainted from a model that knows nothing about zout/zerr, so
        // their text is held until Shutdown() gives the screen back. Returns false if not full-screen.
        bool                            HoldOutput(const std::string& utf8, bool bErr);
        void                            WriteHeldOutput();
        void                            WriteRaw(const std::string& utf8);      // straight to the console, as Render() does

        struct HeldText
        {
            std::string text;
            bool        bErr = false;
        };
        std::vector<HeldText>           mHeldOutput;
        size_t                          mHeldBytes = 0;
        std::mutex                      mHeldMutex;

        bool                            mbInitted = false;
        bool                            mbScreenInvalid = true;
        bool                            mbCursorVisible = true;
        bool                            mbStylizedOut = true;
        bool                            mbStylizedErr = true;   // stderr is redirected independently of stdout, so it gets its own test
        bool                            mbErrIsTTY = true;      // detected once at construction; SetStylizedOut must not override it

        tConsoleBuffer                  mBackBuffer;
        tConsoleBuffer                  mDrawStateBuffer;

        int64_t                         frontBufferIndex = 0;
        Rect                            screenInfo;
        bool                            mbConsoleHasFocus = true;  // needs to be set from the windows loop

        bool                            mbAltScreen = false;
        void                            LeaveAltScreen();

        ZFile::tZFileRAMBasePtr         mPipedInput = nullptr;

#ifdef _WIN64

        HANDLE                          mhOriginalOutput = INVALID_HANDLE_VALUE;
        DWORD                           originalOutputMode = 0;
        DWORD                           originalInputMode = 0;
        UINT                            originalCodePage = 0;
        int                             originalStdoutMode = -1;

        bool                            mbHotkeyHooksEnabled    = false;    // desired state
        bool                            mbHotkeysHooked         = false;    // tracked state

        void                            UpdateHotkeyHooks();

#endif

        HANDLE mhInput = INVALID_HANDLE_VALUE;
        HANDLE mhOutput = INVALID_HANDLE_VALUE;
    };

    extern NativeConsole gConsole;


    int16_t ScreenW();
    int16_t ScreenH();

    extern std::wstring appPath;
    extern std::wstring appName;
    extern std::wstring appVersion;

#ifdef ENABLE_COMMAND_HISTORY
    const size_t    kCommandHistoryLimit = 25; 

    std::wstring HistoryPath();
    bool LoadHistory();
    bool SaveHistory();
    bool AddToHistory(const std::wstring& sCommandLine);     // removes if previously seen and appends to end

    typedef std::pair<int64_t, std::wstring> tTimeStampCommandPair;
    typedef std::list<tTimeStampCommandPair> tCommandHistory;
    extern tCommandHistory commandHistory;

    bool DeleteHistoryEntry(int64_t nIndex);                                                // 1 based, numbered the way --history lists them

    // The config files --config has run, kept apart from the command lines and saved in the same
    // file. --config_history lists them.
    extern tCommandHistory configHistory;
    bool AddToConfigHistory(const std::wstring& sConfigPath);   // a full path; removes if previously seen and appends to end
#endif

    // stdin and stdout are both a terminal, so a question can be seen and answered. False for a
    // redirected or piped run.
    bool IsInteractive();

    void WriteOut(const std::wstring& text);

    // The app's name followed by sArgs (a CLI_Parser command line), the way it would be typed at a
    // prompt: arguments are requoted for the parent shell. Fully qualified, an app outside the
    // current folder gets its whole path.
    std::wstring ComposeCommandLine(const std::wstring& sArgs, bool bFullyQualifiedPath = false);

    // Hands a command line back to the shell instead of running it, so it can be reviewed and
    // edited before being run. On Windows the text is synthesized as keystrokes and lands in the
    // shell's input line; there is no equivalent on Linux (TIOCSTI is off by default since 6.2 and
    // a child cannot write its parent's readline buffer), so there it is only echoed to stdout.
    bool OutputCommandToShell(const std::wstring& sCommandLine);

};  // namespace CLP

