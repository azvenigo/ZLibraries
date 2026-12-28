#pragma once

#ifdef ENABLE_HTTP
#include "ZFile.h"
#include "ZFileRAM.h"
#include "zhelpers/FileHelpers.h"
#include "HTTPCache.h"
#include "curl/curl.h"
#include <functional>
#include <queue>
#include <map>
#include <vector>
#include <thread>
#include <condition_variable>
#include <atomic>
#include <chrono>

//////////////////////////////////////////////////////////////////////////////////////////
// HTTP backing for the ZFile interface, in three layers:
//
//   ZFileHTTP                one remote file, presented as a seekable ZFile. Reads become byte-range GETs;
//                            writes buffer in memory and POST on close.
//   ZFileHTTPSession         one host. Owns the connection pool: a set of reusable CURL handles, each
//                            holding a live keep-alive connection, that any thread can borrow. Many files
//                            against the same server share connections.
//   ZFileHTTPSessionManager  process-wide registry of sessions keyed by base URL, refcounted and reaped
//                            after an idle timeout.
//
// Only compiled when ENABLE_HTTP is defined; ZFile::Open falls back to ZFileLocal otherwise.
//////////////////////////////////////////////////////////////////////////////////////////
namespace ZFile
{
    class ZFileHTTPSession;

    typedef std::shared_ptr<ZFileHTTPSession> tZFileHTTPSessionPtr;

    // TLS trust settings for every HTTPS request in the process. Handles pick them up when they are
    // initialized, so set these at startup, before the first HTTP file is opened.
    //
    // By default a server has to present a certificate that chains to the OS certificate store and is
    // issued for the host being contacted. Outside Windows that store is SSL_CERT_FILE / SSL_CERT_DIR when
    // set, else libcurl's built in bundle, else the usual system bundle. To reach a server with a
    // self-signed or private-CA certificate, prefer gsTrustedCAFile, which keeps the connection
    // authenticated. With gbSkipCertCheck the traffic is still encrypted, but to whoever answers, which is
    // no defense against interception.
    extern bool         gbSkipCertCheck;    // true = accept any certificate from any host
    extern std::string  gsTrustedCAFile;    // PEM file of the only CA / certificate to trust. Empty = OS store


    //////////////////////////////////////////////////////////////////////////////////////////
    // HTTPPoolConfig: process-wide connection pool settings, applied to each ZFileHTTPSession when it is
    // created. Sessions are created on demand inside ZFile::Open, so an application configures them here
    // rather than one by one.
    //
    // Call SetHTTPPoolConfig() during startup, before the first HTTP file is opened. Sessions already
    // running keep the settings they were created with; ApplyPoolConfigToExistingSessions() pushes a new
    // pool size onto them.
    struct HTTPPoolConfig
    {
        // Pooled CURL handles per host, and therefore the maximum number of simultaneous connections to
        // that host. This is the concurrency limit for reads and uploads: a caller thread blocks in
        // AcquireHandle() until one is free. Raise it for a fast LAN target, lower it for a shared or
        // rate-limited server.
        int  nConnectionsPerHost = 16;

        // Threads draining the fire-and-forget queue (QueueRequest/QueueUpload). Started lazily on first
        // use.
        int  nAsyncWorkers = 4;

        // CURLOPT_TIMEOUT for every request on a pooled handle.
        long nTimeoutSeconds = 60;

        // CURLOPT_CONNECTTIMEOUT: how long to wait for a host to accept a connection. Kept well under
        // nTimeoutSeconds so a dead host is recognized quickly instead of consuming the whole transfer
        // timeout.
        long nConnectTimeoutSeconds = 10;

        // After a request fails because the host could not be reached, every request to that host
        // fails immediately with the same error for this long, instead of each one waiting out its
        // own connect timeout. 0 disables it.
        long nUnreachableHoldSeconds = 5;
    };

    void            SetHTTPPoolConfig(const HTTPPoolConfig& config);
    HTTPPoolConfig  GetHTTPPoolConfig();


    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileHTTP: a file on a web server, behaving like any other ZFile. Random reads turn into HTTP range
    // requests, and mCache keeps already-fetched blocks so that seeking back over a region doesn't
    // re-request it. Writing is not incremental: bytes accumulate in mFileRAM and go up as a single POST
    // when the file is closed.
    //
    // Constructed only through ZFile::Open (the constructor is protected and Open is a friend).
    class ZFileHTTP : public ZFileBase
    {
        friend class ZFileBase;
        friend std::error_code ZFile::Open(const ZPath& path, tZFilePtr& pFile, uint32_t flags);
        friend bool FH::Exists(const ZPath& path);      // probes existence with a HEAD, without a full open
    public:
        ~ZFileHTTP() override;

