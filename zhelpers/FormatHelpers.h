//////////////////////////////////////////////////////////////////////////////////////////////////
// FormatHelpers: colored, aligned text on a terminal. Bottom to top:
//   - color constants, and the 0xAARRGGBB and 64-bit (background << 32 | foreground) conventions
//   - ANSI escape sequence literals, in A / W / build-neutral flavors
//   - visible width: VisLength, VisMetrics, AnsiSubstring, Strip...
//   - ZAttrib, a foreground and background color pair that converts to and from ANSI text
//   - ColorScheme, the named palettes the user picks between
//   - Style, how one piece of text draws: color, alignment, wrapping, padding
//
// ZAttrib is for arithmetic on colors (blending, brightness). Style holds ANSI text instead, because most
// of the drawing code concatenates strings.
//
// A string carrying escape sequences has more characters than it has columns on screen. Anything doing
// layout must measure with VisLength/VisMetrics and cut with AnsiSubstring, never with length() or
// substr().
//////////////////////////////////////////////////////////////////////////////////////////////////
#pragma once
#include "StringHelpers.h"
#include <optional>
#include <vector>
#include <cwctype>
#include "ZColor.h"

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Named colors, 0xAARRGGBB. Foreground-only values; shift into the high half with MAKE_BG to
// make a background, or combine both halves into one uint64_t for a full attribute.

const uint64_t WHITE_ON_BLACK   = 0xFF000000FFffffff;
const uint32_t TRANS            = 0x00000000;
const uint32_t BLACK            = 0xFF000000;
const uint32_t WHITE            = 0xFFFFFFFF;
const uint32_t RED              = 0xFFFF0000;
const uint32_t GREEN            = 0xFF00FF00;
const uint32_t BLUE             = 0xFF0000FF;
const uint32_t YELLOW           = 0xFFFFFF00;
const uint32_t CYAN             = 0xFF00FFFF;
const uint32_t MAGENTA          = 0xFFFF00FF;
const uint32_t SILVER           = 0xFFC0C0C0;
const uint32_t GRAY             = 0xFF808080;
const uint32_t MAROON           = 0xFF800000;
const uint32_t OLIVE            = 0xFF808000;
const uint32_t PURPLE           = 0xFF800080;
const uint32_t TEAL             = 0xFF008080;
const uint32_t NAVY             = 0xFF000080;
const uint32_t ORANGE           = 0xFFFFA500;
const uint32_t PINK             = 0xFFFFC0CB;
const uint32_t LIME             = 0xFF00FF00;
const uint32_t BROWN            = 0xFFA52A2A;
const uint32_t GOLD             = 0xFFd3b115;
const uint32_t INDIGO           = 0xFF4B0082;
const uint32_t VIOLET           = 0xFFEE82EE;
const uint32_t LIGHTGRAY        = 0xFFD3D3D3;
const uint32_t DARKGRAY         = 0xFFA9A9A9;
const uint32_t LIGHTBLUE        = 0xFFADD8E6;
const uint32_t DARKBLUE         = 0xFF00008B;
const uint32_t LIGHTGREEN       = 0xFF90EE90;
const uint32_t DARKGREEN        = 0xFF006400;
const uint32_t LIGHTCYAN        = 0xFFE0FFFF;
const uint32_t DARKCYAN         = 0xFF008B8B;
const uint32_t LIGHTMAGENTA     = 0xFFFF77FF;
const uint32_t DARKMAGENTA      = 0xFF8B008B;

const uint64_t WHITE_ON_GRAY = ((uint64_t)WHITE << 32) | GRAY;

// A full attribute is one uint64_t: background in the high 32 bits, foreground in the low 32.
// MAKE_BG promotes a plain color into the background half; the GET_* accessors pull out a
// single channel. GET_A / GET_BA are the alpha bytes, which ZAttrib and Table::ResolveColor
// read as "is this channel set at all" - alpha 0 means "inherit from the table's style".
#define MAKE_BG(x) ((uint64_t)x << 32)

#define GET_A(x)  (uint8_t)(((uint64_t)x &  0x00000000ff000000) >> 24)
#define GET_R(x)  (uint8_t)(((uint64_t)x &  0x0000000000ff0000) >> 16)
#define GET_G(x)  (uint8_t)(((uint64_t)x &  0x000000000000ff00) >> 8)
#define GET_B(x)  (uint8_t) ((uint64_t)x &   0x00000000000000ff)
#define GET_BA(x) (uint8_t)(((uint64_t)x & 0xff00000000000000) >> 56)
#define GET_BR(x) (uint8_t)(((uint64_t)x & 0x00ff000000000000) >> 48)
#define GET_BG(x) (uint8_t)(((uint64_t)x & 0x0000ff0000000000) >> 40)
#define GET_BB(x) (uint8_t)(((uint64_t)x & 0x000000ff00000000) >> 32)


////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ANSI escape literals, as _W (wide), _A (narrow), and an unsuffixed alias for whichever matches _UNICODE.
//
// ANSI_CUSTOM_STYLE is not an escape sequence but a marker meaning "the caller supplies this Style's color,
// don't emit one", checked by Table::StyledOut.

#define ANSI_CUSTOM_STYLE_W    L"[CUSTOMSTYLE]"
#define ANSI_RESET_W           L"\x1b[0m"

