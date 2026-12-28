#include "FileHelpers.h"
#include "zhelpers/file/ZFileHTTP.h"
#include "zhelpers/LoggingHelpers.h"
#include <atomic>
#include <cstring>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include "DebugHelpers.h"
#include <cwctype>
#include <string_view>
#include <type_traits>
#include <vector>
#include <algorithm>
#include <memory>
#include <cstdint>

#ifdef _WIN64
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#include <winver.h>
#endif

#ifndef zout
#define zout cout
#endif

using namespace std;
namespace fs=std::filesystem;

namespace FH
{
    bool ReadWholeFile(const fs::path& path, std::vector<uint8_t>& outVector)
    {
        std::error_code ec;
        const uintmax_t nSize = fs::file_size(path, ec);
        if (ec)
            return false;

        ifstream inFile(path, std::ios::binary);
        if (!inFile)
            return false;

        outVector.resize((size_t)nSize);
        return nSize == 0 || (bool)inFile.read((char*)outVector.data(), (std::streamsize)nSize);
    }

    std::error_code WriteFileAtomic(const fs::path& path, const std::vector<uint8_t>& data, bool bReplace)
    {
        // Numbered, so two threads writing the same file each have their own
        static std::atomic<uint32_t> nTemp{ 0 };
        fs::path temp(path);
        temp += "." + std::to_string(++nTemp) + ".ztmp";

        std::error_code ec;
        {
            ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out || !out.write((const char*)data.data(), (std::streamsize)data.size()) || !out.flush())
                ec = std::make_error_code(std::errc::io_error);
        }

        if (!ec)
        {
            if (bReplace)
                fs::rename(temp, path, ec);
            else
                ec = MoveNoReplace(temp, path);
        }

        if (ec)
        {
            std::error_code ecRemove;
            fs::remove(temp, ecRemove);
        }
        return ec;
    }

    std::error_code MoveNoReplace(const fs::path& from, const fs::path& to)
    {
#ifdef _WIN64
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_COPY_ALLOWED))
            return {};
        return std::error_code((int)GetLastError(), std::system_category());
#else
        // rename() replaces, so look first. symlink_status, as a dangling link is something too. The
        // same file under both names is a change of case, on a file system that ignores it.
        std::error_code ec;
        const fs::file_status there = fs::symlink_status(to, ec);
        if (there.type() != fs::file_type::not_found)
        {
            if (there.type() == fs::file_type::none)
                return ec;
            if (!fs::equivalent(from, to, ec) || ec || fs::is_symlink(there))
                return std::make_error_code(std::errc::file_exists);
        }

        ec.clear();
        fs::rename(from, to, ec);
        if (ec != std::errc::cross_device_link)
            return ec;

        ec.clear();
        if (!fs::copy_file(from, to, fs::copy_options::none, ec))
        {
            if (!ec)
                ec = std::make_error_code(std::errc::io_error);
            std::error_code ecRemove;
            if (ec != std::errc::file_exists)
                fs::remove(to, ecRemove);
            return ec;
        }

        std::error_code ecOther;
        const auto time = fs::last_write_time(from, ecOther);
        if (!ecOther)
            fs::last_write_time(to, time, ecOther);

        fs::remove(from, ec);
        if (ec)
            fs::remove(to, ecOther);
        return ec;
