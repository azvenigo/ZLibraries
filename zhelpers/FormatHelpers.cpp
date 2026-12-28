#include "Table.h"
#include "StringHelpers.h"
#include <chrono>

using namespace std;





Style Style::Default(L"\x1b[37m\x1b[49m");
Style Style::Title(L"\x1b[38;2;255;165;0m", Style::CENTER, Style::NO_WRAP);
Style Style::Section(L"\x1b[38;2;255;165;0m", Style::CENTER, Style::NO_WRAP);
Style Style::Subsection(L"\x1b[36m", Style::LEFT, Style::NO_WRAP);
Style Style::Param(L"\x1b[33m", Style::LEFT, Style::NO_WRAP);
Style Style::Warn(L"\x1b[38;2;255;165;0m");
Style Style::Err(L"\x1b[31m");
Style Style::Border(L"\x1b[34m", Style::CENTER, Style::NO_WRAP);
Style Style::Good(L"\x1b[32m");
Style Style::Highlight(L"\x1b[30m");
Style Style::Highlight_bg(L"\x1b[43m");
Style Style::Panel_bg(L"\x1b[48;2;26;26;42m");
Style Style::Subtle(L"\x1b[38;2;128;128;138m");

ColorScheme Style::current_color_scheme;

const vector<ColorScheme>& Style::GetSchemes()
{
    static const vector<ColorScheme> schemes =
    { {
            //  name            defaultText                    title                            section                           subsection                        param                             warning                           error                             border                            good                              highlight                      highlightBG                    panelBG                        subtleText
            {   L"default",     ZAttrib((uint64_t)0xFFC7CED6), ZAttrib((uint64_t)0xFFE0A238),   ZAttrib((uint64_t)0xFF33C2B0),    ZAttrib((uint64_t)0xFF6674E0),    ZAttrib((uint64_t)0xFFD9A84C),    ZAttrib((uint64_t)0xFFE0A238),    ZAttrib((uint64_t)0xFFE0555A),    ZAttrib((uint64_t)0xFF4E5A72),    ZAttrib((uint64_t)0xFF3ECF8E),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF8A5A15)),  ZAttrib(MAKE_BG(0xFF131A22)),  ZAttrib((uint64_t)0xFF7C8794) },  // near-black slate, amber/teal/indigo network-dashboard accents
            {   L"bare",        ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)WHITE),        ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),          ZAttrib((uint64_t)0),          ZAttrib((uint64_t)0),          ZAttrib((uint64_t)0)          },
            {   L"cool",        ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFF00E8FF),   ZAttrib((uint64_t)0xFF11A8FF),    ZAttrib((uint64_t)0xFF00BEBE),    ZAttrib((uint64_t)CYAN),          ZAttrib((uint64_t)0xFFFFAA00),    ZAttrib((uint64_t)0xFFFF4444),    ZAttrib((uint64_t)0xFF3C64C8),    ZAttrib((uint64_t)0xFF44DD88),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF006666)),  ZAttrib(MAKE_BG(0xFF0D1A2A)),  ZAttrib((uint64_t)0xFF74858F) },  // deep cool blue-black
            {   L"highcontrast",ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFFFFFF00),   ZAttrib((uint64_t)0xFFFFFF60),    ZAttrib((uint64_t)0xFF60FFFF),    ZAttrib((uint64_t)0xFFFFFF60),    ZAttrib((uint64_t)0xFFFF8800),    ZAttrib((uint64_t)0xFFFF0000),    ZAttrib((uint64_t)WHITE),         ZAttrib((uint64_t)0xFF00FF00),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFFFFFF60)),  ZAttrib(MAKE_BG(0xFF000000)),  ZAttrib((uint64_t)0xFF909090) },  // pure black
            {   L"mono",        ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)WHITE),        ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),             ZAttrib((uint64_t)0),          ZAttrib((uint64_t)0),          ZAttrib((uint64_t)0),          ZAttrib((uint64_t)0)          },
            {   L"forest",      ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFFAAFF66),   ZAttrib((uint64_t)0xFF50C850),    ZAttrib((uint64_t)0xFF8CC878),    ZAttrib((uint64_t)0xFFB4DC64),    ZAttrib((uint64_t)0xFFD2A032),    ZAttrib((uint64_t)0xFFCC4422),    ZAttrib((uint64_t)0xFF3C783C),    ZAttrib((uint64_t)0xFF66CC44),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF1E4A1E)),  ZAttrib(MAKE_BG(0xFF0A1A0A)),  ZAttrib((uint64_t)0xFF7A9070) },  // near-black green
            {   L"sunset",      ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFFFF9060),   ZAttrib((uint64_t)0xFFFF6450),    ZAttrib((uint64_t)0xFFFFA032),    ZAttrib((uint64_t)0xFFFFC864),    ZAttrib((uint64_t)0xFFFF8C1E),    ZAttrib((uint64_t)0xFFDC3232),    ZAttrib((uint64_t)0xFFB45096),    ZAttrib((uint64_t)0xFF64DC96),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF5A1A40)),  ZAttrib(MAKE_BG(0xFF1A0A14)),  ZAttrib((uint64_t)0xFF99807A) },  // deep wine
            {   L"ocean",       ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFF00EEFF),   ZAttrib((uint64_t)0xFF00B4DC),    ZAttrib((uint64_t)0xFF50A0DC),    ZAttrib((uint64_t)0xFF64C8C8),    ZAttrib((uint64_t)0xFFFFAA22),    ZAttrib((uint64_t)0xFFFF4444),    ZAttrib((uint64_t)0xFF3264B4),    ZAttrib((uint64_t)0xFF44DDAA),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF1A3D5A)),  ZAttrib(MAKE_BG(0xFF0A1520)),  ZAttrib((uint64_t)0xFF7A8C99) },  // deep ocean
            {   L"dracula",     ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFFFF79C6),   ZAttrib((uint64_t)0xFFFF79C6),    ZAttrib((uint64_t)0xFFBD93F9),    ZAttrib((uint64_t)0xFF50FA7B),    ZAttrib((uint64_t)0xFFFFB86C),    ZAttrib((uint64_t)0xFFFF5555),    ZAttrib((uint64_t)0xFF6272A4),    ZAttrib((uint64_t)0xFF50FA7B),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF3D2B5E)),  ZAttrib(MAKE_BG(0xFF1E1527)),  ZAttrib((uint64_t)0xFF6272A4) },  // dracula canonical bg
            {   L"nord",        ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFF8FBCBB),   ZAttrib((uint64_t)0xFF88C0D0),    ZAttrib((uint64_t)0xFF81A1C1),    ZAttrib((uint64_t)0xFF8FBCBB),    ZAttrib((uint64_t)0xFFEBCB8B),    ZAttrib((uint64_t)0xFFBF616A),    ZAttrib((uint64_t)0xFF4C566A),    ZAttrib((uint64_t)0xFFA3FE8C),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF2E3440)),  ZAttrib(MAKE_BG(0xFF242933)),  ZAttrib((uint64_t)0xFF7581A0) },  // nord polar night
            {   L"amber",       ZAttrib((uint64_t)0xFFFFB400), ZAttrib((uint64_t)0xFFFFEE00),   ZAttrib((uint64_t)0xFFFFDC50),    ZAttrib((uint64_t)0xFFFFC832),    ZAttrib((uint64_t)0xFFC88C00),    ZAttrib((uint64_t)0xFFFF6400),    ZAttrib((uint64_t)0xFFC83200),    ZAttrib((uint64_t)0xFFB47800),    ZAttrib((uint64_t)GREEN),         ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF664400)),  ZAttrib(MAKE_BG(0xFF1A0F00)),  ZAttrib((uint64_t)0xFF8F7038) },  // dark phosphor black
            {   L"neon",        ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)0xFFFFFFFF),   ZAttrib((uint64_t)0xFF00FFB4),    ZAttrib((uint64_t)0xFF00DCFF),    ZAttrib((uint64_t)0xFFFF00DC),    ZAttrib((uint64_t)0xFFFFDC00),    ZAttrib((uint64_t)0xFFFF3232),    ZAttrib((uint64_t)0xFF6400C8),    ZAttrib((uint64_t)0xFF00FF64),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF3C0066)),  ZAttrib(MAKE_BG(0xFF0D0020)),  ZAttrib((uint64_t)0xFF8A7CA8) },  // near-black violet
            {   L"earth",       ZAttrib((uint64_t)0xFFD2BEA0), ZAttrib((uint64_t)0xFFFFD080),   ZAttrib((uint64_t)0xFFC88C50),    ZAttrib((uint64_t)0xFFB4A064),    ZAttrib((uint64_t)0xFFDCB478),    ZAttrib((uint64_t)0xFFC87832),    ZAttrib((uint64_t)0xFFB43C3C),    ZAttrib((uint64_t)0xFF8C643C),    ZAttrib((uint64_t)0xFF88AA55),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF4A3820)),  ZAttrib(MAKE_BG(0xFF14100A)),  ZAttrib((uint64_t)0xFF8A7C66) },  // dark soil
            {   L"matrix",      ZAttrib((uint64_t)0xFF00C850), ZAttrib((uint64_t)0xFF00FF50),   ZAttrib((uint64_t)0xFF00FF50),    ZAttrib((uint64_t)0xFF00DC64),    ZAttrib((uint64_t)0xFF32C878),    ZAttrib((uint64_t)0xFFCCBB00),    ZAttrib((uint64_t)0xFFDD2222),    ZAttrib((uint64_t)0xFF007832),    ZAttrib((uint64_t)0xFF50FF78),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF003818)),  ZAttrib(MAKE_BG(0xFF000D00)),  ZAttrib((uint64_t)0xFF3A7A50) },  // near-black green
            {   L"rose",        ZAttrib((uint64_t)0xFFE8C8C8), ZAttrib((uint64_t)0xFFFFAAAA),   ZAttrib((uint64_t)0xFFFF6688),    ZAttrib((uint64_t)0xFFCC88AA),    ZAttrib((uint64_t)0xFFDDA0B0),    ZAttrib((uint64_t)0xFFFFAA44),    ZAttrib((uint64_t)0xFFFF4466),    ZAttrib((uint64_t)0xFF994466),    ZAttrib((uint64_t)0xFF88DDAA),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF6B1A30)),  ZAttrib(MAKE_BG(0xFF1A080E)),  ZAttrib((uint64_t)0xFF96787E) },  // deep rose black
            {   L"volcanic",    ZAttrib((uint64_t)0xFFDDAA88), ZAttrib((uint64_t)0xFFFF6600),   ZAttrib((uint64_t)0xFFFF4400),    ZAttrib((uint64_t)0xFFCC5500),    ZAttrib((uint64_t)0xFFDD8800),    ZAttrib((uint64_t)0xFFFFAA00),    ZAttrib((uint64_t)0xFFFF2200),    ZAttrib((uint64_t)0xFF883300),    ZAttrib((uint64_t)0xFF88CC44),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF6B2200)),  ZAttrib(MAKE_BG(0xFF180800)),  ZAttrib((uint64_t)0xFF8C6A50) },  // deep charcoal
            {   L"arctic",      ZAttrib((uint64_t)0xFFCCE8F0), ZAttrib((uint64_t)0xFFFFFFFF),   ZAttrib((uint64_t)0xFF88CCFF),    ZAttrib((uint64_t)0xFF99DDEE),    ZAttrib((uint64_t)0xFFAADDCC),    ZAttrib((uint64_t)0xFFFFCC66),    ZAttrib((uint64_t)0xFFFF6666),    ZAttrib((uint64_t)0xFF6699BB),    ZAttrib((uint64_t)0xFF66FFBB),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF1A3344)),  ZAttrib(MAKE_BG(0xFF0A1520)),  ZAttrib((uint64_t)0xFF7F949E) },  // deep arctic blue
            {   L"cyberpunk",   ZAttrib((uint64_t)0xFFCCBB00), ZAttrib((uint64_t)0xFFFFEE00),   ZAttrib((uint64_t)0xFFFFCC00),    ZAttrib((uint64_t)0xFFFF44AA),    ZAttrib((uint64_t)0xFFDDAA00),    ZAttrib((uint64_t)0xFFFF8800),    ZAttrib((uint64_t)0xFFFF2266),    ZAttrib((uint64_t)0xFF884400),    ZAttrib((uint64_t)0xFF44FF88),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF553300)),  ZAttrib(MAKE_BG(0xFF0D0800)),  ZAttrib((uint64_t)0xFF807640) },  // near-black yellow
            {   L"twilight",    ZAttrib((uint64_t)0xFFC4BEDA), ZAttrib((uint64_t)0xFFF2B07A),   ZAttrib((uint64_t)0xFFB39DDB),    ZAttrib((uint64_t)0xFF8FA6E0),    ZAttrib((uint64_t)0xFFA89CC0),    ZAttrib((uint64_t)0xFFE8B968),    ZAttrib((uint64_t)0xFFE0697A),    ZAttrib((uint64_t)0xFF4E4270),    ZAttrib((uint64_t)0xFF8FD9A8),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF3E2F63)),  ZAttrib(MAKE_BG(0xFF13111F)),  ZAttrib((uint64_t)0xFF7E7A92) },  // deep indigo-plum
            {   L"uplink",      ZAttrib((uint64_t)LIGHTGRAY),  ZAttrib((uint64_t)ORANGE),       ZAttrib((uint64_t)ORANGE),        ZAttrib((uint64_t)CYAN),          ZAttrib((uint64_t)YELLOW),        ZAttrib((uint64_t)ORANGE),        ZAttrib((uint64_t)RED),           ZAttrib((uint64_t)BLUE),          ZAttrib((uint64_t)GREEN),         ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF806600)),  ZAttrib(MAKE_BG(0xFF1A1A2A)),  ZAttrib((uint64_t)0xFF80808A) },  // dark blue-tinted black
            {   L"midnight",    ZAttrib((uint64_t)0xFFD6DCE5), ZAttrib((uint64_t)0xFF0070D1),   ZAttrib((uint64_t)0xFF6EC1E4),    ZAttrib((uint64_t)0xFF3FBF7F),    ZAttrib((uint64_t)0xFFE361A6),    ZAttrib((uint64_t)0xFFF2A900),    ZAttrib((uint64_t)0xFFEE2E24),    ZAttrib((uint64_t)0xFF2A4E8C),    ZAttrib((uint64_t)0xFF00A652),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF0070D1)),  ZAttrib(MAKE_BG(0xFF0B0F1A)),  ZAttrib((uint64_t)0xFF6B7A99) },  // navy-black
            {   L"cobalt",      ZAttrib((uint64_t)0xFFE0E3E8), ZAttrib((uint64_t)0xFF0070D1),   ZAttrib((uint64_t)0xFF4DA6FF),    ZAttrib((uint64_t)0xFF8FC7FF),    ZAttrib((uint64_t)0xFFF5A623),    ZAttrib((uint64_t)0xFFFF7A00),    ZAttrib((uint64_t)0xFFFF2A2A),    ZAttrib((uint64_t)0xFF35404D),    ZAttrib((uint64_t)0xFF44D67C),    ZAttrib((uint64_t)WHITE),      ZAttrib(MAKE_BG(0xFF0070D1)),  ZAttrib(MAKE_BG(0xFF0A0A0C)),  ZAttrib((uint64_t)0xFF8A8F98) },  // near-black, blue with a warm orange highlight
        } };
    return schemes;
}