// SGR 39 / 49: back to the terminal's own default for one half of the attribute. A restore token needs
// both, since a foreground color can't clear a background, and a guessed RGB value would be wrong on a
// light terminal.
#define ANSI_FG_DEFAULT_W      L"\x1b[39m"
#define ANSI_BG_DEFAULT_W      L"\x1b[49m"
#define ANSI_BLACK_W           L"\x1b[30m"
#define ANSI_RED_W             L"\x1b[31m"
#define ANSI_GREEN_W           L"\x1b[32m"
#define ANSI_BLUE_W            L"\x1b[34m"
#define ANSI_YELLOW_W          L"\x1b[33m"
#define ANSI_PURPLE_W          L"\x1b[35m"
#define ANSI_CYAN_W            L"\x1b[36m"
#define ANSI_WHITE_W           L"\x1b[37m"
#define ANSI_ORANGE_W          L"\x1b[38;2;255;165;0m"
#define ANSI_GRAY_W            L"\x1b[38;2;128;128;128m"
#define ANSI_LIGHT_BLUE_W      L"\x1b[38;2;17;168;255m"
#define ANSI_BG_BLACK_W        L"\x1b[40m"
#define ANSI_BG_RED_W          L"\x1b[41m"
#define ANSI_BG_GREEN_W        L"\x1b[42m"
#define ANSI_BG_BLUE_W         L"\x1b[44m"
#define ANSI_BG_YELLOW_W       L"\x1b[43m"
#define ANSI_BG_PURPLE_W       L"\x1b[45m"
#define ANSI_BG_CYAN_W         L"\x1b[46m"
#define ANSI_BG_WHITE_W        L"\x1b[47m"
#define ANSI_BG_ORANGE_W       L"\x1b[48;2;255;165;0m"
#define ANSI_BG_GRAY_W         L"\x1b[48;2;128;128;128m"

#define ANSI_CUSTOM_STYLE_A    "[CUSTOMSTYLE]"
#define ANSI_RESET_A           "\x1b[0m"
#define ANSI_FG_DEFAULT_A      "\x1b[39m"
#define ANSI_BG_DEFAULT_A      "\x1b[49m"
#define ANSI_BLACK_A           "\x1b[30m"
#define ANSI_RED_A             "\x1b[31m"
#define ANSI_GREEN_A           "\x1b[32m"
#define ANSI_BLUE_A            "\x1b[34m"
#define ANSI_YELLOW_A          "\x1b[33m"
#define ANSI_PURPLE_A          "\x1b[35m"
#define ANSI_CYAN_A            "\x1b[36m"
#define ANSI_WHITE_A           "\x1b[37m"
#define ANSI_ORANGE_A          "\x1b[38;2;255;165;0m"
#define ANSI_GRAY_A            "\x1b[38;2;128;128;128m"
#define ANSI_LIGHT_BLUE_A      "\x1b[38;2;17;168;255m"
#define ANSI_BG_BLACK_A        "\x1b[40m"
#define ANSI_BG_RED_A          "\x1b[41m"
#define ANSI_BG_GREEN_A        "\x1b[42m"
#define ANSI_BG_BLUE_A         "\x1b[44m"
#define ANSI_BG_YELLOW_A       "\x1b[43m"
#define ANSI_BG_PURPLE_A       "\x1b[45m"
#define ANSI_BG_CYAN_A         "\x1b[46m"
#define ANSI_BG_WHITE_A        "\x1b[47m"
#define ANSI_BG_ORANGE_A       "\x1b[48;2;255;165;0m"
#define ANSI_BG_GRAY_A         "\x1b[48;2;128;128;128m"

#ifdef _UNICODE
    #define ANSI_CUSTOM_STYLE   ANSI_CUSTOM_STYLE_W
    #define ANSI_RESET          ANSI_RESET_W
    #define ANSI_FG_DEFAULT     ANSI_FG_DEFAULT_W
    #define ANSI_BG_DEFAULT     ANSI_BG_DEFAULT_W
    #define ANSI_BLACK          ANSI_BLACK_W
    #define ANSI_RED            ANSI_RED_W
    #define ANSI_GREEN          ANSI_GREEN_W
    #define ANSI_BLUE           ANSI_BLUE_W
    #define ANSI_YELLOW         ANSI_YELLOW_W
    #define ANSI_PURPLE         ANSI_PURPLE_W
    #define ANSI_CYAN           ANSI_CYAN_W
    #define ANSI_WHITE          ANSI_WHITE_W
    #define ANSI_ORANGE         ANSI_ORANGE_W
    #define ANSI_GRAY           ANSI_GRAY_W
    #define ANSI_LIGHT_BLUE     ANSI_LIGHT_BLUE_W
    #define ANSI_BG_BLACK       ANSI_BG_BLACK_W
    #define ANSI_BG_RED         ANSI_BG_RED_W
    #define ANSI_BG_GREEN       ANSI_BG_GREEN_W
    #define ANSI_BG_BLUE        ANSI_BG_BLUE_W
    #define ANSI_BG_YELLOW      ANSI_BG_YELLOW_W
    #define ANSI_BG_PURPLE      ANSI_BG_PURPLE_W
    #define ANSI_BG_CYAN        ANSI_BG_CYAN_W
    #define ANSI_BG_WHITE       ANSI_BG_WHITE_W
    #define ANSI_BG_ORANGE      ANSI_BG_ORANGE_W
    #define ANSI_BG_GRAY        ANSI_BG_GRAY_W

