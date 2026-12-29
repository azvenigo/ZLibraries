#include "ZUpdate.h"
#include "StringHelpers.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>

#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable: 4365) // for json.hpp : conversion from int to uint8_t
    #pragma warning(disable: 4623) // for json.hpp : default constructor was implicitly defined as deleted
    #pragma warning(disable: 5039) // for json.hpp : throwing function passed to extern "C"
#endif
#include "json.hpp"
#ifdef _MSC_VER
    #pragma warning(pop)
#endif

#ifdef ENABLE_TALLY
    #include "ZTally.h"
#endif

#ifdef _WIN32
    #include <Windows.h>
    #include <winhttp.h>
    #include <bcrypt.h>
    #include <io.h>
    #pragma comment(lib, "winhttp.lib")
    #pragma comment(lib, "bcrypt.lib")
    #define ZUPDATE_SUPPORTED
#elif defined(__linux__) || defined(__APPLE__)
    #include "sha.h"
    #include <dlfcn.h>
    #include <fcntl.h>
    #include <sys/stat.h>
    #include <unistd.h>
    #include <ctime>
    #include <cstring>
    #ifdef __APPLE__
        #include <CoreFoundation/CoreFoundation.h>
        #include <Security/Security.h>
        #include <crt_externs.h>
        #include <mach-o/dyld.h>
        #include <spawn.h>
        #include <sys/wait.h>
        #include <cerrno>
        #include <climits>
        #include <filesystem>
        #include <vector>
    #endif
    #define ZUPDATE_SUPPORTED
#endif

namespace ZUpdate
{
    namespace
    {
#ifdef _WIN64
        constexpr const char* kPlatform = "win64";
#elif defined(__APPLE__)
        constexpr const char* kPlatform = "mac";
#else
        constexpr const char* kPlatform = "linux";
#endif

        // Everything the background check touches. Allocated once and never freed, so the
        // detached thread can't outlive it while the process is tearing down.
        struct State
        {
            std::mutex  mutex;
            std::string sHost;              // "" = the app named none, so there is nothing to ask
            std::string sVersion;
            bool        bStarted = false;
            bool        bFound = false;     // a newer release came back
            bool        bNotice = false;    // print it at exit
            Release     release;
            int64_t     nAck = -1;          // tally batch the server stored, not yet acked
        };

        State& TheState()
        {
            static State* pState = new State;
            return *pState;
        }

        // "/v/<app>?v=...&p=...[&id=...&t=...]". Called on the app's thread: it takes the tally batch.
        std::string RequestPath(const std::string& sApp, const std::string& sVersion)
        {
            std::string sPath = "/v/" + SH::URL_Encode(sApp) + "?v=" + SH::URL_Encode(sVersion) + "&p=" + kPlatform;

#ifdef ENABLE_TALLY
            std::string sId = ZTally::gTally.InstallId();     // "" when the user opted out
            if (!sId.empty())
            {
                sPath += "&id=" + sId;

                std::string sTelemetry = ZTally::gTally.BeginSubmit();
                if (!sTelemetry.empty())
                    sPath += "&t=" + SH::URL_Encode(sTelemetry);
            }
#endif

            return sPath;
        }

        void ApplyAck(int64_t nAck)
        {
#ifdef ENABLE_TALLY
            if (nAck >= 0)
                ZTally::gTally.Ack((uint32_t)nAck);
#else
            (void)nAck;
#endif
        }

        // False when the reply isn't a release (the app isn't published, or the body is garbage).
        bool ParseRelease(const std::string& sBody, Release& release, int64_t& nAck)
        {
            nlohmann::json j = nlohmann::json::parse(sBody, nullptr, false);
            if (!j.is_object())
                return false;

            auto Text = [&](const char* pKey, std::string& sOut)
            {
                auto it = j.find(pKey);
                if (it != j.end() && it->is_string())
                    sOut = it->get<std::string>();
            };

            Text("latest", release.sLatest);
            Text("url", release.sUrl);
            Text("sha256", release.sSha256);
            Text("min_supported", release.sMinSupported);
            Text("notes_url", release.sNotesUrl);

            auto size = j.find("size");
            if (size != j.end() && size->is_number_integer())
                release.nSize = size->get<int64_t>();

            auto ack = j.find("ack");
            if (ack != j.end() && ack->is_number_unsigned() && ack->get<uint64_t>() <= UINT32_MAX)
                nAck = (int64_t)ack->get<uint64_t>();

            return !release.sLatest.empty() && !release.sUrl.empty();
        }

        constexpr uint32_t kCheckTimeoutMS = 5000;     // the background check
        constexpr uint32_t kAskTimeoutMS   = 15000;    // a check the user is waiting on
        constexpr uint32_t kFetchTimeoutMS = 60000;    // downloading a release (per network operation)

#ifdef _WIN32
        std::wstring ExePath()
        {
            std::wstring sPath(MAX_PATH, L'\0');
            while (true)
            {
                DWORD nLen = GetModuleFileNameW(nullptr, sPath.data(), (DWORD)sPath.size());
                if (nLen == 0)
                    return {};
                if (nLen < sPath.size())
                {
                    sPath.resize(nLen);
                    return sPath;
                }
                sPath.resize(sPath.size() * 2);
            }
        }