void Style::ApplyScheme(const ColorScheme& scheme)
{
#ifdef ENABLE_ANSI_OUT
    // Default is the restore-to baseline, so it must always name a background. ToAnsiW emits one
    // only when the attribute's ba is set, and most schemes leave defaultText's background unset
    // meaning "inherit" - so fall back to SGR 49 (the terminal's own background) rather than
    // leaving a foreground-only token that cannot clear someone else's background.
    Default.color       = scheme.defaultText.ToAnsiW();
    if (scheme.defaultText.ba == 0)
        Default.color  += ANSI_BG_DEFAULT_W;

    Title.color         = scheme.title.ToAnsiW(); 
    Section.color       = scheme.section.ToAnsiW();
    Subsection.color    = scheme.subsection.ToAnsiW();
    Param.color         = scheme.param.ToAnsiW();
    Warn.color          = scheme.warning.ToAnsiW();
    Err.color           = scheme.error.ToAnsiW();
    Border.color        = scheme.border.ToAnsiW();
    Good.color          = scheme.good.ToAnsiW();
    Highlight.color     = scheme.highlight.ToAnsiW();
    Highlight_bg.color  = scheme.highlightBG.ToAnsiW();
    Panel_bg.color      = scheme.panelBG.ToAnsiW();
    Subtle.color        = scheme.subtleText.ToAnsiW();


#endif
    current_color_scheme = scheme;
}