#else // !_UNICODE

    #define ANSI_CUSTOM_STYLE   ANSI_CUSTOM_STYLE_A
    #define ANSI_RESET          ANSI_RESET_A
    #define ANSI_FG_DEFAULT     ANSI_FG_DEFAULT_A
    #define ANSI_BG_DEFAULT     ANSI_BG_DEFAULT_A
    #define ANSI_BLACK          ANSI_BLACK_A
    #define ANSI_RED            ANSI_RED_A
    #define ANSI_GREEN          ANSI_GREEN_A
    #define ANSI_BLUE           ANSI_BLUE_A
    #define ANSI_YELLOW         ANSI_YELLOW_A
    #define ANSI_PURPLE         ANSI_PURPLE_A
    #define ANSI_CYAN           ANSI_CYAN_A
    #define ANSI_WHITE          ANSI_WHITE_A
    #define ANSI_ORANGE         ANSI_ORANGE_A
    #define ANSI_GRAY           ANSI_GRAY_A
    #define ANSI_LIGHT_BLUE     ANSI_LIGHT_BLUE_A
    #define ANSI_BG_BLACK       ANSI_BG_BLACK_A
    #define ANSI_BG_RED         ANSI_BG_RED_A
    #define ANSI_BG_GREEN       ANSI_BG_GREEN_A
    #define ANSI_BG_BLUE        ANSI_BG_BLUE_A
    #define ANSI_BG_YELLOW      ANSI_BG_YELLOW_A
    #define ANSI_BG_PURPLE      ANSI_BG_PURPLE_A
    #define ANSI_BG_CYAN        ANSI_BG_CYAN_A
    #define ANSI_BG_WHITE       ANSI_BG_WHITE_A
    #define ANSI_BG_ORANGE      ANSI_BG_ORANGE_A
    #define ANSI_BG_GRAY        ANSI_BG_GRAY_A

#endif








// n copies of character c. Note this expands to an unqualified `wstring`, so it only compiles
// where `using namespace std;` is in effect.
#define PAD(n, c) wstring((size_t)n, c)


////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Measuring and cutting text that contains ANSI escapes
//
// An escape sequence takes characters in the string but no columns on screen, and a CJK or emoji codepoint
// takes one character but two columns. Everything here works in display columns.
//
// Both CSI sequences (ESC [ ... final) and charset designators (ESC ( F) are recognized and treated as zero
// width.

bool validateAnsiSequences(const std::wstring& input);   // true if every escape in the string is well formed

// First maxLength visible columns of input, with escape sequences kept whole, where substr() would cut one
// in half. maxLines caps the number of lines taken (0 = no limit).
std::wstring AnsiSubstring(const std::wstring& input, int64_t maxLength, int64_t maxLines = 0);

inline int64_t nextWhitespace(const std::wstring& s, int64_t offset) { return (int64_t)s.find_first_of(L" \t\n\r\f\v", (size_t)offset); }
inline int64_t nextNonWhitespace(const std::wstring& s, int64_t offset) { return (int64_t)s.find_first_not_of(L" \t\n\r\f\v", (size_t)offset); }


// Display columns occupied by s. Use it instead of length() on styled text.
inline int64_t VisLength(const std::wstring& s)
{
    int64_t length = 0;
    size_t pos = 0;
    while (pos < s.size())
    {
        if (s[pos] == L'\x1b' && pos + 1 < s.size())
        {
            wchar_t c = s[pos + 1];
            if (c == L'[') // CSI sequence
            {
                pos += 2; // Skip ESC and '['
                while (pos < s.size() && !(s[pos] >= 0x40 && s[pos] <= 0x7E))
                    pos++;
                if (pos < s.size())
                    pos++; // Skip final command character
            }
            else if (c == L'(' || c == L')' || c == L'*' || c == L'+') // Charset designator (ESC ( F)
            {
                pos += (pos + 2 < s.size()) ? 3 : s.size() - pos; // Skip ESC, selector, final (or to end if truncated)
            }
            else
            {
                // Unrecognized two-char escape — ESC is non-visible, treat following char as visible
                pos++; // Skip ESC
                length += SH::CodepointWidth(s[pos]);
                pos++; // Skip the following character
            }
        }
        else
        {
            length += SH::CodepointWidth(s[pos]);
            pos++;
        }
    }
    return length;
}

// Widest line and line count in one pass, for sizing a multi-line block.
template<typename ContainerT>
inline void VisMetrics(const ContainerT& container, int64_t& outMaxWidth)
{
    outMaxWidth = 0;
    for (const auto& s : container)
        outMaxWidth = std::max<int64_t>(outMaxWidth, VisLength(s));
}


// Widest line and line count in one pass, for sizing a multi-line block.
inline void VisMetrics(const std::wstring& s, int64_t& outMaxWidth, int64_t& outLineCount)
{
    outMaxWidth = 0;
    outLineCount = 1;
    int64_t lineWidth = 0;
    size_t pos = 0;
    while (pos < s.size())
    {
        if (s[pos] == L'\n')
        {
            outMaxWidth = std::max<int64_t>(outMaxWidth, lineWidth);
            lineWidth = 0;
            outLineCount++;
            pos++;
        }
        else if (s[pos] == L'\r')
        {
            pos++; // Skip CR (handle CRLF naturally)
        }
        else if (s[pos] == L'\x1b' && pos + 1 < s.size())
        {
            wchar_t c = s[pos + 1];
            if (c == L'[') // CSI sequence
            {
                pos += 2;
                while (pos < s.size() && !(s[pos] >= 0x40 && s[pos] <= 0x7E))
                    pos++;
                if (pos < s.size())
                    pos++;
            }
            else if (c == L'(' || c == L')' || c == L'*' || c == L'+') // Charset designator
            {
                pos += (pos + 2 < s.size()) ? 3 : s.size() - pos;
            }
            else
            {
                pos++; // Skip ESC
                lineWidth += SH::CodepointWidth(s[pos]);
                pos++;
            }
        }
        else
        {
            lineWidth += SH::CodepointWidth(s[pos]);
            pos++;
        }
    }
    outMaxWidth = std::max<int64_t>(outMaxWidth, lineWidth); // Final line
}