        std::string ExeName()
        {
            std::wstring sPath = ExePath();
            size_t nSlash = sPath.find_last_of(L"\\/");
            if (nSlash != std::wstring::npos)
                sPath = sPath.substr(nSlash + 1);
            size_t nDot = sPath.find_last_of(L'.');
            if (nDot != std::wstring::npos)
                sPath.resize(nDot);
            return SH::w2s(sPath);
        }

        struct Handle
        {
            HINTERNET h = nullptr;
            explicit Handle(HINTERNET handle) : h(handle) {}
            ~Handle() { if (h) WinHttpCloseHandle(h); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
        };

        // One GET, redirects followed. onData gets the body as it arrives and returns false to stop.
        bool Get(const std::string& sUrlUTF8, uint32_t nTimeoutMS, const std::function<bool(const char*, size_t)>& onData, std::string& sError)
        {
            const std::wstring sUrl(SH::s2w(sUrlUTF8));
            URL_COMPONENTS parts = {};
            parts.dwStructSize = sizeof(parts);
            parts.dwHostNameLength = (DWORD)-1;
            parts.dwUrlPathLength = (DWORD)-1;
            parts.dwExtraInfoLength = (DWORD)-1;
            if (!WinHttpCrackUrl(sUrl.c_str(), 0, 0, &parts))
            {
                sError = "bad url";
                return false;
            }

            std::wstring sHost(parts.lpszHostName, parts.dwHostNameLength);
            std::wstring sPath(parts.lpszUrlPath, parts.dwUrlPathLength);
            sPath.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
            DWORD nFlags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;

            Handle session(WinHttpOpen(L"ZUpdate", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session.h)
            {
                sError = "no network";
                return false;
            }
            WinHttpSetTimeouts(session.h, (int)nTimeoutMS, (int)nTimeoutMS, (int)nTimeoutMS, (int)nTimeoutMS);

            Handle connect(WinHttpConnect(session.h, sHost.c_str(), parts.nPort, 0));
            Handle request(connect.h ? WinHttpOpenRequest(connect.h, L"GET", sPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, nFlags) : nullptr);
            if (!request.h ||
                !WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(request.h, nullptr))
            {
                sError = "couldn't reach " + SH::w2s(sHost);
                return false;
            }

            DWORD nStatus = 0;
            DWORD nStatusSize = sizeof(nStatus);
            WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &nStatus, &nStatusSize, WINHTTP_NO_HEADER_INDEX);
            if (nStatus != HTTP_STATUS_OK)
            {
                sError = nStatus == HTTP_STATUS_NOT_FOUND ? "not found" : SH::w2s(sHost) + " answered " + std::to_string(nStatus);
                return false;
            }

            char buf[16384];
            DWORD nRead = 0;
            while (true)
            {
                if (!WinHttpReadData(request.h, buf, sizeof(buf), &nRead))
                {
                    sError = "the download was cut off";
                    return false;
                }
                if (nRead == 0)
                    return true;
                if (!onData(buf, nRead))
                    return false;   // onData set sError
            }
        }

        class Sha256
        {
        public:
            Sha256()
            {
                if (BCryptOpenAlgorithmProvider(&mAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0)
                    BCryptCreateHash(mAlg, &mHash, nullptr, 0, nullptr, 0, 0);
            }
            ~Sha256()
            {
                if (mHash)
                    BCryptDestroyHash(mHash);
                if (mAlg)
                    BCryptCloseAlgorithmProvider(mAlg, 0);
            }
            Sha256(const Sha256&) = delete;
            Sha256& operator=(const Sha256&) = delete;

            bool Update(const char* pData, size_t nLen)
            {
                return mHash && BCryptHashData(mHash, (PUCHAR)pData, (ULONG)nLen, 0) == 0;
            }

            std::string Hex()
            {
                unsigned char digest[32];
                if (!mHash || BCryptFinishHash(mHash, digest, sizeof(digest), 0) != 0)
                    return {};

                static const char* kHex = "0123456789abcdef";
                std::string sOut;
                for (unsigned char c : digest)
                {
                    sOut += kHex[c >> 4];
                    sOut += kHex[c & 15];
                }
                return sOut;
            }

        private:
            BCRYPT_ALG_HANDLE  mAlg = nullptr;
            BCRYPT_HASH_HANDLE mHash = nullptr;
        };

