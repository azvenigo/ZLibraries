#include "OSHelpers.h"
#include "StringHelpers.h"

#include <chrono>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include <shellapi.h>
    #pragma comment(lib, "shell32.lib")
#else
    #include <cerrno>
    #include <cstdio>
    #include <cstdlib>
    #include <fcntl.h>
    #include <sys/stat.h>
    #include <sys/wait.h>
    #include <unistd.h>
    #ifdef __APPLE__
        #include <mach-o/dyld.h>
        #include <objc/message.h>
        #include <objc/runtime.h>
        #include <sys/mount.h>
        #include <sys/param.h>
        #include <sys/sysctl.h>

        extern "C" void* objc_autoreleasePoolPush(void);
        extern "C" void  objc_autoreleasePoolPop(void* pPool);
    #endif
#endif

using namespace std;
namespace fs = std::filesystem;

namespace OSH
{
    // clock_cast would say it everywhere, but Apple's libc++ hasn't got it.
    time_t ToTimeT(fs::file_time_type t)
    {
#ifdef _MSC_VER
        const auto sys = chrono::clock_cast<chrono::system_clock>(t);
#else
        const auto sys = chrono::file_clock::to_sys(t);
#endif
        return chrono::system_clock::to_time_t(chrono::time_point_cast<chrono::system_clock::duration>(sys));
    }

#ifdef _WIN32

    namespace
    {
        bool ShellOpen(const wstring& sFile, const wstring& sParams)
        {
            // Anything over 32 is success; the rest are SE_ERR_* codes.
            return (INT_PTR)ShellExecuteW(nullptr, L"open", sFile.c_str(), sParams.empty() ? nullptr : sParams.c_str(), nullptr, SW_SHOWNORMAL) > 32;
        }

        // As CommandLineToArgvW will split it back up: quoted when it has to be, with the
        // backslashes before a quote doubled.
        wstring QuoteArg(const wstring& s)
        {
            if (!s.empty() && s.find_first_of(L" \t\"") == wstring::npos)
                return s;

            wstring sOut(L"\"");
            size_t nSlashes = 0;
            for (wchar_t c : s)
            {
                if (c == L'\\')
                {
                    nSlashes++;
                    continue;
                }
                sOut.append(c == L'"' ? nSlashes * 2 + 1 : nSlashes, L'\\');
                nSlashes = 0;
                sOut.push_back(c);
            }
            sOut.append(nSlashes * 2, L'\\');
            sOut.push_back(L'"');
            return sOut;
        }
    }

    bool OpenWithDefault(const fs::path& path)
    {
        return ShellOpen(path.wstring(), {});
    }

    bool OpenURL(const string& sURL)
    {
        return ShellOpen(SH::s2w(sURL), {});
    }

    bool RevealInFolder(const fs::path& path)
    {
        return ShellOpen(L"explorer", L"/select,\"" + path.wstring() + L"\"");
    }

    bool Launch(const fs::path& exe, const vector<string>& args)
    {
        wstring sParams;
        for (const string& s : args)
            sParams += (sParams.empty() ? L"" : L" ") + QuoteArg(SH::s2w(s));
        return ShellOpen(exe.wstring(), sParams);
    }

    bool HasTrash(const fs::path& path)
    {
        // On a share or a removable drive, SHFileOperation's FOF_ALLOWUNDO deletes for good,
        // without a word.
        const wstring sRoot = path.root_path().wstring();
        if (sRoot.length() < 2 || sRoot[1] != L':')
            return false;       // \\server\share and the like
        return GetDriveTypeW(sRoot.c_str()) == DRIVE_FIXED;
    }

    bool MoveToTrash(const fs::path& path)
    {
        if (!HasTrash(path))
            return false;

        // Wide, so any file name works, and no length cap. pFrom is a list ending in a double null.
        wstring sFrom = path.wstring();
        sFrom.push_back(L'\0');

        SHFILEOPSTRUCTW fileOp = {};
        fileOp.wFunc = FO_DELETE;
        fileOp.pFrom = sFrom.c_str();
        // FOF_WANTNUKEWARNING: a file the bin won't take (too large for it, say) is asked about
        // rather than destroyed.
        fileOp.fFlags = FOF_ALLOWUNDO | FOF_NOERRORUI | FOF_NOCONFIRMATION | FOF_SILENT | FOF_WANTNUKEWARNING;
        return SHFileOperationW(&fileOp) == 0 && !fileOp.fAnyOperationsAborted;
    }