inline bool ContainsAnsiSequences(const std::wstring& s)
{
    size_t pos = 0;

    while (pos < s.size())
    {
        if (s[pos] == L'\x1b')
        {
            if (pos + 1 < s.size())
            {
                wchar_t c = s[pos + 1];
                if (c == L'[') // CSI
                    return true;
                if (c == L'(' || c == L')' || c == L'*' || c == L'+') // Charset designators
                    return true;
            }
        }
        pos++;
    }

    return false;
}



inline std::string StripAnsiSequencesA(const std::string& s)
{
    std::string result;
    size_t pos = 0;

    while (pos < s.size())
    {
        if (s[pos] == '\x1b' && pos + 1 < s.size())
        {
            char c = s[pos + 1];
            if (c == '[') // CSI sequence
            {
                pos += 2; // Skip '\x1b['

                // Skip all characters valid inside the ANSI sequence
                while (pos < s.size() && (isdigit(s[pos]) || s[pos] == ';' ||
                    s[pos] == '?' || s[pos] == ':' ||
                    s[pos] == '.' || s[pos] == '='))
                {
                    pos++;
                }

                if (pos < s.size())
                    pos++; // Skip the final letter
            }
            else if (c == '(' || c == ')' || c == '*' || c == '+') // Charset designator
            {
                // Expect ESC + selector + final
                if (pos + 2 < s.size())
                    pos += 3;
                else
                    pos = s.size(); // incomplete at end
            }
            else
            {
                // Not recognized, keep the ESC as literal
                result += s[pos];
                pos++;
            }
        }
        else
        {
            result += s[pos];
            pos++;
        }
    }

    return result;
}


inline std::wstring StripAnsiSequencesW(const std::wstring& s)
{
    std::wstring result;
    size_t pos = 0;

    while (pos < s.size())
    {
        if (s[pos] == L'\x1b' && pos + 1 < s.size())
        {
            wchar_t c = s[pos + 1];
            if (c == L'[') // CSI sequence
            {
                pos += 2; // Skip L'\x1b['

                // Skip all characters valid inside the ANSI sequence
                while (pos < s.size() && (iswdigit(s[pos]) || s[pos] == L';' ||
                    s[pos] == L'?' || s[pos] == L':' ||
                    s[pos] == L'.' || s[pos] == L'='))
                {
                    pos++;
                }

                if (pos < s.size())
                    pos++; // Skip the final letter
            }
            else if (c == L'(' || c == L')' || c == L'*' || c == L'+') // Charset designator
            {
                // Expect ESC + selector + final
                if (pos + 2 < s.size())
                    pos += 3;
                else
                    pos = s.size(); // incomplete at end
            }
            else
            {
                // Not recognized, keep the ESC as literal
                result += s[pos];
                pos++;
            }
        }
        else
        {
            result += s[pos];
            pos++;
        }
    }

    return result;
}

#ifdef _UNICODE
    inline std::wstring StripAnsiSequences(const std::wstring& s) { return StripAnsiSequencesW(s); }
#else
    inline std::string StripAnsiSequences(const std::string& s) { return StripAnsiSequencesA(s); } 
#endif


////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Building ANSI color sequences
//
// 24-bit truecolor (SGR 38;2 / 48;2), not the 16-color palette. AnsiCol sets both halves, AnsiFG and AnsiBG
// one each. The uint32_t overloads take 0xAARRGGBB and the uint64_t ones the packed BG|FG attribute.

inline std::wstring AnsiCol(uint8_t r, uint8_t g, uint8_t b, uint8_t bg_r, uint8_t bg_g, uint8_t bg_b)
{
    std::wstring s;
    s += L"\033[38;2;" + std::to_wstring(r) + L";" + std::to_wstring(g) + L";" + std::to_wstring(b) + L"m";
    s += L"\033[48;2;" + std::to_wstring(bg_r) + L";" + std::to_wstring(bg_g) + L";" + std::to_wstring(bg_b) + L"m"; //background color
    return s;
};

inline std::wstring AnsiFG(uint8_t r, uint8_t g, uint8_t b)
{
    std::wstring s;
    s += L"\033[38;2;" + std::to_wstring(r) + L";" + std::to_wstring(g) + L";" + std::to_wstring(b) + L"m";
    return s;
};

inline std::wstring AnsiBG(uint8_t bg_r, uint8_t bg_g, uint8_t bg_b)
{
    std::wstring s;
    s += L"\033[48;2;" + std::to_wstring(bg_r) + L";" + std::to_wstring(bg_g) + L";" + std::to_wstring(bg_b) + L"m"; //background color
    return s;
};


inline std::wstring AnsiCol(uint32_t col)
{
    return AnsiFG((uint8_t)((col & 0x00ff0000) >> 16), (uint8_t)((col & 0x0000ff00) >> 8), (uint8_t)(col & 0x000000ff));
}

inline std::wstring AnsiCol(uint64_t col)
{
    return AnsiCol(
        (uint8_t)((col & 0x0000000000ff0000) >> 16), 
        (uint8_t)((col & 0x000000000000ff00) >>  8), 
        (uint8_t)((col & 0x00000000000000ff)      ),
        (uint8_t)((col & 0x00ff000000000000) >> 48), 
        (uint8_t)((col & 0x0000ff0000000000) >> 40), 
        (uint8_t)((col & 0x000000ff00000000) >> 32) );
}