        bool OlderThanAnHour(const std::wstring& sPath)
        {
            WIN32_FILE_ATTRIBUTE_DATA data;
            if (!GetFileAttributesExW(sPath.c_str(), GetFileExInfoStandard, &data))
                return false;

            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            ULARGE_INTEGER a;
            ULARGE_INTEGER b;
            a.LowPart = data.ftLastWriteTime.dwLowDateTime;
            a.HighPart = data.ftLastWriteTime.dwHighDateTime;
            b.LowPart = now.dwLowDateTime;
            b.HighPart = now.dwHighDateTime;
            return b.QuadPart > a.QuadPart + 36000000000ULL;   // 100ns ticks
        }

        // What an earlier update left beside the exe: the replaced exe(s), and a download that never
        // got swapped in. A recent .new is left alone in case another copy is applying it right now.
        void CleanUpBeside(const std::wstring& sExe)
        {
            std::wstring sDir = sExe.substr(0, sExe.find_last_of(L"\\/") + 1);

            WIN32_FIND_DATAW find;
            HANDLE hFind = FindFirstFileW((sExe + L".old*").c_str(), &find);
            if (hFind != INVALID_HANDLE_VALUE)
            {
                do
                {
                    DeleteFileW((sDir + find.cFileName).c_str());     // fails harmlessly if that one is still running
                } while (FindNextFileW(hFind, &find));
                FindClose(hFind);
            }

            if (OlderThanAnHour(sExe + L".new"))
                DeleteFileW((sExe + L".new").c_str());
        }

        bool StderrIsConsole()
        {
            return _isatty(_fileno(stderr)) != 0;
        }

#elif defined(ZUPDATE_SUPPORTED)
#ifdef __APPLE__
        std::string ExePath()
        {
            char buf[PATH_MAX];
            char resolved[PATH_MAX];
            uint32_t nSize = sizeof(buf);
            if (_NSGetExecutablePath(buf, &nSize) != 0 || !realpath(buf, resolved))
                return {};
            return resolved;
        }
#else
        std::string ExePath()
        {
            std::string sPath(256, '\0');
            while (true)
            {
                const ssize_t nLen = readlink("/proc/self/exe", sPath.data(), sPath.size());
                if (nLen <= 0)
                    return {};
                if ((size_t)nLen < sPath.size())
                {
                    sPath.resize((size_t)nLen);
                    return sPath;
                }
                sPath.resize(sPath.size() * 2);
            }
        }
#endif

        std::string ExeName()
        {
            const std::string sPath = ExePath();
            return sPath.substr(sPath.find_last_of('/') + 1);
        }

        // libcurl, loaded when first needed rather than linked: every desktop has libcurl.so.4, but linking
        // it would mean its headers to build and its presence to start at all. Its ABI is stable, so the
        // few calls and option numbers are declared here. macOS has its own.
        struct Curl
        {
            enum : int
            {
                kWriteData          = 10001,
                kUrl                = 10002,
                kUserAgent          = 10018,
                kWriteFunction      = 20011,
                kLowSpeedLimit      = 19,
                kLowSpeedTime       = 20,
                kFollowLocation     = 52,
                kMaxRedirs          = 68,
                kNoSignal           = 99,
                kConnectTimeoutMS   = 156,
                kInfoResponseCode   = 0x200002,
                kGlobalDefault      = 3
            };

            int   (*global_init)(long) = nullptr;
            void* (*easy_init)() = nullptr;
            int   (*easy_setopt)(void*, int, ...) = nullptr;
            int   (*easy_perform)(void*) = nullptr;
            int   (*easy_getinfo)(void*, int, ...) = nullptr;
            void  (*easy_cleanup)(void*) = nullptr;
            const char* (*easy_strerror)(int) = nullptr;
        };

        // Null when there's no libcurl.
        const Curl* TheCurl()
        {
            static const Curl* pCurl = []() -> const Curl*
            {
#ifdef __APPLE__
                void* pLib = dlopen("/usr/lib/libcurl.4.dylib", RTLD_NOW | RTLD_LOCAL);
#else
                void* pLib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
#endif
                if (!pLib)
                    return nullptr;

                static Curl curl;
                curl.global_init   = (int (*)(long))dlsym(pLib, "curl_global_init");
                curl.easy_init     = (void* (*)())dlsym(pLib, "curl_easy_init");
                curl.easy_setopt   = (int (*)(void*, int, ...))dlsym(pLib, "curl_easy_setopt");
                curl.easy_perform  = (int (*)(void*))dlsym(pLib, "curl_easy_perform");
                curl.easy_getinfo  = (int (*)(void*, int, ...))dlsym(pLib, "curl_easy_getinfo");
                curl.easy_cleanup  = (void (*)(void*))dlsym(pLib, "curl_easy_cleanup");
                curl.easy_strerror = (const char* (*)(int))dlsym(pLib, "curl_easy_strerror");
                if (!curl.global_init || !curl.easy_init || !curl.easy_setopt || !curl.easy_perform ||
                    !curl.easy_getinfo || !curl.easy_cleanup || !curl.easy_strerror)
                    return nullptr;

                // Nothing waits for the check at exit, so OpenSSL's own cleanup there would free
                // what its thread is still using. (OPENSSL_INIT_NO_ATEXIT, before anything else inits it)
                if (auto initCrypto = (int (*)(uint64_t, const void*))dlsym(pLib, "OPENSSL_init_crypto"))
                    initCrypto(0x00080000, nullptr);

                // Once, before any other thread can be in curl: it isn't thread-safe.
                if (curl.global_init(Curl::kGlobalDefault) != 0)
                    return nullptr;
                return &curl;
            }();
            return pCurl;
        }