const ColorScheme Style::FindScheme(const std::wstring& name)
{
    for (const auto& s : GetSchemes())
        if (s.name == name)
            return s;
    return GetSchemes()[0];
}

wstring AnsiSubstring(const wstring& input, int64_t maxLength, int64_t maxLines)
{
    if (input.empty())
        return L"";

    std::wstring result;
    int64_t visibleChars = 0;
    int64_t visibleLines = 1;

    enum class State
    {
        TEXT,
        ESC,
        CSI,
        OSC,
        PARAM
    };

    State state = State::TEXT;
    int64_t i = 0;

    auto withinLimits = [&]()
        {
            if (state != State::TEXT) return true;  // always finish an ANSI sequence
            if (maxLength > 0 && visibleChars >= maxLength) return false;
            if (maxLines > 0 && visibleLines > maxLines)  return false;
            return true;
        };

    while (i < (int64_t)input.length() && withinLimits())
    {
        wchar_t c = input[(size_t)i];
        result.push_back(c);

        switch (state)
        {
        case State::TEXT:
            if (c == L'\x1B')
            {
                state = State::ESC;
            }
            else if (c == L'\n')
            {
                visibleLines++;
                if (maxLines > 0 && visibleLines > maxLines)
                    result.pop_back();  // don't include the newline that pushes us over
            }
            else
            {
                int64_t w = SH::CodepointWidth(c);
                if (maxLength > 0 && visibleChars + w > maxLength)
                {
                    result.pop_back();
                    result.push_back(L' ');
                    visibleChars++;
                }
                else
                {
                    visibleChars += w;
                }
            }
            break;

        case State::ESC:
            if (c == L'[') state = State::CSI;
            else if (c == L']') state = State::OSC;
            else                state = State::TEXT;
            break;

        case State::CSI:
        case State::PARAM:
            if ((c >= L'0' && c <= L'9') || c == L';' || c == L'?' || c == L':')
                state = State::PARAM;
            else if (c >= 0x40 && c <= 0x7E)
                state = State::TEXT;
            break;

        case State::OSC:
            if (c == L'\x07')
            {
                state = State::TEXT;
            }
            else if (c == L'\x1B')
            {
                state = State::ESC;
                i--;  // reprocess this ESC on next iteration
            }
            break;
        }

        i++;
    }

    // Consume any dangling ANSI sequence so styling isn't left open
    while (state != State::TEXT && i < (int64_t)input.length())
    {
        wchar_t c = input[(size_t)i++];
        result.push_back(c);

        switch (state)
        {
        case State::ESC:
            if (c == L'[') state = State::CSI;
            else if (c == L']') state = State::OSC;
            else                state = State::TEXT;
            break;

        case State::CSI:
        case State::PARAM:
            if ((c >= L'0' && c <= L'9') || c == L';' || c == L'?' || c == L':')
                state = State::PARAM;
            else if (c >= 0x40 && c <= 0x7E)
                state = State::TEXT;
            break;

        case State::OSC:
            if (c == L'\x07' || (c == L'\\' && result.size() >= 2 && result[result.size() - 2] == L'\x1B'))
                state = State::TEXT;
            break;

        case State::TEXT:
        default:
            break;
        }
    }

    return result;
}