inline std::wstring AnsiBG(uint64_t col)
{
    return AnsiBG(
        (uint8_t)((col & 0x00ff000000000000) >> 48),
        (uint8_t)((col & 0x0000ff0000000000) >> 40),
        (uint8_t)((col & 0x000000ff00000000) >> 32));
}

// Splits "<escapes><text><escapes>" into its three parts, so the text can be worked on without
// disturbing the styling wrapped around it.
std::tuple<std::wstring, std::wstring, std::wstring>
SplitAnsiWrapped(const std::wstring& input);


////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ZAttrib: a foreground and a background color, four bytes each.
//
// Converts implicitly to uint64_t (the packed BG|FG attribute) and to std::wstring (the ANSI sequence). It
// can also be built from an ANSI string, so a color that arrived as text can be adjusted numerically, as
// AdjustBrightness and the zebra rows do.
//
// An alpha byte (a, ba) of 0 means "not set", which Table::ResolveColor treats as "inherit this channel
// from the table style".
class ZAttrib
{
public:
    //--- construction --------------------------------------------------------

    ZAttrib()
    {
    }

    ZAttrib(uint32_t fg, uint32_t bg)
    {
        SetFG(fg);
        SetBG(bg);
    }

    ZAttrib(uint64_t col)
    {
        Set(col);
    }

    ZAttrib(const std::string& sAnsi)
    {
        FromAnsiImpl<char>(sAnsi.c_str());
    }

    ZAttrib(const std::wstring& sAnsi)
    {
        FromAnsiImpl<wchar_t>(sAnsi.c_str());
    }

    ZAttrib(const ZAttrib& rhs)
    {
        *this = rhs;
    }

    //--- conversion and comparison -------------------------------------------

    operator uint64_t() const
    {
        return ((uint64_t)ba << 56) | ((uint64_t)br << 48) | ((uint64_t)bg << 40) | ((uint64_t)bb << 32) | ((uint64_t)a << 24) | ((uint64_t)r << 16) | ((uint64_t)g << 8) | b;
    }

    inline operator std::wstring() const { return ToAnsiW(); }

    bool operator ==(const ZAttrib& rhs) const
    {
        return (uint64_t)*this == (uint64_t)rhs;
    }

    bool operator !=(const ZAttrib& rhs) const
    {
        return (uint64_t)*this != (uint64_t)rhs;
    }

    ZAttrib& operator |=(uint64_t rhs)
    {
        a |= GET_A(rhs);
        r |= GET_R(rhs);
        g |= GET_G(rhs);
        b |= GET_B(rhs);

        ba |= GET_BA(rhs);
        br |= GET_BR(rhs);
        bg |= GET_BG(rhs);
        bb |= GET_BB(rhs);

        return *this;
    }

    const ZAttrib& operator =(const ZAttrib& rhs)
    {
        Set((uint64_t)rhs);
        return *this;
    }


    //--- setting channels ----------------------------------------------------

    inline void Set(uint64_t col)
    {
        ba = GET_BA(col);
        br = GET_BR(col);
        bg = GET_BG(col);
        bb = GET_BB(col);

        a = GET_A(col);
        r = GET_R(col);
        g = GET_G(col);
        b = GET_B(col);
    }

    inline void SetFG(uint32_t col)
    {
        a = (uint8_t)((col & 0xff000000) >> 24);
        r = (uint8_t)((col & 0x00ff0000) >> 16);
        g = (uint8_t)((col & 0x0000ff00) >> 8);
        b = (uint8_t)(col & 0x000000ff);
    }

    inline void SetBG(uint32_t col)
    {
        ba = (uint8_t)((col & 0xff000000) >> 24);
        br = (uint8_t)((col & 0x00ff0000) >> 16);
        bg = (uint8_t)((col & 0x0000ff00) >> 8);
        bb = (uint8_t)(col & 0x000000ff);
    }

    inline void SetFG(uint8_t _a, uint8_t _r, uint8_t _g, uint8_t _b)
    {
        a = _a;
        r = _r;
        g = _g;
        b = _b;
    }

    inline void SetBG(uint8_t _a, uint8_t _r, uint8_t _g, uint8_t _b)
    {
        ba = _a;
        br = _r;
        bg = _g;
        bb = _b;
    }

    //--- ANSI text <-> channels ----------------------------------------------

    // The 256-color palette (38;5;n / 48;5;n) as ARGB: 0-15 are the basic and bright colors as the
    // cases in FromAnsiImpl map them, 16-231 a 6x6x6 color cube and 232-255 a ramp of grays.
    static uint32_t Ansi256ToARGB(int n)
    {
        static const uint32_t first16[16] =
        {
            0xFF000000, 0xFFFF0000, 0xFF00FF00, 0xFFFFFF00, 0xFF0000FF, 0xFFFF00FF, 0xFF00FFFF, 0xFFFFFFFF,
            0xFF808080, 0xFFFF6060, 0xFF60FF60, 0xFFFFFF60, 0xFF6060FF, 0xFFFF60FF, 0xFF60FFFF, 0xFFFFFFFF
        };

        if (n < 0)
            n = 0;
        if (n > 255)
            n = 255;

        if (n < 16)
            return first16[n];

        if (n < 232)
        {
            static const uint32_t level[6] = { 0, 95, 135, 175, 215, 255 };
            n -= 16;
            return 0xFF000000 | (level[n / 36] << 16) | (level[(n / 6) % 6] << 8) | level[n % 6];
        }

        uint32_t gray = (uint32_t)(8 + (n - 232) * 10);
        return 0xFF000000 | (gray << 16) | (gray << 8) | gray;
    }