        // One GET, redirects followed. onData gets the body as it arrives and returns false to stop.
        // Times out like WinHTTP does: per step, not for the whole transfer.
        bool Get(const std::string& sUrl, uint32_t nTimeoutMS, const std::function<bool(const char*, size_t)>& onData, std::string& sError)
        {
            const Curl* pCurl = TheCurl();
            if (!pCurl)
            {
                sError = "no libcurl";
                return false;
            }

            struct Transfer
            {
                const Curl*     pCurl;
                void*           pEasy;
                const std::function<bool(const char*, size_t)>* pOnData;
                bool            bStopped = false;
            };

            // Only a 200's body is the file; anything else is a page about the error.
            auto Write = [](char* pData, size_t nSize, size_t nCount, void* pUser) -> size_t
            {
                Transfer& t = *(Transfer*)pUser;
                long nStatus = 0;
                t.pCurl->easy_getinfo(t.pEasy, Curl::kInfoResponseCode, &nStatus);
                if (nStatus == 200 && !(*t.pOnData)(pData, nSize * nCount))
                {
                    t.bStopped = true;
                    return 0;
                }
                return nSize * nCount;
            };
            size_t (*pWrite)(char*, size_t, size_t, void*) = Write;

            void* pEasy = pCurl->easy_init();
            if (!pEasy)
            {
                sError = "no network";
                return false;
            }

            Transfer t{ pCurl, pEasy, &onData };
            pCurl->easy_setopt(pEasy, Curl::kUrl, sUrl.c_str());
            pCurl->easy_setopt(pEasy, Curl::kUserAgent, "ZUpdate");
            pCurl->easy_setopt(pEasy, Curl::kFollowLocation, 1L);
            pCurl->easy_setopt(pEasy, Curl::kMaxRedirs, 10L);
            pCurl->easy_setopt(pEasy, Curl::kNoSignal, 1L);       // timeouts without SIGALRM, from any thread
            pCurl->easy_setopt(pEasy, Curl::kConnectTimeoutMS, (long)nTimeoutMS);
            pCurl->easy_setopt(pEasy, Curl::kLowSpeedLimit, 1L);
            pCurl->easy_setopt(pEasy, Curl::kLowSpeedTime, (long)((nTimeoutMS + 999) / 1000));
            pCurl->easy_setopt(pEasy, Curl::kWriteFunction, pWrite);
            pCurl->easy_setopt(pEasy, Curl::kWriteData, &t);

            const int nResult = pCurl->easy_perform(pEasy);
            long nStatus = 0;
            pCurl->easy_getinfo(pEasy, Curl::kInfoResponseCode, &nStatus);
            const std::string sCurlError(nResult != 0 ? pCurl->easy_strerror(nResult) : "");
            pCurl->easy_cleanup(pEasy);

            if (t.bStopped)
                return false;   // onData set sError

            if (nResult != 0 && nStatus == 0)
            {
                sError = "couldn't reach the server (" + sCurlError + ")";
                return false;
            }
            if (nStatus != 200)
            {
                sError = nStatus == 404 ? "not found" : "the server answered " + std::to_string(nStatus);
                return false;
            }
            if (nResult != 0)
            {
                sError = "the download was cut off (" + sCurlError + ")";
                return false;
            }
            return true;
        }

        class Sha256
        {
        public:
            Sha256()                                        { mHash.Init(); }
            bool Update(const char* pData, size_t nLen)     { mHash.Compute((const uint8_t*)pData, nLen); return true; }

            std::string Hex()
            {
                mHash.Final();
                std::string sOut(mHash.ToString());
                for (char& c : sOut)
                    c = (char)tolower((unsigned char)c);
                return sOut;
            }

        private:
            SHA::SHA256Hash mHash;
        };

