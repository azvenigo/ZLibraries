#include "CLI_Common.h"
#include "CLI_Parser.h"
#include "LoggingHelpers.h"
#include "FormatHelpers.h"
#include "Table.h"
#include "StringHelpers.h"
#include <list>
#include <map>
#include <fstream>
#include <filesystem>
#include "CLI_WinElements.h"
#include "CLI_WinBase.h"
#include <string>


#ifdef _WIN64

    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)

    #include <fcntl.h>
    #include <io.h>
    #include <shellapi.h>
    #include <tlhelp32.h>

#pragma warning(disable: 4365) // for json.hpp : conversion from int to uint8_t
#pragma warning(disable: 4623) // for json.hpp : default constructor was implicitly defined as deleted

#else

    #ifndef ZCLI_STREAM_ONLY
        #include <sys/ioctl.h>
        #include <pwd.h>
        #include <termios.h>
        #include <csignal>
        #include <unistd.h>
        static termios g_original_termios;

        // Fatal signals (a crash, Ctrl-C, kill) skip NativeConsole::Shutdown(), which would
        // leave the terminal in mouse-reporting, alt-screen, no-echo mode. This handler
        // undoes that using only async-signal-safe calls, then lets the signal proceed.
        static const int kFatalSignals[] = { SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGINT, SIGTERM, SIGHUP };
        static const size_t kNumFatalSignals = sizeof(kFatalSignals) / sizeof(kFatalSignals[0]);
        static struct sigaction g_previous_actions[kNumFatalSignals];

        static void WriteStr(const char* s)
        {
            (void)write(STDOUT_FILENO, s, strlen(s));
        }

        static void FatalSignalHandler(int sig)
        {
            WriteStr("\x1b[?1006l\x1b[?1002l\x1b[?1000l\x1b[?1049l\x1b[0m\x1b[?25h");
            tcsetattr(STDIN_FILENO, TCSANOW, &g_original_termios);

            if (sig != SIGINT && sig != SIGTERM && sig != SIGHUP)
            {
                // The runtime's own error text went to the alt screen we just left
                const char* name = "unknown";
                switch (sig)
                {
                case SIGABRT: name = "SIGABRT"; break;
                case SIGSEGV: name = "SIGSEGV"; break;
                case SIGBUS:  name = "SIGBUS";  break;
                case SIGFPE:  name = "SIGFPE";  break;
                case SIGILL:  name = "SIGILL";  break;
                }
                WriteStr("\nTerminated by fatal signal ");
                WriteStr(name);
                WriteStr("\n");
            }

            // SA_RESETHAND restored the default action; re-raise so the exit status and core dump are normal
            raise(sig);
        }

        static void InstallFatalSignalHandlers()
        {
            struct sigaction sa = {};
            sa.sa_handler = FatalSignalHandler;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = SA_RESETHAND | SA_NODEFER;
            for (size_t i = 0; i < kNumFatalSignals; i++)
                sigaction(kFatalSignals[i], &sa, &g_previous_actions[i]);
        }

        static void RemoveFatalSignalHandlers()
        {
            for (size_t i = 0; i < kNumFatalSignals; i++)
                sigaction(kFatalSignals[i], &g_previous_actions[i], nullptr);
        }
    #endif

    #include <unistd.h>
    #include <limits.h>
    #include <locale>
    #include <cstdio>   // popen/pclose
    #ifdef __APPLE__
        #include <crt_externs.h>
        #define environ (*_NSGetEnviron())
        #include <mach-o/dyld.h>
    #endif

#endif

#include "json.hpp"

#ifdef ENABLE_TALLY
    #include "ZTally.h"
#endif


using namespace std;
using json = nlohmann::json;

#ifndef _WIN64
// Modifier key state written by the Linux input parser, read by GetKeyState()
bool g_linux_ctrl_held    = false;
bool g_linux_shift_held   = false;
bool g_linux_alt_held     = false;
bool g_linux_lbutton_held = false;

SHORT GetKeyState(int vk)
{
    switch (vk)
    {
    case VK_CONTROL: return g_linux_ctrl_held    ? (SHORT)0x8000 : 0;
    case VK_SHIFT:   return g_linux_shift_held   ? (SHORT)0x8000 : 0;
    case VK_MENU:    return g_linux_alt_held      ? (SHORT)0x8000 : 0;
    case VK_LBUTTON: return g_linux_lbutton_held  ? (SHORT)0x8000 : 0;
    }
    return 0;
}

bool ParseSGRMouse(const uint8_t* buf, size_t n, size_t& consumed, MOUSE_EVENT_RECORD& out)
{
    size_t i = 0;
    int btn = 0, x = 0, y = 0;

    while (i < n && buf[i] >= '0' && buf[i] <= '9') btn = btn * 10 + (buf[i++] - '0');
    if (i >= n || buf[i] != ';') return false;
    i++;
    while (i < n && buf[i] >= '0' && buf[i] <= '9') x = x * 10 + (buf[i++] - '0');
    if (i >= n || buf[i] != ';') return false;
    i++;
    while (i < n && buf[i] >= '0' && buf[i] <= '9') y = y * 10 + (buf[i++] - '0');
    if (i >= n || (buf[i] != 'M' && buf[i] != 'm')) return false;

    bool release = (buf[i] == 'm');
    consumed = i + 1;

    out.dwMousePosition.X = (SHORT)(x - 1);
    out.dwMousePosition.Y = (SHORT)(y - 1);
    out.dwControlKeyState = 0;
    out.dwButtonState     = 0;
    out.dwEventFlags      = 0;

    int  button = btn & 3;
    bool motion = (btn & 32) != 0;
    bool scroll = (btn & 64) != 0;

    if (scroll)
    {
        out.dwEventFlags  = MOUSE_WHEELED;
        int16_t delta = (button == 0) ? 120 : -120;
        out.dwButtonState = (DWORD)((uint16_t)delta << 16);
        return true;
    }

    if (motion) out.dwEventFlags = MOUSE_MOVED;

    if (!release)
    {
        if (button == 0) out.dwButtonState = FROM_LEFT_1ST_BUTTON_PRESSED;
        if (button == 2) out.dwButtonState = RIGHTMOST_BUTTON_PRESSED;
    }

    g_linux_lbutton_held = (button == 0 && !release);
    return true;
}

size_t ParseLinuxBytes(const uint8_t* buf, size_t n, LinuxEvent& ev)
{
    ev = {};
    if (n == 0) return 0;

    g_linux_ctrl_held  = false;
    g_linux_shift_held = false;
    g_linux_alt_held   = false;

    if (buf[0] != 0x1b)
    {
        if (buf[0] == 0x7f || buf[0] == 0x08)
        {
            ev = { LinuxEvent::Key, VK_BACK, L'\b' };
            return 1;
        }
        if (buf[0] == '\r' || buf[0] == '\n')
        {
            ev = { LinuxEvent::Key, VK_RETURN, L'\r' };
            return 1;
        }
        if (buf[0] == '\t')
        {
            ev = { LinuxEvent::Key, VK_TAB, L'\t' };
            return 1;
        }
        if (buf[0] >= 1 && buf[0] <= 26)
        {
            g_linux_ctrl_held = true;
            wchar_t letter = (wchar_t)(L'A' + buf[0] - 1);
            ev = { LinuxEvent::Key, (int)letter, letter };
            return 1;
        }
        size_t seqLen = 1;
        uint8_t c = buf[0];
        if      ((c & 0xE0) == 0xC0) seqLen = 2;
        else if ((c & 0xF0) == 0xE0) seqLen = 3;
        else if ((c & 0xF8) == 0xF0) seqLen = 4;
        if (seqLen > n) return 0;

        uint32_t cp = 0;
        if      (seqLen == 1) cp = buf[0];
        else if (seqLen == 2) { cp = buf[0] & 0x1F; cp = (cp << 6) | (buf[1] & 0x3F); }
        else if (seqLen == 3) { cp = buf[0] & 0x0F; cp = (cp << 6) | (buf[1] & 0x3F); cp = (cp << 6) | (buf[2] & 0x3F); }
        else                  { cp = buf[0] & 0x07; cp = (cp << 6) | (buf[1] & 0x3F); cp = (cp << 6) | (buf[2] & 0x3F); cp = (cp << 6) | (buf[3] & 0x3F); }

        // For ASCII letters, set VK code (always uppercase, matching Windows convention).
        // Infer shift from uppercase so callers can use GetKeyState(VK_SHIFT).
        int kc = 0;
        if (cp >= 'a' && cp <= 'z')      kc = (int)(cp - 32);
        else if (cp >= 'A' && cp <= 'Z') { kc = (int)cp; g_linux_shift_held = true; }
        else if (cp >= '0' && cp <= '9') kc = (int)cp;

        ev = { LinuxEvent::Key, kc, (wchar_t)cp };
        return seqLen;
    }

    if (n < 2) return 0;    // lone ESC — wait for more

    if (buf[1] == 'O' && n >= 3)
    {
        static const int ss3map[] = { VK_F1, VK_F2, VK_F3, VK_F4 };
        if (buf[2] >= 'P' && buf[2] <= 'S')
        {
            ev = { LinuxEvent::Key, ss3map[buf[2] - 'P'], 0 };
            return 3;
        }
    }

    if (buf[1] != '[')
    {
        g_linux_alt_held = true;
        ev = { LinuxEvent::Key, 0, (wchar_t)buf[1] };
        return 2;
    }

    if (n < 3) return 0;

    if (buf[2] == '<')
    {
        size_t mouseConsumed = 0;
        MOUSE_EVENT_RECORD mouseEv = {};
        if (!ParseSGRMouse(buf + 3, n - 3, mouseConsumed, mouseEv))
            return 0;
        ev = { LinuxEvent::Mouse, 0, 0, mouseEv };
        return 3 + mouseConsumed;
    }

    size_t i = 2;
    int    p1 = 0, p2 = 0;
    bool   hasP2 = false;

    while (i < n && buf[i] >= '0' && buf[i] <= '9') p1 = p1 * 10 + (buf[i++] - '0');
    if (i >= n) return 0;
    if (buf[i] == ';')
    {
        i++;
        hasP2 = true;
        while (i < n && buf[i] >= '0' && buf[i] <= '9') p2 = p2 * 10 + (buf[i++] - '0');
    }
    if (i >= n) return 0;

    char term = (char)buf[i];
    size_t consumed = i + 1;
    ev.type = LinuxEvent::Key;

    if (hasP2 && p2 >= 2)
    {
        int m = p2 - 1;
        g_linux_shift_held = (m & 1) != 0;
        g_linux_alt_held   = (m & 2) != 0;
        g_linux_ctrl_held  = (m & 4) != 0;
    }

    switch (term)
    {
    case 'A': ev.keycode = VK_UP;    break;
    case 'B': ev.keycode = VK_DOWN;  break;
    case 'C': ev.keycode = VK_RIGHT; break;
    case 'D': ev.keycode = VK_LEFT;  break;
    case 'H': ev.keycode = VK_HOME;  break;
    case 'F': ev.keycode = VK_END;   break;
    case 'Z': ev.keycode = VK_TAB; g_linux_shift_held = true; break;
    case '~':
    {
        static const int tilde[] = {
            0, VK_HOME, VK_INSERT, VK_DELETE, VK_END, VK_PRIOR, VK_NEXT,
            0,0,0,0,
            VK_F1, VK_F2, VK_F3, VK_F4, VK_F5,
            0,
            VK_F6, VK_F7, VK_F8, VK_F9, VK_F10,
            0,
            VK_F11, VK_F12
        };
        ev.keycode = (p1 >= 1 && p1 <= 24) ? tilde[p1] : 0;
        if (!ev.keycode) ev.type = LinuxEvent::None;
        break;
    }
    default: ev.type = LinuxEvent::None; break;
    }

    return consumed;
}
#endif // !_WIN64