        [[nodiscard]] virtual std::error_code Close() override;    // for a writable file, this is where the POST happens

        // Positional (random access): each miss against mCache becomes a range request
        [[nodiscard]] virtual std::error_code Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead) override;
        [[nodiscard]] virtual std::error_code Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten) override;

        // Stream style
        [[nodiscard]] virtual std::error_code Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead) override;
        [[nodiscard]] virtual std::error_code Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten) override;
        [[nodiscard]] virtual std::error_code SeekRead(int64_t offset) override;
        [[nodiscard]] virtual std::error_code SeekWrite(int64_t offset) override;

        // Not const: the first call may cost a round trip (see ResolveMetadata) and fills in mnFileSize
        virtual int64_t             GetFileSize() override;

        // Fetches the whole file in a single unranged GET instead of the cache-line-oriented ranged path
        // Read() uses. For small files that are always read start to finish this is one request instead of
        // (at minimum) a HEAD plus a ranged GET. Bypasses mCache.
        [[nodiscard]] std::error_code ReadWholeFile(std::vector<uint8_t>& outData) override;   // one unranged GET, no HEAD

        std::string                 GetServerResponse() const { return msResponse; }   // body returned by the closing POST

    protected:
        ZFileHTTP();

        virtual std::error_code     OpenInternal(const ZPath& path, uint32_t flags) override;

        // Fetching, through the shared session's pooled handles
        std::error_code             ReadFromSessionRange(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead);

        // Metadata resolution behind GetFileSize()/FH::Exists().
        //
        // Opening for read costs nothing: no HEAD, no connection. mnFileSize starts at -1 ("not yet known")
        // and is filled in by whichever of these happens first:
        //   - any GET response, free, from its Content-Length/Content-Range headers
        //   - an explicit HEAD, issued only when something asks and nothing has answered
        bool                        ResolveMetadata();          // ensures mnFileSize/mLastError reflect the server; HEADs only if still unknown. Returns false if the file could not be resolved (404, unreachable).
        bool                        GetFileSizeViaSession();    // the blocking HEAD itself
        void                        UpdateFileSizeFromHeaders(const std::map<std::string, std::string>& headers);  // learns the size from a GET response

        // Uploading. Called only from Close(), for a file opened writable. POSTs on a borrowed pooled
        // connection, on the calling thread, and returns the real result for Close() to report.
        std::error_code             PostViaSession();

        ZPath                       mURL;

        // Write path: everything written is staged here until Close() POSTs it
        ZFileRAM                    mFileRAM;
        std::string                 msResponse;     // raw bytes off the wire; must stay narrow, curl writes into it

        // Read path: blocks already fetched, so re-reads and backward seeks stay local
        HTTPCache                   mCache;

        // Connection state. Sharing and pooling live on ZFileHTTPSession, which is per host rather than per
        // file.
        tZFileHTTPSessionPtr        mpSession;              // shared per-host session, from ZFileHTTPSessionManager; this is the connection pool
    };

    // One unit of work for a session's worker thread. Covers GET (optionally with a byte range),
    // HEAD and POST; exactly one of the three callbacks is used, matching the method.
    struct HTTPRequestTask
    {
        std::string url;
        std::string method;  // "GET", "POST", "HEAD", etc.
        std::vector<uint8_t> data;  // For POST data
        std::string contentType;

        // Range request support
        int64_t rangeStart = -1;
        int64_t rangeEnd = -1;

        // Different callback types for different request types
        std::function<void(bool success, long responseCode, const std::string& response)> uploadCallback;
        std::function<void(bool success, long responseCode, const std::string& response, const std::map<std::string, std::string>& headers)> headCallback;
        std::function<void(bool success, long responseCode, const std::vector<uint8_t>& data, const std::map<std::string, std::string>& headers)> rangeCallback;

        int retryCount;

        HTTPRequestTask() : contentType("application/octet-stream"), retryCount(0) {}
    };


    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileHTTPSession: the connection pool for one host, shared by every file on it.
    //
    // The pool is a set of CURL easy handles. Each handle owns its connection cache, so reusing one keeps
    // the underlying TCP (and TLS) connection alive and later requests skip connect and handshake. A CURLSH
    // alongside them shares DNS and TLS session state across handles, but not CURL_LOCK_DATA_CONNECT:
    // curl's shared connection cache has a small MAXCONNECTS and under concurrency evicts connections
    // faster than they get reused.
    //
    // Two ways to get work onto the pool:
    //
    //   ExecuteSync   borrows a handle and runs the transfer on the calling thread, blocking until it
    //                 completes. Every ZFileHTTP entry point uses this, since all of them return a result
    //                 to their caller. Concurrency is min(caller threads, nConnectionsPerHost).
    //
    //   QueueRequest  fire-and-forget, dispatched to async worker threads that are started lazily on
    //                 first use.
    //
    // Not created directly: ask ZFileHTTPSessionManager for one by base URL, which makes the pool
    // process-wide rather than per file.
    class ZFileHTTPSession
    {
    public:
        ZFileHTTPSession(const std::string& baseURL);
        ~ZFileHTTPSession();

        // Session management
        bool Initialize();
        void Shutdown();
        bool IsActive() const { return mbActive; }

        //////////////////////////////////////////////////////////////////////////////////////
        // HandleLease: an exclusive borrow of one pooled connection, returned to the pool when it goes out
        // of scope. A CURL easy handle must never be used by two threads at once; the lease guarantees
        // that.
        //
        // Move-only. Test it before use: a default/empty lease means the pool is shutting down.
        class HandleLease
        {
        public:
            HandleLease() : mpSession(nullptr), mpCurl(nullptr) {}
            HandleLease(ZFileHTTPSession* pSession, CURL* pCurl) : mpSession(pSession), mpCurl(pCurl) {}
            ~HandleLease() { Release(); }

            HandleLease(const HandleLease&) = delete;
            HandleLease& operator=(const HandleLease&) = delete;

            HandleLease(HandleLease&& rhs) noexcept : mpSession(rhs.mpSession), mpCurl(rhs.mpCurl)
            {
                rhs.mpSession = nullptr;
                rhs.mpCurl = nullptr;
            }

            HandleLease& operator=(HandleLease&& rhs) noexcept
            {
                if (this != &rhs)
                {
                    Release();
                    mpSession = rhs.mpSession;
                    mpCurl = rhs.mpCurl;
                    rhs.mpSession = nullptr;
                    rhs.mpCurl = nullptr;
                }
                return *this;
            }

            void Release()
            {
                if (mpSession && mpCurl)
                    mpSession->ReleaseCurlHandle(mpCurl);
                mpSession = nullptr;
                mpCurl = nullptr;
            }

            CURL* Get() const { return mpCurl; }
            explicit operator bool() const { return mpCurl != nullptr; }

        private:
            ZFileHTTPSession* mpSession;
            CURL* mpCurl;
        };

        // Borrows a connection, blocking until one is free. Returns an empty lease only when the
        // session is shutting down.
        HandleLease AcquireHandle();

        //////////////////////////////////////////////////////////////////////////////////////
        // Synchronous request paths. Each borrows a pooled connection and runs the transfer on the calling
        // thread. All return true on success.
        //
        // ecTransport is set when the request never completed an HTTP exchange: a curl failure
        // (ZError::MakeCurlError, so `ec == std::errc::host_unreachable` etc. work), a host remembered as
        // unreachable, or a session that is not running. It is clear whenever the server answered, in which
        // case responseCode carries the outcome. Check it first.

        bool ExecuteSync(const HTTPRequestTask& task, long& responseCode, std::string& response,
                         std::vector<uint8_t>& binaryData, std::map<std::string, std::string>& headers,
                         std::error_code& ecTransport);

        bool PerformHeadSync(const std::string& url, long& responseCode, std::string& response,
                             std::map<std::string, std::string>& headers, std::error_code& ecTransport);

        // nOffset < 0 requests the whole file with no Range header; otherwise a byte range of
        // nLength bytes, which must come back 206 Partial Content.
        bool PerformGetSync(const std::string& url, int64_t nOffset, int64_t nLength, long& responseCode,
                            std::vector<uint8_t>& data, std::map<std::string, std::string>& headers,
                            std::error_code& ecTransport);

        // The pooled upload
        bool PerformPostSync(const std::string& url, const std::vector<uint8_t>& data, const std::string& contentType,
                             long& responseCode, std::string& response, std::error_code& ecTransport);

        // The error a request to this host would get right now without trying, or a clear code. Set only
        // within nUnreachableHoldSeconds of a request that could not reach the host. No network traffic.
        std::error_code RecentUnreachableError();

        //////////////////////////////////////////////////////////////////////////////////////
        // Asynchronous (fire-and-forget) request paths. Worker threads start on first use.
        //
        // The callback runs later, on a worker thread, so anything it captures must outlive the request.
        // That is why ZFileHTTP's own upload on close uses PerformPostSync instead.
        void QueueRequest(const HTTPRequestTask& task);
        void QueueUpload(const std::string& relativePath, const std::vector<uint8_t>& data, std::function<void(bool, long, const std::string&)> callback = nullptr);

        //////////////////////////////////////////////////////////////////////////////////////
        // Connection management

        // Resizes the pool, i.e. the number of simultaneous connections permitted to this host, and wakes
        // anyone blocked in AcquireHandle. Growing takes effect immediately (new handles are created on
        // demand); shrinking takes effect as borrowed handles come back, since a transfer in flight is
        // never interrupted. Safe from any thread. Values below 1 clamp to 1.
        void SetPoolSize(int nConnections);
        int  GetPoolSize() const { return mnPoolSize.load(); }

        void SetAuthentication(const std::string& username, const std::string& password);
        void SetTimeout(long timeoutSeconds) { mnTimeoutSeconds = timeoutSeconds; }
        void SetConnectTimeout(long timeoutSeconds) { mnConnectTimeoutSeconds = timeoutSeconds; }
        void SetUnreachableHold(long holdSeconds) { mnUnreachableHoldSeconds = holdSeconds < 0 ? 0 : holdSeconds; }
        void SetAsyncWorkerCount(int nWorkers) { mnAsyncWorkers = nWorkers < 0 ? 0 : nWorkers; }

        // Statistics
        struct Stats
        {
            uint64_t totalRequests = 0;
            uint64_t totalBytes = 0;        // POST payload bytes sent
            uint64_t successfulRequests = 0;
            uint64_t failedRequests = 0;
            uint64_t totalTime = 0;         // milliseconds, summed across requests
            uint64_t handlesCreated = 0;    // pooled connections ever opened
        };
        Stats GetStats() const;
        std::string GetBaseURL() const { return msBaseURL; }

    private:

        // One async worker's loop body, draining mRequestQueue until shutdown.
        void ProcessRequestQueue();
        void ProcessSingleRequest(const HTTPRequestTask& task);
        bool ExecuteCurlRequest(CURL* curl, const HTTPRequestTask& task, long& responseCode, std::string& response, std::vector<uint8_t>& binaryData, std::map<std::string, std::string>& headers, CURLcode& curlResult);

        // Updates the unreachable-host memory from one finished transfer's CURLcode
        void NoteReachability(CURLcode curlResult);

        void EnsureAsyncWorkers();      // starts the async worker threads on first queued request
        void RecordStats(const HTTPRequestTask& task, bool bSuccess, uint64_t nMilliseconds);

        // CURL management
        void ReleaseCurlHandle(CURL* curl);
        void InitializeCurlHandle(CURL* curl);

        // Static CURL callbacks
        static size_t WriteResponseCallback(char* buffer, size_t size, size_t nitems, void* userp);
        static size_t WriteBinaryDataCallback(char* buffer, size_t size, size_t nitems, void* userp);   // userp is a BinaryCapture
        static void CurlLockCallback(CURL* handle, curl_lock_data data, curl_lock_access access, void* userp);
        static void CurlUnlockCallback(CURL* handle, curl_lock_data data, void* userp);

    private:
        std::string msBaseURL;
        std::string msUsername;
        std::string msPassword;
        bool mbActive;

        // The connection pool proper
        CURLSH* mpCurlShare;
        std::vector<CURL*> mAvailableHandles;                         // idle, each still holding its keep-alive connection
        std::vector<CURL*> mActiveHandles;                            // currently leased out
        std::recursive_mutex  mCurlMutex;                             // guards both vectors
        std::condition_variable_any mHandleAvailableCondition;        // signaled by ReleaseCurlHandle/SetPoolSize/Shutdown; needs _any to pair with the recursive_mutex above
        // No mutex for the share here: CurlLockCallback/CurlUnlockCallback pick one of a process-wide array
        // indexed by curl_lock_data (see SharedCurlMutex in the .cpp)

        // Async queue. Workers are started lazily by EnsureAsyncWorkers.
        std::vector<std::thread> mWorkerThreads;
        std::mutex mWorkerStartMutex;
        bool mbWorkersStarted;
        std::condition_variable mQueueCondition;
        bool mbShutdownRequested;

        std::queue<HTTPRequestTask> mRequestQueue;
        std::mutex mRequestQueueMutex;

        std::atomic<int> mnPoolSize;        // simultaneous connections to this host
        std::atomic<int> mnAsyncWorkers;
        long mnTimeoutSeconds;
        long mnConnectTimeoutSeconds;
        long mnUnreachableHoldSeconds;

        // Unreachable-host memory. Set by a request that could not reach the host, cleared by any
        // request that did; while now < mUnreachableUntil, ExecuteSync fails with mUnreachableError
        // without touching the network.
        std::mutex mUnreachableMutex;
        std::error_code mUnreachableError;
        std::chrono::steady_clock::time_point mUnreachableUntil;

        // Statistics
        Stats mStats;
        mutable std::mutex mStatsMutex;
    };

    //////////////////////////////////////////////////////////////////////////////////////////
    // ZFileHTTPSessionManager: process-wide singleton owning one ZFileHTTPSession per base URL, so that
    // every file on the same server shares one connection pool. Sessions are reference counted as files
    // come and go, and a background thread retires ones that have been idle past mnSessionTimeoutSeconds.
    class ZFileHTTPSessionManager
    {
    public:
        static ZFileHTTPSessionManager& Instance();

        // Session management functions
        static void CloseHTTPSession(const std::string& baseURL);
        static void CloseAllHTTPSessions();
        static void PrintHTTPSessionStats();

        // Orderly teardown: stops the cleanup thread, closes every session, and runs curl_global_cleanup.
        // Idempotent.
        //
        // A normal process that is just exiting does not need to call this: the manager is deliberately
        // leaked. It exists for DLL hosts, which must call it from their own shutdown entry point while
        // threads can still run. Calling it from DllMain deadlocks: the loader lock is held there and this
        // joins a thread.
        void ShutdownAll();

        // Get or create session for base URL
        tZFileHTTPSessionPtr GetOrCreateSession(const std::string& url);
        void DecrementSessionRef(const std::string& baseURL);

        // Manual session management
        void CloseSession(const std::string& baseURL);
        void CloseAllSessions();
        void SetSessionTimeout(int timeoutSeconds) { mnSessionTimeoutSeconds = timeoutSeconds; }

        // Pushes the current HTTPPoolConfig's connection count onto every session already running.
        // SetHTTPPoolConfig alone only affects sessions created afterwards.
        void ApplyPoolConfigToExistingSessions();

        // Statistics
        int64_t GetActiveSessionCount() const;
        void PrintSessionStats() const;

        // Total pooled connections opened across all live sessions. With pooling working it stays near
        // (hosts * nConnectionsPerHost) no matter how many files are moved.
        uint64_t GetTotalHandlesCreated() const;

    private:
        ZFileHTTPSessionManager();
        ~ZFileHTTPSessionManager();

        // Cleanup expired sessions
        void CleanupExpiredSessions();

        struct SessionInfo
        {
            tZFileHTTPSessionPtr session;
            std::atomic<int> refCount;
            std::chrono::time_point<std::chrono::steady_clock> lastUsed;

            SessionInfo(tZFileHTTPSessionPtr s) : session(s), refCount(1), lastUsed(std::chrono::steady_clock::now()) {}
        };

        mutable std::recursive_mutex mSessionsMutex;
        std::map<std::string, std::shared_ptr<SessionInfo>> mSessions;
        int mnSessionTimeoutSeconds;

        // Cleanup thread. Started lazily by EnsureCleanupThread rather than in the constructor, which can
        // run under the Windows loader lock where a new thread cannot be scheduled.
        //
        // mbCleanupRunning is set by the thread itself once it reaches its entry point, and is what the
        // start handshake waits on: it is the only way to tell "starting" from "will never start". It also
        // gates the join in ShutdownAll, since a thread that failed the handshake was detached and must not
        // be joined.
        bool EnsureCleanupThread();
        void CleanupThreadFunction();

        std::thread mCleanupThread;
        std::mutex mCleanupMutex;
        std::condition_variable mCleanupCondition;
        std::atomic<bool> mbShutdown;

        std::mutex mCleanupStartMutex;      // serializes start/shutdown of the cleanup thread
        bool mbCleanupStarted;              // guarded by mCleanupStartMutex; start attempted (success or not)
        std::mutex mCleanupAckMutex;
        std::condition_variable mCleanupAckCondition;
        std::atomic<bool> mbCleanupRunning; // set by the thread once it is actually running
    };

};//ZFile
#endif