//////////////////////////////////////////////////////////////////////////////////////////////////
// StringHelpers
// Purpose: A collection of string formatting and conversion utilities.
//
// Roughly in the order they appear:
//   - case conversion, ASCII only and deliberately not locale-aware
//   - widening/narrowing between std::string (UTF-8) and std::wstring
//   - parsing text into values, and rendering values back as text
//   - human-readable formatting: byte sizes, rates, percentages, durations, timestamps
//   - packing containers into a single delimited string and back out again
//   - searching and comparing, with an optional case-insensitive mode throughout
//   - loading and saving whole text files
//   - encoding: BOM/heuristic detection, UTF conversion, terminal display width, URL escaping
//
// Naming convention: functions that deal in text come in A (narrow/UTF-8) and W (wide) pairs
// with an unsuffixed alias resolving to whichever matches the UNICODE build setting. Where a
// function takes a value rather than text there is usually only one, taking or returning wide.
//
// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#pragma once

#include <stdint.h>
#include <string>
#include <concepts>
#include <optional>
#include <algorithm>
#include <filesystem>
#include <list>
#include <vector>
#include <map>
#include <set>

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#endif

#ifndef _T

#ifdef UNICODE
    #define _T(x) L##x
#else
    #define _T(x) x
#endif // _UNICODE

#endif // _T

typedef std::set<std::string>   tStringSet;
typedef std::list<std::string>  tStringList;
typedef std::vector<std::string> tStringArray;

typedef std::set<std::wstring>   tWStringSet;
typedef std::list<std::wstring>  tWStringList;
typedef std::vector<std::wstring> tWStringArray;