    fs::path ExecutablePath()
    {
        vector<wchar_t> buf(MAX_PATH);
        for (;;)
        {
            const DWORD nLen = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
            if (nLen == 0)
                return {};
            if (nLen < buf.size())
                return fs::path(wstring(buf.data(), nLen));
            buf.resize(buf.size() * 2);     // truncated
        }
    }

    uint32_t ProcessId()
    {
        return (uint32_t)GetCurrentProcessId();
    }

    uint64_t PhysicalMemory()
    {
        MEMORYSTATUSEX memory = {};
        memory.dwLength = sizeof(memory);
        return GlobalMemoryStatusEx(&memory) ? (uint64_t)memory.ullTotalPhys : 0;
    }

    tm LocalTime(time_t t)
    {
        tm local = {};
        if (localtime_s(&local, &t) != 0)       // before 1970 or after 3000; it leaves -1 in every field
        {
            local = {};
            local.tm_mday = 1;
        }
        return local;
    }

#else

    namespace
    {
        // The freedesktop.org Trash spec: https://specifications.freedesktop.org/trash-spec/latest/

        fs::path HomeTrash()
        {
            if (const char* pData = getenv("XDG_DATA_HOME"); pData && *pData)
                return fs::path(pData) / "Trash";
            if (const char* pHome = getenv("HOME"); pHome && *pHome)
                return fs::path(pHome) / ".local/share/Trash";
            return {};
        }

        bool Device(const fs::path& path, dev_t& dev)
        {
            struct stat st;
            if (stat(path.c_str(), &st) != 0)
                return false;
            dev = st.st_dev;
            return true;
        }

        // The nearest folder of path that is there, so a trash not yet made can be placed.
        fs::path NearestExisting(fs::path path)
        {
            error_code ec;
            while (!path.empty() && !fs::exists(path, ec) && path.has_relative_path())
                path = path.parent_path();
            return path;
        }

        // The top of the volume path is on: the last folder up before the device changes.
        fs::path VolumeTop(const fs::path& folder, dev_t dev)
        {
            fs::path top = folder;
            while (top.has_relative_path())
            {
                dev_t parentDev;
                if (!Device(top.parent_path(), parentDev) || parentDev != dev)
                    break;
                top = top.parent_path();
            }
            return top;
        }

        bool UsableTrash(const fs::path& trash)
        {
            struct stat st;
            return lstat(trash.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() && access(trash.c_str(), W_OK | X_OK) == 0;
        }

        // The trash a delete of path goes to, made (with its files and info folders) if bCreate;
        // empty when there is none. The home trash for anything on the home trash's volume, and
        // $topdir/.Trash-$uid for anything elsewhere -- the shared $topdir/.Trash is not used.
        fs::path TrashFor(const fs::path& path, bool bCreate)
        {
            error_code ec;
            const fs::path abs = fs::absolute(path, ec);
            dev_t dev;
            if (ec || !Device(abs, dev))
                return {};

            fs::path trash;
            const fs::path home = HomeTrash();
            dev_t homeDev;
            if (!home.empty() && Device(NearestExisting(home), homeDev) && homeDev == dev)
            {
                trash = home;
            }
            else
            {
                const fs::path top = VolumeTop(abs.parent_path(), dev);
                trash = top / (".Trash-" + to_string(getuid()));
                if (!fs::exists(trash, ec) && !bCreate)
                    return access(top.c_str(), W_OK | X_OK) == 0 ? trash : fs::path();
                if (!fs::exists(trash, ec) && mkdir(trash.c_str(), 0700) != 0)
                    return {};
                if (!UsableTrash(trash))
                    return {};
            }

            if (bCreate)
            {
                fs::create_directories(trash / "files", ec);
                fs::create_directories(trash / "info", ec);
                if (!fs::is_directory(trash / "files", ec) || !fs::is_directory(trash / "info", ec))
                    return {};
            }
            return trash;
        }

        // Path= is a URL-style path: everything but the unreserved characters and '/' escaped.
        string EscapePath(const string& s)
        {
            string sOut;
            for (unsigned char c : s)
            {
                if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~')
                {
                    sOut.push_back((char)c);
                }
                else
                {
                    char hex[4];
                    snprintf(hex, sizeof(hex), "%%%02X", c);
                    sOut += hex;
                }
            }
            return sOut;
        }

        // Run argv, detached: the child forks the program and exits at once, so the program is
        // never our zombie. A pipe that closes on exec says whether exec worked.
        bool Spawn(const vector<string>& args)
        {
            if (args.empty())
                return false;

            vector<char*> argv;
            for (const string& s : args)
                argv.push_back(const_cast<char*>(s.c_str()));
            argv.push_back(nullptr);

            int fds[2];
#ifdef __APPLE__        // no pipe2
            if (pipe(fds) != 0)
                return false;
            fcntl(fds[0], F_SETFD, FD_CLOEXEC);
            fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#else
            if (pipe2(fds, O_CLOEXEC) != 0)
                return false;
#endif

            const pid_t pid = fork();
            if (pid == 0)
            {
                // Only async-signal-safe calls from here: this process may have had other threads.
                setsid();
                if (fork() == 0)
                {
                    execvp(argv[0], argv.data());
                    const int nErr = errno;
                    (void)!write(fds[1], &nErr, sizeof(nErr));
                    _exit(127);
                }
                _exit(0);
            }

            close(fds[1]);
            if (pid < 0)
            {
                close(fds[0]);
                return false;
            }
            waitpid(pid, nullptr, 0);

            int nErr = 0;
            ssize_t n;
            do { n = read(fds[0], &nErr, sizeof(nErr)); } while (n < 0 && errno == EINTR);
            close(fds[0]);
            return n == 0;      // closed by a successful exec
        }
    }

#ifdef __APPLE__
    bool OpenWithDefault(const fs::path& path)
    {
        return Spawn({ "/usr/bin/open", path.string() });
    }

