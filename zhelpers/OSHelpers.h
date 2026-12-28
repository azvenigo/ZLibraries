#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

//////////////////////////////////////////////////////////////////////////////////////////
// OSH - what an app asks of the desktop and the OS around it: open a file the way a double
// click would, show it in its folder, start another program, send a file to the trash.
// Each call has a Windows implementation, a freedesktop one (Linux) and a macOS one.
//
// Nothing here throws. Nothing here waits for a program it starts.
//////////////////////////////////////////////////////////////////////////////////////////
namespace OSH
{
    // With whatever the desktop opens it with: ShellExecute "open", or xdg-open.
    bool                    OpenWithDefault(const std::filesystem::path& path);
    bool                    OpenURL(const std::string& sURL);

    // The file manager on path's folder, with path selected where the file manager can be told
    // to (Explorer). Elsewhere the folder is just opened.
    bool                    RevealInFolder(const std::filesystem::path& path);

    // exe, each of args one argument. An exe with no folder is looked up on PATH. False if it
    // could not be started.
    bool                    Launch(const std::filesystem::path& exe, const std::vector<std::string>& args = {});

    // Whether path can go to the Recycle Bin / trash, so a delete of it could be undone. Windows
    // keeps a Recycle Bin on fixed drives only. freedesktop has the home trash, and one at the
    // top of any other volume we may write to.
    bool                    HasTrash(const std::filesystem::path& path);

    // To the Recycle Bin / trash. False, with path untouched, if it has none (HasTrash) or the
    // move failed. Never a permanent delete -- that is the caller's call to make.
    bool                    MoveToTrash(const std::filesystem::path& path);

#ifdef __APPLE__
    // The other disks Finder shows: cards, external drives, disk images and shares. The mount table
    // answers, so none of them is touched, and macOS doesn't ask the user about them.
    struct Volume
    {
        std::filesystem::path   path;               // /Volumes/<name>
        bool                    bNetwork = false;
    };
    std::vector<Volume>     MountedVolumes();
#endif

    std::filesystem::path   ExecutablePath();       // this process's exe, wherever it was started from
    uint32_t                ProcessId();
    uint64_t                PhysicalMemory();       // installed RAM in bytes; 0 if it can't be told
    std::tm                 LocalTime(std::time_t t);       // January 1st 1900 for a time the system can't convert
    std::time_t             ToTimeT(std::filesystem::file_time_type t);
}