namespace CLP
{

    wstring appPath;
    wstring appName;
    wstring appVersion;
    bool show_expert_parameters = false;
    bool block_history_save = false;    // for automation tasks, don't need history saved
    bool update_check = true;
    bool cle_tooltip = true;


    NativeConsole gConsole;

#ifdef _WIN64
    tWStringList GetWideArgs()
    {
        int argc;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        tWStringList args;
        for (int i = 0; i < argc; i++)
            args.push_back(argv[i]);

        LocalFree(argv);
        return args;
    }
#else
    tWStringList GetWideArgs()
    {
        tWStringList args;
#ifdef __APPLE__
        for (int i = 0; i < *_NSGetArgc(); i++)
        {
            if (const char* pArg = (*_NSGetArgv())[i]; pArg && *pArg)
                args.push_back(SH::s2w(std::string(pArg)));
        }
        return args;
#else
        string cmdline;
        // Fallback to reading from /proc/self/cmdline
        std::ifstream cmdFile("/proc/self/cmdline");
        std::string content((std::istreambuf_iterator<char>(cmdFile)), std::istreambuf_iterator<char>());
        cmdline = content;

        std::istringstream iss(cmdline);
        std::string token;
        while (std::getline(iss, token, '\0'))
        {
            if (!token.empty())
                args.push_back(SH::s2w(token));
        }
        return args;
#endif
    }
#endif