        // The release into fd, which it closes: the size and hash published for it, starting with sMagic,
        // and on disk before anything is swapped (see the Windows half). kUpdated when it is all there;
        // otherwise sNew is deleted.
        eResult Download(const Release& release, int fd, const std::string& sNew, const std::string& sMagic, const char* pNotIt, std::string& sError)
        {
            Sha256 hash;
            int64_t nReceived = 0;
            auto onData = [&](const char* pData, size_t nLen)
            {
                if (nReceived == 0 && (nLen < sMagic.size() || memcmp(pData, sMagic.data(), sMagic.size()) != 0))
                {
                    sError = pNotIt;
                    return false;
                }

                nReceived += (int64_t)nLen;
                if (nReceived > release.nSize)
                {
                    sError = "the download is bigger than the release";
                    return false;
                }

                while (nLen > 0)
                {
                    const ssize_t nWritten = write(fd, pData, nLen);
                    if (nWritten <= 0)
                    {
                        sError = "couldn't write " + sNew;
                        return false;
                    }
                    hash.Update(pData, (size_t)nWritten);
                    pData += nWritten;
                    nLen -= (size_t)nWritten;
                }
                return true;
            };

            bool bOK = Get(release.sUrl, kFetchTimeoutMS, onData, sError);
            if (bOK && fsync(fd) != 0)
            {
                sError = "couldn't write " + sNew;
                bOK = false;
            }
            close(fd);

            if (!bOK)
            {
                unlink(sNew.c_str());
                if (sError == "not found")
                    sError = "the release file isn't on the server";
                return kDownloadFailed;
            }

            std::string sExpected(release.sSha256);
            for (char& c : sExpected)
                c = (char)tolower((unsigned char)c);

            if (nReceived != release.nSize || hash.Hex() != sExpected)
            {
                unlink(sNew.c_str());
                sError = "the download doesn't match the published release";
                return kBadDownload;
            }
            return kUpdated;
        }

#ifdef __APPLE__
        // The app's bundle, "" when the exe isn't in one.
        std::string BundlePath()
        {
            const std::string sExe(ExePath());
            const size_t nEnd = sExe.rfind(".app/Contents/MacOS/");
            return nEnd == std::string::npos ? std::string() : sExe.substr(0, nEnd + 4);
        }

        // The folders an update makes beside the app, hidden: what it is putting together, renamed once
        // it holds the app that was replaced.
        std::string BesidePrefix(const std::string& sBundle, const char* pKind)
        {
            const size_t nName = sBundle.find_last_of('/') + 1;
            return sBundle.substr(0, nName) + "." + sBundle.substr(nName) + pKind;
        }
        constexpr const char* kUpdateFolder = ".update.";
        constexpr const char* kOldFolder    = ".old.";

        // What an earlier update left beside the app. A recent one that wasn't finished is left alone
        // in case another copy is applying it right now.
        void CleanUpBeside(const std::string&)
        {
            const std::string sBundle(BundlePath());
            if (sBundle.empty())
                return;

            const std::string sOld(BesidePrefix(sBundle, kOldFolder));
            const std::string sUpdate(BesidePrefix(sBundle, kUpdateFolder));

            // Listed first, then deleted.
            std::vector<std::filesystem::path> leftovers;
            std::error_code ec;
            for (std::filesystem::directory_iterator it(std::filesystem::path(sBundle).parent_path(), ec), end; !ec && it != end; it.increment(ec))
            {
                const std::string s(it->path().string());
                struct stat st;
                if (s.starts_with(sOld) || (s.starts_with(sUpdate) && stat(s.c_str(), &st) == 0 && time(nullptr) > st.st_mtime + 3600))
                    leftovers.push_back(it->path());
            }
            for (const std::filesystem::path& p : leftovers)
                std::filesystem::remove_all(p, ec);
        }

        // Unpacks a zip as Finder does, with what a signature needs kept.
        bool Unzip(const std::string& sZip, const std::string& sFolder)
        {
            const char* args[] = { "/usr/bin/ditto", "-x", "-k", sZip.c_str(), sFolder.c_str(), nullptr };
            pid_t pid = 0;
            int nStatus = 0;
            if (posix_spawn(&pid, args[0], nullptr, nullptr, (char* const*)args, *_NSGetEnviron()) != 0)
                return false;
            while (waitpid(pid, &nStatus, 0) < 0)
            {
                if (errno != EINTR)
                    return false;
            }
            return WIFEXITED(nStatus) && WEXITSTATUS(nStatus) == 0;
        }

        // Releases a CoreFoundation object.
        template <typename T>
        struct Ref
        {
            T ref = nullptr;
            ~Ref() { if (ref) CFRelease(ref); }
        };

        bool PathUrl(const std::string& sPath, Ref<CFURLRef>& url)
        {
            url.ref = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8*)sPath.data(), (CFIndex)sPath.size(), true);
            return url.ref != nullptr;
        }