    // Parses a run of SGR sequences into this attribute and returns how many characters were
    // consumed (0 if pChars does not begin with a recognized escape). Handles truecolor
    // (38;2/48;2), 256-color (38;5/48;5), the 16 basic colors and the 8 bright ones.
    template<typename CharT>
    int64_t FromAnsiImpl(const CharT* pChars)
    {
        if (!pChars || pChars[0] != L'\x1b')
            return 0;

        int64_t pos = 0;
        bool anyConsumed = false;

        while (pChars[pos] == L'\x1b')
        {
            CharT next = pChars[pos + 1];
            if (next == '[')
            {
                // CSI sequence (SGR)
                pos += 2;
                int codes[20] = { 0 };
                int codeCount = 0;
                int num = 0;
                bool hasNum = false;

                while (pChars[pos])
                {
                    CharT c = pChars[pos];
                    if (c >= '0' && c <= '9')
                    {
                        num = num * 10 + (c - '0');
                        hasNum = true;
                    }
                    else if (c == ';')
                    {
                        if (hasNum && codeCount < 20)
                            codes[codeCount++] = num;
                        num = 0;
                        hasNum = false;
                    }
                    else if (c >= '@' && c <= '~') // final character
                    {
                        if (hasNum && codeCount < 20)
                            codes[codeCount++] = num;

                        if (c == 'm')  // SGR
                        {
                            int i = 0;
                            while (i < codeCount)
                            {
                                int code = codes[i++];
                                switch (code)
                                {
                                case 0:
                                    SetFG(0xFF, 0xFF, 0xFF, 0xFF); // reset FG to white
                                    SetBG(0xFF, 0x00, 0x00, 0x00); // reset BG to black
                                    break;

                                case 1: // bold, ignored
                                    break;

                                case 38: // Foreground extended color
                                    if (i < codeCount)
                                    {
                                        int colorType = codes[i++];
                                        if (colorType == 2 && i + 2 < codeCount) // RGB
                                        {
                                            // RGB color: 38;2;r;g;b
                                            uint8_t R = (uint8_t)codes[i++];
                                            uint8_t G = (uint8_t)codes[i++];
                                            uint8_t B = (uint8_t)codes[i++];
                                            SetFG(0xFF, R, G, B);
                                        }
                                        else if (colorType == 5 && i < codeCount) // 256-color
                                        {
                                            // 256-color: 38;5;n
                                            SetFG(Ansi256ToARGB(codes[i++]));
                                        }
                                    }
                                    break;

                                case 48: // Background extended color
                                    if (i < codeCount)
                                    {
                                        int colorType = codes[i++];
                                        if (colorType == 2 && i + 2 < codeCount) // RGB
                                        {
                                            // RGB color: 48;2;r;g;b
                                            uint8_t R = (uint8_t)codes[i++];
                                            uint8_t G = (uint8_t)codes[i++];
                                            uint8_t B = (uint8_t)codes[i++];
                                            SetBG(0xFF, R, G, B);
                                        }
                                        else if (colorType == 5 && i < codeCount) // 256-color
                                        {
                                            // 256-color: 48;5;n
                                            SetBG(Ansi256ToARGB(codes[i++]));
                                        }
                                    }
                                    break;

                                case 30: SetFG(0xFF, 0x00, 0x00, 0x00); break; // Black
                                case 31: SetFG(0xFF, 0xFF, 0x00, 0x00); break; // Red
                                case 32: SetFG(0xFF, 0x00, 0xFF, 0x00); break; // Green
                                case 33: SetFG(0xFF, 0xFF, 0xFF, 0x00); break; // Yellow
                                case 34: SetFG(0xFF, 0x00, 0x00, 0xFF); break; // Blue
                                case 35: SetFG(0xFF, 0xFF, 0x00, 0xFF); break; // Magenta
                                case 36: SetFG(0xFF, 0x00, 0xFF, 0xFF); break; // Cyan
                                case 37: SetFG(0xFF, 0xFF, 0xFF, 0xFF); break; // White
                                // SGR 39/49 mean the terminal's own default, which is not a color this
                                // class can name, so they map to alpha 0, "not set": the enclosing style
                                // shows through, and ToAnsi emits nothing for that half. Opaque black
                                // instead would override the table background for everything after it.
                                case 39: SetFG(0x00, 0x00, 0x00, 0x00); break; // Default FG, unset
                                case 40: SetBG(0xFF, 0x00, 0x00, 0x00); break; // BG Black
                                case 41: SetBG(0xFF, 0xFF, 0x00, 0x00); break; // BG Red
                                case 42: SetBG(0xFF, 0x00, 0xFF, 0x00); break; // BG Green
                                case 43: SetBG(0xFF, 0xFF, 0xFF, 0x00); break; // BG Yellow
                                case 44: SetBG(0xFF, 0x00, 0x00, 0xFF); break; // BG Blue
                                case 45: SetBG(0xFF, 0xFF, 0x00, 0xFF); break; // BG Magenta
                                case 46: SetBG(0xFF, 0x00, 0xFF, 0xFF); break; // BG Cyan
                                case 47: SetBG(0xFF, 0xFF, 0xFF, 0xFF); break; // BG White
                                case 49: SetBG(0x00, 0x00, 0x00, 0x00); break; // Default BG, unset (see 39)
                                default:
                                    if (code >= 90 && code <= 97)
                                    {
                                        // Bright foreground colors
                                        static const uint32_t brightFg[8] =
                                        {
                                            0xFF808080, 0xFFFF6060, 0xFF60FF60, 0xFFFFFF60,
                                            0xFF6060FF, 0xFFFF60FF, 0xFF60FFFF, 0xFFFFFFFF
                                        };
                                        SetFG(brightFg[code - 90]);
                                    }
                                    else if (code >= 100 && code <= 107)
                                    {
                                        // Bright background colors
                                        static const uint32_t brightBg[8] =
                                        {
                                            0xFF808080, 0xFFFF6060, 0xFF60FF60, 0xFFFFFF60,
                                            0xFF6060FF, 0xFFFF60FF, 0xFF60FFFF, 0xFFFFFFFF
                                        };
                                        SetBG(brightBg[code - 100]);
                                    }
                                    break;
                                }
                            }
                        }

                        pos++; // consume final character
                        anyConsumed = true;
                        break;
                    }
                    else
                    {
                        // Invalid inside CSI
                        return anyConsumed ? pos : 0;
                    }
                    pos++;
                }
            }
            else
            {
                // Not recognized
                return anyConsumed ? pos : 0;
            }
        }

        return anyConsumed ? pos : 0;
    }