    NativeConsole::NativeConsole()
    {
        LOG::SetWriteOutFn([](const std::wstring& text) { gConsole.WriteOut(text); });
        LOG::SetWriteErrFn([](const std::wstring& text) { gConsole.WriteErr(text); });

#ifndef ZCLI_STREAM_ONLY
        lastCursorPos = { -1, -1 };

#ifdef _WIN64
        mbStylizedOut = _isatty(_fileno(stdout)) != 0; // if output is redirected turn off stylized out
        mbErrIsTTY = _isatty(_fileno(stderr)) != 0;   // ...and stderr can be redirected on its own
        mbStylizedErr = mbErrIsTTY;

        if (mbStylizedOut)
        {
            mhOutput = GetStdHandle(STD_OUTPUT_HANDLE);
            mhOriginalOutput = mhOutput;
            DWORD mode = 0;
            GetConsoleMode(mhOutput, &mode);
            mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
            SetConsoleMode(mhOutput, mode);
        }

        // VT processing is a property of the handle: without this, colored error text arrives as literal
        // escapes whenever stdout is redirected and stderr is still the console.
        if (mbStylizedErr)
        {
            HANDLE hErr = GetStdHandle(STD_ERROR_HANDLE);
            DWORD errMode = 0;
            if (GetConsoleMode(hErr, &errMode))
                SetConsoleMode(hErr, errMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }

        SetConsoleOutputCP(CP_UTF8);
#else
        mbStylizedOut = isatty(fileno(stdout));
        mbErrIsTTY = isatty(fileno(stderr));
        mbStylizedErr = mbErrIsTTY;
        setlocale(LC_ALL, "en_US.UTF-8");
#endif // _WIN64
#endif // !ZCLI_STREAM_ONLY
    }

    void NativeConsole::WriteOut(const std::wstring& text)
    {
        if (!mbStylizedOut)
        {
            std::wstring safeText(text);
            SH::ToAsciiSafe(safeText);
            WriteOut(SH::w2s(safeText));
        }
        else
            WriteOut(SH::w2s(text));
    }


    void NativeConsole::WriteErr(const std::wstring& text)
    {
        std::wstring safeText(text);
        if (!mbStylizedErr)
            SH::ToAsciiSafe(safeText);

        WriteErr(SH::w2s(safeText));
    }

    void WriteOut(const std::wstring& text)
    {
        gConsole.WriteOut(text);
    };

#ifdef ZCLI_STREAM_ONLY
    int16_t ScreenW() { return 120; }
    int16_t ScreenH() { return 30; }

    bool NativeConsole::Shutdown()
    {
        return true;
    }

    bool NativeConsole::Init()
    {
        return true;
    }

    // The stream backend preserves ANSI escapes for the output receiver.

    void NativeConsole::WriteOut(const std::string& utf8)
    {
        // Flush on each write so redirected or fully buffered output is delivered promptly.
        cout << utf8 << std::flush;
    }

    void NativeConsole::WriteErr(const std::string& utf8)
    {
        // cerr is tied to cout, so the order against WriteOut holds; flush for the same reason as above.
        cerr << utf8 << std::flush;
    }

    std::wstring ExpandEnvVars(const std::wstring& s) { return s; }
    bool IsInteractive() { return false; }

#else // !ZCLI_STREAM_ONLY

#ifdef _WIN64
    std::wstring GetExecutablePath()
    {
        std::wstring result;
        DWORD size = MAX_PATH;

        while (true)
        {
            result.resize(size);
            DWORD len = GetModuleFileNameW(nullptr, result.data(), size);
            if (len < size)
            {
                result.resize(len);
                return result;
            }
            size *= 2;
        }
    }

#else // !_WIN64

    std::wstring GetExecutablePath()
    {
        char buffer[PATH_MAX];
#ifdef __APPLE__
        uint32_t nSize = sizeof(buffer);
        char resolved[PATH_MAX];
        if (_NSGetExecutablePath(buffer, &nSize) != 0 || !realpath(buffer, resolved))
            return {};
        return SH::s2w(std::string(resolved));
#else
        ssize_t len = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
        if (len == -1)
            return {};

        buffer[len] = '\0';
        return SH::s2w(std::string(buffer));
#endif
    }
#endif // !_WIN64




    // Styles

    ZAttrib kAttribFolderListBG(MAKE_BG(0xff000044));

    ZAttrib kAttribListBoxBG(MAKE_BG(ORANGE));
    ZAttrib kAttribListBoxEntry(WHITE);
    ZAttrib kAttribListBoxSelectedEntry(BLACK | MAKE_BG(YELLOW));
    ZAttrib kAttribListBoxBorder(WHITE | MAKE_BG(ORANGE));

    ZAttrib kAttribParamListBG(MAKE_BG(0xff4444aa));
    ZAttrib kAttribTopInfoBG(BLACK | MAKE_BG(0xFF333399));

    ZAttrib kAttribHelpBG(0xFF444444FF00ff00);

    ZAttrib kAttribDialogBorder(0xFF222222FFffffff);

    ZAttrib kAttribScrollbarBG(BLACK | MAKE_BG(GOLD));
    ZAttrib kAttribScrollbarThumb(WHITE | MAKE_BG(GOLD));


    void UpdateAttributesFromConsoleScheme()
    {
        const ColorScheme& s = Style::current_color_scheme;

        // A role the scheme leaves unset (all of "mono"'s accents) draws uncolored text fine, but
        // the editor's windows and frames still need a color, so those fall back to grays. A frame
        // with no color would also trip WinBase's caption asserts.
        auto fgOf = [](const ZAttrib& role, uint32_t fallback) { return role.a ? role.FG() : fallback; };
        auto bgOf = [](const ZAttrib& role, uint32_t fallback) { return role.ba ? role.BG() : fallback; };
        uint32_t textFG         = fgOf(s.defaultText, 0xFFC0C0C0);
        uint32_t borderFG       = fgOf(s.border, 0xFF707070);
        uint32_t sectionFG      = fgOf(s.section, 0xFFE0E0E0);
        uint32_t panelBG        = bgOf(s.panelBG, 0xFF141414);
        uint32_t highlightFG    = fgOf(s.highlight, 0xFF000000);
        uint32_t highlightBG    = bgOf(s.highlightBG, 0xFFC0C0C0);

        // Dialog border: border color as BG, default text as FG, both dimmed
        kAttribDialogBorder.SetFG(textFG);
        kAttribDialogBorder.SetBG(borderFG);            // border's FG becomes the BG block color
        kAttribDialogBorder.AdjustBrightness(1.0f, 0.15f);


        kAttribParamListBG = s.panelBG;
        kAttribParamListBG.SetBG(panelBG);
        kAttribParamListBG.AdjustBrightness(0.0f, 1.8f);  // brighten ~80% from panelBG

        kAttribTopInfoBG = s.panelBG;
        kAttribTopInfoBG.SetBG(panelBG);
        kAttribTopInfoBG.AdjustBrightness(1.0f, 0.4f);

        // Scrollbar: border color tinted, two brightness levels
        kAttribScrollbarBG.SetFG(borderFG);
        kAttribScrollbarBG.SetBG(borderFG);
        kAttribScrollbarBG.AdjustBrightness(0.3f, 0.2f);

        kAttribScrollbarThumb.SetFG(textFG);
        kAttribScrollbarThumb.SetBG(borderFG);
        kAttribScrollbarThumb.AdjustBrightness(1.0f, 0.5f);

        // Listbox
        kAttribListBoxBG.SetBG(panelBG);
        kAttribListBoxEntry.SetFG(textFG);
        kAttribListBoxEntry.SetBG(panelBG);
        kAttribListBoxSelectedEntry.SetFG(highlightFG);
        kAttribListBoxSelectedEntry.SetBG(highlightBG);

        kAttribListBoxBorder.SetFG(panelBG);
        kAttribListBoxBorder.SetBG(sectionFG);

        kAttribFolderListBG.SetBG(panelBG);
        kAttribFolderListBG.SetFG(sectionFG);
        kAttribFolderListBG.AdjustBrightness(1.5f, 0.5f);
    }



    void NativeConsole::OnMouse(Point coord)
    {
        lastMousePos = coord;
    }

    void NativeConsole::SetCursorVisible(bool bVisible)
    {
        if (mbCursorVisible != bVisible)
            mbScreenInvalid = true;
        mbCursorVisible = bVisible;
    }

    void NativeConsole::SetCursorPosition(Point coord, bool bForce)
    {
        if (!mbStylizedOut)
            return;

        wstring out;
        if (bForce || coord.x != lastCursorPos.x || coord.y != lastCursorPos.y)
        {
            out = L"\x1b[" + to_wstring(coord.x + 1) + L"G\x1b[" + to_wstring(coord.y + 1) + L"d";
            lastCursorPos = coord;
        }

        if (mbCursorVisible)
            out += L"\x1b[?25h\x1b[1 q";
        else
            out += L"\x1b[?25l";

    #ifdef _WIN64
            DWORD written;
            WriteConsole(mhOutput, out.c_str(), (DWORD)out.length(), &written, NULL);
    #else // !_WIN64
            {
                std::string utf8 = SH::w2s(out);
                (void)write(STDOUT_FILENO, utf8.data(), utf8.size());
            }
    #endif // !_WIN64
    }

#ifdef _WIN64

    bool NativeConsole::ConsoleHasFocus()
    {
        return mbConsoleHasFocus;
    }

#else // !_WIN64

    bool NativeConsole::ConsoleHasFocus()
    {
        // No reliable cross-platform focus detection for terminals; assume focused.
        return true;
    }
#endif








#ifdef _WIN64
    void NativeConsole::SetEnableHotkeyHooks(bool bEnable)
    {
        mbHotkeyHooksEnabled = bEnable;
        UpdateHotkeyHooks();
    }

    void NativeConsole::UpdateHotkeyHooks()
    {
        if (ConsoleHasFocus())
        {
            if (mbHotkeyHooksEnabled && !mbHotkeysHooked)
            {
                if (!RegisterHotKey(nullptr, CTRL_V_HOTKEY, MOD_CONTROL, _T('V')))
                {
                    zerr << L"Error registering hotkey:" << GetLastError() << L"\n";
                    return;
                }

                if (!RegisterHotKey(nullptr, SHIFT_INSERT_HOTKEY, MOD_SHIFT, VK_INSERT))
                {
                    zerr << L"Error registering hotkey:" << GetLastError() << L"\n";
                    return;
                }

                mbHotkeysHooked = true;
            }

            if (!mbHotkeyHooksEnabled && mbHotkeysHooked)
            {
                UnregisterHotKey(nullptr, CTRL_V_HOTKEY);
                UnregisterHotKey(nullptr, SHIFT_INSERT_HOTKEY);

                mbHotkeysHooked = false;
            }
        }
        else
        {
            // If console doesn't have focus, release any hotkey hooks
            if (mbHotkeysHooked)
            {
                UnregisterHotKey(nullptr, CTRL_V_HOTKEY);
                UnregisterHotKey(nullptr, SHIFT_INSERT_HOTKEY);

                mbHotkeysHooked = false;
            }
        }
    }

#endif


    // Dimensions to assume when stdout is not a console. A redirected handle has no size to report, and a
    // zero Width() breaks every caller that divides it up. These match the fallbacks of the non-CLE
    // ScreenW()/ScreenH().
    static const int16_t kFallbackScreenW = 120;
    static const int16_t kFallbackScreenH = 30;


    bool NativeConsole::ScreenChanged() const
    {
        if (!mbStylizedOut)
            return false;

#ifdef _WIN64
        CONSOLE_SCREEN_BUFFER_INFO newScreenInfo;
        if (!GetConsoleScreenBufferInfo(mhOutput, &newScreenInfo))
        {
            // Debug level, not stderr: this fires on every call once the handle stops being a console, and
            // a raw wcerr would both flood the stream and fix its orientation to wide, silently discarding
            // the narrow writes of LOG's default sink.
            OUT_DEBUG(L"ScreenChanged: failed to get console info.\n");
            return false;
        }
        return newScreenInfo.dwSize.X != screenInfo.w() || newScreenInfo.dwSize.Y != screenInfo.h();
#else // !_WIN64
        struct winsize w;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == -1)
            return false;
        return w.ws_col != screenInfo.w() || w.ws_row != screenInfo.h();
#endif // !_WIN64
    }

    bool NativeConsole::UpdateScreenInfo()
    {
        // A handle that isn't a console can't be queried, and a zero Width() breaks the word wrap in Table,
        // so take the fallback dimensions.
        if (!mbStylizedOut)
        {
            if (screenInfo.w() == kFallbackScreenW && screenInfo.h() == kFallbackScreenH)
                return false;

            screenInfo.l = 0;
            screenInfo.t = 0;
            screenInfo.r = kFallbackScreenW;
            screenInfo.b = kFallbackScreenH;
        }
        else
        {
#ifdef _WIN64
            HANDLE hOutput = GetStdHandle(STD_OUTPUT_HANDLE);
            if (hOutput == INVALID_HANDLE_VALUE)
                return false;

            CONSOLE_SCREEN_BUFFER_INFO si;
            if (!GetConsoleScreenBufferInfo(hOutput, &si))
            {
                // Debug level rather than a raw wcerr, for the same reasons as in ScreenChanged()
                OUT_DEBUG(L"UpdateScreenInfo: failed to get console info.\n");
                return false;
            }

            if (si.dwSize.X == screenInfo.w() && si.dwSize.Y == screenInfo.h())
                return false;

            screenInfo.l = si.srWindow.Left;
            screenInfo.t = si.srWindow.Top;
            screenInfo.r = screenInfo.l + si.dwSize.X;
            screenInfo.b = screenInfo.t + si.dwSize.Y;
#else // !_WIN64
            struct winsize w;
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == -1)
                return false;

            if (w.ws_col == screenInfo.w() && w.ws_row == screenInfo.h())
                return false;

            screenInfo.l = 0;
            screenInfo.t = 0;
            screenInfo.r = w.ws_col;
            screenInfo.b = w.ws_row;
#endif // !_WIN64
        }