        // Whether an app is whole and is this one by its signature: what macOS itself goes by for the
        // same app from the same developer. Never so for a build signed ad hoc, which is only itself.
        bool SameSigner(const std::string& sApp)
        {
            Ref<CFURLRef> url;
            Ref<SecCodeRef> self;
            Ref<SecStaticCodeRef> own;
            Ref<SecStaticCodeRef> other;
            Ref<SecRequirementRef> requirement;
            const SecCSFlags nFlags = kSecCSStrictValidate | kSecCSCheckAllArchitectures | kSecCSCheckNestedCode;
            return PathUrl(sApp, url) &&
                   SecCodeCopySelf(kSecCSDefaultFlags, &self.ref) == errSecSuccess &&
                   SecCodeCopyStaticCode(self.ref, kSecCSDefaultFlags, &own.ref) == errSecSuccess &&
                   SecCodeCopyDesignatedRequirement(own.ref, kSecCSDefaultFlags, &requirement.ref) == errSecSuccess &&
                   SecStaticCodeCreateWithPath(url.ref, kSecCSDefaultFlags, &other.ref) == errSecSuccess &&
                   SecStaticCodeCheckValidity(other.ref, nFlags, requirement.ref) == errSecSuccess;
        }

        std::string BundleVersion(const std::string& sApp)
        {
            Ref<CFURLRef> url;
            Ref<CFDictionaryRef> info;
            char buf[128] = {};
            if (PathUrl(sApp, url))
                info.ref = CFBundleCopyInfoDictionaryInDirectory(url.ref);
            if (info.ref)
            {
                CFTypeRef value = CFDictionaryGetValue(info.ref, kCFBundleVersionKey);
                if (!value || CFGetTypeID(value) != CFStringGetTypeID() || !CFStringGetCString((CFStringRef)value, buf, sizeof(buf), kCFStringEncodingUTF8))
                    return {};
            }
            return buf;
        }

        // sNew takes sApp's place and sApp goes to sNew's: in one step where the disk can, so that there
        // is an app at sApp throughout.
        bool SwapApps(const std::string& sNew, const std::string& sApp)
        {
            if (renamex_np(sNew.c_str(), sApp.c_str(), RENAME_SWAP) == 0)
                return true;
            if (errno != ENOTSUP && errno != EINVAL)
                return false;

            const std::string sAside(sNew + ".old");
            if (rename(sApp.c_str(), sAside.c_str()) != 0)
                return false;
            if (rename(sNew.c_str(), sApp.c_str()) != 0)
            {
                rename(sAside.c_str(), sApp.c_str());
                return false;
            }
            return true;
        }
#else
        // A download that never got swapped in, left by an update that was cut short. A recent one is
        // left alone in case another copy is applying it right now. (The swap itself leaves nothing.)
        void CleanUpBeside(const std::string& sExe)
        {
            struct stat st;
            const std::string sNew(sExe + ".new");
            if (stat(sNew.c_str(), &st) == 0 && time(nullptr) > st.st_mtime + 3600)
                unlink(sNew.c_str());
        }
#endif

        bool StderrIsConsole()
        {
            return isatty(fileno(stderr)) != 0;
        }
#endif

#ifdef ZUPDATE_SUPPORTED
        bool AskService(const std::string& sHost, const std::string& sPath, uint32_t nTimeoutMS, Release& release, int64_t& nAck, std::string& sError)
        {
            if (sHost.empty())
            {
                sError = "no update service set for this app";
                return false;
            }

            std::string sBody;
            auto onData = [&](const char* pData, size_t nLen)
            {
                sBody.append(pData, nLen);
                return sBody.size() < 65536;    // a release is a few hundred bytes
            };

            if (!Get("https://" + sHost + sPath, nTimeoutMS, onData, sError))
            {
                if (sError == "not found")
                    sError = "no release published for this app";
                if (sError.empty())
                    sError = "the reply was too long";
                return false;
            }

            if (!ParseRelease(sBody, release, nAck))
            {
                sError = "no release published for this app";
                return false;
            }
            return true;
        }
#endif

        void OnExit()
        {
            State& state = TheState();
            std::lock_guard<std::mutex> lock(state.mutex);

            ApplyAck(state.nAck);
            state.nAck = -1;

#ifdef ZUPDATE_SUPPORTED
            if (state.bFound && state.bNotice && StderrIsConsole())
            {
                std::string sName = ExeName();
                fprintf(stderr, "\n%s %s is available (this is %s). Update with: %s --update\n",
                        sName.c_str(), state.release.sLatest.c_str(), state.sVersion.c_str(), sName.c_str());
            }
#endif
        }
    }


    void SetHost(const std::string& sHost)
    {
        State& state = TheState();
        std::lock_guard<std::mutex> lock(state.mutex);
        state.sHost = sHost;
    }

    void Start(const std::string& sApp, const std::string& sVersion, bool bNoticeAtExit)
    {
#ifdef ZUPDATE_SUPPORTED
        State& state = TheState();
        std::string sHost;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (state.bStarted)
                return;
            state.bStarted = true;
            state.bNotice = bNoticeAtExit;
            state.sVersion = sVersion;
            sHost = state.sHost;
        }

        std::string sPath = RequestPath(sApp, sVersion);
        atexit(OnExit);