    inline int64_t FromAnsi(const char* pChars) { return FromAnsiImpl<char>(pChars); }
    int64_t FromAnsi(const wchar_t* pChars) { return FromAnsiImpl<wchar_t>(pChars); }

    std::string ToAnsi() const;
    std::wstring ToAnsiW() const;

    uint32_t FG() const { return (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b; }
    uint32_t BG() const { return (uint32_t)ba << 24 | (uint32_t)br << 16 | (uint32_t)bg << 8 | (uint32_t)bb; }


    // Scales each half toward or away from black, 1.0 leaving it unchanged. Used for the
    // dimmed alternate rows when Style::zebraRows is on.
    void AdjustBrightness(float fNormalizedFG, float fNormalizedBG);

    //--- channels ------------------------------------------------------------
    // Foreground defaults to opaque white, background to alpha 0, i.e. "unset - inherit".

    uint8_t a = 0xFF;
    uint8_t r = 0xFF;
    uint8_t g = 0xFF;
    uint8_t b = 0xFF;

    uint8_t ba = 0;
    uint8_t br = 0; // background
    uint8_t bg = 0; // background
    uint8_t bb = 0; // background
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ColorScheme: one named palette, with a color for each semantic role. Code says "this is an error" and the
// active scheme decides what that looks like.
//
// A role left at 0 (alpha 0) is unset and draws without color, as in the "bare" and "mono" schemes. See
// Style::GetSchemes for the built-in set and Style::ApplyScheme for how one is installed.
struct ColorScheme
{
    std::wstring name;
    ZAttrib defaultText;
    ZAttrib title;
    ZAttrib section;
    ZAttrib subsection;
    ZAttrib param;
    ZAttrib warning;
    ZAttrib error;
    ZAttrib border;
    ZAttrib good;
    ZAttrib highlight;
    ZAttrib highlightBG;
    ZAttrib panelBG;
    ZAttrib subtleText;
};



////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Style: how a piece of text draws: its color, which edge it aligns to, whether it may wrap, and the
// padding around it. Attached to a Table cell, row or column, and resolved per cell by Table::ResolveStyle.
//
// The color is ready-made ANSI text rather than a ZAttrib, because the drawing code concatenates.
// ExtractColor/ExtractStyle go the other way, pulling styling out of a string with escapes already
// embedded.
//
// It also holds the process-wide named styles (Default, Title, Err, ...) and the color schemes.
struct Style
{
    // Indices into a Table::BorderTiles array, and doubling as the alignment values for
    // Style::alignment - where LEFT/CENTER/RIGHT mean what they say and the rest are unused
    // in that role.
    enum eSide : uint8_t
    {
        // sides
        LEFT = 0,
        TOP = 1,
        RIGHT = 2,
        BOTTOM = 3,
        CENTER = 4,

        // corners
        TL = 5,
        TR = 6,
        BL = 7,
        BR = 8,

        // cross connections (intersecting characters)
        XL = 9,
        XT = 10,
        XR = 11,
        XB = 12,
        XC = 13
    };

    enum eWrapping : uint8_t
    {
        NO_WRAP = 0,        // single line only
        CHAR_WRAP = 1,      // break up string by char
        WORD_WRAP = 2       // only wrap on whitespace boundaries
    };

    // How Table::AutosizeColumns divides the available width. UNSPECIFIED gives each column
    // what it asks for and hands the remainder to the last; EVEN_SPACED makes them all equal;
    // PROPORTIONAL leaves narrow columns alone and shares the slack among the wide ones.
    enum eSpacing : uint8_t
    {
        UNSPECIFIED = 0,
        EVEN_SPACED = 1,
        PROPORTIONAL = 2
    };

    enum eZebraRows : uint8_t
    {
        DISABLED    = 0,
        ENABLED     = 1
    };


    Style(std::string _color = {}, eSide _alignment = LEFT, eWrapping _wrapping = CHAR_WRAP, uint8_t _padding = 1, char _padchar = ' ', eSpacing _spacing = UNSPECIFIED, eZebraRows _zebraRows = eZebraRows::DISABLED)
        : Style(SH::s2w(_color), _alignment, _wrapping, _padding, SH::s2w(_padchar), _spacing, _zebraRows) {
    }

    Style(std::wstring _color, eSide _alignment = LEFT, eWrapping _wrapping = CHAR_WRAP, uint8_t _padding = 1, wchar_t _padchar = L' ', eSpacing _spacing = UNSPECIFIED, eZebraRows _zebraRows = eZebraRows::DISABLED);
    Style(eSide _alignment);
    Style(eWrapping _wrapping);

    friend std::wostream& operator <<(std::wostream& os, Style& style);

    std::wstring        color_w() const { return color; }
    std::string         color_a() const { return SH::w2s(color); }

    // The color in the build's character width. A member rather than a macro, since a global #define col()
    // breaks any other use of that name.
#ifdef _UNICODE
    std::wstring        col() const { return color_w(); }
#else
    std::string         col() const { return color_a(); }
#endif


    //--- the style itself ----------------------------------------------------
    // spacing and zebraRows only mean anything on a Table's tableStyle - they describe the
    // table as a whole, not an individual cell.

    std::wstring        color;                      // ready-made ANSI sequence, empty for uncolored
    eSide               alignment = LEFT;
    eWrapping           wrapping = CHAR_WRAP;
    uint8_t             padding = 1;                // blank columns on each side, inside the cell
    wchar_t             padchar = L' ';
    eSpacing            spacing = UNSPECIFIED;
    eZebraRows          zebraRows = DISABLED;

    //--- reading style back out of already-styled text -----------------------

    bool                ExtractColor(const std::wstring& s);
    static bool         ExtractStyle(const std::wstring& s, std::wstring& ansi, std::wstring& rest);  // if a string starts with an ansi sequence split it out

    bool                AdjustAnsiBrightness(float fNormalizedFG, float fNormalizedBG);
    static bool         AdjustAnsiBrightness(std::wstring& s, float fNormalizedFG, float fNormalizedBG);    // adjusts the foreground/background colors higher or lower by a percentage of original

    //--- the process-wide named styles ---------------------------------------
    // One per ColorScheme role. Reach for these through the ANSI_* macros below rather than by
    // name, so that the build's character width is handled for you. Rewritten wholesale by
    // ApplyScheme when the user selects a scheme.

static Style Default;
static Style Title;
static Style Section;
static Style Subsection;
static Style Param;
static Style Warn;
static Style Err;
static Style Border;
static Style Good;          // success / match indicators
static Style Highlight;     // search highlight foreground
static Style Highlight_bg;  // search highlight background
static Style Panel_bg;
static Style Subtle;


    [[maybe_unused]] static void ResetCols()            // reset to built-in default scheme
    {
       // Default is the baseline every other style is restored to, so it has to name both halves: a
       // foreground on its own can't clear a background set by something else.
       Default.color        = ANSI_WHITE_W ANSI_BG_DEFAULT_W;
       Title.color          = ANSI_ORANGE_W;
       Section.color        = ANSI_ORANGE_W;
       Subsection.color     = ANSI_CYAN_W;
       Warn.color           = ANSI_ORANGE_W;
       Param.color          = ANSI_YELLOW_W;
       Err.color            = ANSI_RED_W;
       Border.color         = ANSI_BLUE_W;
       Good.color           = ANSI_GREEN_W;
       Highlight.color      = ANSI_BLACK_W;
       Highlight_bg.color   = ANSI_BG_YELLOW_W;
       Panel_bg.color       = L"\x1b[48;2;26;26;42m";
       Subtle.color         = L"\x1b[38;2;128;128;138m";

    };

    // Clears every role, Panel_bg included - anything left set would keep emitting escapes into
    // output that is meant to carry none.
    [[maybe_unused]] static void DisableCols()          // disable colored output
    {
        Default.color.clear();
        Title.color.clear();
        Section.color.clear();
        Subsection.color.clear();
        Warn.color.clear();
        Param.color.clear();
        Err.color.clear();
        Border.color.clear();
        Good.color.clear();
        Highlight.color.clear();
        Highlight_bg.color.clear();
        Panel_bg.color.clear();
        Subtle.color.clear();

    };

    //--- color scheme support ------------------------------------------------
    // ApplyScheme copies a scheme's roles into the static Styles above, which is what makes a
    // scheme change take effect everywhere at once.

    static void                             ApplyScheme(const ColorScheme& scheme);
    static const ColorScheme                FindScheme(const std::wstring& name);   // case-sensitive; unknown names fall back to the first scheme
    static const std::vector<ColorScheme>&  GetSchemes();

    static ColorScheme current_color_scheme;

};


////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Shorthand for the active scheme's colors. Prefer these to naming the Style statics directly -
// col() resolves to the right character width for the build.


    #define ANSI_DEFAULT        Style::Default.col()         
    #define ANSI_TITLE          Style::Title.col()           
    #define ANSI_SECTION        Style::Section.col()         
    #define ANSI_SUBSECTION     Style::Subsection.col()      
    #define ANSI_PARAM          Style::Param.col()           
    #define ANSI_WARNING        Style::Warn.col()         
    #define ANSI_ERROR          Style::Err.col()           
    #define ANSI_BORDER         Style::Border.col()          
    #define ANSI_GOOD           Style::Good.col()            
    #define ANSI_HIGHLIGHT      Style::Highlight.col()       
    #define ANSI_HIGHLIGHT_BG   Style::Highlight_bg.col()    
    #define ANSI_PANEL_BG       Style::Panel_bg.col()        
    #define ANSI_SUBTLE         Style::Subtle.col()

typedef std::optional<Style>        tOptionalStyle;
typedef std::vector<tOptionalStyle> tOptionalStyleArray;