        mBackBuffer.clear();
        mDrawStateBuffer.clear();
        size_t screenchars = (size_t)(screenInfo.w() * screenInfo.h());
        mBackBuffer.resize(screenchars);
        mDrawStateBuffer.resize(screenchars);

        return true;
    }

    bool NativeConsole::Update(bool bForce)
    {
        if (!mbInitted)
            return false;

#ifdef _WIN64
        UpdateHotkeyHooks();
#endif

        if (UpdateScreenInfo() || bForce)
        {
            ClearNativeConsole();

            return true;
        }

        return false;
    }

    void NativeConsole::ClearNativeConsole()
    {
#ifdef _WIN64
        DWORD written;
        COORD origin = { 0, 0 };
        size_t screenchars = (size_t)(screenInfo.w() * screenInfo.h());
        FillConsoleOutputCharacter(mhOutput, _T(' '), (DWORD)screenchars, origin, &written);
        FillConsoleOutputAttribute(mhOutput, 0x07, (DWORD)screenchars, origin, &written);
#else // !_WIN64
        // Move to top-left, clear entire screen, reset attributes
        const char* seq = "\x1b[H\x1b[2J\x1b[0m";
        (void)write(STDOUT_FILENO, seq, strlen(seq));
#endif // !_WIN64
        mbScreenInvalid = true;
    }


    bool NativeConsole::Init()
    {
        if (mbInitted)
            return true;

#ifdef _WIN64
        if (mbStylizedOut)
        {
            UpdateAttributesFromConsoleScheme();

            mhOutput = CreateFile(_T("CONOUT$"), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            CONSOLE_SCREEN_BUFFER_INFO si;
            if (!GetConsoleScreenBufferInfo(mhOutput, &si))
            {
                zerr << L"Failed to get console info.\n";
                return false;
            }

            // enable color output on windows
            GetConsoleMode(mhOutput, &originalOutputMode);
            DWORD mode = originalOutputMode;
            mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;

            SetConsoleMode(mhOutput, mode);
        }

        // Read any piped input before making any changes to the std input handle
        ReadPipe();     

        mhInput = GetStdHandle(STD_INPUT_HANDLE);


        // Set console mode to allow reading mouse and key events
        DWORD input_mode = 0;
        if (!GetConsoleMode(mhInput, &originalInputMode))
        {
            // Piped input: reopen for interactive input
            CloseHandle(mhInput);
            mhInput = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);

            if (mhInput == INVALID_HANDLE_VALUE)
            {
                zerr << L"Failed to get console mode.\n";
                return false;
            }

            SetStdHandle(STD_INPUT_HANDLE, mhInput);
            if (!GetConsoleMode(mhInput, &input_mode))
            {
                zerr << L"Failed to get console mode after creating new stdin\n";
                return false;
            }
        }
        input_mode = originalInputMode | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS | ENABLE_WINDOW_INPUT;
        input_mode &= ~(ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE);
        if (!SetConsoleMode(mhInput, input_mode))
        {
            zerr << L"Failed to set console mode.\n";
            return false;
        }

        originalCodePage = GetConsoleOutputCP();

        SetConsoleOutputCP(CP_UTF8);

#else // !_WIN64

        // Save original terminal input settings
        if (tcgetattr(STDIN_FILENO, &g_original_termios) == -1)
            return false;

        termios raw = g_original_termios;

        // Disable canonical mode and echo. ISIG stays on so Ctrl-C still generates a signal; handling it as
        // a raw keypress would need its own signal and cleanup handling.
        raw.c_lflag &= ~(ECHO | ICANON);

        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;

        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1)
            return false;

        setlocale(LC_ALL, "en_US.UTF-8");

        // Enable xterm mouse: click + button-motion + SGR extended format
        const char* mouseEnable = "\x1b[?1000h\x1b[?1002h\x1b[?1006h";
        (void)write(STDOUT_FILENO, mouseEnable, strlen(mouseEnable));

        InstallFatalSignalHandlers();
#endif // !_WIN64

        // The alternate screen leaves the original contents alone, and terminals don't reflow it when
        // the window is resized the way they do the main one. Last, so a failure above doesn't strand us in it.
        if (mbStylizedOut)
        {
            cout << std::flush;
            wcout << std::flush;
            WriteRaw("\x1b[?1049h");
            mbAltScreen = true;
        }

        screenInfo = { 0,0,0,0 };
        UpdateScreenInfo();

        mbScreenInvalid = true;
        mbInitted = true;

        // The screen is ours now; the progress footer would paint over it.
        LOG::Progress::SetFullScreen(true);

        return true;
    }

    void NativeConsole::LeaveAltScreen()
    {
        if (!mbAltScreen)
            return;

        WriteRaw("\x1b[?1049l");     // brings back the original contents and cursor
        mbAltScreen = false;
    }

    bool NativeConsole::Shutdown()
    {
        if (!mbInitted)
            return true;
       
#ifdef _WIN64
        mbHotkeyHooksEnabled = false;
        UpdateHotkeyHooks();

        LeaveAltScreen();

        // Restore input console mode
        SetConsoleMode(mhInput, originalInputMode);
        CloseHandle(mhInput); 

        CloseHandle(mhOutput);
        SetStdHandle(STD_OUTPUT_HANDLE, mhOriginalOutput);
        mhOutput = mhOriginalOutput;    // the handle WriteRaw used until now is closed
#else // !_WIN64
        RemoveFatalSignalHandlers();

        // Disable mouse tracking before restoring terminal
        const char* mouseDisable = "\x1b[?1006l\x1b[?1002l\x1b[?1000l";
        (void)write(STDOUT_FILENO, mouseDisable, strlen(mouseDisable));

        LeaveAltScreen();

        tcsetattr(STDIN_FILENO, TCSANOW, &g_original_termios);
#endif // !_WIN64

        if (mbStylizedOut)
            wcout << L"\x1b[5 q\x1b[?25h"  ANSI_WHITE << ANSI_BG_BLACK << ANSI_RESET << std::flush;    // show cursor, reset colors

        {
            std::lock_guard<std::mutex> lock(mHeldMutex);
            mbInitted = false;
        }
        WriteHeldOutput();
        LOG::Progress::SetFullScreen(false);
        return true;
    }

    // Reads stdin to EOF into pDest. Returns false if a write failed, since truncated input would look
    // valid.
    static bool DrainStdinInto(const ZFile::tZFilePtr& pDest)
    {
        char tmp[4096];
        int64_t bytesWritten = 0;

        while (std::cin.read(tmp, sizeof(tmp)) || std::cin.gcount() > 0)
        {
            const std::error_code ec = pDest->Write((uint8_t*)&tmp[0], (int64_t)std::cin.gcount(), bytesWritten);
            if (ec)
            {
                OUT_ERR(L"Failed buffering piped input: " << SH::s2w(ec.message()) << L"\n");
                return false;
            }
        }

        return true;
    }

    bool NativeConsole::ReadPipe()
    {
        ASSERT(!mbInitted);

#ifdef _WIN64
        if (_isatty(_fileno(stdin)))
            return false;

        HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
        DWORD type = GetFileType(h);

        if (type == FILE_TYPE_PIPE)
        {
            DWORD bytesAvail = 0;
            int waits = 10;
            int waitMS = 10;
            while (waits-- > 0)
            {
                if (PeekNamedPipe(h, nullptr, 0, nullptr, &bytesAvail, nullptr) && bytesAvail > 0)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(waitMS));
            }
            if (bytesAvail == 0)
                return false;

            mPipedInput.reset(new ZFile::ZFileRAM);
            if (!DrainStdinInto(mPipedInput))
                return false;
        }
        else if (type == FILE_TYPE_DISK || type == FILE_TYPE_CHAR)
        {
            mPipedInput.reset(new ZFile::ZFileRAM);
            if (!DrainStdinInto(mPipedInput))
                return false;
        }
        else
        {
            return false;
        }

        return true;

#else // !_WIN64
        // On Linux, check if stdin is a terminal; if not, read it as piped input
        if (isatty(STDIN_FILENO))
            return false;

        mPipedInput.reset(new ZFile::ZFileRAM);
        if (!DrainStdinInto(mPipedInput))
            return false;

        return mPipedInput->GetFileSize() > 0;
#endif // !_WIN64
    }

    bool IsInteractive()
    {
#ifdef _WIN64
        return _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
        return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
#endif
    }

    // The shell a handed-off line is typed into.  Windows PowerShell passes arguments to a
    // program differently from the newer one.
    enum class Shell { kCmd, kWindowsPowerShell, kPowerShell, kPosix };

    static bool IsPowerShell(Shell shell) { return shell == Shell::kWindowsPowerShell || shell == Shell::kPowerShell; }