std::tuple<std::wstring, std::wstring, std::wstring>
SplitAnsiWrapped(const std::wstring& input)
{
    enum State {
        Normal,
        EscapeStart,
        CSI,
        OSC,
        Charset
    };

    std::wstring leading, plain, trailing;
    State state = Normal;
    size_t i = 0;

    // --- Step 1: Parse leading ANSI sequences ---
    for (; i < input.size(); ++i) 
    {
        wchar_t c = input[i];

        switch (state) 
        {
        case Normal:
            if (c == L'\x1B') 
            {
                leading.push_back(c);
                state = EscapeStart;
            }
            else 
            {
                // First non-ANSI char: done with leading
                goto plain_loop;
            }
            break;

        case EscapeStart:
            leading.push_back(c);
            if (c == L'[') 
            {
                state = CSI;
            }
            else if (c == L']') 
            {
                state = OSC;
            }
            else if (c == L'(' || c == L')' || c == L'*' || c == L'+') 
            {
                state = Charset;
            }
            else 
            {
                state = Normal; // single char escape
            }
            break;

        case CSI:
            leading.push_back(c);
            if (c >= 0x40 && c <= 0x7E) 
            {
                state = Normal;
            }
            break;

        case OSC:
            leading.push_back(c);
            if (c == L'\x07') 
            {
                state = Normal;
            }
            else if (c == L'\x1B' && i + 1 < input.size() && input[i + 1] == L'\\') 
            {
                leading.push_back(input[++i]);
                state = Normal;
            }
            break;

        case Charset:
            leading.push_back(c);
            state = Normal;
            break;
        }
    }

plain_loop:
    // --- Step 2: Capture plain text until first trailing ANSI ---
    for (; i < input.size(); ++i) 
    {
        if (input[i] == L'\x1B') 
        {
            // Found start of trailing ANSI
            break;
        }
        plain.push_back(input[i]);
    }

    // --- Step 3: Everything else is trailing ANSI ---
    for (; i < input.size(); ++i) 
    {
        trailing.push_back(input[i]);
    }

    return { leading, plain, trailing };
}

