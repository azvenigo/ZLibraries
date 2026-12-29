#pragma once

#include <cstdint>
#include <string>

//////////////////////////////////////////////////////////////////////////////////////////////////
// ZUpdate: checks the vercheck service (github.com/azvenigo/ZVersionCheck) for a newer build of
// the running app, and on request replaces the running exe with it.
//
//   ZUpdate::SetHost("www.example.com");                // the server that runs the service
//   ZUpdate::Start("zfiletool", ZAPP_VERSION, true);    // returns at once
//   ...the app runs as normal...
//   // at exit: one line on stderr, only if a newer build was reported in time
//
// The check runs on a detached thread with short timeouts and never reports an error. Nothing
// waits for it: if the reply hasn't arrived by the time the app exits, the app exits anyway and
// the thread goes with it. A GUI app passes bNoticeAtExit=false and asks Available() instead.
//
// Apply() downloads the release beside the running exe as <exe>.new,
// checks its size and sha256 against what the service published, then renames the running exe to
// <exe>.old and <exe>.new into its place (Windows allows renaming a running exe). The next Start()
// from the new build deletes the .old. On Linux <exe>.new is renamed over the exe in one step, and
// nothing is left over. The running process carries on as the old version until it exits.
//
// On a Mac the release is a zip of the .app, and the whole app is replaced. Besides the size and
// sha256 it has to be signed as the running one is (so a build signed ad hoc can't update) and be the
// version that was offered. It is put together in a hidden folder beside the app, which afterwards
// holds the old one until the next Start(). A copy macOS runs from its download folder or a disk
// image can't be replaced: Apply() says to move it to Applications.
//
// Built with ENABLE_TALLY, the check carries the pending ZTally batch and the install id, and the
// server's ack is applied on the app's own thread, in Available() or at exit. A lost ack only
// means the same batch is sent again, which the server drops.
//
// Versions compare as runs of digits, so "1.0.0.95" < "1.0.0.100" and "2026.10.16.0905" <
// "2026.10.16.1432". Anything else in the string only separates numbers.
//
// Windows: WinHTTP + BCrypt, linked from here. Linux: libcurl.so.4, loaded at run time (no build
// dependency; without it the check fails silently like any other), and sha.cpp, which the app
// builds alongside. macOS: the same with its own libcurl, and the Security and CoreFoundation
// frameworks, which the app links.
//////////////////////////////////////////////////////////////////////////////////////////////////

namespace ZUpdate
{
    struct Release
    {
        std::string sLatest;
        std::string sUrl;           // the file Apply() downloads
        std::string sSha256;
        int64_t     nSize = 0;
        std::string sMinSupported;  // "" = not set
        std::string sNotesUrl;      // "" = not set; a page for people to read
    };

    enum eResult
    {
        kUpdated,
        kUnsupported,       // not from where this copy runs
        kNotWritable,       // can't create a file beside the exe (e.g. under Program Files)
        kDownloadFailed,
        kBadDownload,       // size, sha256 or signature didn't match, or the release names neither
        kSwapFailed         // the renames failed; the running exe was put back
    };

    // Starts the background check and returns at once. Once per process; later calls do nothing.
    void Start(const std::string& sApp, const std::string& sVersion, bool bNoticeAtExit);

    // Non-blocking. True once the background check has found a release newer than this build.
    bool Available(Release& release);

    // Blocking check, for when the user asks to update. True with a release, newer or not.
    bool Check(const std::string& sApp, const std::string& sVersion, Release& release, std::string& sError);

    // Blocking. Downloads the release and swaps it in for the running exe. See the header comment.
    eResult Apply(const Release& release, std::string& sError);

    // <0, 0 or >0 as a is older than, the same as or newer than b.
    int  CompareVersions(const std::string& a, const std::string& b);
    inline bool IsNewer(const std::string& sLatest, const std::string& sCurrent) { return CompareVersions(sLatest, sCurrent) > 0; }

    // The service to ask. There is no default: call this before Start() or Check(), or neither
    // finds a release.
    void SetHost(const std::string& sHost);
};