#ifdef _WIN64
    static Shell ParentShell()
    {
        HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (hSnapshot == INVALID_HANDLE_VALUE)
            return Shell::kCmd;

        std::map<DWORD, PROCESSENTRY32W> processes;
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        for (BOOL bMore = Process32FirstW(hSnapshot, &entry); bMore; bMore = Process32NextW(hSnapshot, &entry))
            processes[entry.th32ProcessID] = entry;
        CloseHandle(hSnapshot);

        auto self = processes.find(GetCurrentProcessId());
        if (self == processes.end())
            return Shell::kCmd;

        auto parent = processes.find(self->second.th32ParentProcessID);
        if (parent == processes.end())
            return Shell::kCmd;

        const wchar_t* name = parent->second.szExeFile;
        if (_wcsicmp(name, L"powershell.exe") == 0)
            return Shell::kWindowsPowerShell;
        if (_wcsicmp(name, L"pwsh.exe") == 0)
            return Shell::kPowerShell;

        return Shell::kCmd;
    }
#else
    static Shell ParentShell() { return Shell::kPosix; }
#endif

    static bool NeedsShellQuotes(const std::wstring& s, Shell shell)
    {
        const wchar_t* sSpecial = (shell == Shell::kPosix) ? L" \t\n&();'\"`$!~#*?<>|[]{}\\" : L" \t\n&()^;,='\"`$@{}[]!%+~#<>|";
        return s.empty() || s.find_first_of(sSpecial) != wstring::npos;
    }

    // What goes between double quotes for the C runtime to read back as s.  Backslashes ahead
    // of a quote are doubled, including any at the end when a closing quote will follow them.
    static std::wstring EscapeForCRT(const std::wstring& s, std::wstring_view sQuote, bool bQuoteFollows)
    {
        std::wstring sEscaped;
        size_t nBackslashes = 0;
        for (wchar_t c : s)
        {
            if (c == L'\"')
            {
                sEscaped.append(nBackslashes, L'\\');
                sEscaped += sQuote;
            }
            else
                sEscaped += c;

            nBackslashes = (c == L'\\') ? nBackslashes + 1 : 0;
        }

        if (bQuoteFollows)
            sEscaped.append(nBackslashes, L'\\');

        return sEscaped;
    }

    // s as the shell will pass it to a program, as one argument, quoted only if it has to be
    static std::wstring QuoteForShell(const std::wstring& s, Shell shell)
    {
        if (!NeedsShellQuotes(s, shell))
            return s;

        if (shell == Shell::kPosix)
            return L"'" + SH::replaceTokens(s, L"'", L"'\\''") + L"'";

        // cmd: "" reads as a quote and, unlike \", doesn't unbalance cmd's own quoting
        if (shell == Shell::kCmd)
            return L"\"" + EscapeForCRT(s, L"\"\"", true) + L"\"";

        // PowerShell: single quotes, so '$' stays as is.  Windows PowerShell doesn't escape what it
        // passes on, drops an empty argument, and adds double quotes around one with blanks.
        std::wstring sValue(s);
        if (shell == Shell::kWindowsPowerShell)
            sValue = s.empty() ? std::wstring(L"\"\"") : EscapeForCRT(s, L"\\\"", SH::ContainsWhitespace(s));

        return L"'" + SH::replaceTokens(sValue, L"'", L"''") + L"'";
    }

    // The program name or path as the shell will run it
    static std::wstring ProgramForShell(const std::wstring& sPath, Shell shell)
    {
        std::wstring sQuoted = QuoteForShell(sPath, shell);

        // PowerShell takes a quoted path as a string unless it's invoked with '&', which cmd rejects
        if (sQuoted != sPath && IsPowerShell(shell))
            sQuoted = L"& " + sQuoted;

        return sQuoted;
    }

    static std::wstring ArgumentForShell(const std::wstring& sArg, Shell shell)
    {
        // "-key:" stays outside the quotes, as it's typed.  PowerShell needs the whole argument quoted.
        size_t colon = sArg.find(L':');
        if ((shell == Shell::kCmd || shell == Shell::kPosix) && colon != wstring::npos && colon + 1 < sArg.length() && sArg[0] == L'-')
        {
            std::wstring sKey = sArg.substr(0, colon + 1);
            if (!NeedsShellQuotes(sKey, shell))
                return sKey + QuoteForShell(sArg.substr(colon + 1), shell);
        }

        return QuoteForShell(sArg, shell);
    }

    std::wstring ComposeCommandLine(const std::wstring& sArgs, bool bFullyQualifiedPath)
    {
        std::wstring sCommandLine;
        const Shell shell = ParentShell();
        
        if (bFullyQualifiedPath)
        {
            std::error_code ec;
            std::filesystem::path appFolder = std::filesystem::absolute(appPath, ec).lexically_normal();

            // If no appPath is provided, or if the appPath is already the current working folder, no need to output the fully qualified path name
            if (appPath.empty() || ec)
                sCommandLine = std::filesystem::path(appName).wstring();
            else if (std::filesystem::equivalent(appFolder, std::filesystem::current_path(), ec))
            {
                sCommandLine = std::filesystem::path(appName).wstring();
                if (IsPowerShell(shell))     // which doesn't look in the current folder
                    sCommandLine = L".\\" + sCommandLine;
                sCommandLine = ProgramForShell(sCommandLine, shell);
            }
            else
                sCommandLine = ProgramForShell((appFolder / std::filesystem::path(appName)).wstring(), shell);
        }
        else
        {
            sCommandLine = std::filesystem::path(appName).wstring();
        }

        // our quoting isn't the shell's, so each argument is requoted for it
        for (const auto& sArg : CLI_Parser::ToList(sArgs))
            sCommandLine += L" " + ArgumentForShell(sArg, shell);

        return sCommandLine;
    }

    bool OutputCommandToShell(const std::wstring& sCommandLine)
    {
#ifdef _WIN64
        HWND hwnd = GetConsoleWindow();
        if (!hwnd)
        {
            zout << L"Failed to get console window!\n";
            return false;
        }

        SetForegroundWindow(hwnd);
        Sleep(50);

        std::vector<INPUT> inputs;
        inputs.reserve(sCommandLine.size() * 2);

        for (wchar_t c : sCommandLine)
        {
            INPUT keyDown = {};
            keyDown.type = INPUT_KEYBOARD;
            keyDown.ki.wScan = c;
            keyDown.ki.dwFlags = KEYEVENTF_UNICODE;
            inputs.push_back(keyDown);

            INPUT keyUp = {};
            keyUp.type = INPUT_KEYBOARD;
            keyUp.ki.wScan = c;
            keyUp.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            inputs.push_back(keyUp);
        }

        SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
        return true;
#else // !_WIN64
        // Nothing can put text into the parent shell's input line, so echo it to stdout and let
        // the user take it from there.
        std::string utf8 = SH::w2s(sCommandLine) + "\n";
        (void)write(STDOUT_FILENO, utf8.data(), utf8.size());
        return true;
#endif // !_WIN64
    }

    void NativeConsole::WriteOut(const std::string& utf8)
    {
        if (!utf8.empty() && !HoldOutput(utf8, false))
            WriteRaw(utf8);
    }

    bool NativeConsole::HoldOutput(const std::string& utf8, bool bErr)
    {
        std::lock_guard<std::mutex> lock(mHeldMutex);   // zout is used from worker threads too
        if (!mbInitted)
            return false;

        const size_t kMaxHeldBytes = 1024 * 1024;       // something logging every frame can't grow without limit
        if (mHeldBytes + utf8.size() <= kMaxHeldBytes)
        {
            mHeldBytes += utf8.size();
            mHeldOutput.push_back({ utf8, bErr });
        }
        return true;
    }

    void NativeConsole::WriteHeldOutput()
    {
        std::vector<HeldText> held;
        {
            std::lock_guard<std::mutex> lock(mHeldMutex);
            held.swap(mHeldOutput);
            mHeldBytes = 0;
        }

        for (const auto& h : held)
        {
            if (h.bErr)
                WriteErr(h.text);
            else
                WriteOut(h.text);
        }
        cout << std::flush;
    }

    void NativeConsole::WriteRaw(const std::string& utf8)
    {
#ifdef _WIN64
        if (mbStylizedOut)
        {
            const char* ptr = utf8.data();
            size_t remaining = utf8.size();
            while (remaining > 0)
            {
                DWORD written = 0;
                if (!WriteFile(mhOutput, ptr, (DWORD)remaining, &written, NULL) || written == 0)
                    break;
                ptr += written;
                remaining -= written;
            }
        }
        else
        {
            cout << StripAnsiSequencesA(utf8);
        }
#else // !_WIN64
        (void)write(STDOUT_FILENO, utf8.data(), utf8.size());
#endif // !_WIN64
    }

    void NativeConsole::WriteErr(const std::string& utf8)
    {
        if (utf8.empty())
            return;

        if (HoldOutput(utf8, true))
            return;

        // Keep the color when stderr is a terminal; strip it only when it has been redirected,
        // so a captured error log doesn't fill up with escape sequences.
        cerr << (mbStylizedErr ? utf8 : StripAnsiSequencesA(utf8));
    }

    int64_t NativeConsole::Width()
    { 
        if (!mbInitted)
            UpdateScreenInfo();

        return screenInfo.r - screenInfo.l;
    }

    int64_t NativeConsole::Height()
    { 
        if (!mbInitted)
            UpdateScreenInfo();

        return screenInfo.b - screenInfo.t;
    }



    bool NativeConsole::Render()
    {
        if (!mbInitted)
            return false;

        std::string frame;           // the whole update, so a resize can't land partway through it

        // temp buffers, all UTF-8
        std::string utf8Run;         // accumulated UTF-8 characters for WriteFile
        std::string ansiBeforeRun;   // any ANSI sequences that must precede the utf8Run (cursor move + attributes)
        int lastY = -1, lastX = -1;  // last position written by utf8Run; used to detect contiguous runs
        ZAttrib currentAttrib;       // we track console attrib state here for grouping
        bool attribKnown = false;

        auto flushUTF8Run = [&]() -> bool
            {
                if (utf8Run.empty() && ansiBeforeRun.empty())
                    return true;

                std::string combined = ansiBeforeRun + utf8Run;
                ansiBeforeRun.clear();
                utf8Run.clear();
                lastY = -1;
                lastX = -1;

                frame += combined;
                return true;
            };

        auto sendCursorMoveAnsi = [&](int y, int x) -> void
            {
                // 1-based ANSI cursor positioning
                ansiBeforeRun += "\x1b[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H";
            };

        auto sendAttribAnsi = [&](const ZAttrib& a) -> void
            {
                // ZAttrib::ToAnsiA() should return std::string containing ANSI/VT SGR codes
                ansiBeforeRun += a.ToAnsi();
            };

#ifndef _WIN64
        // Hide cursor before writing to prevent it jumping visibly around the screen
        (void)write(STDOUT_FILENO, "\x1b[?25l", 6);
#endif

        Point savePos = lastCursorPos;
        int64_t w = Width();
        int64_t h = Height();

        // iterate buffer
        for (int64_t y = 0; y < h; ++y)
        {
            for (int64_t x = 0; x < w; ++x)
            {
                size_t idx = (size_t)(y * w + x);
                ZChar c = mBackBuffer[idx];

                if (c.c == 0 && (c.attrib.a > 0 || c.attrib.ba > 0))
                    c.c = _T(' ');

                if (mDrawStateBuffer[idx] == c)
                    continue;

                // Check if this is a continuation cell (char is 0 or special marker)
                // Skip continuation cells - they were handled with their parent char
                if (x > 0)
                {
                    size_t prevIdx = (size_t)(y * w + (x - 1));
                    ZChar prevChar = mBackBuffer[prevIdx];
                    if (SH::CodepointWidth(prevChar.c) > 1)
                    {
                        // This cell is the continuation of the previous double-width char
                        // Update draw state but don't render
                        mDrawStateBuffer[idx] = c;
                        continue;
                    }
                }


                // prepare character to write (convert to UTF-8)
                wchar_t wc = (c.c < 32) ? _T(' ') : (wchar_t)c.c;
                std::string utf8Char = SH::WCharToUTF8(wc);

                // Decide if we can append to the current utf8Run as contiguous:
                bool contiguous = (lastY == (int)y && lastX + 1 == (int)x);

                // If not contiguous, flush the current run and start a new one
                if (!contiguous)
                {
                    if (!flushUTF8Run())
                        return false; // failure, bail

                    // schedule cursor move + possibly attribute change before next write
                    sendCursorMoveAnsi((int)y, (int)x);

                    if (!attribKnown || c.attrib != currentAttrib)
                    {
                        sendAttribAnsi(c.attrib);
                        currentAttrib = c.attrib;
                        attribKnown = true;
                    }

                    // start new run with this char
                    utf8Run += utf8Char;
                    lastY = (int)y;
                    lastX = (int)x;
                }
                else
                {
                    // contiguous: but we still may need to change attributes prior to appending
                    if (c.attrib != currentAttrib)
                    {
                        // flush current utf8Run so that attribute change (ansi) takes effect before next chars
                        if (!flushUTF8Run())
                            return false;

                        sendCursorMoveAnsi((int)y, (int)x);
                        sendAttribAnsi(c.attrib);
                        currentAttrib = c.attrib;
                        attribKnown = true;

                        // now start a new run with this char
                        utf8Run += utf8Char;
                        lastY = (int)y;
                        lastX = (int)x;
                    }
                    else
                    {
                        // same attrib and contiguous: simply append char
                        utf8Run += utf8Char;
                        lastX = (int)x;
                    }
                }
            }
        }

        // flush whatever remains
        flushUTF8Run();

        // laid out for a size the window no longer is; the caller's loop picks up the new one and redraws
        if (ScreenChanged())
            return false;

        // Synchronized output (?2026, ignored where unsupported) shows the frame all at once. Without
        // autowrap (?7), a row that no longer fits is clipped instead of pushing the rest along.
        if (!frame.empty())
        {
            if (mbStylizedOut)
                frame = "\x1b[?2026h\x1b[?7l" + frame + "\x1b[?7h\x1b[?2026l";
            WriteRaw(frame);
        }

        SetCursorPosition(savePos, true);
        mDrawStateBuffer = mBackBuffer;
        mbScreenInvalid = false;

        return true;
    }


    std::wstring ExpandEnvVars(const std::wstring& s)
    {
    #ifdef _WIN64
        DWORD size = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
        if (size == 0)
            return s;

        std::wstring result(size - 1, L'\0');
        DWORD actualSize = ExpandEnvironmentStringsW(s.c_str(), &result[0], size);
        if (actualSize == 0 || actualSize > size)
            return s;

        return result.substr(0, actualSize - 1);
    #else // !_WIN64
        std::wstring result;
        result.reserve(s.size());

        size_t i = 0;
        while (i < s.size())
        {
            if (s[i] == L'$')
            {
                // Handle ${VAR_NAME} form
                if (i + 1 < s.size() && s[i + 1] == L'{')
                {
                    size_t end = s.find(L'}', i + 2);
                    if (end != std::wstring::npos)
                    {
                        std::wstring varName = s.substr(i + 2, end - (i + 2));
                        std::string varNameA = SH::w2s(varName);
                        const char* val = getenv(varNameA.c_str());
                        if (val)    // unset is left as typed, as on Windows
                        {
                            result += SH::s2w(val);
                            i = end + 1;
                            continue;
                        }
                    }
                }
                // Handle $VAR_NAME form
                else
                {
                    size_t start = i + 1;
                    size_t end = start;
                    while (end < s.size() && (iswalnum(s[end]) || s[end] == L'_'))
                        ++end;
                    if (end > start)
                    {
                        std::wstring varName = s.substr(start, end - start);
                        std::string varNameA = SH::w2s(varName);
                        const char* val = getenv(varNameA.c_str());
                        if (val)
                        {
                            result += SH::s2w(val);
                            i = end;
                            continue;
                        }
                    }
                }
            }
            result += s[i++];
        }

        return result;
    #endif // !_WIN64
    }

    tKeyValList GetEnvVars()
    {
        tKeyValList keyVals;

    #ifdef _WIN64
        LPWCH envStrings = GetEnvironmentStringsW();
        if (envStrings)
        {
            LPWCH current = envStrings;
            while (*current != L'\0')
            {
                std::wstring envVar(current);
                size_t equalPos = envVar.find(L'=');
                if (equalPos != std::wstring::npos && equalPos > 0)
                {
                    keyVals.push_back({ envVar.substr(0, equalPos),
                                        envVar.substr(equalPos + 1) });
                }
                current += wcslen(current) + 1;
            }
            FreeEnvironmentStringsW(envStrings);
        }
    #else // !_WIN64
        // environ is a POSIX global - array of "KEY=VALUE" char* entries, terminated by nullptr
        for (char** env = environ; *env != nullptr; ++env)
        {
            std::wstring envVar = SH::s2w(*env);
            size_t equalPos = envVar.find(L'=');
            if (equalPos != std::wstring::npos && equalPos > 0)
            {
                keyVals.push_back({ envVar.substr(0, equalPos),
                                    envVar.substr(equalPos + 1) });
            }
        }
    #endif // !_WIN64

        return keyVals;
    }