bool Style::ExtractColor(const std::wstring& s)
{
    wstring ansi;
    wstring rest;
    if (!ExtractStyle(s, ansi, rest))
        return false;

    color = ansi;
    return true;
}

bool Style::ExtractStyle(const std::wstring& s, std::wstring& ansi, std::wstring& rest)
{
    size_t i = 0;
    bool found = false;

    while (i + 2 < s.size() && s[i] == L'\x1b' && s[i + 1] == L'[')
    {
        size_t pos = i + 2;

        while (pos < s.size())
        {
            wchar_t c = s[pos];

            // End of CSI sequence (SGR, cursor, etc.)
            if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'))
            {
                ansi.append(s.substr(i, pos - i + 1));
                i = pos + 1;
                found = true;
                break;
            }

            // Invalid CSI character
            if (!(c >= L'0' && c <= L'9') && c != L';')
                return false;

            ++pos;
        }

        if (pos >= s.size())
            return false;
    }

    if (!found)
        return false;

    rest = StripAnsiSequencesW(s.substr(i));
    return true;
}



bool Style::AdjustAnsiBrightness(float fNormalizedFG, float fNormalizedBG)
{
    return AdjustAnsiBrightness(color, fNormalizedFG, fNormalizedBG);
}

bool Style::AdjustAnsiBrightness(std::wstring& s, float fNormalizedFG, float fNormalizedBG)
{
    wstring ansi;
    wstring rest;
    if (!ExtractStyle(s, ansi, rest))
        return false;

    ZAttrib color(ansi);
    color.AdjustBrightness(fNormalizedFG, fNormalizedBG);

    s = color.ToAnsiW() + rest;
    return true;
}


