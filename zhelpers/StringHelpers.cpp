#include "StringHelpers.h"
#include "DebugHelpers.h"
#include <stdint.h>
#include <inttypes.h>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <fstream>
#include <format>
#include <chrono>
#include <ctime>
#include <stdexcept>
#include <cctype>
#include <cwctype>
#include <cstring>
#include <charconv>
#include <filesystem>
#include <unordered_map>

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#else
    #include <locale>
#endif

using namespace std;
namespace fs = std::filesystem;

#ifdef _WIN32
#pragma warning(disable : 4244)
#endif

namespace SH
{
#ifdef _WIN64
    std::wstring s2w(string_view utf8)
    {
        if (utf8.empty())
            return {};

        // an invalid byte comes through as U+FFFD, rather than costing the rest of the text
        int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
        if (len <= 0)
            return {};

        std::wstring wide((size_t)len, L'\0');

        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), wide.data(), len);

        return wide;
    }

    std::string w2s(wstring_view wide)
    {
        if (wide.empty())
            return {};

        int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);     // an unpaired surrogate becomes U+FFFD

        if (len <= 0)
            return {};

        std::string utf8((size_t)len, '\0');

        WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), utf8.data(), len, nullptr, nullptr);

        return utf8;
    }
#else   // ! _WIN64
    std::wstring s2w(string_view utf8)
    {
        std::wstring wide;
        wide.reserve(utf8.size()); // worst case 1:1

        const unsigned char* s = reinterpret_cast<const unsigned char*>(utf8.data());
        const unsigned char* e = s + utf8.size();

        while (s < e)
        {
            uint32_t cp = 0;
            unsigned char c = *s++;

            if (c < 0x80) {
                cp = c;
            }
            else if ((c & 0xE0) == 0xC0 && s < e) {
                cp = ((c & 0x1F) << 6) |
                    (*s++ & 0x3F);
            }
            else if ((c & 0xF0) == 0xE0 && s + 1 < e) {
                cp = ((c & 0x0F) << 12) |
                    ((s[0] & 0x3F) << 6) |
                    ((s[1] & 0x3F));
                s += 2;
            }
            else if ((c & 0xF8) == 0xF0 && s + 2 < e) {
                cp = ((c & 0x07) << 18) |
                    ((s[0] & 0x3F) << 12) |
                    ((s[1] & 0x3F) << 6) |
                    ((s[2] & 0x3F));
                s += 3;
            }
            else {
                // invalid sequence; replace
                wide.push_back(L'?');
                continue;
            }

            if constexpr (sizeof(wchar_t) == 2) {
                // UTF-16
                if (cp <= 0xFFFF) {
                    wide.push_back(static_cast<wchar_t>(cp));
                }
                else {
                    cp -= 0x10000;
                    wchar_t high = static_cast<wchar_t>(0xD800 + (cp >> 10));
                    wchar_t low = static_cast<wchar_t>(0xDC00 + (cp & 0x3FF));
                    wide.push_back(high);
                    wide.push_back(low);
                }
            }
            else {
                // UTF-32
                wide.push_back(static_cast<wchar_t>(cp));
            }
        }
        return wide;
    }

    std::string w2s(wstring_view wide)
    {
        std::string utf8;
        utf8.reserve(wide.size() * 3); // average

        wchar_t pending = 0;  // surrogate-pair accumulator; must not be static (not thread-safe)
        for (wchar_t wc : wide)
        {
            uint32_t cp;

            if constexpr (sizeof(wchar_t) == 2) {
                // Handle surrogate pairs
                if (pending) {
                    if (wc >= 0xDC00 && wc <= 0xDFFF) {
                        cp = 0x10000 + (((pending - 0xD800) << 10) |
                            (wc - 0xDC00));
                        pending = 0;
                    }
                    else {
                        // bad pair; encode both as '?'
                        utf8.push_back('?');
                        cp = wc;
                        pending = 0;
                    }
                }
                else if (wc >= 0xD800 && wc <= 0xDBFF) {
                    pending = wc;
                    continue;
                }
                else {
                    cp = wc;
                }
            }
            else {
                cp = static_cast<uint32_t>(wc);
            }

            if (cp < 0x80) {
                utf8.push_back(static_cast<char>(cp));
            }
            else if (cp < 0x800) {
                utf8.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                utf8.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            else if (cp < 0x10000) {
                utf8.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                utf8.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                utf8.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            else {
                utf8.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                utf8.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                utf8.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                utf8.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }

        return utf8;
    }
#endif



    tStringSet w2s(const tWStringSet& wset)
    {
        tStringSet aset;
        for (const auto& s : wset) { aset.insert(w2s(s)); }
        return aset;
    }

    tWStringSet s2w(const tStringSet& aset)
    {
        tWStringSet wset;
        for (const auto& s : aset) { wset.insert(s2w(s)); }
        return wset;
    }

    tStringList w2s(const tWStringList& wlist)
    {
        tStringList alist;
        for (const auto& s : wlist) { alist.push_back(w2s(s)); }
        return alist;
    }
    
    tWStringList s2w(const tStringList& alist)
    {
        tWStringList wlist;
        for (const auto& s : alist) { wlist.push_back(s2w(s)); }
        return wlist;
    }

    tStringArray w2s(const tWStringArray& warray)
    {
        tStringArray aarray(warray.size());
        for (size_t i = 0; i < warray.size(); i++)
            aarray[i] = w2s(warray[i]);
        return aarray;
    }

    tWStringArray s2w(const tStringArray& aarray)
    {
        tWStringArray warray(aarray.size());
        for (size_t i = 0; i < aarray.size(); i++)
            warray[i] = s2w(aarray[i]);
        return warray;
    }

    string ToHexStringA(uint32_t nVal, bool bIncludeDecimal)
    {
        if (bIncludeDecimal)
            // 8-digit lowercase hex, then decimal
            return std::format("0x{:08x} ({})", nVal, nVal);
        else
            return std::format("0x{:08x}", nVal);
    }

    string ToHexStringA(uint64_t nVal, bool bIncludeDecimal)
    {
        if (bIncludeDecimal)
            // 16-digit uppercase hex, then decimal
            return std::format("0x{:016X} ({})", nVal, nVal);
        else
            return std::format("0x{:016X}", nVal);
    }

    wstring ToHexStringW(uint32_t nVal, bool bIncludeDecimal)
    {
        if (bIncludeDecimal)
            // 8-digit lowercase hex, then decimal
            return std::format(L"0x{:08x} ({})", nVal, nVal);
        else
            return std::format(L"0x{:08x}", nVal);
    }

    wstring ToHexStringW(uint64_t nVal, bool bIncludeDecimal)
    {
        if (bIncludeDecimal)
            // 16-digit uppercase hex, then decimal
            return std::format(L"0x{:016X} ({})", nVal, nVal);
        else
            return std::format(L"0x{:016X}", nVal);
    }

    static bool IsHexDigit(char c)
    {
        return std::isxdigit(static_cast<unsigned char>(c)) != 0;
    }

    static int HexValue(char c)
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    std::vector<uint8_t> FromByteString(const std::string& sText)
    {
        std::vector<uint8_t> out;
        std::string token;

        auto flushToken = [&](void)
            {
                if (token.empty())
                    return;

                const char* p = token.c_str();

                // Skip optional 0x
                if (token.size() >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
                    p += 2;

                std::string hexDigits;
                while (*p)
                {
                    if (IsHexDigit(*p))
                        hexDigits.push_back(*p);
                    ++p;
                }

                // If odd digit count, pad left (e.g. "F" -> "0F")
                if (hexDigits.size() & 1)
                    hexDigits.insert(hexDigits.begin(), '0');

                // Parse pairs
                for (size_t i = 0; i + 1 < hexDigits.size(); i += 2)
                {
                    int hi = HexValue(hexDigits[i]);
                    int lo = HexValue(hexDigits[i + 1]);
                    int v = (hi << 4) | lo;
                    out.push_back(static_cast<uint8_t>(v));
                }

                token.clear();
            };

        for (char c : sText)
        {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == 'x' || c == 'X')
            {
                token.push_back(c);
            }
            else
            {
                flushToken();
            }
        }

        flushToken();
        return out;
    }












    string FromBinA(uint8_t* pBuf, int32_t nLength)
    {
        string sRet;
        for (int32_t i = 0; i < nLength; i++)
        {
            sRet += std::format("{:02X}", pBuf[i]);
        }

        return sRet;
    }

    string	FromIntA(int64_t nVal)
    {
        return std::format("{}", nVal);
    }

    // The whole of a number as a person types it: a sign, commas, 0x hex or a decimal with one
    // point, then optionally a unit from sizeEntryTable. False for anything else, and for what
    // doesn't fit an int64.
    static bool ParseNumber(string s, int64_t& outInt, double& outFloat)
    {
        make_upper(s);
        s.erase(std::remove(s.begin(), s.end(), ','), s.end());

        size_t i = 0;
        bool bNegative = false;
        if (i < s.length() && (s[i] == '-' || s[i] == '+'))
            bNegative = s[i++] == '-';

        int nBase = 10;
        if (s.compare(i, 2, "0X") == 0)
        {
            nBase = 16;
            i += 2;
        }

        const size_t digitsStart = i;
        size_t point = string::npos;
        for (; i < s.length(); i++)
        {
            if (nBase == 16 ? std::isxdigit((unsigned char)s[i]) : std::isdigit((unsigned char)s[i]))
                continue;
            if (s[i] != '.' || nBase != 10 || point != string::npos)
                break;
            point = i;
        }

        const string sDigits = s.substr(digitsStart, i - digitsStart);
        if (sDigits.empty() || sDigits == ".")
            return false;

        int64_t unit = 1;
        if (i < s.length())
        {
            const string sLabel = s.substr(i);
            const sSizeEntry* pEnd = sizeEntryTable + sizeEntryTableSize;
            const sSizeEntry* pEntry = std::find_if(sizeEntryTable, pEnd, [&sLabel](const sSizeEntry& entry) { return sLabel == entry.label; });
            if (pEntry == pEnd)
                return false;
            unit = pEntry->value;
        }

        const string sWhole = sDigits.substr(0, sDigits.find('.'));
        uint64_t whole = 0;
        if (!sWhole.empty() && std::from_chars(sWhole.data(), sWhole.data() + sWhole.size(), whole, nBase).ec != std::errc())
            return false;

        const uint64_t limit = (uint64_t)INT64_MAX + (bNegative ? 1u : 0u);
        if (whole > limit / (uint64_t)unit)
            return false;
        uint64_t magnitude = whole * (uint64_t)unit;

        // "1.5GB" counts the half; the nudge keeps one that should come out whole from truncating short
        if (point != string::npos)
        {
            const double fFraction = std::stod("0" + sDigits.substr(sDigits.find('.')));
            const uint64_t part = (uint64_t)(fFraction * (double)unit + 0.000001);
            if (part > limit - magnitude)
                return false;
            magnitude += part;
        }

        outInt = (int64_t)(bNegative ? 0 - magnitude : magnitude);

        const double fValue = (nBase == 16) ? (double)magnitude : std::stod(sDigits) * (double)unit;
        outFloat = bNegative ? -fValue : fValue;
        return true;
    }

    double ToDouble(string sVal)
    {
        TRY_ALL
        {
            int64_t nValue = 0;
            double fValue = 0;
            if (ParseNumber(sVal, nValue, fValue))
                return fValue;

            return stod(sVal, NULL);    // an exponent, or whatever number it starts with
        }
        CATCH_ALL

        return 0;
    }

    double ToDouble(wstring sVal)
    {
        return ToDouble(w2s(sVal));
    }

    string FromDoubleA(double fVal, int64_t nPrecision)
    {
        if (nPrecision == kAuto)
            return std::format("{}", fVal);
        return std::format("{:.{}f}", fVal, nPrecision);
    }

    wstring FromDoubleW(double fVal, int64_t nPrecision)
    {
        if (nPrecision == kAuto)
            return std::format(L"{}", fVal);
        return std::format(L"{:.{}f}", fVal, nPrecision);
    }

    bool ToBool(wstring msValue)
    {
        make_lower(msValue);
        return  msValue == L"1" ||
                msValue == L"t" ||
                msValue == L"true" ||
                msValue == L"y" ||
                msValue == L"yes" ||
                msValue == L"on";
    }

    void SplitToken(string& sBefore, string& sAfter, string_view token)
    {
        size_t pos = sAfter.find(token);
        if (pos == string::npos)
        {
            sBefore = sAfter;
            sAfter = "";
            return;
        }

        sBefore = sAfter.substr(0, pos);
        sAfter = sAfter.substr(pos + token.length());
    }

    void SplitToken(wstring& sBefore, wstring& sAfter, wstring_view token)
    {
        size_t pos = sAfter.find(token);
        if (pos == string::npos)
        {
            sBefore = sAfter;
            sAfter = L"";
            return;
        }

        sBefore = sAfter.substr(0, pos).c_str();
        sAfter = sAfter.substr(pos + token.length()).c_str();
    }

    string replaceTokens(std::string input, std::string token, string_view value, bool bCaseSensitive)
    {
        string result(input);

        if (token.empty())      // found everywhere, so it would never finish
            return result;

        if (!bCaseSensitive)
        {
            make_lower(input);
            make_lower(token);
        }

        size_t pos = 0;
        while ((pos = input.find(token, pos)) != std::string::npos)
        {
            result.replace(pos, token.length(), value);
            input.replace(pos, token.length(), value);  // keep positions in sync
            pos += value.length();
        }
        return result;
    }

    std::wstring replaceTokens(std::wstring input, std::wstring token, wstring_view value, bool bCaseSensitive)
    {
        wstring result(input);
        if (token.empty())
            return result;

        if (bCaseSensitive == false)
        {
            make_lower(input);
            make_lower(token);
        }

        size_t pos = 0;
        while ((pos = input.find(token, pos)) != std::wstring::npos)
        {
            result.replace(pos, token.length(), value);
            input.replace(pos, token.length(), value);  // keep positions in sync
            pos += value.length();
        }
        return result;
    }


    wstring FormatFriendlyElapsedTimeW(int64_t us, int64_t precision)
    {
        int64_t hours = us / 3600000000LL;
        us %= 3600000000ULL;
        int64_t minutes = us / 60000000LL;
        us %= 60000000ULL;
        int64_t seconds = us / 1000000LL;
        us %= 1000000ULL;

        std::wostringstream oss;
        if (hours > 0)
        {
            oss << hours << L":";
            oss << std::setfill(L'0') << std::setw(2) << minutes << L":";
            oss << std::setfill(L'0') << std::setw(2) << seconds << L".";
        }
        else if (minutes > 0)
        {
            oss << minutes << L":";
            oss << std::setfill(L'0') << std::setw(2) << seconds << L".";
        }
        else
        {
            oss << seconds << L".";
        }

        // Apply precision to microseconds
        if (precision > 6)
            precision = 6;  // Max precision is 6 digits for microseconds
        if (precision <= 0)
            precision = 1; // Minimum precision is 1 digit

        // Calculate the divisor to truncate microseconds to desired precision
        int64_t divisor = 1;
        for (int i = 0; i < (6 - (int)precision); i++)
            divisor *= 10;

        int64_t truncated_us = us / divisor;

        oss << std::setfill(L'0') << std::setw((std::streamsize)precision) << truncated_us;
        return oss.str();
    }

    // Zero decimals once v hits triple digits, one decimal in double digits, two decimals below that.
    static wstring FormatMagnitudeScaledW(double v, const wchar_t* unit)
    {
        int precision = (v < 10.0) ? 2 : (v < 100.0) ? 1 : 0;
        std::wostringstream oss;
        oss << std::fixed << std::setprecision(precision) << v << unit;
        return oss.str();
    }

    wstring FormatFriendlyElapsedAdaptiveW(int64_t us)
    {
        if (us < 0)
            us = 0;

        if (us < 1000)
            return std::to_wstring(us) + L"us";

        if (us < 1000000)
            return FormatMagnitudeScaledW((double)us / 1000.0, L"ms");

        if (us < 60000000)
            return FormatMagnitudeScaledW((double)us / 1000000.0, L"s");

        int64_t totalSeconds = us / 1000000LL;
        int64_t hours = totalSeconds / 3600;
        int64_t minutes = (totalSeconds % 3600) / 60;
        double seconds = (double)(us % 60000000LL) / 1000000.0;

        std::wostringstream oss;
        if (hours > 0)
            oss << hours << L":" << std::setfill(L'0') << std::setw(2) << minutes << L" ";
        else
            oss << minutes << L"m ";

        oss << FormatMagnitudeScaledW(seconds, L"s");
        return oss.str();
    }

    wstring FormatFriendlyBytesW(int64_t nBytes, int64_t sizeType, bool bIncludeBytes)
    {
        switch (sizeType)
        {
        case kKiB:
            return std::format(L"{} KiB", nBytes / kKiB);

        case kMiB:
            return std::format(L"{} MiB", nBytes / kMiB);

        case kGiB:
            return std::format(L"{} GiB", nBytes / kGiB);
        default:
            break;
        }

        wstring ret;
        if (nBytes < kKiB)
        {
            ret = std::format(L"{}B", nBytes);
            bIncludeBytes = false; // already reported in bytes
        }
        else if (nBytes < kMiB)
        {
            ret = std::format(L"{:.1f}KiB", (double)nBytes / (double)kKiB);
        }
        else if (nBytes < kGiB)
        {
            ret = std::format(L"{:.1f}MiB", (double)nBytes / (double)kMiB);
        }
        else if (nBytes < kTiB)
        {
            ret = std::format(L"{:.1f}GiB", (double)nBytes / (double)kGiB);
        }
        else
        {
            ret = std::format(L"{:.1f}TiB", (double)nBytes / (double)kTiB);
        }

        if (bIncludeBytes)
            ret += L" (" + with_commas_w(nBytes) + L")";

        return ret;
    }

    wstring FormatRateW(int64_t bytes, int64_t elapsed_us)
    {
        if (elapsed_us <= 0) return L"---";
        double bps = (double)bytes / ((double)elapsed_us / 1e6);
        if (bps < kKiB) return std::format(L"{:.1f} B/s", bps);
        else if (bps < kMiB) return std::format(L"{:.1f} KiB/s", bps / kKiB);
        else if (bps < kGiB) return std::format(L"{:.1f} MiB/s", bps / kMiB);
        else if (bps < kTiB) return std::format(L"{:.1f} GiB/s", bps / kGiB);
        else                 return std::format(L"{:.1f} TiB/s", bps / kTiB);
    }

    // seconds as "HH:MM:SS" or "MM:SS"
    wstring FormatDurationW(int64_t seconds)
    {
        int64_t h = seconds / 3600;
        int64_t m = (seconds % 3600) / 60;
        int64_t s = seconds % 60;
        if (h > 0) return std::format(L"{:02}:{:02}:{:02}", h, m, s);
        else       return std::format(L"{:02}:{:02}", m, s);
    }

    // 0.734 as "73.4%"
    wstring FormatPercentW(double fraction, int precision)
    {
        return std::format(L"{:.{}f}%", fraction * 100.0, precision);
    }

    // Microseconds since epoch as local date (and time) in the user's locale.
    // Falls back to "2025-05-14 13:42:07" where the locale or time zone database isn't available.
    wstring FormatTimePointW(int64_t us_epoch, bool includeTime)
    {
        auto tp = std::chrono::system_clock::time_point(std::chrono::microseconds(us_epoch));

#ifndef __APPLE__       // its libc++ has no time zones yet
        try
        {
            auto local = std::chrono::zoned_time{ std::chrono::current_zone(), tp };

            if (includeTime)
                return std::format(std::locale(""), L"{:L%x %X}", local);

            return std::format(std::locale(""), L"{:L%x}", local);
        }
        catch (const std::runtime_error&)
        {
        }
#endif

        auto tt = std::chrono::system_clock::to_time_t(tp);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &tt);
#else
        localtime_r(&tt, &tm);
#endif
        if (includeTime)
            return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec);
        return std::format(L"{:04}-{:02}-{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    }

    wstring FormatFriendlyRelativeTimeW(int64_t time_s)
    {
        using namespace std::chrono;


        int64_t now_s = std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1);


        bool future = time_s > now_s;
        int64_t delta = future ? (time_s - now_s) : (now_s - time_s);

        auto suffix = future ? L" from now" : L" ago";

        auto plural = [](int64_t v, const wchar_t* unit)
            {
                return std::format(L"{} {}{}", v, unit, (v == 1 ? L"" : L"s"));
            };

        if (delta < 60)
            return plural(delta, L"second") + suffix;

        delta /= 60; // minutes
        if (delta < 60)
            return plural(delta, L"minute") + suffix;

        delta /= 60; // hours
        if (delta < 24)
            return plural(delta, L"hour") + suffix;

        delta /= 24; // days

        return plural(delta, L"day") + suffix;
    }


    bool Compare(string_view a, string_view b, bool bCaseSensitive)
    {
        if (bCaseSensitive)
            return a.compare(b) == 0;

        return ((a.size() == b.size()) && equal(a.begin(), a.end(), b.begin(), [](auto char1, auto char2) { return to_upper(char1) == to_upper(char2); }));
    }

    bool Compare(std::wstring_view a, std::wstring_view b, bool bCaseSensitive)
    {
        if (bCaseSensitive)
            return a.compare(b) == 0;

        return ((a.size() == b.size()) && equal(a.begin(), a.end(), b.begin(), [](auto char1, auto char2) { return to_upper(char1) == to_upper(char2); }));
    }


    bool StartsWith(string_view a, string_view prefix, bool bCaseSensitive)
    {
        if (a.length() < prefix.length())
            return false;
        if (bCaseSensitive)
            return a.substr(0, prefix.length()) == prefix;
        return equal(prefix.begin(), prefix.end(), a.begin(), [](auto c1, auto c2) { return to_upper(c1) == to_upper(c2); });
    }

    bool StartsWith(wstring_view a, wstring_view prefix, bool bCaseSensitive)
    {
        if (a.length() < prefix.length())
            return false;
        if (bCaseSensitive)
            return a.substr(0, prefix.length()) == prefix;
        return equal(prefix.begin(), prefix.end(), a.begin(), [](auto c1, auto c2) { return to_upper(c1) == to_upper(c2); });
    }

    bool EndsWith(string_view a, string_view suffix, bool bCaseSensitive)
    {
        if (a.size() < suffix.size())
            return false;
        size_t offset = a.size() - suffix.size();
        if (bCaseSensitive)
            return a.substr(offset) == suffix;
        return equal(suffix.begin(), suffix.end(), a.begin() + (ptrdiff_t)offset, [](auto c1, auto c2) { return to_upper(c1) == to_upper(c2); });
    }

    bool EndsWith(wstring_view a, wstring_view suffix, bool bCaseSensitive)
    {
        if (a.size() < suffix.size())
            return false;
        size_t offset = a.size() - suffix.size();
        if (bCaseSensitive)
            return a.substr(offset) == suffix;
        return equal(suffix.begin(), suffix.end(), a.begin() + (ptrdiff_t)offset, [](auto c1, auto c2) { return to_upper(c1) == to_upper(c2); });
    }

    int64_t Find(string_view a, string_view sub, bool bCaseSensitive, int64_t startpos)
    {
        if (sub.empty())
            return string::npos;

        if (startpos >= (int64_t)a.size())
            return (int64_t)string::npos;

        if (bCaseSensitive)
            return (int64_t)a.find(sub, (size_t)startpos);

        auto it = std::search(a.begin() + (ptrdiff_t)startpos, a.end(), sub.begin(), sub.end(), [](char ch1, char ch2) { return to_upper(ch1) == to_upper(ch2); });
        if (it == a.end())
            return string::npos;
        return (int64_t)std::distance(a.begin(), it);
    }

    int64_t Find(wstring_view a, wstring_view sub, bool bCaseSensitive, int64_t startpos)
    {
        if (sub.empty())
            return string::npos;

        if (startpos >= (int64_t)a.size())
            return (int64_t)string::npos;

        if (bCaseSensitive)
            return (int64_t)a.find(sub, (size_t)startpos);

        auto it = std::search(a.begin() + (ptrdiff_t)startpos, a.end(), sub.begin(), sub.end(), [](wchar_t ch1, wchar_t ch2) { return to_upper(ch1) == to_upper(ch2); });
        if (it == a.end())
            return wstring::npos;
        return (int64_t)std::distance(a.begin(), it);
    }

    bool Contains(string_view a, string_view sub, bool bCaseSensitive)
    {
        if (bCaseSensitive)
            return a.find(sub) != string::npos;

        auto it = std::search(a.begin(), a.end(), sub.begin(), sub.end(), [](char ch1, char ch2) { return to_upper(ch1) == to_upper(ch2); });
        return it != a.end();
    }

    bool Contains(wstring_view a, wstring_view sub, bool bCaseSensitive)
    {
        if (bCaseSensitive)
            return a.find(sub) != wstring::npos;

        auto it = std::search(a.begin(), a.end(), sub.begin(), sub.end(), [](wchar_t ch1, wchar_t ch2) { return to_upper(ch1) == to_upper(ch2); });
        return it != a.end();
    }

    // Converts user readable numbers into ints
    // Supports hex (0x12345)
    // Strips commas (1,000,000)
    // Supports trailing scaling labels  (k, kb, kib, m, mb, mib, etc.)
    int64_t ToInt(string sReadable)
    {
        TRY_ALL
        {
            // "4 GiB" reads as "4GiB"
            sReadable.erase(std::remove_if(sReadable.begin(), sReadable.end(), [](char c) { return c == ',' || std::isspace((unsigned char)c); }), sReadable.end());

            int64_t nValue = 0;
            double fValue = 0;
            if (ParseNumber(sReadable, nValue, fValue))
                return nValue;

            // not wholly a number, so whatever number it starts with
            const bool bHex = sReadable.starts_with("0x") || sReadable.starts_with("0X");
            return strtoll(sReadable.c_str(), NULL, bHex ? 16 : 10);
        }
        CATCH_ALL

        return 0;
    }

    bool IsANumber(std::string sReadable)
    {
        TRY_ALL
        {
            int64_t nValue = 0;
            double fValue = 0;
            return ParseNumber(sReadable, nValue, fValue);
        }
        CATCH_ALL

        return false;
    }



    string FromVector(tStringArray& stringVector, const char token)
    {
        string msValue;
        for (uint32_t i = 0; i < stringVector.size(); i++)
        {
            ASSERT(stringVector[i].find(token) == string::npos);   // cannot encode extended ascii character token

            if (!stringVector[i].empty())
            {
                msValue += stringVector[i] + token;
            }
        }

        if (!msValue.empty())
            msValue = msValue.substr(0, msValue.length() - 1);	// remove the trailing token

        return msValue;
    }

    wstring FromVector(tWStringArray& stringVector, const wchar_t token)
    {
        wstring msValue;
        for (uint32_t i = 0; i < stringVector.size(); i++)
        {
            ASSERT(stringVector[i].find(token) == wstring::npos);   // cannot encode extended ascii character token

            if (!stringVector[i].empty())
            {
                msValue += stringVector[i] + token;
            }
        }

        if (!msValue.empty())
            msValue = msValue.substr(0, msValue.length() - 1);	// remove the trailing token

        return msValue;
    }

    void ToVector(const string& sEncoded, tStringArray& outStringVector, const char token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::string::npos)
        {
            outStringVector.push_back(sEncoded.substr(previous, current - previous));
            previous = current + 1;
            current = sEncoded.find(token, previous);
        }
        outStringVector.push_back(sEncoded.substr(previous, current - previous));
    }

    void ToVector(const wstring& sEncoded, tWStringArray& outStringVector, const wchar_t token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::wstring::npos)
        {
            outStringVector.push_back(sEncoded.substr(previous, current - previous));
            previous = current + 1;
            current = sEncoded.find(token, previous);
        }
        outStringVector.push_back(sEncoded.substr(previous, current - previous));
    }

    wstring FromList(const tWStringList& stringList, const wchar_t token)
    {
        wstring msValue;
        for (auto& s : stringList)
        {
            ASSERT(s.find(token) == wstring::npos);   // cannot encode extended ascii character token

            if (!s.empty())
            {
                msValue += s + token;
            }
        }

        if (!msValue.empty())
            msValue = msValue.substr(0, msValue.length() - 1);	// remove the trailing token

        return msValue;
    }

    string FromList(const tStringList& stringList, const char token)
    {
        string msValue;
        for (auto& s : stringList)
        {
            ASSERT(s.find(token) == string::npos);   // cannot encode extended ascii character token

            if (!s.empty())
            {
                msValue += s + token;
            }
        }

        if (!msValue.empty())
            msValue = msValue.substr(0, msValue.length() - 1);	// remove the trailing token

        return msValue;
    }

    void ToList(const wstring& sEncoded, tWStringList& stringList, const wchar_t token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::wstring::npos)
        {
            stringList.push_back(sEncoded.substr(previous, current - previous));
            previous = current + 1;
            current = sEncoded.find(token, previous);
        }
        stringList.push_back(sEncoded.substr(previous, current - previous));
    }

    void ToList(const string& sEncoded, tStringList& stringList, const char token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::string::npos)
        {
            stringList.push_back(sEncoded.substr(previous, current - previous));
            previous = current + 1;
            current = sEncoded.find(token, previous);
        }
        stringList.push_back(sEncoded.substr(previous, current - previous));
    }



    string FromSet(const tStringSet& stringSet, const char token)
    {
        string msValue;
        for (auto s : stringSet)
        {
            ASSERT(s.find(token) == string::npos);   // cannot encode extended ascii character token

            if (!s.empty())
            {
                msValue += s + token;
            }
        }

        if (!msValue.empty())
            msValue = msValue.substr(0, msValue.length() - 1);	// remove the trailing token

        return msValue;
    }

    void ToSet(const std::string& sEncoded, tStringSet& outStringSet, const char token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::string::npos)
        {
            outStringSet.insert(sEncoded.substr(previous, current - previous));
            previous = current + 1;
            current = sEncoded.find(token, previous);
        }
        outStringSet.insert(sEncoded.substr(previous, current - previous));
    }


    wstring FromSet(const tWStringSet& stringSet, const wchar_t token)
    {
        wstring msValue;
        for (auto s : stringSet)
        {
            ASSERT(s.find(token) == wstring::npos);   // cannot encode extended ascii character token

            if (!s.empty())
            {
                msValue += s + token;
            }
        }

        if (!msValue.empty())
            msValue = msValue.substr(0, msValue.length() - 1);	// remove the trailing token

        return msValue;
    }

    void ToSet(const std::wstring& sEncoded, tWStringSet& outStringSet, const wchar_t token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::wstring::npos)
        {
            outStringSet.insert(sEncoded.substr(previous, current - previous));
            previous = current + 1;
            current = sEncoded.find(token, previous);
        }
        outStringSet.insert(sEncoded.substr(previous, current - previous));
    }


    string FromMap(const map<string, string>& stringMap, const char token)
    {
        string sReturn;
        for (map<string, string>::const_iterator it = stringMap.begin(); it != stringMap.end(); it++)
        {
            string msKey = (*it).first;
            string msValue = (*it).second;

            if (msKey.find(token) != string::npos ||
                msValue.find(token) != string::npos ||
                msKey.find(kCharEqualityTokenA) != string::npos ||
                msValue.find(kCharEqualityTokenA) != string::npos)
            {
                ASSERT(false);
                cerr << "Converting to a string array doesn't support extended ascii characters.\n";
                return "";
            }
            if (!msKey.empty())
                sReturn += msKey + kCharEqualityTokenA + msValue + token;
        }

        if (!sReturn.empty())
            sReturn = sReturn.substr(0, sReturn.length() - 1);	// remove the trailing token

        return sReturn;
    }

    wstring FromMap(const map<wstring, wstring>& stringMap, const wchar_t token)
    {
        wstring sReturn;
        for (map<wstring, wstring>::const_iterator it = stringMap.begin(); it != stringMap.end(); it++)
        {
            wstring msKey = (*it).first;
            wstring msValue = (*it).second;

            if (msKey.find(token) != wstring::npos ||
                msValue.find(token) != wstring::npos ||
                msKey.find(kCharEqualityTokenW) != wstring::npos ||
                msValue.find(kCharEqualityTokenW) != wstring::npos)
            {
                ASSERT(false);
                cerr << "Converting to a string array doesn't support extended ascii characters.\n";
                return {};
            }
            if (!msKey.empty())
                sReturn += msKey + kCharEqualityTokenW + msValue + token;
        }

        if (!sReturn.empty())
            sReturn = sReturn.substr(0, sReturn.length() - 1);	// remove the trailing token

        return sReturn;
    }

    void ToMap(const string& sEncoded, map<string, string>& outStringMap, const char token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::string::npos)
        {
            std::size_t equalIndex = sEncoded.find(kCharEqualityTokenA, previous);
            if (equalIndex < current)    // an entry without one is skipped
            {
                // substr takes a length, not an end position
                string msKey(sEncoded.substr(previous, equalIndex - previous));
                string sVal(sEncoded.substr(equalIndex + 1, current - (equalIndex + 1)));
                outStringMap[msKey] = sVal;
            }

            previous = current + 1;
            current = sEncoded.find(token, previous);
        }

        // final value - no trailing token, so the value runs to the end of the string
        std::size_t equalIndex = sEncoded.find(kCharEqualityTokenA, previous);
        if (equalIndex != std::string::npos)
        {
            string msKey(sEncoded.substr(previous, equalIndex - previous));
            string sVal(sEncoded.substr(equalIndex + 1));
            outStringMap[msKey] = sVal;
        }
    }

    void ToMap(const wstring& sEncoded, map<wstring, wstring>& outStringMap, const wchar_t token)
    {
        std::size_t current, previous = 0;

        current = sEncoded.find(token);
        while (current != std::wstring::npos)
        {
            std::size_t equalIndex = sEncoded.find(kCharEqualityTokenW, previous);
            if (equalIndex < current)    // an entry without one is skipped
            {
                // substr takes a length, not an end position
                wstring msKey(sEncoded.substr(previous, equalIndex - previous));
                wstring sVal(sEncoded.substr(equalIndex + 1, current - (equalIndex + 1)));
                outStringMap[msKey] = sVal;
            }

            previous = current + 1;
            current = sEncoded.find(token, previous);
        }

        // final value - no trailing token, so the value runs to the end of the string
        std::size_t equalIndex = sEncoded.find(kCharEqualityTokenW, previous);
        if (equalIndex != std::wstring::npos)
        {
            wstring msKey(sEncoded.substr(previous, equalIndex - previous));
            wstring sVal(sEncoded.substr(equalIndex + 1));
            outStringMap[msKey] = sVal;
        }
    }

    bool ContainsWhitespace(string_view s, bool bSkipQuotes)
    {
        if (bSkipQuotes)
        {
            for (size_t i = 0; i < s.length(); i++)
            {
                char c = s[i];
                if (std::isspace((uint8_t)c))
                    return true;
                if (c == '\'' || c == '\"')
                {
                    size_t match = (size_t)FindMatching(s, (int64_t)i);     // skip quote
                    if (match != string::npos)
                        i = match;
                }
            }

            return false;
        }

        return std::any_of(s.begin(), s.end(), [](char c) { return std::isspace((uint8_t)(c)); });
    }

    bool ContainsWhitespace(wstring_view s, bool bSkipQuotes)
    {
        if (bSkipQuotes)
        {
            for (size_t i = 0; i < s.length(); i++)
            {
                wchar_t c = s[i];
                if (std::iswspace(c))
                    return true;
                if (c == L'\'' || c == L'\"')
                {
                    size_t match = (size_t)FindMatching(s, (int64_t)i);     // skip quote
                    if (match != string::npos)
                        i = match;
                }
            }

            return false;
        }

        return std::any_of(s.begin(), s.end(), [](wchar_t c) { return std::iswspace(c) != 0; });
    }


    // 0 for a character that doesn't open anything
    static char ClosingFor(wchar_t opening)
    {
        switch (opening)
        {
        case L'\"': return '\"';
        case L'\'': return '\'';
        case L'{':  return '}';
        case L'[':  return ']';
        case L'<':  return '>';
        case L'(':  return ')';
        case L'`':  return '`';
        default:    return 0;
        }
    }

    // found remembers each opener's result. Without it an opener that never closes is rescanned by
    // every one around it, which doubles the work with each.
    template <typename View>
    static size_t MatchFrom(View s, size_t i, std::unordered_map<size_t, size_t>& found)
    {
        auto it = found.find(i);
        if (it != found.end())
            return it->second;

        const auto end = (typename View::value_type)ClosingFor((wchar_t)s[i]);
        size_t result = View::npos;
        for (size_t j = i + 1; j < s.length(); j++)
        {
            if (s[j] == end)
            {
                result = j;
                break;
            }

            if (ClosingFor((wchar_t)s[j]))   // another enclosure is skipped whole, if it closes
            {
                size_t match = MatchFrom(s, j, found);
                if (match != View::npos)
                    j = match;
            }
        }

        found[i] = result;
        return result;
    }

    int64_t FindMatching(string_view s, int64_t i)
    {
        if (i < 0 || (size_t)i >= s.length() || !ClosingFor((wchar_t)s[(size_t)i]))
            return (int64_t)string::npos;

        std::unordered_map<size_t, size_t> found;
        return (int64_t)MatchFrom(s, (size_t)i, found);
    }

    int64_t FindMatching(wstring_view s, int64_t i)
    {
        if (i < 0 || (size_t)i >= s.length() || !ClosingFor(s[(size_t)i]))
            return (int64_t)wstring::npos;

        std::unordered_map<size_t, size_t> found;
        return (int64_t)MatchFrom(s, (size_t)i, found);
    }