#ifdef ENABLE_CLE

    bool WinInfo::Init(const Rect& r)
    {
        bAutoScrollbar = true;
        return WinBase::Init(r);
    }


    void WinInfo::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        WinBase::BasePaint();

        int64_t firstDrawRow = mTopVisibleRow;

        Rect drawArea;
        GetInnerArea(drawArea);

        Rect textArea(mTextArea);
        int64_t shiftX = drawArea.l;
        int64_t shiftY = drawArea.t - firstDrawRow;     // shift the text output so that the in-view text starts with the firstdrawrow

        textArea.l += shiftX;
        textArea.r += shiftX;
        textArea.t += shiftY;
        textArea.b += shiftY;


        scrollBar->mbVisible = bAutoScrollbar;

        if (bAutoScrollbar)
        {
            int64_t nRows = textArea.h();
            Rect sbArea(drawArea.r, drawArea.t, drawArea.r + 1, drawArea.b);    // drawArea is reduced by 1 for scrollbar
            scrollBar->Update(sbArea, 0, nRows - drawArea.h() - 1, mTopVisibleRow);
            scrollBar->mbVisible = true;
        }

        DrawClippedAnsiText(textArea, mText, true, &drawArea);

        WinBase::RenderToBackBuf(backBuf);
    }

    void WinTable::SetVisible(bool bVisible)
    {
        mbVisible = bVisible; 
        mRenderedW = 0;
        mRenderedH = 0;
    }

    bool WinTable::Init(const Rect& r)
    {
        mRenderedW = 0;
        mRenderedH = 0;
        mTable.Clear();

        return WinInfo::Init(r);
    }


    void WinTable::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        if (mArea.w() != mRenderedW || mArea.h() != mRenderedH)
        {
            mRenderedW = mArea.w();
            mRenderedH = mArea.h();

            Rect drawArea;
            GetInnerArea(drawArea);

            mTable.SetRenderWidth(drawArea.w());

            SetText(mTable.ToStringW());
        }

        return WinInfo::Paint(backBuf);
    }

    void WinInfo::UpdateCaptions()
    {
        Rect drawArea;
        GetInnerArea(drawArea);
        int64_t drawHeight = drawArea.b - drawArea.t;

        if (mTextArea.h() > drawHeight)
        {
            positionCaption[WinBase::Position::RT] = L"Lines (" + to_wstring(mTopVisibleRow + 1) + L"-" + to_wstring(mTopVisibleRow + drawHeight) + L"/" + to_wstring(mTextArea.h()) + L")";
            positionCaption[WinBase::Position::RB] = L"[ESC][UP/DOWN][PAGE Up/Down][HOME/END]";
        }
        else
        {
            positionCaption[WinBase::Position::RT].clear();
        }

        gConsole.Invalidate();
    }

    void WinInfo::SetText(const std::wstring _text)
    {
        mText = _text;
        mTextArea = GetTextOuputRect(mText);
    }

    void WinInfo::SetTopLineVisible(int64_t _topLine)
    {
        Rect drawArea;
        GetInnerArea(drawArea);
        int64_t drawHeight = drawArea.b - drawArea.t;

        if (_topLine < 0)
            _topLine = 0;

        if (mTextArea.h() > drawHeight && _topLine > (mTextArea.h() - drawHeight))
            _topLine = std::max<int64_t>(0, (mTextArea.h() - drawHeight));


        WinBase::SetTopLineVisible(_topLine);
    }

    bool WinInfo::OnKey(int keycode, wchar_t c)
    {
        bool bHandled = false;
        Rect drawArea;
        GetInnerArea(drawArea);
        int64_t drawHeight = drawArea.b - drawArea.t;


        if ((keycode >= VK_F1 && keycode <= VK_F24) || keycode == VK_ESCAPE)
        {
            mText.clear();
            SetVisible(false);
            mbDone = true;
            return true;
        }

        if (mTextArea.h() > drawHeight)
        {
            if (keycode == VK_UP)
            {
                SetTopLineVisible(mTopVisibleRow - 1 - c);
                bHandled = true;
            }
            else if (keycode == VK_DOWN)
            {
                SetTopLineVisible(mTopVisibleRow + 1 + c);
                bHandled = true;
            }
            else if (keycode == VK_HOME)
            {
                SetTopLineVisible(0);
                bHandled = true;
            }
            else if (keycode == VK_PRIOR)
            {
                SetTopLineVisible(mTopVisibleRow - drawHeight);
                bHandled = true;
            }
            else if (keycode == VK_NEXT)
            {
                SetTopLineVisible(mTopVisibleRow + drawHeight);
                bHandled = true;
            }
            else if (keycode == VK_END)
            {
                SetTopLineVisible(mTextArea.h() - drawHeight);
                bHandled = true;
            }
        }

        UpdateCaptions();

        return bHandled;
    }


    std::wstring GetTextFromClipboard()
    {
#ifdef _WIN64
        if (!OpenClipboard(nullptr))
            return {};

        std::wstring result;

        if (IsClipboardFormatAvailable(CF_UNICODETEXT))
        {
            HANDLE hData = GetClipboardData(CF_UNICODETEXT);
            if (hData)
            {
                const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(hData));
                if (text)
                {
                    result = text;
                    GlobalUnlock(hData);
                }
            }
        }
        else if (IsClipboardFormatAvailable(CF_TEXT))
        {
            HANDLE hData = GetClipboardData(CF_TEXT);
            if (hData)
            {
                const char* text = static_cast<const char*>(GlobalLock(hData));
                if (text)
                {
                    int len = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
                    if (len > 0)
                    {
                        result.resize((size_t)len - 1);
                        MultiByteToWideChar(CP_ACP, 0, text, -1, result.data(), len);
                    }
                    GlobalUnlock(hData);
                }
            }
        }

        CloseClipboard();
        return result;