    bool OpenURL(const string& sURL)
    {
        return Spawn({ "/usr/bin/open", sURL });
    }

    bool RevealInFolder(const fs::path& path)
    {
        error_code ec;
        if (fs::is_directory(path, ec))
            return OpenWithDefault(path);
        return Spawn({ "/usr/bin/open", "-R", path.string() });
    }
#else
    bool OpenWithDefault(const fs::path& path)
    {
        return Spawn({ "xdg-open", path.string() });
    }

    bool OpenURL(const string& sURL)
    {
        return Spawn({ "xdg-open", sURL });
    }

    bool RevealInFolder(const fs::path& path)
    {
        error_code ec;
        return OpenWithDefault(fs::is_directory(path, ec) ? path : path.parent_path());
    }
#endif

    bool Launch(const fs::path& exe, const vector<string>& args)
    {
        vector<string> all{ exe.string() };
        all.insert(all.end(), args.begin(), args.end());
        return Spawn(all);
    }

#ifdef __APPLE__
    std::vector<Volume> MountedVolumes()
    {
        std::vector<Volume> volumes;
        const int nCount = getfsstat(nullptr, 0, MNT_NOWAIT);
        if (nCount <= 0)
            return volumes;

        std::vector<struct statfs> mounts((size_t)nCount + 4);     // one may arrive meanwhile
        const int nGot = getfsstat(mounts.data(), (int)(mounts.size() * sizeof(struct statfs)), MNT_NOWAIT);
        for (int i = 0; i < nGot; i++)
        {
            const string sPath(mounts[i].f_mntonname);
            if (sPath.starts_with("/Volumes/") && !(mounts[i].f_flags & MNT_DONTBROWSE))
                volumes.push_back({ sPath, !(mounts[i].f_flags & MNT_LOCAL) });
        }
        std::sort(volumes.begin(), volumes.end(), [](const Volume& a, const Volume& b) { return a.path < b.path; });
        return volumes;
    }

    // Network volumes have none: Finder deletes from those at once.
    bool HasTrash(const fs::path& path)
    {
        struct statfs st;
        return statfs(path.c_str(), &st) == 0 && (st.f_flags & MNT_LOCAL) && !(st.f_flags & MNT_RDONLY);
    }