#ifdef _DEBUG
    class FindMatchingUnitTest
    {
    public:
        FindMatchingUnitTest()
        {
            // empty
            string s1("");
            ASSERT(FindMatching(s1, 0) == (int64_t)string::npos);
            ASSERT(FindMatching(s1, 6) == (int64_t)string::npos);

            string s2("<>");
            ASSERT(FindMatching(s2, 0) == 1);
            ASSERT(FindMatching(s2, 1) == (int64_t)string::npos);

            string s3("<test>");
            ASSERT(FindMatching(s3, 0) == 5);
            ASSERT(FindMatching(s3, 1) == (int64_t)string::npos);

            string s4("[enclose<>enclose]");
            ASSERT(FindMatching(s4, 0) == 17);

            string s5("[< <<>><<<>>> >]");
            ASSERT(FindMatching(s5, 0) == 15);
            ASSERT(FindMatching(s5, 1) == 14);

            string s6("[Dave's Crabshack]");
            ASSERT(FindMatching(s6, 0) == 17);
            ASSERT(FindMatching(s6, 6) == (int64_t)string::npos);



            // malformed tests
            string m1("<");
            ASSERT(FindMatching(m1, 0) == (int64_t)string::npos);

            string m2("<<blah>");   // malformed
            ASSERT(FindMatching(m2, 0) == (int64_t)string::npos);
            ASSERT(FindMatching(m2, 1) == 6);   // however if we look for enclosure starting with second, that should work

            string m3("{}\"\'blah\'<>");    // no closing '"'
            ASSERT(FindMatching(m3, 1) == (int64_t)string::npos);    // starting on a '}' is not correct
            ASSERT(FindMatching(m3, 2) == (int64_t)string::npos);
        }
    };

    FindMatchingUnitTest gFindMatchingUnitTestInstance;