namespace SH
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Delimiters used by the container packing functions (FromVector/ToList/FromMap/...). Obscure
    // characters, so that packed payloads survive strings containing commas, tabs or pipes. Split separates
    // elements; Equality separates a map's key from its value.

    const wchar_t kCharSplitTokenW = L'∎';
    const wchar_t kCharEqualityTokenW = L'Ξ';

    const char kCharSplitTokenA = (const char) -77; // extended ascii character |
    const char kCharEqualityTokenA = (const char)-9; // extended ascii character


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Size units: decimal (kKB = 1000) and binary (kKiB = 1024). Pass one as the sizeType to
    // FormatFriendlyBytes to pin the scale, or kAuto to let it choose. ToInt and IsANumber use the parallel
    // sizeEntryTable to recognize a trailing unit on input such as "4GiB".

    static const int64_t kAuto = 0LL;
    static const int64_t kBytes = 1LL;
    static const int64_t kK = 1000LL;
    static const int64_t kKB = 1000LL;
    static const int64_t kKiB = 1024LL;

    static const int64_t kM = 1000LL * 1000LL;
    static const int64_t kMB = 1000LL * 1000LL;
    static const int64_t kMiB = 1024LL * 1024LL;

    static const int64_t kG = 1000LL * 1000LL * 1000LL;
    static const int64_t kGB = 1000LL * 1000LL * 1000LL;
    static const int64_t kGiB = 1024LL * 1024LL * 1024LL;

    static const int64_t kT = 1000LL * 1000LL * 1000LL * 1000LL;
    static const int64_t kTB = 1000LL * 1000LL * 1000LL * 1000LL;
    static const int64_t kTiB = 1024LL * 1024LL * 1024LL * 1024LL;

    static const int64_t kP = 1000LL * 1000LL * 1000LL * 1000LL * 1000LL;
    static const int64_t kPB = 1000LL * 1000LL * 1000LL * 1000LL * 1000LL;
    static const int64_t kPiB = 1024LL * 1024LL * 1024LL * 1024LL * 1024LL;


    struct sSizeEntry
    {
        const char* label;
        int64_t     value;
    };

    static const sSizeEntry sizeEntryTable[] =
    {
        { "B"     , 1 },

        { "K"     , kK},
        { "KB"    , kKB},
        { "KIB"   , kKiB},

        { "M"     , kM},
        { "MB"    , kMB},
        { "MIB"   , kMiB},

        { "G"     , kG},
        { "GB"    , kGB},
        { "GIB"   , kGiB},

        { "T"     , kT},
        { "TB"    , kTB},
        { "TIB"   , kTiB},

        { "P"     , kP},
        { "PB"    , kPB},
        { "PIB"   , kPiB}
    };


    inline bool isVisibleAscii(char c) { return c >= 32 && c <= 126; }

    static const size_t sizeEntryTableSize = sizeof(sizeEntryTable) / sizeof(sSizeEntry);


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Case conversion
    //
    // ASCII only: anything outside a-z / A-Z is returned untouched and no locale is consulted, so results
    // are identical on every machine. For identifier and path comparison; this is not Unicode case folding.
    //
    // to_upper/to_lower return a copy; make_upper/make_lower modify in place.

    inline char         to_upper(char c)                { return (c >= 'a' && c <= 'z') ? (char)(c & 0xDF) : c; }
    inline wchar_t      to_upper(wchar_t c)             { return (c >= L'a' && c <= L'z') ? (wchar_t)(c - 32) : c; }

    inline char         to_lower(char c)                { return (c >= 'A' && c <= 'Z') ? (char)(c | 0x20) : c; }
    inline wchar_t      to_lower(wchar_t c)             { return (c >= L'A' && c <= L'Z') ? (wchar_t)(c + 32) : c; }

    inline std::string  to_upper(std::string_view s)    { std::string result(s); for (char& c : result) c = to_upper(c); return result; }
    inline std::wstring to_upper(std::wstring_view s)   { std::wstring result(s); for (wchar_t& c : result) c = to_upper(c); return result; }
    inline std::string  to_lower(std::string_view s)    { std::string result(s); for (char& c : result) c = to_lower(c); return result; }
    inline std::wstring to_lower(std::wstring_view s)   { std::wstring result(s); for (wchar_t& c : result) c = to_lower(c); return result; }

    inline void         make_lower(std::string& rhs)    { std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](char c) { return to_lower(c); }); }
    inline void         make_upper(std::string& rhs)    { std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](char c) { return to_upper(c); }); }

    inline void         make_lower(std::wstring& rhs)   { std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](wchar_t c) { return to_lower(c); }); }
    inline void         make_upper(std::wstring& rhs)   { std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](wchar_t c) { return to_upper(c); }); }


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Explicit Widen or Narrow
    //
    // The narrow side is UTF-8, not the ANSI codepage. The round trip is lossless for well-formed input, so
    // these are safe to use on paths and filenames. Malformed input yields an empty string (Windows) or '?'
    // substitutions (elsewhere).
    //
    // The single-character overloads are a plain cast, correct for ASCII only.

    inline wchar_t  s2w(char c) { return static_cast<wchar_t>(c); }
    inline char     w2s(wchar_t c) { return static_cast<char>(c); }

    std::string     w2s(std::wstring_view sVal);
    std::wstring    s2w(std::string_view sVal);

    tStringSet      w2s(const tWStringSet& wset);
    tWStringSet     s2w(const tStringSet& aset);

    tStringList     w2s(const tWStringList& wlist);
    tWStringList    s2w(const tStringList& alist);

    tStringArray    w2s(const tWStringArray& warray);
    tWStringArray   s2w(const tStringArray& aarray);

    template<class S> requires std::same_as<S, std::string>
    std::optional<std::wstring> s2w(const std::optional<S>& s)
    {
        return s ? std::optional<std::wstring>(s2w(*s)) : std::nullopt;
    }

    template<class S> requires std::same_as<S, std::wstring>
    std::optional<std::string> w2s(const std::optional<S>& s)
    {
        return s ? std::optional<std::string>(w2s(*s)) : std::nullopt;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Automatic Widening by Type
    inline std::wstring to_wide(const std::string& s) { return SH::s2w(s); }
    inline std::wstring to_wide(const std::wstring& s) { return s; }
    inline std::wstring to_wide(const wchar_t* p) { return std::wstring(p); }
    inline std::wstring to_wide(const char* p) { return SH::s2w(std::string(p)); }

    template <typename T>
    inline T to_wide(T v) { return v; }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Text -> value
    //
    // Forgiving parsers for user and config input. ToInt accepts a leading sign, embedded commas, an 0x
    // prefix, or a trailing unit from sizeEntryTable ("4GiB"). None of these report failure: call IsANumber
    // first to distinguish "zero" from "not a number".

    bool                        ToBool(std::wstring sVal);
    inline bool                 ToBool(std::string sVal) { return ToBool(s2w(sVal)); }

    double                      ToDouble(std::string sVal);
    double                      ToDouble(std::wstring sVal);

    int64_t                     ToInt(std::string sReadable);
    inline int64_t              ToInt(std::wstring sReadable) { return ToInt(w2s(sReadable)); }

    bool                        IsANumber(std::string sReadable); // true if hex, negative/positive, with commas, a single period for float, or a size unit from the table above
    inline bool                 IsANumber(std::wstring sReadable) { return IsANumber(w2s(sReadable)); }

    // Parses a string of hex byte pairs and returns the bytes they describe: the inverse of FromBin.
    std::vector<uint8_t>        FromByteString(const std::string& sText);
    inline std::vector<uint8_t> FromByteString(const std::wstring& sText) { return FromByteString(w2s(sText)); }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Value -> text, literal
    //
    // Exact renderings, for round-tripping and for display where precision matters.

    std::string                 ToHexStringA(uint32_t nVal, bool bIncludeDecimal = false);
    std::wstring                ToHexStringW(uint32_t nVal, bool bIncludeDecimal = false);

    std::string                 ToHexStringA(uint64_t nVal, bool bIncludeDecimal = false);
    std::wstring                ToHexStringW(uint64_t nVal, bool bIncludeDecimal = false);

    std::string	                FromIntA(int64_t nVal);
    inline std::wstring         FromIntW(int64_t nVal) { return s2w(FromIntA(nVal)); }

    std::string	                FromBinA(uint8_t* pBuf, int32_t nLength);   // buffer as hex byte pairs; parse back with FromByteString
    inline std::wstring         FromBinW(uint8_t* pBuf, int32_t nLength) { return s2w(FromBinA(pBuf, nLength)); }

    std::string                 FromDoubleA(double fVal, int64_t nPrecision = kAuto);   // kAuto trims trailing zeroes
    std::wstring                FromDoubleW(double fVal, int64_t nPrecision = kAuto);

    // (with_commas_a / with_commas_w, further down, group the digits of an integer)

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Value -> text, human readable
    //
    // These round and pick a scale to read well in a table or a progress line. Not for anything that has to
    // be parsed back.

    std::wstring                FormatPercentW(double fraction, int precision);     // takes 0.0-1.0, not 0-100
    inline std::string          FormatPercentA(double fraction, int precision) { return w2s(FormatPercentW(fraction, precision)); }

    // Byte count scaled to sizeType, or to whatever fits when kAuto. bIncludeBytes appends the
    // exact figure alongside, e.g. "1.4 MiB (1,468,006 bytes)".
    std::wstring                FormatFriendlyBytesW(int64_t nBytes, int64_t sizeType = kAuto, bool bIncludeBytes = false);
    inline std::string          FormatFriendlyBytesA(int64_t nBytes, int64_t sizeType = kAuto, bool bIncludeBytes = false) { return SH::w2s(FormatFriendlyBytesW(nBytes, sizeType, bIncludeBytes)); }

    std::wstring                FormatRateW(int64_t bytes, int64_t elapsed_us);     // throughput, e.g. "12.4 MB/s"
    inline std::string          FormatRateA(int64_t bytes, int64_t elapsed_us) { return w2s(FormatRateW(bytes, elapsed_us)); };

    // Times:
    //   RelativeTime    - an absolute instant described against now ("3 minutes ago")
    //   ElapsedTime     - a microsecond span at a caller-chosen precision
    //   ElapsedAdaptive - the same span, letting the function pick the scale
    //   Duration        - a whole-second span
    //   TimePoint       - an absolute instant as a calendar date, optionally with the time
    std::wstring                FormatFriendlyRelativeTimeW(int64_t time);
    inline std::string          FormatFriendlyRelativeTimeA(int64_t time) { return w2s(FormatFriendlyRelativeTimeW(time)); }

    std::wstring                FormatFriendlyElapsedTimeW(int64_t us, int64_t precision);
    inline std::string          FormatFriendlyElapsedTimeA(int64_t us, int64_t precision) { return w2s(FormatFriendlyElapsedTimeW(us, precision)); }

    // Format microseconds using whichever scale reads best: "12us", "312ms", "1.35s", "1m 2.50s", "1:05 12.8s"
    std::wstring                FormatFriendlyElapsedAdaptiveW(int64_t us);
    inline std::string          FormatFriendlyElapsedAdaptiveA(int64_t us) { return w2s(FormatFriendlyElapsedAdaptiveW(us)); }


    std::wstring                FormatDurationW(int64_t seconds);
    inline std::string          FormatDurationA(int64_t seconds) { return w2s(FormatDurationW(seconds)); }

    std::wstring                FormatTimePointW(int64_t us_epoch, bool includeTime);
    inline std::string          FormatTimePointA(int64_t us_epoch, bool includeTime) { return w2s(FormatTimePointW(us_epoch, includeTime)); }


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Container packing
    //
    // Flattens a container into one delimited string and back, for storing a list or map in a single config
    // value, registry entry or command-line argument. Round trips are exact as long as no element contains
    // the token; pass your own if the payload could contain the default ones.

    std::string                 FromVector(tStringArray& stringVector, const char token = kCharSplitTokenA);
    std::wstring                FromVector(tWStringArray& stringVector, const wchar_t token = kCharSplitTokenW);

    void                        ToVector(const std::string& sEncoded, tStringArray& outStringVector, const char token = kCharSplitTokenA);
    void                        ToVector(const std::wstring& sEncoded, tWStringArray& outStringVector, const wchar_t token = kCharSplitTokenW);

    std::wstring                FromList(const tWStringList& stringList, const wchar_t token = kCharSplitTokenW);
    std::string                 FromList(const tStringList& stringList, const char token = kCharSplitTokenA);

    void                        ToList(const std::wstring& sEncoded, tWStringList& outStringList, const wchar_t token = kCharSplitTokenW);
    void                        ToList(const std::string& sEncoded, tStringList& outStringList, const char token = kCharSplitTokenA);

    std::string                 FromMap(const std::map<std::string, std::string>& stringMap, const char token = kCharSplitTokenA);
    std::wstring                FromMap(const std::map<std::wstring, std::wstring>& stringMap, const wchar_t token = kCharSplitTokenW);

    void                        ToMap(const std::string& sEncoded, std::map<std::string, std::string>& outStringMap, const char token = kCharSplitTokenA);
    void                        ToMap(const std::wstring& sEncoded, std::map<std::wstring, std::wstring>& outStringMap, const wchar_t token = kCharSplitTokenW);

    std::string                 FromSet(const tStringSet& stringSet, const char delimiter = kCharSplitTokenA);
    std::wstring                FromSet(const tWStringSet& stringSet, const wchar_t delimiter = kCharSplitTokenW);

    void                        ToSet(const std::string& sEncoded, tStringSet& outStringSet, const char token = kCharSplitTokenA);
    void                        ToSet(const std::wstring& sEncoded, tWStringSet& outStringSet, const wchar_t token = kCharSplitTokenW);

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Editing and structure
    //
    // FindMatching, and ContainsWhitespace with bSkipQuotes, treat brackets and quotes alike as
    // enclosures. Command lines don't: only quotes group there (see CLI_Parser::EncloseWhitespaces).

    void                        SplitToken(std::string& sBefore, std::string& sAfter, std::string_view token);
    void                        SplitToken(std::wstring& sBefore, std::wstring& sAfter, std::wstring_view token);

    std::string                 replaceTokens(std::string input, std::string token, std::string_view value, bool bCaseSensitive = true);
    std::wstring                replaceTokens(std::wstring input, std::wstring token, std::wstring_view value, bool bCaseSensitive = true);

    int64_t                     FindMatching(std::string_view s, int64_t i);   // given an opening character at i, find its closure: '"' -> '"' or '{' -> '}'. Different pairs inside the enclosure are skipped
    int64_t                     FindMatching(std::wstring_view s, int64_t i);

    bool                        ContainsWhitespace(std::string_view s, bool bSkipQuotes = false);   // if bSkipQuotes, it ignores whitespace in enclosures
    bool                        ContainsWhitespace(std::wstring_view s, bool bSkipQuotes = false);

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Searching and comparing
    //
    // Every one of these takes bCaseSensitive. Case folding is the ASCII-only rule described above.

    bool                        Compare(std::string_view a, std::string_view b, bool bCaseSensitive);
    bool                        Compare(std::wstring_view a, std::wstring_view b, bool bCaseSensitive);

    int64_t                     Find(std::string_view a, std::string_view sub, bool bCaseSensitive, int64_t startpos = 0);
    int64_t                     Find(std::wstring_view a, std::wstring_view sub, bool bCaseSensitive, int64_t startpos = 0);

    bool                        Contains(std::string_view a, std::string_view sub, bool bCaseSensitive);
    bool                        Contains(std::wstring_view a, std::wstring_view sub, bool bCaseSensitive);

    bool                        StartsWith(std::string_view a, std::string_view prefix, bool bCaseSensitive = true);
    bool                        StartsWith(std::wstring_view a, std::wstring_view prefix, bool bCaseSensitive = true);

    bool                        EndsWith(std::string_view a, std::string_view suffix, bool bCaseSensitive = true);
    bool                        EndsWith(std::wstring_view a, std::wstring_view suffix, bool bCaseSensitive = true);

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Whole-file text I/O
    //
    // Read or write a complete file in one call. The wide overloads handle encoding: Load
    // detects the file's encoding (see DetectEncodingWithHeuristics) and decodes, Save writes UTF-8.

    bool                        Load(const std::filesystem::path& filename, std::string& s);
    bool                        Load(const std::filesystem::path& filename, std::wstring& s);

    bool                        Save(const std::filesystem::path& filename, std::string_view s);
    bool                        Save(const std::filesystem::path& filename, std::wstring_view s);

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Templates and inline helpers

    // Group the digits of an integer: 1468006 -> "1,468,006". Negative values keep their sign
    // outside the grouping.
    template<typename T>
    std::wstring with_commas_w(T value)
    {
        std::wstring s = std::to_wstring(value);
        std::wstring result;
        result.reserve(s.size() + s.size() / 3);

        int count = 0;
        for (auto it = s.rbegin(); it != s.rend(); ++it) {
            if (count == 3 && *it != '-') {
                result.push_back(',');
                count = 0;
            }
            result.push_back(*it);
            if (*it != '-') ++count;
        }
        std::reverse(result.begin(), result.end());
        return result;
    }

    template<typename T>
    std::string with_commas_a(T value)
    {
        std::string s = std::to_string(value);
        std::string result;
        result.reserve(s.size() + s.size() / 3);

        int count = 0;
        for (auto it = s.rbegin(); it != s.rend(); ++it) {
            if (count == 3 && *it != '-') {
                result.push_back(',');
                count = 0;
            }
            result.push_back(*it);
            if (*it != '-') ++count;
        }
        std::reverse(result.begin(), result.end());
        return result;
    }


    // Is s equal to any element of the container, under the same case rule as SH::Compare?
    // Works with any container of strings - set, list, vector.
    template <class T>
    inline bool InContainer(std::string_view s, const T& container, bool bCaseSensitive = true)
    {
        for (const auto& s2 : container)
        {
            if (Compare(s, s2, bCaseSensitive))
                return true;
        }

        return false;
    }

    template <class T>
    inline bool InContainer(std::wstring_view s, const T& container, bool bCaseSensitive = true)
    {
        for (const auto& s2 : container)
        {
            if (SH::Compare(s, s2, bCaseSensitive))
                return true;
        }

        return false;
    }


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Width-neutral aliases, resolved by UNICODE
    //
    // Call these when the character width should follow the build. Call the A or W form
    // directly when it should not.

#ifdef UNICODE
    #define with_commas     with_commas_w
    inline std::wstring     ToHexString(uint32_t nVal, bool bIncludeDecimal = false) { return ToHexStringW(nVal, bIncludeDecimal); }
    inline std::wstring     ToHexString(uint64_t nVal, bool bIncludeDecimal = false) { return ToHexStringW(nVal, bIncludeDecimal); }
    inline std::wstring     FromInt(int64_t nVal) { return FromIntW(nVal); }
    inline std::wstring     FromBin(uint8_t* pBuf, int32_t nLength) { return FromBinW(pBuf, nLength); }
    inline std::wstring     FromDouble(double fVal, int64_t nPrecision = kAuto) { return FromDoubleW(fVal, nPrecision); }
    inline std::wstring     FormatPercent(double fraction, int precision) { return FormatPercentW(fraction, precision); }
    inline std::wstring     FormatRate(int64_t bytes, int64_t elapsed_us) { return FormatRateW(bytes, elapsed_us); }
    inline std::wstring     FormatFriendlyBytes(int64_t nBytes, int64_t sizeType = kAuto, bool bIncludeBytes = false) { return FormatFriendlyBytesW(nBytes, sizeType, bIncludeBytes); }
    inline std::wstring     FormatFriendlyRelativeTime(int64_t time) { return FormatFriendlyRelativeTimeW(time); }
    inline std::wstring     FormatFriendlyElapsedTime(int64_t us, int64_t precision = 2) { return FormatFriendlyElapsedTimeW(us, precision); }
    inline std::wstring     FormatFriendlyElapsedAdaptive(int64_t us) { return FormatFriendlyElapsedAdaptiveW(us); }

#else
    #define with_commas     with_commas_a
    inline std::string      ToHexString(uint32_t nVal, bool bIncludeDecimal = false) { return ToHexStringA(nVal, bIncludeDecimal); }
    inline std::string      ToHexString(uint64_t nVal, bool bIncludeDecimal = false) { return ToHexStringA(nVal, bIncludeDecimal); }
    inline std::string      FromInt(int64_t nVal) { return FromIntA(nVal); }
    inline std::string      FromBin(uint8_t* pBuf, int32_t nLength) { return FromBinA(pBuf, nLength); }
    inline std::string      FromDouble(double fVal, int64_t nPrecision = kAuto) { return FromDoubleA(fVal, nPrecision); }
    inline std::string      FormatPercent(double fraction, int precision) { return FormatPercentA(fraction, precision); }
    inline std::string      FormatRate(int64_t bytes, int64_t elapsed_us) { return FormatRateA(bytes, elapsed_us); }
    inline std::string      FormatFriendlyBytes(int64_t nBytes, int64_t sizeType = kAuto, bool bIncludeBytes = false) { return FormatFriendlyBytesA(nBytes, sizeType, bIncludeBytes); }
    inline std::string      FormatFriendlyRelativeTime(int64_t time) { return FormatFriendlyRelativeTimeA(time); }
    inline std::string      FormatFriendlyElapsedTime(int64_t us, int64_t precision) { return FormatFriendlyElapsedTimeA(us, precision); }
    inline std::string      FormatFriendlyElapsedAdaptive(int64_t us) { return FormatFriendlyElapsedAdaptiveA(us); }

#endif




    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // Encoding/Decoding
    //
    // For reading files of unknown provenance: work out what encoding a buffer is in, then decode it. Used
    // by SH::Load.

    enum class Encoding
    {
        UTF8,
        UTF16_LE,
        UTF16_BE,
        UTF32_LE,
        UTF32_BE,
        ASCII_OR_UNKNOWN    // no BOM and nothing conclusive: treat as bytes
    };

    // Checks for a BOM first; failing that, guesses from byte patterns (null distribution,
    // valid UTF-8 sequences). A guess, not a guarantee.
    Encoding DetectEncodingWithHeuristics(const uint8_t* buffer, int64_t size);

    std::wstring Utf16BytesToWString(const uint8_t* data, int64_t byteCount, Encoding encoding);
    std::wstring Utf32BytesToWString(const uint8_t* data, int64_t byteCount, Encoding encoding);

    // Best-effort rendering of arbitrary bytes as displayable UTF-8. Returns false when the
    // data is not plausibly text.
    bool BinaryDataToUTF8(const uint8_t* data, int64_t size, std::string& outUtf8);

    [[maybe_unused]]static std::string WCharToUTF8(wchar_t wc)
    {
#ifdef _WIN32
        char utf8[8] = { 0 };
        int len = WideCharToMultiByte(CP_UTF8, 0, &wc, 1, utf8, sizeof(utf8), nullptr, nullptr);
        if (len > 0)
            return std::string(utf8, (size_t)len);
        return " ";
#else
        return w2s(std::wstring(1, wc));
#endif
    }

    // Returns the number of terminal columns a single Unicode codepoint occupies:
    //   0  C0/C1 controls, combining marks, zero-width characters
    //   2  East Asian Wide / Fullwidth, and emoji typically rendered double-wide in modern terminals
    //   1  everything else
    // A conservative subset, not a full Unicode database: extend the table when adding new double-wide
    // characters.
    static inline int32_t CodepointWidth(wchar_t wc)
    {
        char32_t cp = (char32_t)(unsigned int)wc;

        // Zero-width / control
        if (cp == 0) return 0;
        if (cp < 32 || (cp >= 0x7F && cp < 0xA0)) return 0;   // C0/C1
        if (cp == 0x00AD) return 1;   // soft hyphen

        // Combining / zero-width ranges
        if ((cp >= 0x0300 && cp <= 0x036F) ||   // Combining Diacritical Marks
            (cp >= 0x1AB0 && cp <= 0x1AFF) ||
            (cp >= 0x1DC0 && cp <= 0x1DFF) ||
            (cp >= 0x20D0 && cp <= 0x20FF) ||   // Combining Diacritical Marks for Symbols
            (cp >= 0xFE20 && cp <= 0xFE2F))     // Combining Half Marks
            return 0;

        // CJK Unified Ideographs and common East-Asian wide ranges
        if ((cp >= 0x1100 && cp <= 0x115F) ||  // Hangul Jamo
            (cp >= 0x2329 && cp <= 0x232A) ||  // Angle brackets
            (cp >= 0x2E80 && cp <= 0x303E) ||  // CJK Radicals, Kangxi, etc.
            (cp >= 0x3041 && cp <= 0x33BF) ||  // Hiragana, Katakana, CJK compat
            (cp >= 0x33FF && cp <= 0x33FF) ||
            (cp >= 0x3400 && cp <= 0x4DBF) ||  // CJK Extension A
            (cp >= 0x4E00 && cp <= 0x9FFF) ||  // CJK Unified Ideographs
            (cp >= 0xA000 && cp <= 0xA4CF) ||  // Yi
            (cp >= 0xA960 && cp <= 0xA97F) ||  // Hangul Jamo Extended-A
            (cp >= 0xAC00 && cp <= 0xD7FF) ||  // Hangul Syllables + Jamo Ext-B
            (cp >= 0xF900 && cp <= 0xFAFF) ||  // CJK Compatibility Ideographs
            (cp >= 0xFE10 && cp <= 0xFE1F) ||  // Vertical Forms
            (cp >= 0xFE30 && cp <= 0xFE4F) ||  // CJK Compatibility Forms
            (cp >= 0xFF00 && cp <= 0xFF60) ||  // Fullwidth Latin / Katakana
            (cp >= 0xFFE0 && cp <= 0xFFE6))     // Fullwidth Signs
            return 2;

        // Supplementary CJK
        if ((cp >= 0x1B000 && cp <= 0x1B0FF) ||
            (cp >= 0x1B100 && cp <= 0x1B12F) ||
            (cp >= 0x1F004 && cp <= 0x1F004) ||   // Mahjong tile
            (cp >= 0x1F0CF && cp <= 0x1F0CF) ||   // Playing card
            (cp >= 0x20000 && cp <= 0x2FFFD) ||
            (cp >= 0x30000 && cp <= 0x3FFFD))
            return 2;

        // Terminals disagree on Misc Symbols (U+2600-U+26FF), Dingbats and block elements. Most modern ones
        // draw them 1 column wide, except those in the Unicode "Emoji" category such as U+26A1. Too wide
        // costs one extra space, while too narrow overflows the box.
        if (cp == 0x26A1)        // HIGH VOLTAGE: 2-wide in most terminals
            return 2;
        if (cp == 0x23F1)        // STOPWATCH: 1-wide despite being "emoji"
            return 1;

        // Block Elements fill exactly one cell in most terminals
        if (cp >= 0x2580 && cp <= 0x259F)
            return 1;

        return 1;
    }


    // Degrades a string to plain ASCII for output that cannot carry Unicode: a redirected stream, a
    // terminal on a legacy codepage, or --cols:bare. Box-drawing characters become -, | and +, block
    // elements become # and ., arrows and check marks become ASCII stand-ins, and anything else non-ASCII
    // becomes '?'.
    //
    // Keep this in step with Table::GetBorderTilesArray, or a new border style will render as a row of '?'.
    inline wchar_t ToAsciiSafe(wchar_t c)
    {
        switch (c)
        {
        // horizontal rules - light, heavy, double, dashed and dotted variants
        case L'─': case L'━': case L'═':
        case L'┄': case L'┅': case L'┈': case L'┉': case L'╌': case L'╍':
                                                 return L'-';
        // vertical rules - same variants
        case L'│': case L'┃': case L'║':
        case L'┆': case L'┇': case L'┊': case L'┋': case L'╎': case L'╏':
                                                 return L'|';
        case L'█': case L'▓': case L'▒':         return L'#';
        case L'░':                               return L'.';
        case L'→':                               return L'>';
        case L'←':                               return L'<';
        case L'↑':                               return L'^';
        case L'↓':                               return L'v';
        case L'•': case L'·':                    return L'*';
        case L'…':                               return L'.';
        case L'✓':                               return L'Y';
        case L'✗': case L'×':                   return L'x';
        default:
            if (c < 128)
                return c;
            // Anything left in the box drawing block is a corner, tee or cross. Catching the whole range
            // keeps a new border style from falling through to '?'.
            if (c >= 0x2500 && c <= 0x257F)
                return L'+';
            return L'?';
        }
    }

    inline void ToAsciiSafe(std::wstring& s)
    {
        for (size_t i = 0; i < s.length(); i++)
        {
            if (s[i] >= 128)
                s[i] = ToAsciiSafe(s[i]);
        }
    }


    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // URL encoding
    //
    // Percent-escaping for query strings and path segments. URL_Safe passes RFC 3986's full "unreserved"
    // set: alphanumerics plus '-', '_', '.' and '~'. Escaping those four would still resolve, but the
    // result is no longer a string a caller can pattern-match on, such as testing for a file extension.

    inline bool URL_Safe(char c)
    {
        if (c >= 'A' && c <= 'Z')
            return true;
        if (c >= 'a' && c <= 'z')
            return true;
        if (c >= '0' && c <= '9')
            return true;

        // The rest of the "unreserved" set, which must never be percent-encoded
        if (c == '-' || c == '_' || c == '.' || c == '~')
            return true;

        return false;
    }

    inline std::string URL_Encode(const std::string& sRaw)
    {
        char byteToAscii[] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F' };

        std::string sResult;
        for (const char c : sRaw)
        {
            if (URL_Safe(c))
                sResult += c;
            else
            {
                // Through unsigned: a byte of 0x80 and up is a negative char, and shifting that
                // indexes off the front of the table.
                const unsigned char b = (unsigned char)c;
                sResult += "%";
                sResult += byteToAscii[b >> 4];
                sResult += byteToAscii[b & 0x0F];
            }
        }
        return sResult;
    }

    inline std::string URL_Decode(const std::string& sEncoded)
    {
        std::string sResult;
        for (size_t i = 0; i < sEncoded.length(); i++)
        {
            char c = *(sEncoded.c_str()+i);

            if (c == '%' && i + 2 < sEncoded.length())
            {
                auto hexVal = [](char h) -> char {
                    if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                    if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                    return h - '0';
                };
                char upper = hexVal(*(sEncoded.c_str() + i + 1));
                char lower = hexVal(*(sEncoded.c_str() + i + 2));
                sResult += (char)((upper << 4) | lower);
                i += 2;
            }
            else
                sResult += c;
        }
        return sResult;
    }

    // Encode a whole path, treating '/' as structure rather than content. URL_Encode escapes '/', which is
    // right for a single segment or a query value, but over a full path yields "data%2Ffile.bin", which
    // only resolves when the far end decodes before it splits.
    inline std::string URL_EncodePath(const std::string& sRawPath)
    {
        std::string sResult;
        for (const char c : sRawPath)
        {
            if (c == '/')
                sResult += c;
            else
                sResult += URL_Encode(std::string(1, c));
        }
        return sResult;
    }

    // Canonicalize a URL from an over-eager encoder by unescaping only what should never have been escaped.
    // Not a full decode: decoding %20 would put a raw space back into the URL, and a filename that contains
    // '%' would be corrupted.
    inline std::string URL_DecodeUnreserved(const std::string& sURL)
    {
        std::string sResult;
        for (size_t i = 0; i < sURL.length(); i++)
        {
            if (sURL[i] == '%' && i + 2 < sURL.length())
            {
                const std::string sEscape  = sURL.substr(i, 3);
                const std::string sDecoded = URL_Decode(sEscape);

                if (sDecoded.length() == 1 && (URL_Safe(sDecoded[0]) || sDecoded[0] == '/'))
                {
                    sResult += sDecoded;
                    i += 2;
                    continue;
                }
            }

            sResult += sURL[i];
        }
        return sResult;
    }
};