wstring RepeatAnsiString(const wstring& s, int64_t w)
{
    if (w <= 0)
        return {};

    int64_t width = w;

    // simplest case for commonly called single char
    if (s.length() == 1)
        return wstring((size_t)width, s[0]);

    auto [start, text, end] = SplitAnsiWrapped(s);
    int64_t visLen = (int64_t)text.length();

    // no visible characters to repeat (e.g. an ANSI sequence with no visible text) -
    // there's nothing to grow "remaining" against, so bail out instead of looping forever
    if (visLen <= 0)
        return start + end;

    wstring sOut;
    int64_t remaining = width;
    while (remaining > 0)
    {
        sOut += text;
        if (visLen >= remaining)
            break;
        remaining -= visLen;
    }

    // if the text sequence is multiple characters it may have gone over, so trim it
    sOut = sOut.substr(0, (size_t)width);
    return start + sOut + end;
}

bool validateAnsiSequences(const std::wstring& input)
{
    enum class State
    {
        TEXT,       // Normal text
        ESC,        // Escape character seen
        CSI,        // Control Sequence Introducer (ESC [)
        OSC,        // Operating System Command (ESC ])
        PARAM,      // Parameter in CSI
        PRIVATE,    // Private mode parameter (after ?)
        INTERMEDIATE // Intermediate bytes (between params and final byte)
    };

    State state = State::TEXT;
    size_t i = 0;

    while (i < input.length())
    {
        wchar_t c = input[i];

        switch (state) 
        {
        case State::TEXT:
            if (c == L'\x1B')
            {  // ESC character
                state = State::ESC;
            }
            break;

        case State::ESC:
            if (c == L'[')
            {
                state = State::CSI;
            }
            else if (c == L']')
            {
                state = State::OSC;
            }
            else if (c >= 0x28 && c <= 0x2B) 
            {
                // Charset designation: ESC (, ), * or +
                state = State::INTERMEDIATE;
            }
            else if (c >= 0x40 && c <= 0x5F) 
            {
                // 2-character escape sequence
                state = State::TEXT;
            }
            else 
            {
                std::cerr << "Invalid escape sequence at position " << i << std::endl;
                return false;
            }
            break;

        case State::CSI:
            if (c == L'?')
            {
                state = State::PRIVATE;
            }
            else if (c >= L'0' && c <= L'9')
            {
                state = State::PARAM;
            }
            else if (c >= 0x20 && c <= 0x2F) 
            {
                state = State::INTERMEDIATE;
            }
            else if (c >= 0x40 && c <= 0x7E) 
            {
                // Final byte - end of CSI sequence
                state = State::TEXT;
            }
            else {
                std::cerr << "Invalid character in CSI sequence at position " << i << std::endl;
                return false;
            }
            break;

        case State::PRIVATE:
            if (c >= L'0' && c <= L'9')
            {
                // Parameter digits after ?
                // Stay in PRIVATE state
            }
            else if (c == L';')
            {
                // Parameter separator
                // Stay in PRIVATE state
            }
            else if (c >= 0x20 && c <= 0x2F) 
            {
                state = State::INTERMEDIATE;
            }
            else if (c >= 0x40 && c <= 0x7E) 
            {
                // Final byte
                state = State::TEXT;
            }
            else {
                std::cerr << "Invalid character in private mode sequence at position " << i << std::endl;
                return false;
            }
            break;

        case State::PARAM:
            if (c >= L'0' && c <= L'9')
            {
                // Stay in PARAM state for digits
            }
            else if (c == L';')
            {
                // Parameter separator
                // Stay in PARAM state
            }
            else if (c >= 0x20 && c <= 0x2F) 
            {
                state = State::INTERMEDIATE;
            }
            else if (c >= 0x40 && c <= 0x7E) 
            {
                // Final byte
                state = State::TEXT;
            }
            else 
            {
                std::cerr << "Invalid character in parameter at position " << i << std::endl;

                int64_t starti = (int64_t)i - 64;
                if (starti < 0)
                    starti = 0;

                return false;
            }
            break;

        case State::INTERMEDIATE:
            if (c >= 0x20 && c <= 0x2F) 
            {
                // Stay in INTERMEDIATE state
            }
            else if (c >= 0x30 && c <= 0x7E) 
            {
                // Final byte
                state = State::TEXT;
            }
            else {
                std::cerr << "Invalid intermediate byte at position " << i << std::endl;
                return false;
            }
            break;

        case State::OSC:
            // For Operating System Commands, we look for ST (String Terminator)
            // which is ESC \ or BEL character
            if (c == L'\x07')
            { // BEL character
                state = State::TEXT;
            }
            else if (c == L'\x1B')
            {
                // Check for ESC 
                if (i + 1 < input.length() && input[i + 1] == L'\\')
                {
                    state = State::TEXT;
                    i++; // Skip the next character (\)
                }
                else 
                {
                    std::cerr << "Invalid OSC termination at position " << i << std::endl;
                    return false;
                }
            }
            // Otherwise stay in OSC state
            break;
        }

        i++;
    }

    // Check if we ended in the middle of a sequence
    if (state != State::TEXT) 
    {
        std::cerr << "Unterminated ANSI sequence at the end of string" << std::endl;
        return false;
    }

    return true;
}