#endif
    bool Load(const std::filesystem::path& path, std::wstring& outWide)
    {
        std::string utf8;
        if (!Load(path, utf8))
            return false;

        outWide = s2w(utf8);
        return true;
    }

    bool Load(const std::filesystem::path& path, std::string& outUtf8)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;

        std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

        const uint8_t* data = reinterpret_cast<const uint8_t*>(bytes.data());
        int64_t size = (int64_t)bytes.size();

        return BinaryDataToUTF8(data, size, outUtf8);
    }

    bool BinaryDataToUTF8(const uint8_t* data, int64_t size, std::string& outUtf8)
    {
        Encoding encoding = DetectEncodingWithHeuristics(data, size);

        // Skip BOM
        if (encoding == Encoding::UTF8 && size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        {
            data += 3;
            size -= 3;
        }
        else if (size >= 2 && ((encoding == Encoding::UTF16_LE && data[0] == 0xFF && data[1] == 0xFE) || (encoding == Encoding::UTF16_BE && data[0] == 0xFE && data[1] == 0xFF)))
        {
            data += 2;
            size -= 2;
        }
        else if ((encoding == Encoding::UTF32_LE || encoding == Encoding::UTF32_BE) && size >= 4)
        {
            data += 4;
            size -= 4;
        }

        switch (encoding)
        {
        case Encoding::UTF8:
            outUtf8.assign(reinterpret_cast<const char*>(data), (size_t)size);
            return true;

        case Encoding::UTF16_LE:
        case Encoding::UTF16_BE:
        {
            std::wstring wide = Utf16BytesToWString(data, size, encoding);
            outUtf8 = w2s(wide);
            return true;
        }

        case Encoding::UTF32_LE:
        case Encoding::UTF32_BE:
        {
            std::wstring wide = Utf32BytesToWString(data, size, encoding);
            outUtf8 = w2s(wide);
            return true;
        }

        case Encoding::ASCII_OR_UNKNOWN:
        default:
            // treat as UTF-8
            outUtf8.assign(reinterpret_cast<const char*>(data), (size_t)size);
            return true;
        }
    }


    bool Save(const std::filesystem::path& path, string_view utf8)
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file)
            return false;

        file.write(utf8.data(), (int64_t)utf8.size());
        file.close();   // flushes, so a full disk shows up here
        return !file.fail();
    }

    bool Save(const std::filesystem::path& path, wstring_view wide)
    {
        return Save(path, w2s(wide));
    }




    std::wstring Utf16BytesToWString(const uint8_t* data, int64_t byteCount, Encoding encoding)
    {
        if (!data || byteCount < 2)
            return {};

        size_t charCount = (size_t)byteCount / 2;
        std::wstring out;
        out.resize(charCount);

        if (encoding == Encoding::UTF16_LE)
        {
            for (size_t i = 0; i < charCount; ++i)
            {
                uint16_t lo = data[i * 2 + 0];
                uint16_t hi = data[i * 2 + 1];
                out[i] = static_cast<wchar_t>((hi << 8) | lo);
            }
        }
        else // UTF16_BE
        {
            for (size_t i = 0; i < charCount; ++i)
            {
                uint16_t hi = data[i * 2 + 0];
                uint16_t lo = data[i * 2 + 1];
                out[i] = static_cast<wchar_t>((hi << 8) | lo);
            }
        }

        return out;
    }

    std::wstring Utf32BytesToWString(const uint8_t* data, int64_t byteCount, Encoding encoding)
    {
        if (!data || byteCount < 4)
            return {};

        size_t charCount = (size_t)byteCount / 4;
        std::wstring out;
        out.reserve(charCount * 2); // worst case: every codepoint needs a surrogate pair

        for (size_t i = 0; i < charCount; ++i)
        {
            uint32_t cp;
            if (encoding == Encoding::UTF32_LE)
            {
                cp = (uint32_t)data[i * 4 + 0]
                    | (uint32_t)data[i * 4 + 1] << 8
                    | (uint32_t)data[i * 4 + 2] << 16
                    | (uint32_t)data[i * 4 + 3] << 24;
            }
            else // UTF32_BE
            {
                cp = (uint32_t)data[i * 4 + 0] << 24
                    | (uint32_t)data[i * 4 + 1] << 16
                    | (uint32_t)data[i * 4 + 2] << 8
                    | (uint32_t)data[i * 4 + 3];
            }

            // UTF-32 codepoint to UTF-16 (wchar_t on Windows)
            if (cp <= 0xFFFF)
            {
                out += static_cast<wchar_t>(cp);
            }
            else if (cp <= 0x10FFFF)
            {
                // Surrogate pair
                cp -= 0x10000;
                out += static_cast<wchar_t>(0xD800 + (cp >> 10));
                out += static_cast<wchar_t>(0xDC00 + (cp & 0x3FF));
            }
            // else: invalid codepoint, skip
        }

        return out;
    }

    bool IsValidUTF8(const uint8_t* buffer, int64_t size)
    {
        size_t i = 0;
        while (i < (size_t)size) 
        {
            if (buffer[i] <= 0x7F) 
            {
                i++;  // ASCII character
            }
            else if ((buffer[i] & 0xE0) == 0xC0) 
            {
                // 2-byte sequence
                if (i + 1 >= (size_t)size || (buffer[i + 1] & 0xC0) != 0x80)
                    return false;
                i += 2;
            }
            else if ((buffer[i] & 0xF0) == 0xE0) 
            {
                // 3-byte sequence
                if (i + 2 >= (size_t)size || (buffer[i + 1] & 0xC0) != 0x80 || (buffer[i + 2] & 0xC0) != 0x80)
                    return false;
                i += 3;
            }
            else if ((buffer[i] & 0xF8) == 0xF0) 
            {
                // 4-byte sequence
                if (i + 3 >= (size_t)size || (buffer[i + 1] & 0xC0) != 0x80 || (buffer[i + 2] & 0xC0) != 0x80 || (buffer[i + 3] & 0xC0) != 0x80)
                    return false;
                i += 4;
            }
            else 
            {
                return false;  // Invalid UTF-8
            }
        }
        return true;
    }

    bool LooksLikeUTF16(const uint8_t* buffer, int64_t size) 
    {
        if (size < 2 || size % 2 != 0) 
            return false;

        // Check for null bytes pattern typical of UTF-16 (every other byte for ASCII range)
        int nullCount = 0;
        for (int64_t i = 1; i < std::min<int64_t>((int64_t)size, 100); i += 2) 
        {
            if (buffer[(size_t)i - 1] == 0) return false;     // zeros on both sides is binary data
            if (buffer[(size_t)i] == 0) nullCount++;
        }
        return nullCount > ((std::min<int64_t>((int64_t)size, 100) / 2) * 7)/10;  // 70% threshold
    }

    Encoding DetectEncodingWithHeuristics(const uint8_t* buffer, int64_t size) 
    {
        if (size >= 3 && buffer[0] == 0xEF && buffer[1] == 0xBB && buffer[2] == 0xBF)
            return Encoding::UTF8;

        // UTF-32 first, since its LE BOM starts with UTF-16's
        if (size >= 4 && buffer[0] == 0xFF && buffer[1] == 0xFE && buffer[2] == 0x00 && buffer[3] == 0x00)
            return Encoding::UTF32_LE;

        if (size >= 4 && buffer[0] == 0x00 && buffer[1] == 0x00 && buffer[2] == 0xFE && buffer[3] == 0xFF)
            return Encoding::UTF32_BE;

        if (size >= 2 && buffer[0] == 0xFF && buffer[1] == 0xFE)
            return Encoding::UTF16_LE;

        if (size >= 2 && buffer[0] == 0xFE && buffer[1] == 0xFF)
            return Encoding::UTF16_BE;

        // No BOM - use heuristics. UTF-16 first, since ASCII in UTF-16 is also valid UTF-8.
        if (LooksLikeUTF16(buffer, size)) 
        {
            return Encoding::UTF16_LE;  // Assume little-endian on Windows
        }
        if (IsValidUTF8(buffer, size))
        {
            return Encoding::UTF8;
        }

        return Encoding::ASCII_OR_UNKNOWN;  // Assume ASCII/ANSI
    }
}