#else // !_WIN64
        // Try xclip, then xsel (handles both X11 and some Wayland setups)
        FILE* pipe = popen("xclip -selection clipboard -o 2>/dev/null || xsel --clipboard --output 2>/dev/null", "r");
        if (!pipe)
            return {};
        std::string result;
        char buf[256];
        while (fgets(buf, sizeof(buf), pipe))
            result += buf;
        pclose(pipe);
        return SH::s2w(result);
#endif // !_WIN64
    }

    bool CopyTextToClipboard(const std::wstring& text)
    {
#ifdef _WIN64
        if (!OpenClipboard(NULL))
        {
            zerr << L"Error opening clipboard\n";
            return false;
        }

        if (!EmptyClipboard())
        {
            CloseClipboard();
            zerr << L"Error emptying clipboard\n";
            return false;
        }

        size_t bytes = (text.length() + 1) * sizeof(wchar_t);
        HGLOBAL hClipboardData = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!hClipboardData)
        {
            CloseClipboard();
            zerr << L"Error allocating memory for clipboard\n";
            return false;
        }

        wchar_t* pBuffer = static_cast<wchar_t*>(GlobalLock(hClipboardData));
        if (pBuffer == NULL)
        {
            CloseClipboard();
            zerr << L"Error locking memory for clipboard\n";
            return false;
        }

        wcscpy_s(pBuffer, text.length() + 1, text.c_str());
        GlobalUnlock(hClipboardData);

        if (!SetClipboardData(CF_UNICODETEXT, hClipboardData))
        {
            CloseClipboard();
            zerr << L"Error setting clipboard data\n";
            return false;
        }

        CloseClipboard();
        return true;
#else // !_WIN64
        std::string utf8 = SH::w2s(text);
        FILE* pipe = popen("xclip -selection clipboard 2>/dev/null || xsel --clipboard --input 2>/dev/null", "w");
        if (!pipe)
            return false;
        fwrite(utf8.data(), 1, utf8.size(), pipe);
        return pclose(pipe) == 0;
#endif // !_WIN64
    }


    WinTable helpTableWin;

    void ShowEnvVars()
    {
        wstring sText;

        int64_t w = gConsole.Width();
        int64_t h = gConsole.Height();

        if (w < 1)
            w = 1;
        if (h < 8)
            h = 8;

        Rect drawArea;
        helpTableWin.GetInnerArea(drawArea);
        int64_t drawWidth = drawArea.r - drawArea.l - 2;

        helpTableWin.mTable.SetBorderStyle(L"", ANSI_BORDER);
        helpTableWin.mTable.tableStyle.color = Style::Default.color_w() + Style::Panel_bg.color_w();

        helpTableWin.Init(Rect(0, 0, w, h));
        helpTableWin.Clear(Style::Panel_bg.color_w());
        helpTableWin.SetEnableFrame(true, kAttribDialogBorder);
        helpTableWin.SetEnableSelection();
        helpTableWin.bAutoScrollbar = true;

        helpTableWin.mTable.tableTitle = Style::Title.color_w() + L" Environment ";

        helpTableWin.mTable.AddSeparator(Style::Section, { L" Launch Arguments " });
#ifdef _WIN64
        helpTableWin.mTable.AddRow(Style::Param.color_w() + GetCommandLineW());
#else
        {
            wstring cmdline;
            for (const auto& arg : GetWideArgs())
                cmdline += arg + L" ";
            helpTableWin.mTable.AddRow(Style::Param.col() + cmdline);
        }
#endif
        helpTableWin.mTable.AddRow(L" ");
        helpTableWin.mTable.AddSeparator(Style::Section, { L" Working Folder " });
        helpTableWin.mTable.AddRow(Style::Param.color_w() + std::filesystem::current_path().wstring());
        helpTableWin.mTable.AddRow(L" ");
        helpTableWin.mTable.AddSeparator(Style::Section, { L" Environment Variables " });
        helpTableWin.mTable.AddRow(L"");
        helpTableWin.mTable.AddSeparator(Style::Subsection, { L" Key ", L" VALUE " });

        Style keyStyle(ANSI_PARAM);
        keyStyle.wrapping = Style::NO_WRAP;

        Style valueStyle;
        valueStyle.wrapping = Style::CHAR_WRAP;

        tKeyValList keyVals = GetEnvVars();
        size_t paircount = keyVals.size();
        size_t count = 0;
        for (const auto& kv : keyVals)
        {
            wstring msKey(kv.first);
            wstring sVal(kv.second);

#ifdef _DEBUG
            for (auto c : msKey)
            {
                ASSERT(c != _T('\0'));
            }

            for (auto c : sVal)
            {
                ASSERT(c != _T('\0'));
            }
#endif

            sVal = SH::replaceTokens(sVal, L";", L";\n");

            helpTableWin.mTable.AddRow(Cell(msKey, keyStyle), Cell(sVal, valueStyle));

            if (count+1 < paircount)
                helpTableWin.mTable.AddSeparator();
            count++;
        }


        helpTableWin.mTable.SetMaxRenderWidth(CLP::ScreenW());
        helpTableWin.mTable.AlignWidth(drawWidth);

        helpTableWin.SetText(SH::to_wide(helpTableWin.mTable.ToString()));
        helpTableWin.UpdateCaptions();
        gConsole.Invalidate();
    }

    int16_t ScreenW()
    {
        return (int16_t)CLP::gConsole.Width();
    }

    int16_t ScreenH()
    {
        return (int16_t)CLP::gConsole.Height();
    }