#endif
    }

    bool SameContents(const fs::path& a, const fs::path& b)
    {
        std::error_code ecA, ecB;
        const uintmax_t nSize = fs::file_size(a, ecA);
        if (nSize != fs::file_size(b, ecB) || ecA || ecB)
            return false;

        ifstream inA(a, std::ios::binary);
        ifstream inB(b, std::ios::binary);
        std::vector<char> bufA(1024 * 1024), bufB(bufA.size());
        for (uintmax_t nLeft = nSize; nLeft > 0; )
        {
            const size_t nChunk = (size_t)std::min<uintmax_t>(nLeft, bufA.size());
            if (!inA.read(bufA.data(), (std::streamsize)nChunk) || !inB.read(bufB.data(), (std::streamsize)nChunk) ||
                memcmp(bufA.data(), bufB.data(), nChunk) != 0)
                return false;
            nLeft -= nChunk;
        }
        return (bool)inA && (bool)inB;
    }

    bool ScanFolderW(wstring sFolder, tWStringList& fileListResults, int64_t& totalBytes, bool bRecursive)
    {
        totalBytes = 0;

        std::error_code ec;
        if (!fs::is_directory(sFolder, ec) || ec)
        {
            ASSERT(false);
            return false;
        }

        auto processEntry = [&](const fs::directory_entry& entry)
            {
                std::error_code e;
                if (!entry.is_regular_file(e) || e)
                    return;

                const auto size = entry.file_size(e);
                if (e)
                    return;                            // locked / vanished between list and stat

                totalBytes += static_cast<int64_t>(size);

                fs::path p = entry.path();
                p.make_preferred();
                fileListResults.push_back(p.lexically_normal().wstring());
            };

        constexpr auto opts = fs::directory_options::skip_permission_denied;

        if (bRecursive)
        {
            fs::recursive_directory_iterator it(sFolder, opts, ec), end;
            for (; it != end; it.increment(ec))
                processEntry(*it);
        }
        else
        {
            fs::directory_iterator it(sFolder, opts, ec), end;
            for (; it != end; it.increment(ec))
                processEntry(*it);
        }

        return !ec;     // an error ends the iteration early, leaving the list partial
    }

    bool ScanFolderA(std::string sFolder, tStringList& fileListResults, int64_t& totalBytes, bool bRecursive)
    {
        tWStringList list;
        if (!ScanFolderW(SH::s2w(sFolder), list, totalBytes, bRecursive))
            return false;

        fileListResults = SH::w2s(list);

        return true;
    }


    std::string CanonicalizeA(const std::string& sPath, bool bEncloseWhitespaces)
    {
        return SH::w2s(CanonicalizeW(SH::s2w(sPath), bEncloseWhitespaces));
    }

    std::wstring CanonicalizeW(const std::wstring& sPath, bool bEncloseWhitespaces)
    {
        std::wstring sStripped(sPath);
        if (sStripped.length() > 2 &&
            ((sStripped.front() == L'\"' && sStripped.back() == L'\"') ||
             (sStripped.front() == L'\'' && sStripped.back() == L'\'')))     // strip enclosures
        {
            sStripped = sStripped.substr(1, sStripped.length() - 2);
        }

        fs::path path(sStripped);

        // weakly_canonical, since canonical throws unless the whole path exists, which breaks callers
        // naming a file they're about to create. It resolves the longest existing prefix, symlinks and all,
        // and lexically normalizes the rest.
        std::error_code ec;
        fs::path resolved = fs::weakly_canonical(path, ec);
        if (ec)
            return sPath;

        std::wstring sReturnPath = resolved.wstring();
        if (fs::is_directory(resolved, ec) && !sReturnPath.empty() && sReturnPath.back() != (wchar_t)fs::path::preferred_separator)    // a root has its own
            sReturnPath += fs::path::preferred_separator;

        if (bEncloseWhitespaces && SH::ContainsWhitespace(sReturnPath))
            return L"\"" + sReturnPath + L"\"";

        return sReturnPath;
    }

    bool HasPermission(const fs::path& path, Perms perms)
    {
        std::error_code existsError;
        if (!fs::exists(path, existsError))
            return false;

        TRY_ALL
        {
            std::error_code ec;
            fs::perms permissions = fs::status(path, ec).permissions();

            if (ec)
            {
                zout << "Error checking status: " << ec.message() << "\n";
                return false;
            }

            if (perms & kRead)
            {
                bool canRead = (permissions & fs::perms::owner_read) != fs::perms::none ||
                    (permissions & fs::perms::group_read) != fs::perms::none ||
                    (permissions & fs::perms::others_read) != fs::perms::none;

                if (!canRead)
                    return false;
            }

            if (perms & kWrite)
            {
                bool canWrite = (permissions & fs::perms::owner_write) != fs::perms::none ||
                    (permissions & fs::perms::group_write) != fs::perms::none ||
                    (permissions & fs::perms::others_write) != fs::perms::none;

                if (!canWrite)
                    return false;
            }
        }
        CATCH_TYPE(const std::filesystem::filesystem_error & /*e*/, return false;)
        CATCH_E(zout << "Error: " << e.what() << std::endl; return false;)

        return true;
    }

    bool CanEnter(const std::filesystem::path& dir)
    {
        std::error_code e;
        fs::directory_iterator probe(dir, e);
        return !e;
    }



    // Wildcard matching behind FNMatchA / FNMatchW.
    //
    //   *       any run of characters, including none
    //   ?       exactly one character
    //   [abc]   one character from a set. [a-z] is a range and [!abc] / [^abc] inverts the set.
    //           A ']' placed first in the set is a member rather than the close, and a '[' that
    //           is never closed is just a '['.
    //
    // The pattern is walked directly against the string. Nothing is compiled or allocated, which
    // matters because callers run this once per directory or archive entry.
    namespace
    {
        // Narrow strings may hold UTF-8, where a byte above 127 is a fragment of a longer
        // sequence and has no case of its own - so only ASCII is folded there.
        inline char     FoldCase(char c)    { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
        inline wchar_t  FoldCase(wchar_t c) { return (wchar_t)std::towlower(c); }

        // Ranges compare by code unit value, so plain char must not be treated as signed.
        template <class CharT>
        inline std::make_unsigned_t<CharT> Ordinal(CharT c) { return (std::make_unsigned_t<CharT>)c; }

        // Tests c against the bracket set opening at set[0]. Returns how many pattern characters
        // the set occupies, brackets included, and reports membership through bMember. Returns 0
        // when there is no closing bracket.
        template <class CharT>
        size_t MatchSet(std::basic_string_view<CharT> set, CharT c, bool bFold, bool& bMember)
        {
            size_t iFirst = 1;
            const bool bInverted = set.size() > 1 && (set[1] == CharT('!') || set[1] == CharT('^'));
            if (bInverted)
                iFirst = 2;

            // Searching from one past the first member is what lets "[]x]" contain a ']'
            const size_t iClose = set.find(CharT(']'), iFirst + 1);
            if (iClose == std::basic_string_view<CharT>::npos)
                return 0;

            const std::basic_string_view<CharT> members = set.substr(iFirst, iClose - iFirst);
            auto fold = [bFold](CharT ch) { return bFold ? FoldCase(ch) : ch; };
            const auto target = Ordinal(fold(c));

            bool bListed = false;
            for (size_t i = 0; i < members.size() && !bListed; i++)
            {
                const auto lo = Ordinal(fold(members[i]));
                auto hi = lo;

                // "a-z". A '-' that starts or ends the set has nothing to span and is a member.
                if (i + 2 < members.size() && members[i + 1] == CharT('-'))
                {
                    hi = Ordinal(fold(members[i + 2]));
                    i += 2;
                }

                bListed = (target >= lo && target <= hi);
            }

            bMember = (bListed != bInverted);
            return iClose + 1;
        }

        // Tests c against the single pattern element at pattern[iPattern] - a '?', a bracket set
        // or a literal. Returns the number of pattern characters that element uses, or 0 if c
        // does not match it. '*' is the caller's business and never reaches here.
        template <class CharT>
        size_t MatchOne(std::basic_string_view<CharT> pattern, size_t iPattern, CharT c, bool bFold)
        {
            const CharT p = pattern[iPattern];
            if (p == CharT('?'))
                return 1;

            if (p == CharT('['))
            {
                bool bMember = false;
                const size_t nLength = MatchSet(pattern.substr(iPattern), c, bFold, bMember);
                if (nLength > 0)
                    return bMember ? nLength : 0;
            }

            const bool bSame = bFold ? (FoldCase(p) == FoldCase(c)) : (p == c);
            return bSame ? 1 : 0;
        }

        template <class CharT>
        bool WildcardMatch(std::basic_string_view<CharT> pattern, std::basic_string_view<CharT> text, bool bFold)
        {
            const size_t kNoStar = std::basic_string_view<CharT>::npos;

            size_t iPattern = 0;
            size_t iText = 0;
            size_t iAfterStar = kNoStar;    // pattern position following the most recent '*'
            size_t iStarText = 0;           // where in text that '*' currently hands over

            while (iText < text.size())
            {
                if (iPattern < pattern.size() && pattern[iPattern] == CharT('*'))
                {
                    // Start with the star matching nothing, and remember how to widen it
                    iAfterStar = ++iPattern;
                    iStarText = iText;
                    continue;
                }

                const size_t nUsed = (iPattern < pattern.size()) ? MatchOne(pattern, iPattern, text[iText], bFold) : 0;
                if (nUsed > 0)
                {
                    iPattern += nUsed;
                    iText++;
                    continue;
                }

                // Mismatch. The only recourse is for the last star to take one more character;
                // an earlier star never needs revisiting, since the later one can absorb anything
                // the earlier one could have.
                if (iAfterStar == kNoStar)
                    return false;

                iPattern = iAfterStar;
                iText = ++iStarText;
            }

            // Out of text. Whatever pattern is left has to be able to match nothing.
            return pattern.find_first_not_of(CharT('*'), iPattern) == kNoStar;
        }
    }

    bool FNMatchA(const string& pattern, const string& str, bool bCaseSensitive)
    {
        if (pattern.empty() || pattern == "*" || pattern == str)
            return true;

        return WildcardMatch<char>(pattern, str, !bCaseSensitive);
    }

    bool FNMatchW(const wstring& pattern, const wstring& str, bool bCaseSensitive)
    {
        if (pattern.empty() || pattern == L"*" || pattern == str)
            return true;

        return WildcardMatch<wchar_t>(pattern, str, !bCaseSensitive);
    }


    bool Exists(const ZPath& path)
    {
#ifdef ENABLE_HTTP
        if (path.IsHTTP())
        {
            // Opening for read makes no request, so it proves nothing: ResolveMetadata() is what probes the
            // URL, with a HEAD request.
            ZFile::ZFileHTTP httpFile;
            error_code ec = httpFile.OpenInternal(path, kRead);
            if (!ec && httpFile.ResolveMetadata())
                return true;

            if (!ec)
                ec = httpFile.LastError();

            if (ec && ec != std::errc::no_such_file_or_directory)   // a genuine failure (unreachable, refused, 5xx) is worth reporting; a plain "not found" is not
                zout << L"HTTP error code: " << ec.message() << L"\n";

            return false;
        }
#endif
        // local file
        error_code ec;
        bool bExists = fs::exists(path.ToFSPath(), ec);
        if (ec)
        {
            return false;
        }

        return bExists;
    }

    bool IsDirectory(const ZPath& path)
    {
#ifdef ENABLE_HTTP
        if (path.IsHTTP())
        {
            // for http paths, assume that folders end in a trailing slash (there is no URL standard)
            return SH::EndsWith(path.ToString(), "/");
        }
#endif
        error_code ec;
        bool bIsDirectory = fs::is_directory(path.ToFSPath(), ec);
        if (ec)
        {
            return false;
        }

        return bIsDirectory;
    }

    bool EnsureFolderExists(const ZPath& path)
    {
        if (path.IsEmpty())
            return true;

        std::error_code ec;
        std::filesystem::path folder(FH::CanonicalizeW(path.ToWString()));
        std::filesystem::create_directories(folder, ec);

        return std::filesystem::is_directory(folder, ec);
    }

#ifdef _WIN64
    wstring GetFileVersion(const wstring& sFilePath)
    {
        DWORD dwHandle = 0;
        DWORD dwSize = GetFileVersionInfoSizeW(sFilePath.c_str(), &dwHandle);
        if (dwSize == 0)
            return L"unknown";

        std::vector<uint8_t> buf(dwSize);
        VS_FIXEDFILEINFO* pvFileInfo = nullptr;
        UINT fiLen = 0;

        if (!GetFileVersionInfoW(sFilePath.c_str(), 0, dwSize, buf.data()) ||
            !VerQueryValueW(buf.data(), L"\\", (LPVOID*)&pvFileInfo, &fiLen) ||
            !pvFileInfo || fiLen < sizeof(VS_FIXEDFILEINFO))
            return L"unknown";

        return to_wstring(HIWORD(pvFileInfo->dwFileVersionMS)) + L"." + to_wstring(LOWORD(pvFileInfo->dwFileVersionMS)) + L"." +
               to_wstring(HIWORD(pvFileInfo->dwFileVersionLS)) + L"." + to_wstring(LOWORD(pvFileInfo->dwFileVersionLS));
    }
#endif
}