    // [NSFileManager trashItemAtURL:], through the runtime so that this file stays C++.
    bool MoveToTrash(const fs::path& path)
    {
        error_code ec;
        const fs::path abs = fs::absolute(path, ec);
        if (ec || !HasTrash(abs))
            return false;

        void* pPool = objc_autoreleasePoolPush();
        auto Class_ = [](const char* pName) { return (id)objc_getClass(pName); };
        const id sPath = ((id (*)(id, SEL, const char*))objc_msgSend)(Class_("NSString"), sel_registerName("stringWithUTF8String:"), abs.c_str());
        bool bOK = false;
        if (sPath)
        {
            const id url = ((id (*)(id, SEL, id))objc_msgSend)(Class_("NSURL"), sel_registerName("fileURLWithPath:"), sPath);
            const id manager = ((id (*)(id, SEL))objc_msgSend)(Class_("NSFileManager"), sel_registerName("defaultManager"));
            bOK = ((BOOL (*)(id, SEL, id, id*, id*))objc_msgSend)(manager, sel_registerName("trashItemAtURL:resultingItemURL:error:"), url, nullptr, nullptr);
        }
        objc_autoreleasePoolPop(pPool);
        return bOK;
    }

    fs::path ExecutablePath()
    {
        uint32_t nSize = 0;
        _NSGetExecutablePath(nullptr, &nSize);
        string sPath(nSize, '\0');
        if (_NSGetExecutablePath(sPath.data(), &nSize) != 0)
            return {};
        error_code ec;
        const fs::path exe = fs::canonical(sPath.c_str(), ec);
        return ec ? fs::path(sPath.c_str()) : exe;
    }
#else
    bool HasTrash(const fs::path& path)
    {
        return !TrashFor(path, false).empty();
    }

    bool MoveToTrash(const fs::path& path)
    {
        const fs::path trash = TrashFor(path, true);
        if (trash.empty())
            return false;

        error_code ec;
        const fs::path abs = fs::absolute(path, ec).lexically_normal();
        const string sStem = abs.stem().string();
        const string sExt = abs.extension().string();

        const tm local = LocalTime(time(nullptr));
        char sWhen[32];
        strftime(sWhen, sizeof(sWhen), "%Y-%m-%dT%H:%M:%S", &local);
        const string sInfo = "[Trash Info]\nPath=" + EscapePath(abs.string()) + "\nDeletionDate=" + sWhen + "\n";

        // The info file is made first, exclusively: that is what reserves the name.
        for (int n = 1; n < 10000; n++)
        {
            const string sName = (n == 1) ? abs.filename().string() : sStem + "." + to_string(n) + sExt;
            const fs::path info = trash / "info" / (sName + ".trashinfo");
            const fs::path dest = trash / "files" / sName;

            const int fd = open(info.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            if (fd < 0)
            {
                if (errno == EEXIST)
                    continue;
                return false;
            }
            const bool bWritten = write(fd, sInfo.data(), sInfo.size()) == (ssize_t)sInfo.size();
            close(fd);

            // A file left in files/ with no info would be overwritten by rename; skip its name.
            struct stat st;
            if (!bWritten || lstat(dest.c_str(), &st) == 0)
            {
                unlink(info.c_str());
                if (!bWritten)
                    return false;
                continue;
            }

            if (rename(abs.c_str(), dest.c_str()) == 0)
                return true;

            unlink(info.c_str());
            return false;
        }
        return false;
    }

    fs::path ExecutablePath()
    {
        error_code ec;
        std::string sExe = fs::read_symlink("/proc/self/exe", ec).string();
        if (ec)
            return fs::path();

        // Said of a running exe that an update has been renamed over: the name leads to the new one.
        const std::string kDeleted(" (deleted)");
        if (sExe.ends_with(kDeleted) && !fs::exists(sExe, ec))
            sExe.resize(sExe.size() - kDeleted.size());
        return sExe;
    }
#endif

    uint32_t ProcessId()
    {
        return (uint32_t)getpid();
    }

    uint64_t PhysicalMemory()
    {
#ifdef __APPLE__
        uint64_t nBytes = 0;
        size_t nLen = sizeof(nBytes);
        return sysctlbyname("hw.memsize", &nBytes, &nLen, nullptr, 0) == 0 ? nBytes : 0;
#else
        const long nPages = sysconf(_SC_PHYS_PAGES);
        const long nPageSize = sysconf(_SC_PAGE_SIZE);
        return (nPages > 0 && nPageSize > 0) ? (uint64_t)nPages * (uint64_t)nPageSize : 0;
#endif
    }

    tm LocalTime(time_t t)
    {
        tm local = {};
        if (!localtime_r(&t, &local))
        {
            local = {};
            local.tm_mday = 1;
        }
        return local;
    }

#endif
}