Style::Style(std::wstring _color, eSide _alignment, eWrapping _wrapping, uint8_t _padding, wchar_t _padchar, eSpacing _spacing, eZebraRows _zebraRows)
    : color(_color),
    alignment(_alignment),
    wrapping(_wrapping),
    padding(_padding),
    padchar(_padchar),
    spacing(_spacing),
    zebraRows(_zebraRows)
{
    ASSERT(alignment >= LEFT && alignment <= CENTER);
    ASSERT(wrapping >= NO_WRAP && wrapping <= WORD_WRAP);
}

Style::Style(eSide _alignment) : Style()
{
    ASSERT(alignment >= LEFT && alignment <= CENTER);
    alignment = _alignment;
}

Style::Style(eWrapping _wrapping) : Style()
{
    wrapping = _wrapping;
}

wostream& operator <<(std::wostream& os, Style& style)
{
    os << style.color;
    if (style.alignment == Style::LEFT)
        os << std::left;
    else if (style.alignment == Style::RIGHT)
        os << std::right;

    return os;
}


string ZAttrib::ToAnsi() const
{
    std::ostringstream ansi;

    ansi << "\x1b[";

    bool needSemicolon = false;

    if (a > 0)
    {
        ansi << "38;2;" << static_cast<int>(r) << ";"
            << static_cast<int>(g) << ";"
            << static_cast<int>(b);
        needSemicolon = true;
    }

    if (ba > 0)
    {
        if (needSemicolon)
        {
            ansi << ";";
        }
        ansi << "48;2;" << static_cast<int>(br) << ";"
            << static_cast<int>(bg) << ";"
            << static_cast<int>(bb);
    }

    ansi << "m";

    return ansi.str();
}