        std::thread([sHost, sPath, sVersion]()
        {
            CleanUpBeside(ExePath());

            Release release;
            int64_t nAck = -1;
            std::string sError;
            const bool bRelease = AskService(sHost, sPath, kCheckTimeoutMS, release, nAck, sError);

            State& state = TheState();
            std::lock_guard<std::mutex> lock(state.mutex);
            state.nAck = nAck;      // a platform with no release still acks the telemetry it carried
            if (!bRelease)
                return;     // silent: nothing the user asked for has failed
            state.bFound = IsNewer(release.sLatest, sVersion);
            state.release = release;
        }).detach();
#else
        (void)sApp;
        (void)sVersion;
        (void)bNoticeAtExit;
#endif
    }

    bool Available(Release& release)
    {
        State& state = TheState();
        std::lock_guard<std::mutex> lock(state.mutex);

        ApplyAck(state.nAck);
        state.nAck = -1;

        if (state.bFound)
            release = state.release;
        return state.bFound;
    }

    bool Check(const std::string& sApp, const std::string& sVersion, Release& release, std::string& sError)
    {
#ifdef ZUPDATE_SUPPORTED
        std::string sHost;
        {
            State& state = TheState();
            std::lock_guard<std::mutex> lock(state.mutex);
            sHost = state.sHost;
        }

        int64_t nAck = -1;
        const bool bRelease = AskService(sHost, RequestPath(sApp, sVersion), kAskTimeoutMS, release, nAck, sError);
        ApplyAck(nAck);
        return bRelease;
#else
        (void)sApp;
        (void)sVersion;
        (void)release;
        sError = "updating isn't supported on this platform";
        return false;
#endif
    }

    eResult Apply(const Release& release, std::string& sError)
    {
#ifdef _WIN32
        if (release.sSha256.size() != 64 || release.nSize <= 0)
        {
            sError = "the release doesn't say what its file should be";
            return kBadDownload;
        }

        std::wstring sExe = ExePath();
        std::wstring sNew = sExe + L".new";

        HANDLE hFile = CreateFileW(sNew.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE)
        {
            sError = "can't write beside " + SH::w2s(sExe);
            return kNotWritable;
        }

        Sha256 hash;
        int64_t nReceived = 0;
        auto onData = [&](const char* pData, size_t nLen)
        {
            nReceived += (int64_t)nLen;
            if (nReceived > release.nSize)
            {
                sError = "the download is bigger than the release";
                return false;
            }

            DWORD nWritten = 0;
            if (!WriteFile(hFile, pData, (DWORD)nLen, &nWritten, nullptr) || nWritten != nLen)
            {
                sError = "couldn't write " + SH::w2s(sNew);
                return false;
            }
            return hash.Update(pData, nLen);
        };

        bool bOK = Get(release.sUrl, kFetchTimeoutMS, onData, sError);

        // On disk before the swap below makes it the exe: a power cut after the rename but before the cache
        // is written back would leave a hollow file where the program was.
        if (bOK && !FlushFileBuffers(hFile))
        {
            sError = "couldn't write " + SH::w2s(sNew);
            bOK = false;
        }
        CloseHandle(hFile);

        if (!bOK)
        {
            DeleteFileW(sNew.c_str());
            if (sError == "not found")
                sError = "the release file isn't on the server";
            return kDownloadFailed;
        }

        std::string sExpected(release.sSha256);
        for (char& c : sExpected)
            c = (char)tolower((unsigned char)c);

        if (nReceived != release.nSize || hash.Hex() != sExpected)
        {
            DeleteFileW(sNew.c_str());
            sError = "the download doesn't match the published release";
            return kBadDownload;
        }

        // An .old still running from an earlier update can't be replaced, so step around it.
        std::wstring sOld = sExe + L".old";
        if (!DeleteFileW(sOld.c_str()) && GetFileAttributesW(sOld.c_str()) != INVALID_FILE_ATTRIBUTES)
            sOld += L"." + std::to_wstring(GetTickCount64());

        if (!MoveFileExW(sExe.c_str(), sOld.c_str(), MOVEFILE_WRITE_THROUGH))
        {
            DeleteFileW(sNew.c_str());
            sError = "couldn't move the running exe aside";
            return kSwapFailed;
        }

        if (!MoveFileExW(sNew.c_str(), sExe.c_str(), MOVEFILE_WRITE_THROUGH))
        {
            MoveFileExW(sOld.c_str(), sExe.c_str(), MOVEFILE_WRITE_THROUGH);
            DeleteFileW(sNew.c_str());
            sError = "couldn't move the new exe into place";
            return kSwapFailed;
        }

        return kUpdated;
#elif defined(__linux__)
        if (release.sSha256.size() != 64 || release.nSize <= 0)
        {
            sError = "the release doesn't say what its file should be";
            return kBadDownload;
        }

        const std::string sExe = ExePath();
        const std::string sNew = sExe + ".new";

        // Runnable by whoever could run the old one.
        struct stat st;
        const mode_t nMode = stat(sExe.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0755;
        const int fd = open(sNew.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
        if (fd < 0)
        {
            sError = "can't write beside " + sExe;
            return kNotWritable;
        }
        fchmod(fd, nMode);

        // A release published for another platform (a service that answers every platform with
        // the Windows build) would pass the size and hash checks and leave nothing that runs.
        const eResult result = Download(release, fd, sNew, "\x7f" "ELF", "the release isn't a Linux program", sError);
        if (result != kUpdated)
            return result;

        // One atomic rename. The running process keeps the file it was started from until it exits;
        // the name now leads to the new one.
        if (rename(sNew.c_str(), sExe.c_str()) != 0)
        {
            unlink(sNew.c_str());
            sError = "couldn't move the new exe into place";
            return kSwapFailed;
        }

        return kUpdated;
#else
        if (release.sSha256.size() != 64 || release.nSize <= 0)
        {
            sError = "the release doesn't say what its file should be";
            return kBadDownload;
        }

        const std::string sApp(BundlePath());
        if (sApp.empty())
        {
            sError = "this copy isn't an app";
            return kUnsupported;
        }

        // A download started where it was saved runs from a read-only copy macOS makes elsewhere, and
        // one started from its disk image is read-only too. Neither is a place to put the new one.
        const char* pMoveIt = "move it to the Applications folder and open it from there first";
        if (sApp.find("/AppTranslocation/") != std::string::npos)
        {
            sError = pMoveIt;
            return kUnsupported;
        }

        std::string sFolder(BesidePrefix(sApp, kUpdateFolder) + "XXXXXX");
        if (!mkdtemp(sFolder.data()))
        {
            const bool bReadOnly = errno == EROFS;
            sError = bReadOnly ? pMoveIt : "can't write beside " + sApp;
            return bReadOnly ? kUnsupported : kNotWritable;
        }

        auto Fail = [&](eResult result, const char* pError)
        {
            if (pError)
                sError = pError;
            std::error_code ec;
            std::filesystem::remove_all(sFolder, ec);
            return result;
        };

        const std::string sZip(sFolder + "/download.zip");
        const int fd = open(sZip.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0)
            return Fail(kNotWritable, "couldn't write the download");

        const eResult result = Download(release, fd, sZip, "PK\x03\x04", "the release isn't a Mac app", sError);
        if (result != kUpdated)
            return Fail(result, nullptr);

        const std::string sUnpacked(sFolder + "/new");
        if (!Unzip(sZip, sUnpacked))
            return Fail(kBadDownload, "couldn't unpack the download");
        unlink(sZip.c_str());

        // The one app in it, whatever this copy has been renamed to.
        std::string sNew;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(sUnpacked, ec), end; !ec && it != end; it.increment(ec))
        {
            if (it->path().extension() == ".app" && !it->is_symlink(ec))
                sNew = it->path().string();
        }
        if (sNew.empty())
            return Fail(kBadDownload, "the release isn't a Mac app");

        // An older release is signed just as well, so it has to be the one that was offered too.
        if (!SameSigner(sNew))
            return Fail(kBadDownload, "the download isn't signed as this copy is");
        if (BundleVersion(sNew) != release.sLatest)
            return Fail(kBadDownload, "the download is another version");

        sync();
        if (!SwapApps(sNew, sApp))
            return Fail(kSwapFailed, "couldn't move the new app into place");

        // The running process goes on from the app that was replaced, so that stays until the next Start().
        std::string sOld(BesidePrefix(sApp, kOldFolder) + sFolder.substr(sFolder.size() - 6));
        rename(sFolder.c_str(), sOld.c_str());
        return kUpdated;
#endif
    }

    int CompareVersions(const std::string& a, const std::string& b)
    {
        size_t i = 0;
        size_t j = 0;
        while (true)
        {
            while (i < a.size() && !isdigit((unsigned char)a[i]))
                i++;
            while (j < b.size() && !isdigit((unsigned char)b[j]))
                j++;

            if (i == a.size() || j == b.size())
                return (i == a.size() ? 0 : 1) - (j == b.size() ? 0 : 1);  // more numbers = newer

            // Compare one run of digits by value, without parsing, so length never overflows.
            while (i < a.size() && a[i] == '0')
                i++;
            while (j < b.size() && b[j] == '0')
                j++;

            size_t nEndA = i;
            size_t nEndB = j;
            while (nEndA < a.size() && isdigit((unsigned char)a[nEndA]))
                nEndA++;
            while (nEndB < b.size() && isdigit((unsigned char)b[nEndB]))
                nEndB++;

            if (nEndA - i != nEndB - j)
                return nEndA - i < nEndB - j ? -1 : 1;

            int nCompare = a.compare(i, nEndA - i, b, j, nEndB - j);
            if (nCompare != 0)
                return nCompare < 0 ? -1 : 1;

            i = nEndA;
            j = nEndB;
        }
    }
};
