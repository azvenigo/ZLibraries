#pragma once

#include <string>
#include <string_view>
#include <filesystem>
#include <vector>
#include <cstdint>
#include "StringHelpers.h"
#include "ZPath.h"

//////////////////////////////////////////////////////////////////////////////////////////
// FH: everything that touches the filesystem. If a call has to stat, open, enumerate or create something,
// it belongs here; if it just manipulates the text of a path, it belongs on ZPath.
//
// Nothing here throws: failures come back as false, or as the value passed in. Functions come in A/W pairs
// with an alias that resolves to whichever matches _UNICODE.
//////////////////////////////////////////////////////////////////////////////////////////
namespace FH
{
    enum Perms : uint32_t
    {
        kRead = 1 << 0,
        kWrite = 1 << 1
    };


    //-------------------------------------------------------------------------
    // Interrogation - what is there, and may we touch it
    //-------------------------------------------------------------------------

    // ZPath overloads. Exists understands remote paths too: an HTTP URL is probed with a
    // HEAD request rather than a stat.
    bool                Exists(const ZPath& path);
    bool                IsDirectory(const ZPath& path);

    bool                HasPermission(const std::filesystem::path& path, Perms perms = kRead);
    bool                CanEnter(const std::filesystem::path& path);    // can the directory actually be enumerated

    //-------------------------------------------------------------------------
    // Whole-file and whole-tree access
    //-------------------------------------------------------------------------

    bool                ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& outVector);  // Assumes file is reasonably sized to fit in memory

    // Writes a temp file beside path, then renames it into place, so path is never left half
    // written. With bReplace false, fails with errc::file_exists if path is there.
    std::error_code     WriteFileAtomic(const std::filesystem::path& path, const std::vector<uint8_t>& data, bool bReplace = true);

    // Renames a file or folder, copying a file to another drive if need be. Never replaces: if
    // something is at to already, fails with errc::file_exists and from stays where it was.
    std::error_code     MoveNoReplace(const std::filesystem::path& from, const std::filesystem::path& to);

    bool                SameContents(const std::filesystem::path& a, const std::filesystem::path& b);  // byte for byte; false if either can't be read

    bool                EnsureFolderExists(const ZPath& path);          // creates the whole chain if missing

    // Flat list of every regular file under sFolder, with the byte total. Unreadable
    // subtrees are skipped rather than failing the scan. For repeated queries over a large
    // tree use FH::FileIndex (see the note below) instead.
    bool                ScanFolderA(std::string sFolder, tStringList& fileListResults, int64_t& totalBytes, bool bRecursive = false);
    bool                ScanFolderW(std::wstring sFolder, tWStringList& fileListResults, int64_t& totalBytes, bool bRecursive = false);

    //-------------------------------------------------------------------------
    // Path text that needs the filesystem to resolve
    //-------------------------------------------------------------------------

    std::string         CanonicalizeA(const std::string& sPath, bool bEncloseWhitespaces = false);     // converts slashes, resolves relative paths, adds trailing slash to directories, surrounds with quotes if path includes whitespaces
    std::wstring        CanonicalizeW(const std::wstring& sPath, bool bEncloseWhitespaces = false);

    // Shell-style glob match ('*' and '?') of a single name against a pattern. Text only -
    // nothing is enumerated, so pass it names you already have.
    bool                FNMatchA(const std::string& pattern, const std::string& search, bool bCaseSensitive = true);
    bool                FNMatchW(const std::wstring& pattern, const std::wstring& search, bool bCaseSensitive = true);


    //-------------------------------------------------------------------------
    // Width-neutral aliases, resolved by _UNICODE
    //-------------------------------------------------------------------------

#ifdef _UNICODE
    inline bool         ReadWholeFile(const std::wstring& sPath, std::vector<uint8_t>& outVector) { return ReadWholeFile(std::filesystem::path(sPath), outVector); }
    inline bool         HasPermission(const std::wstring& sPath, Perms perms = kRead) { return HasPermission(std::filesystem::path(sPath), perms); }
    inline bool         ScanFolder(const std::wstring& sFolder, tWStringList& fileListResults, int64_t& totalBytes, bool bRecursive = false) { return ScanFolderW(sFolder, fileListResults, totalBytes, bRecursive); }
    inline std::wstring Canonicalize(const std::wstring& sPath, bool bEncloseWhitespaces = false) { return CanonicalizeW(sPath, bEncloseWhitespaces); }
    inline bool         FNMatch(const std::wstring& pattern, const std::wstring& search, bool bCaseSensitive = true) { return FNMatchW(pattern, search, bCaseSensitive); }
#else
    inline bool         ReadWholeFile(const std::string& sPath, std::vector<uint8_t>& outVector) { return ReadWholeFile(std::filesystem::path(sPath), outVector); }
    inline bool         HasPermission(const std::string& sPath, Perms perms = kRead) { return HasPermission(std::filesystem::path(sPath), perms); }
    inline bool         ScanFolder(const std::string& sFolder, tStringList& fileListResults, int64_t& totalBytes, bool bRecursive = false) { return ScanFolderA(sFolder, fileListResults, totalBytes, bRecursive); }
    inline std::string  Canonicalize(const std::string& sPath, bool bEncloseWhitespaces = false) { return CanonicalizeA(sPath, bEncloseWhitespaces); }
    inline bool         FNMatch(const std::string& pattern, const std::string& search, bool bCaseSensitive = true) { return FNMatchA(pattern, search, bCaseSensitive); }
#endif

    // Indexing of a whole directory tree in memory (FH::FileIndex) is in ZFileIndexer.h.

    //-------------------------------------------------------------------------
    // Platform specific
    //-------------------------------------------------------------------------

#ifdef _WIN64
    // Version string from a PE's resource block, e.g. "1.2.3.4". Empty if the file carries
    // no version resource.
    std::wstring        GetFileVersion(const std::wstring& sFilePath);
    inline std::string  GetFileVersion(const std::string& sFilePath) { return SH::w2s(GetFileVersion(SH::s2w(sFilePath))); }
#endif

}