#else  // !ENABLE_CLE


    int16_t ScreenW()
    {
        #ifdef _WIN64

            // WIN64 window 
            HANDLE hOutput = GetStdHandle(STD_OUTPUT_HANDLE);
            if (hOutput == INVALID_HANDLE_VALUE)
                return 80;
            CONSOLE_SCREEN_BUFFER_INFO si;
            if (!GetConsoleScreenBufferInfo(hOutput, &si))
                return 80;

            return si.dwSize.X;

        #else // !_WIN64
            // Non-Windows method
            struct winsize w;
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == -1)
                return 120; // some default for failure
            return w.ws_col;

        #endif // !_WIN64
    }

    int16_t ScreenH()
    {
    #ifdef _WIN64

        // WIN64 window 
        HANDLE hOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        if (hOutput == INVALID_HANDLE_VALUE)
            return 80;
        CONSOLE_SCREEN_BUFFER_INFO si;
        if (!GetConsoleScreenBufferInfo(hOutput, &si))
            return 80;

        return si.dwSize.Y;

    #else // !_WIN64

        // Non-Windows method
        struct winsize w;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == -1)
            return 30; // some default for failure
        return w.ws_row;

    #endif //_WIN64
    }

#endif // !ENABLE_CLE


#ifdef ENABLE_COMMAND_HISTORY
    tCommandHistory commandHistory;
    tCommandHistory configHistory;
#ifdef ENABLE_TALLY
    static bool tallyLoaded = false;    // see LoadHistory
#endif

    wstring HistoryPath()
    {
    #ifdef _WIN64
        const wchar_t* localAppData = _wgetenv(L"LOCALAPPDATA");
        if (!localAppData)
            return {};
        wstring sPath = localAppData;
        sPath += L"\\" + appName + L"_history";
        return sPath;
    #else // !_WIN64
        // Prefer XDG_DATA_HOME if set, otherwise fall back to ~/.local/share
        const char* xdg = getenv("XDG_DATA_HOME");
        wstring sPath;
        if (xdg && *xdg)
        {
            sPath = SH::s2w(xdg);
        }
        else
        {
            const char* home = getenv("HOME");
            if (!home || !*home)
            {
                // Last resort: look up home dir from passwd entry
                struct passwd* pw = getpwuid(getuid());
                home = pw ? pw->pw_dir : "/tmp";
            }
            sPath = SH::s2w(home) + L"/.local/share";
        }
        sPath += L"/" + appName + L"_history";
        return sPath;
    #endif // !_WIN64
    }

    bool LoadHistory()
    {
        if (appName.empty())
            return false;

        wstring sPath = HistoryPath();
        string utf8;
        if (!SH::Load(sPath, utf8))
            return false;

        json j = json::parse(utf8, nullptr, false);     // discarded, rather than thrown, if it's bad
        if (j.is_discarded())
        {
            // the next save replaces the file, so keep what couldn't be read
            std::error_code ec;
            if (!utf8.empty())
                std::filesystem::copy_file(sPath, sPath + L".bad", std::filesystem::copy_options::overwrite_existing, ec);
            return false;
        }

        commandHistory.clear();

#ifdef ENABLE_TALLY
        // Only the first load takes the tally from disk. History is reloaded at several points
        // during a run, and a later reload would wipe counts recorded since the last save.
        if (!tallyLoaded)
        {
            tallyLoaded = true;
            if (j.contains("tally"))
                ZTally::gTally.FromJson(j["tally"]);
        }
#endif

        if (j.contains("colorScheme"))
        {
            wstring scheme = SH::s2w(j["colorScheme"].get<std::string>());
            Style::ApplyScheme( Style::FindScheme(scheme));
            if (scheme == L"bare")
                gConsole.SetStylizedOut(false);
        }

        if (j.contains("expert"))
        {
            CLP::show_expert_parameters = j["expert"].get<bool>();
        }

        if (j.contains("update_check") && j["update_check"].is_boolean())
            CLP::update_check = j["update_check"].get<bool>();

        if (j.contains("cle_tooltip") && j["cle_tooltip"].is_boolean())
            CLP::cle_tooltip = j["cle_tooltip"].get<bool>();

        configHistory.clear();
        if (j.contains("config_history") && j["config_history"].is_array())
        {
            for (const auto& item : j["config_history"])
            {
                if (item.contains("time") && item.contains("path"))
                    configHistory.emplace_back(item["time"].get<int64_t>(), SH::s2w(item["path"].get<std::string>()));
            }
        }

        if (j.contains("history"))
        {
            json commands = j["history"];
            if (!commands.is_array())
                return false;
            for (const auto& item : commands)
            {
                if (!item.contains("time") || !item.contains("command"))
                    continue;

                uint64_t time = item["time"].get<uint64_t>();
                std::wstring command = SH::s2w(item["command"].get<std::string>());

                commandHistory.emplace_back(time, std::move(command));
            }
        }
    #ifdef ENABLE_CLE
        gConsole.Invalidate();
    #endif
        return true;
    }

    // Writes the history file. SaveHistory() gates this on --no_history; DeleteHistoryEntry() doesn't,
    // since the user asked for that explicitly.
    static bool WriteHistoryFile()
    {
        if (appName.empty())
            return false;

        json j;

        j["colorScheme"] = SH::w2s(Style::current_color_scheme.name);
        j["expert"] = CLP::show_expert_parameters;
        j["update_check"] = CLP::update_check;
        j["cle_tooltip"] = CLP::cle_tooltip;

        json commands = json::array();
        for (const auto& [time, command] : commandHistory)
        {
            commands.push_back({
                { "time", time },
                { "command", SH::w2s(command) }
                });
        }

        j["history"] = commands;

        json configs = json::array();
        for (const auto& [time, path] : configHistory)
            configs.push_back({ { "time", time }, { "path", SH::w2s(path) } });
        j["config_history"] = configs;

#ifdef ENABLE_TALLY
        j["tally"] = ZTally::gTally.ToJson();
#endif

        return SH::Save(HistoryPath(), j.dump(2));
    }

    bool SaveHistory()
    {
        if (appName.empty() || block_history_save)
            return false;

        while (commandHistory.size() > kCommandHistoryLimit)
            commandHistory.pop_front();
        while (configHistory.size() > kCommandHistoryLimit)
            configHistory.pop_front();

        return WriteHistoryFile();
    }

    bool DeleteHistoryEntry(int64_t nIndex)
    {
        if (nIndex < 1 || nIndex > (int64_t)commandHistory.size())
            return false;

        auto it = commandHistory.begin();
        for (int64_t count = 1; count < nIndex; count++)
            it++;

        commandHistory.erase(it);
#ifdef ENABLE_CLE
        gConsole.Invalidate();
#endif

        return WriteHistoryFile();
    }

    // removes the entry if it's already there and appends it to the end, stamped now
    static void AddHistoryEntry(tCommandHistory& history, const std::wstring& sEntry)
    {
        int64_t now_s = GetUSSinceEpoch() / 1000000;
        for (auto it = history.begin(); it != history.end(); it++)
        {
            if (SH::Compare((*it).second, sEntry, false))
            {
                history.erase(it);
                break;
            }
        }

        history.emplace_back(now_s, sEntry);
    }

    bool AddToHistory(const std::wstring& sCommandLine)
    {
        if (block_history_save)
            return false;   // nothing enters the in memory list either, so a later named options save can't persist it

        AddHistoryEntry(commandHistory, sCommandLine);
#ifdef ENABLE_CLE
        gConsole.Invalidate();
#endif

        SaveHistory();

        return true;
    }

    bool AddToConfigHistory(const std::wstring& sConfigPath)
    {
        if (block_history_save)
            return false;

        AddHistoryEntry(configHistory, sConfigPath);
        return SaveHistory();
    }
#endif // ENABLE_COMMAND_HISTORY

#endif // !ZCLI_STREAM_ONLY

}