wstring ZAttrib::ToAnsiW() const
{
    std::wostringstream ansi;

    ansi << L"\x1b[";

    bool needSemicolon = false;

    if (a > 0)
    {
        ansi << L"38;2;" << static_cast<int>(r) << L";"
            << static_cast<int>(g) << L";"
            << static_cast<int>(b);
        needSemicolon = true;
    }

    if (ba > 0)
    {
        if (needSemicolon)
        {
            ansi << L";";
        }
        ansi << L"48;2;" << static_cast<int>(br) << L";"
            << static_cast<int>(bg) << L";"
            << static_cast<int>(bb);
    }

    ansi << L"m";

    return ansi.str();
}

void ZAttrib::AdjustBrightness(float fNormalizedFG, float fNormalizedBG)
{
    uint8_t fgA;
    uint32_t fgH;
    uint32_t fgS;
    uint32_t fgV;

    uint8_t bgA;
    uint32_t bgH;
    uint32_t bgS;
    uint32_t bgV;

    COL::ARGB_To_AHSV(a, r, g, b, fgA, fgH, fgS, fgV);
    COL::ARGB_To_AHSV(ba, br, bg, bb, bgA, bgH, bgS, bgV);

    // Adjust the brightness V
    fgV = (uint32_t)((float)fgV * fNormalizedFG);
    bgV = (uint32_t)((float)bgV * fNormalizedBG);

    COL::AHSV_To_ARGB(fgA, fgH, fgS, fgV, a, r, g, b);
    COL::AHSV_To_ARGB(bgA, bgH, bgS, bgV, ba, br, bg, bb);
}


