#ifdef ENABLE_HTTP

#include "ZFileHTTP.h"
#include <future>
#include "LoggingHelpers.h"
#include <string>
#include <cstdlib>
#include <filesystem>


using namespace std;

namespace ZFile
{
    bool gbSkipCertCheck = false;
    std::string gsTrustedCAFile;

    namespace
    {
        // Where WriteBinaryDataCallback puts a body. A ranged GET also carries its length as a ceiling: a
        // server that ignores Range answers 200 with the whole file, which would otherwise all be buffered
        // here before being rejected.
        struct BinaryCapture
        {
            std::vector<uint8_t>* pData = nullptr;
            int64_t nLimit = -1;        // -1 = no ceiling
            bool bOverflow = false;     // the body ran past nLimit and the transfer was cut off
        };

#ifndef _WIN64
        // Where to find trusted CAs when gsTrustedCAFile isn't set. CURLSSLOPT_NATIVE_CA only means
        // something on Windows; elsewhere libcurl uses the bundle it was built with and ignores OpenSSL's
        // SSL_CERT_FILE / SSL_CERT_DIR. Those are honored here, and a libcurl built without any default
        // gets the usual distro locations.
        struct CATrust
        {
            std::string sFile;      // empty = libcurl's own default
            std::string sDir;
        };

        const CATrust& DefaultCATrust()
        {
            static const CATrust trust = []
            {
                CATrust t;
                auto exists = [](const char* p) { std::error_code ec; return p && *p && std::filesystem::exists(p, ec); };

                const char* pEnvFile = getenv("SSL_CERT_FILE");
                const char* pEnvDir = getenv("SSL_CERT_DIR");
                if (exists(pEnvFile))
                    t.sFile = pEnvFile;
                if (exists(pEnvDir))
                    t.sDir = pEnvDir;
                if (!t.sFile.empty() || !t.sDir.empty())
                    return t;

                const curl_version_info_data* pInfo = curl_version_info(CURLVERSION_NOW);
                if (pInfo && ((pInfo->cainfo && *pInfo->cainfo) || (pInfo->capath && *pInfo->capath)))
                    return t;   // built with a default, which is the system's

                for (const char* p : { "/etc/ssl/certs/ca-certificates.crt",     // Debian, Ubuntu, Arch, Alpine
                                       "/etc/pki/tls/certs/ca-bundle.crt",       // Fedora, RHEL
                                       "/etc/ssl/ca-bundle.pem",                 // openSUSE
                                       "/etc/ssl/cert.pem" })                    // macOS, BSDs
                {
                    if (exists(p))
                    {
                        t.sFile = p;
                        break;
                    }
                }
                return t;
            }();
            return trust;
        }
#endif

        // Process-wide pool defaults. Guarded because SetHTTPPoolConfig may be called while another thread
        // is opening files.
        std::mutex      gPoolConfigMutex;
        HTTPPoolConfig  gPoolConfig;
    }

    void SetHTTPPoolConfig(const HTTPPoolConfig& config)
    {
        std::lock_guard<std::mutex> lock(gPoolConfigMutex);
        gPoolConfig = config;

        if (gPoolConfig.nConnectionsPerHost < 1)
            gPoolConfig.nConnectionsPerHost = 1;
        if (gPoolConfig.nAsyncWorkers < 0)
            gPoolConfig.nAsyncWorkers = 0;
        if (gPoolConfig.nTimeoutSeconds < 1)
            gPoolConfig.nTimeoutSeconds = 1;
        if (gPoolConfig.nConnectTimeoutSeconds < 1)
            gPoolConfig.nConnectTimeoutSeconds = 1;
        if (gPoolConfig.nUnreachableHoldSeconds < 0)
            gPoolConfig.nUnreachableHoldSeconds = 0;
    }

    HTTPPoolConfig GetHTTPPoolConfig()
    {
        std::lock_guard<std::mutex> lock(gPoolConfigMutex);
        return gPoolConfig;
    }

    ZFileHTTPSession::ZFileHTTPSession(const std::string& baseURL) :
        msBaseURL(baseURL),
        mbActive(false),
        mpCurlShare(nullptr),
        mbWorkersStarted(false),
        mbShutdownRequested(false),
        mnPoolSize(GetHTTPPoolConfig().nConnectionsPerHost),
        mnAsyncWorkers(GetHTTPPoolConfig().nAsyncWorkers),
        mnTimeoutSeconds(GetHTTPPoolConfig().nTimeoutSeconds),
        mnConnectTimeoutSeconds(GetHTTPPoolConfig().nConnectTimeoutSeconds),
        mnUnreachableHoldSeconds(GetHTTPPoolConfig().nUnreachableHoldSeconds)
    {
        // Ensure base URL ends with /
        if (!msBaseURL.empty() && msBaseURL.back() != '/')
            msBaseURL += '/';
    }

    ZFileHTTPSession::~ZFileHTTPSession()
    {
        Shutdown();
    }

    // curl_global_init is not thread-safe and must not run from DllMain. Leaving it to curl's lazy init
    // races when two threads create their first handle at once; call_once runs it once, before any handle
    // exists. Paired with curl_global_cleanup in ZFileHTTPSessionManager::ShutdownAll.
    static std::once_flag gCurlGlobalOnce;
    static std::atomic<bool> gbCurlGlobalOK{ false };

    static bool EnsureCurlGlobalInit()
    {
        std::call_once(gCurlGlobalOnce, []
            {
                const CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
                gbCurlGlobalOK = (rc == CURLE_OK);

                if (!gbCurlGlobalOK)
                    OUT_ERR(L"curl_global_init failed: " << SH::s2w(curl_easy_strerror(rc)) << L"\n");
            });

        return gbCurlGlobalOK;
    }

    bool ZFileHTTPSession::Initialize()
    {
        if (mbActive)
            return true;

        if (!EnsureCurlGlobalInit())
            return false;

        mpCurlShare = curl_share_init();
        if (!mpCurlShare)
        {
            zout << L"Failed to initialize CURL share\n";
            return false;
        }

        // CONNECT is not shared: curl's shared connection cache has a small CURLOPT_MAXCONNECTS, so under
        // concurrency it evicts and closes connections faster than they get reused. Reuse comes from each
        // pooled CURL handle keeping its own live connection across many requests (see
        // AcquireHandle/ReleaseCurlHandle). DNS and the TLS session are worth sharing across handles.
        CURLSHcode sharecode;
        sharecode = curl_share_setopt(mpCurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE);
        if (sharecode != CURLSHE_OK)
        {
            zout << L"CURL share setopt COOKIE failed\n";
            curl_share_cleanup(mpCurlShare);
            return false;
        }

        sharecode = curl_share_setopt(mpCurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
        if (sharecode != CURLSHE_OK)
        {
            zout << L"CURL share setopt SSL_SESSION failed\n";
            curl_share_cleanup(mpCurlShare);
            return false;
        }

        sharecode = curl_share_setopt(mpCurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
        if (sharecode != CURLSHE_OK)
        {
            zout << L"CURL share setopt DNS failed\n";
            curl_share_cleanup(mpCurlShare);
            return false;
        }

        // No CURLSHOPT_USERDATA: the callbacks pick their mutex by curl_lock_data (see SharedCurlMutex)
        // rather than from a pointer handed in here.
        curl_share_setopt(mpCurlShare, CURLSHOPT_LOCKFUNC, CurlLockCallback);
        curl_share_setopt(mpCurlShare, CURLSHOPT_UNLOCKFUNC, CurlUnlockCallback);

        // Pre-create the pool, to avoid doing it under the lock later. Nothing connects until a handle
        // performs its first request.
        int nPoolSize = mnPoolSize.load();
        {
            std::lock_guard<std::recursive_mutex> lock(mCurlMutex);
            mAvailableHandles.reserve((size_t)nPoolSize);
            for (int i = 0; i < nPoolSize; ++i)
            {
                CURL* curl = curl_easy_init();
                if (curl)
                {
                    InitializeCurlHandle(curl);
                    mAvailableHandles.push_back(curl);
                }
            }
        }
        {
            std::lock_guard<std::mutex> statsLock(mStatsMutex);
            mStats.handlesCreated += mAvailableHandles.size();
        }

        // No worker threads here: the synchronous paths run on their caller's thread, and workers start
        // lazily in EnsureAsyncWorkers if someone queues fire-and-forget work.
        mbShutdownRequested = false;
        mbWorkersStarted = false;

        mbActive = true;

        OUT_DEBUG(L"ZFileHTTPSession initialized for: " << SH::s2w(msBaseURL) << L" (pool: " << nPoolSize << L" connections)\n");

        return true;
    }

    void ZFileHTTPSession::EnsureAsyncWorkers()
    {
        std::lock_guard<std::mutex> lock(mWorkerStartMutex);
        if (mbWorkersStarted || mbShutdownRequested)
            return;

        int nWorkers = mnAsyncWorkers.load();
        if (nWorkers <= 0)
            nWorkers = 1;       // something queued work; there must be at least one thread to run it

        mWorkerThreads.reserve((size_t)nWorkers);
        for (int i = 0; i < nWorkers; ++i)
            mWorkerThreads.emplace_back(&ZFileHTTPSession::ProcessRequestQueue, this);

        mbWorkersStarted = true;
    }

    void ZFileHTTPSession::SetPoolSize(int nConnections)
    {
        if (nConnections < 1)
            nConnections = 1;

        mnPoolSize = nConnections;

        // Growing: AcquireHandle's predicate now permits more handles, so waiters can proceed and create
        // them on demand. Shrinking: ReleaseCurlHandle retires the surplus as handles come back, so a
        // transfer in flight is never interrupted.
        mHandleAvailableCondition.notify_all();
    }

    void ZFileHTTPSession::Shutdown()
    {
        if (!mbActive)
            return;

        mRequestQueueMutex.lock();
        mbShutdownRequested = true;
        mRequestQueueMutex.unlock();

        mQueueCondition.notify_all();
        mHandleAvailableCondition.notify_all();   // wake anyone blocked in AcquireHandle so they see the shutdown

        // Wait for every async worker to finish. There may be none.
        {
            std::lock_guard<std::mutex> lock(mWorkerStartMutex);
            for (auto& worker : mWorkerThreads)
            {
                if (worker.joinable())
                    worker.join();
            }
            mWorkerThreads.clear();
            mbWorkersStarted = false;
        }

        // Tear down the pool. Anything still in mActiveHandles is leased out to a thread that is
        // mid-transfer; cleaning it up underneath that thread would be a use-after-free, so callers must
        // have finished before Shutdown. The manager guarantees that by only reaping sessions whose
        // refcount has reached zero.
        mCurlMutex.lock();
        for (CURL* curl : mAvailableHandles)
        {
            curl_easy_cleanup(curl);
        }
        for (CURL* curl : mActiveHandles)
        {
            curl_easy_cleanup(curl);
        }
        mAvailableHandles.clear();
        mActiveHandles.clear();
        mCurlMutex.unlock();

        if (mpCurlShare)
        {
            curl_share_cleanup(mpCurlShare);
            mpCurlShare = nullptr;
        }

        mbActive = false;

        OUT_DEBUG(L"ZFileHTTPSession shutdown. Requests: " << mStats.totalRequests << L", success: " << mStats.successfulRequests
                      << L", failed: " << mStats.failedRequests << L", connections opened: " << mStats.handlesCreated << L"\n");
    }

    void ZFileHTTPSession::QueueUpload(const std::string& relativePath, const std::vector<uint8_t>& data, std::function<void(bool, long, const std::string&)> callback)
    {
        HTTPRequestTask task;
        task.url = msBaseURL + relativePath;
        task.method = "POST";
        task.data = data;
        task.uploadCallback = callback;

        QueueRequest(task);
    }

    void ZFileHTTPSession::SetAuthentication(const std::string& username, const std::string& password)
    {
        msUsername = username;
        msPassword = password;
    }

    //////////////////////////////////////////////////////////////////////////////////////////
    // Synchronous request paths. Each borrows a pooled connection and runs the transfer on the calling
    // thread.

    bool ZFileHTTPSession::ExecuteSync(const HTTPRequestTask& task, long& responseCode, std::string& response,
                                       std::vector<uint8_t>& binaryData, std::map<std::string, std::string>& headers,
                                       std::error_code& ecTransport)
    {
        responseCode = 0;
        ecTransport.clear();

        if (!mbActive)
        {
            response = "Session not active";
            ecTransport = std::make_error_code(std::errc::operation_canceled);
            return false;
        }

        // A host that just failed to answer fails again now rather than after another connect timeout.
        // Checked before borrowing a connection and again after, since a thread that waited in
        // AcquireHandle may have been queued behind the request that found out.
        ecTransport = RecentUnreachableError();
        if (ecTransport)
        {
            response = "Host recently unreachable: " + ecTransport.message();
            return false;
        }

        auto startTime = std::chrono::high_resolution_clock::now();

        // Scoped so the connection returns to the pool before we take the stats lock.
        bool bSuccess = false;
        {
            HandleLease lease = AcquireHandle();
            if (!lease)
            {
                response = "Session shutting down";
                ecTransport = std::make_error_code(std::errc::operation_canceled);
                return false;
            }

            ecTransport = RecentUnreachableError();
            if (ecTransport)
            {
                response = "Host recently unreachable: " + ecTransport.message();
                return false;
            }

            CURLcode curlResult = CURLE_OK;
            bSuccess = ExecuteCurlRequest(lease.Get(), task, responseCode, response, binaryData, headers, curlResult);

            NoteReachability(curlResult);
            ecTransport = ZError::MakeCurlError(curlResult);
        }

        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - startTime);
        RecordStats(task, bSuccess, (uint64_t)duration.count());

        OUT_DEBUG(SH::s2w(task.method) << L" " << (bSuccess ? L"succeeded" : L"failed") << L": " << SH::s2w(task.url) << L" (" << duration.count() << L"ms)\n");

        return bSuccess;
    }

    std::error_code ZFileHTTPSession::RecentUnreachableError()
    {
        std::lock_guard<std::mutex> lock(mUnreachableMutex);

        if (mUnreachableError && std::chrono::steady_clock::now() >= mUnreachableUntil)
            mUnreachableError.clear();      // hold expired: the next request is a real attempt

        return mUnreachableError;
    }

    void ZFileHTTPSession::NoteReachability(CURLcode curlResult)
    {
        std::lock_guard<std::mutex> lock(mUnreachableMutex);

        const bool bUnreachable = curlResult == CURLE_COULDNT_RESOLVE_HOST ||
                                  curlResult == CURLE_COULDNT_RESOLVE_PROXY ||
                                  curlResult == CURLE_COULDNT_CONNECT;

        if (bUnreachable)
        {
            if (mnUnreachableHoldSeconds > 0)
            {
                mUnreachableError = ZError::MakeCurlError(curlResult);
                mUnreachableUntil = std::chrono::steady_clock::now() + std::chrono::seconds(mnUnreachableHoldSeconds);
            }
        }
        else
        {
            // Anything else means the host answered (or the failure had nothing to do with
            // reaching it), so a remembered outage is over.
            mUnreachableError.clear();
        }
    }

    bool ZFileHTTPSession::PerformHeadSync(const std::string& url, long& responseCode, std::string& response,
                                           std::map<std::string, std::string>& headers, std::error_code& ecTransport)
    {
        HTTPRequestTask task;
        task.url = url;
        task.method = "HEAD";

        std::vector<uint8_t> unusedBinary;
        return ExecuteSync(task, responseCode, response, unusedBinary, headers, ecTransport);
    }

    bool ZFileHTTPSession::PerformGetSync(const std::string& url, int64_t nOffset, int64_t nLength, long& responseCode,
                                          std::vector<uint8_t>& data, std::map<std::string, std::string>& headers,
                                          std::error_code& ecTransport)
    {
        HTTPRequestTask task;
        task.url = url;
        task.method = "GET";

        if (nOffset >= 0)
        {
            task.rangeStart = nOffset;
            task.rangeEnd = nOffset + nLength - 1;      // HTTP byte ranges are inclusive at both ends
        }
        // Otherwise rangeStart/rangeEnd stay at -1 and ExecuteCurlRequest skips CURLOPT_RANGE, making this
        // a plain unranged GET for the whole body

        // Never invoked on this path, since ExecuteSync returns the data directly, but its presence tells
        // ExecuteCurlRequest to capture the body as binary rather than text
        task.rangeCallback = [](bool, long, const std::vector<uint8_t>&, const std::map<std::string, std::string>&) {};

        std::string unusedResponse;
        return ExecuteSync(task, responseCode, unusedResponse, data, headers, ecTransport);
    }

    bool ZFileHTTPSession::PerformPostSync(const std::string& url, const std::vector<uint8_t>& data, const std::string& contentType,
                                           long& responseCode, std::string& response, std::error_code& ecTransport)
    {
        HTTPRequestTask task;
        task.url = url;
        task.method = "POST";
        task.data = data;
        if (!contentType.empty())
            task.contentType = contentType;

        std::vector<uint8_t> unusedBinary;
        std::map<std::string, std::string> unusedHeaders;
        return ExecuteSync(task, responseCode, response, unusedBinary, unusedHeaders, ecTransport);
    }

    //////////////////////////////////////////////////////////////////////////////////////////
    // Asynchronous (fire-and-forget) path

    void ZFileHTTPSession::QueueRequest(const HTTPRequestTask& task)
    {
        if (!mbActive)
        {
            if (task.uploadCallback) task.uploadCallback(false, 0, "Session not active");
            if (task.headCallback) task.headCallback(false, 0, "Session not active", {});
            if (task.rangeCallback) task.rangeCallback(false, 0, {}, {});
            return;
        }

        EnsureAsyncWorkers();       // starts the worker threads on the first queued request

        mRequestQueueMutex.lock();
        mRequestQueue.push(task);
        mRequestQueueMutex.unlock();

        mQueueCondition.notify_one();

        OUT_DEBUG(L"Queued " << SH::s2w(task.method) << L" request: " << SH::s2w(task.url) << L"\n");
    }


    // One async worker's loop. Each iteration pulls one task and processes it inline, so a slow request
    // stalls only the worker running it.
    void ZFileHTTPSession::ProcessRequestQueue()
    {
        for (;;)
        {
            HTTPRequestTask task;
            {
                std::unique_lock<std::mutex> lock(mRequestQueueMutex);
                mQueueCondition.wait(lock, [this] { return mbShutdownRequested || !mRequestQueue.empty(); });

                if (mRequestQueue.empty())      // shutdown requested and nothing left queued
                    break;

                task = std::move(mRequestQueue.front());
                mRequestQueue.pop();
            }

            ProcessSingleRequest(task);   // outside the lock
        }

        OUT_DEBUG(L"HTTP session worker thread shutting down\n");
    }


    void ZFileHTTPSession::ProcessSingleRequest(const HTTPRequestTask& task)
    {
        std::string response;
        std::vector<uint8_t> binaryData;
        std::map<std::string, std::string> headers;
        long responseCode = 0;
        std::error_code ecTransport;    // not passed to the callbacks; `response` carries the reason as text

        bool success = ExecuteSync(task, responseCode, response, binaryData, headers, ecTransport);

        if (task.uploadCallback)
            task.uploadCallback(success, responseCode, response);
        else if (task.headCallback)
            task.headCallback(success, responseCode, response, headers);
        else if (task.rangeCallback)
            task.rangeCallback(success, responseCode, binaryData, headers);
    }

    void ZFileHTTPSession::RecordStats(const HTTPRequestTask& task, bool bSuccess, uint64_t nMilliseconds)
    {
        std::lock_guard<std::mutex> lock(mStatsMutex);

        mStats.totalRequests++;
        if (task.method == "POST")
            mStats.totalBytes += task.data.size();

        mStats.totalTime += nMilliseconds;

        if (bSuccess)
            mStats.successfulRequests++;
        else
            mStats.failedRequests++;
    }

    ZFileHTTPSession::Stats ZFileHTTPSession::GetStats() const
    {
        std::lock_guard<std::mutex> lock(mStatsMutex);
        return mStats;
    }

    bool ZFileHTTPSession::ExecuteCurlRequest(CURL* curl, const HTTPRequestTask& task, long& responseCode, std::string& response, std::vector<uint8_t>& binaryData, std::map<std::string, std::string>& headers, CURLcode& curlResult)
    {
        curlResult = CURLE_OK;

        // retry logic for CURLE_UNSUPPORTED_PROTOCOL
        const int MAX_RETRIES = 2;

        for (int attempt = 0; attempt < MAX_RETRIES; ++attempt)
        {
            if (attempt > 0)
            {
                // Leftover options from the failed attempt must not carry into the retry
                curl_easy_reset(curl);
                InitializeCurlHandle(curl);

                OUT_DEBUG(L"Retrying request (attempt " << (attempt + 1) << L"): " + SH::s2w(task.url) + L"\n");
            }

            curl_easy_setopt(curl, CURLOPT_URL, task.url.c_str());

            if (task.method == "POST")
            {
                curl_easy_setopt(curl, CURLOPT_POST, 1L);
                curl_easy_setopt(curl, CURLOPT_POSTFIELDS, task.data.data());
                // Not CURLOPT_POSTFIELDSIZE: it takes a long, which silently truncates an upload of 2 GiB
                // or more on Windows, where long is 32-bit
                curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)task.data.size());
            }
            else if (task.method == "HEAD")
            {
                curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
            }
            else if (task.method == "GET")
            {
                curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);

                if (task.rangeStart >= 0 && task.rangeEnd >= 0)
                {
                    std::stringstream rangeHeader;
                    rangeHeader << task.rangeStart << "-" << task.rangeEnd;
                    curl_easy_setopt(curl, CURLOPT_RANGE, rangeHeader.str().c_str());
                }
            }

            // Define ENABLE_PROXY_DEBUGGING to route requests through a local debugging proxy

#ifdef ENABLE_PROXY_DEBUGGING
            curl_easy_setopt(curl, CURLOPT_PROXY, "127.0.0.1:8888");
            curl_easy_setopt(curl, CURLOPT_PROXYTYPE, CURLPROXY_HTTP);
#endif

            struct curl_slist* headerList = nullptr;
            if (task.method == "POST")
            {
                std::string contentTypeHeader = "Content-Type: " + task.contentType;
                headerList = curl_slist_append(headerList, contentTypeHeader.c_str());
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
            }

            BinaryCapture capture;
            if (task.rangeCallback)
            {
                // Cleared per attempt: WriteBinaryDataCallback only appends, so a retry would otherwise
                // follow a previous attempt's partial write
                binaryData.clear();
                capture.pData = &binaryData;
                if (task.method == "GET" && task.rangeStart >= 0 && task.rangeEnd >= task.rangeStart)
                    capture.nLimit = task.rangeEnd - task.rangeStart + 1;
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBinaryDataCallback);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &capture);
            }
            else
            {
                response.clear();
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteResponseCallback);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
            }

            // curl_easy_strerror() can only name the class of error; this buffer says which certificate
            // check failed or which host refused
            char sFailureDetail[CURL_ERROR_SIZE] = "";
            curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, sFailureDetail);

            CURLcode res = curl_easy_perform(curl);

            // The handle goes back to the pool; this stack buffer does not
            curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, nullptr);

            if (headerList)
            {
                curl_slist_free_all(headerList);
                headerList = nullptr;
            }

            // A timeout before any connection was made is a host that never answered, not a slow transfer,
            // but CURLOPT_CONNECTTIMEOUT expiring reports the same CURLE_OPERATION_TIMEDOUT as the
            // whole-transfer limit. Rename it by the stage that hung, COULDNT_RESOLVE_HOST if the name
            // lookup never finished, else COULDNT_CONNECT, so it reads as host_unreachable to callers and
            // the session remembers it. "Never connected" is no TCP connect time and no request bytes sent;
            // a reused connection sends its request at once, so it can't pass. sFailureDetail keeps curl's
            // own wording for the log below.
            if (res == CURLE_OPERATION_TIMEDOUT)
            {
                curl_off_t nLookupMicros = 0;
                curl_off_t nConnectMicros = 0;
                long nRequestBytes = 0;
                curl_easy_getinfo(curl, CURLINFO_NAMELOOKUP_TIME_T, &nLookupMicros);
                curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME_T, &nConnectMicros);
                curl_easy_getinfo(curl, CURLINFO_REQUEST_SIZE, &nRequestBytes);
                if (nConnectMicros == 0 && nRequestBytes == 0)
                    res = (nLookupMicros == 0) ? CURLE_COULDNT_RESOLVE_HOST : CURLE_COULDNT_CONNECT;
            }

            // Cut off for running past the requested range. The host answered, so this is not a transport
            // failure: the caller sees the response code (200 = Range ignored) and a failed request.
            if (res == CURLE_WRITE_ERROR && capture.bOverflow)
            {
                curlResult = CURLE_OK;
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);
                response = "Response exceeded the requested range";
                return false;
            }

            curlResult = res;

            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);

            if (res == CURLE_OK)
            {
                // Headers of a GET as well as a HEAD, so a read can learn the file size from
                // Content-Range/Content-Length instead of needing a separate HEAD (see
                // ZFileHTTP::UpdateFileSizeFromHeaders)
                if (task.method == "HEAD" || task.method == "GET")
                {
                    curl_header* pHeader = nullptr;
                    CURLHcode hRes = curl_easy_header(curl, "Content-Length", 0, CURLH_HEADER, -1, &pHeader);
                    if (hRes == CURLHE_OK && pHeader)
                    {
                        headers["content-length"] = string(pHeader->value);
                    }

                    hRes = curl_easy_header(curl, "Content-Range", 0, CURLH_HEADER, -1, &pHeader);
                    if (hRes == CURLHE_OK && pHeader)
                    {
                        headers["content-range"] = string(pHeader->value);
                    }

                    hRes = curl_easy_header(curl, "Content-Type", 0, CURLH_HEADER, -1, &pHeader);
                    if (hRes == CURLHE_OK && pHeader)
                    {
                        headers["content-type"] = string(pHeader->value);
                    }

                    hRes = curl_easy_header(curl, "Last-Modified", 0, CURLH_HEADER, -1, &pHeader);
                    if (hRes == CURLHE_OK && pHeader)
                    {
                        headers["last-modified"] = string(pHeader->value);
                    }
                }

                if (task.method == "GET" && task.rangeStart >= 0)
                    return responseCode == 206; // a plain 200 means the server ignored our Range header and sent the full body

                return responseCode >= 200 && responseCode < 300;
            }
            else if (res == CURLE_UNSUPPORTED_PROTOCOL && attempt < MAX_RETRIES - 1)
            {
                OUT_DEBUG(L"CURLE_UNSUPPORTED_PROTOCOL error, will retry: " << SH::s2w(task.url) << std::endl);
            }
            else
            {
                const string sReason = sFailureDetail[0] ? string(sFailureDetail) : string(curl_easy_strerror(res));
                zout << L"CURL error:" << SH::s2w(sReason) << L" method:" << SH::s2w(task.method) << L"\n";

                if (res == CURLE_PEER_FAILED_VERIFICATION)
                {
                    zout << L"The server's TLS certificate was not accepted. If this is the right host and it uses a"
                            L" self-signed or private-CA certificate, set ZFile::gsTrustedCAFile to a PEM file of that"
                            L" certificate. Turning verification off (ZFile::gbSkipCertCheck) also works, but then"
                            L" nothing confirms who is on the other end.\n";
#ifndef _WIN64
                    const CATrust& trust = DefaultCATrust();
                    string sUsing = trust.sFile.empty() && trust.sDir.empty() ? string("libcurl's built in bundle") : trust.sFile + (trust.sFile.empty() || trust.sDir.empty() ? "" : ", ") + trust.sDir;
                    zout << L"Trusted CAs come from SSL_CERT_FILE / SSL_CERT_DIR when set, else libcurl's built in"
                            L" bundle or the system's. Using: " << SH::s2w(sUsing) << L"\n";
#endif
                }

                response = "CURL error: " + sReason;
                return false;
            }
        }

        response = "CURL error: All retries failed\n";
        zout << L"All retries failed\n";
        return false;
    }

    size_t ZFileHTTPSession::WriteBinaryDataCallback(char* buffer, size_t size, size_t nitems, void* userp)
    {
        BinaryCapture* pCapture = static_cast<BinaryCapture*>(userp);
        const size_t nTotal = size * nitems;

        if (pCapture->nLimit >= 0 && pCapture->pData->size() + nTotal > (size_t)pCapture->nLimit)
        {
            pCapture->bOverflow = true;
            return 0;       // anything short of nTotal makes curl abort with CURLE_WRITE_ERROR
        }

        pCapture->pData->insert(pCapture->pData->end(), (uint8_t*)buffer, (uint8_t*)buffer + nTotal);
        return nTotal;
    }

    ZFileHTTPSession::HandleLease ZFileHTTPSession::AcquireHandle()
    {
        std::unique_lock<std::recursive_mutex> lock(mCurlMutex);

        // Block until a connection is free. This wait is the concurrency limit: however many threads an
        // application points at one host, only mnPoolSize transfers are ever in flight. Also unblocks on
        // shutdown, returning an empty lease.
        mHandleAvailableCondition.wait(lock, [this]
            {
                return mbShutdownRequested ||
                       !mAvailableHandles.empty() ||
                       (mActiveHandles.size() + mAvailableHandles.size()) < (size_t)mnPoolSize.load();
            });

        if (mbShutdownRequested)
            return HandleLease();

        if (mAvailableHandles.empty())
        {
            // Under the ceiling but nothing idle, which happens after SetPoolSize raised it
            CURL* curl = curl_easy_init();
            if (!curl)
                return HandleLease();

            InitializeCurlHandle(curl);
            mActiveHandles.push_back(curl);

            {
                std::lock_guard<std::mutex> statsLock(mStatsMutex);
                mStats.handlesCreated++;
            }

            return HandleLease(this, curl);
        }

        CURL* curl = mAvailableHandles.back();
        mAvailableHandles.pop_back();
        mActiveHandles.push_back(curl);

        return HandleLease(this, curl);
    }

    void ZFileHTTPSession::ReleaseCurlHandle(CURL* curl)
    {
        std::lock_guard<std::recursive_mutex> lock(mCurlMutex);

        auto it = std::find(mActiveHandles.begin(), mActiveHandles.end(), curl);
        if (it != mActiveHandles.end())
            mActiveHandles.erase(it);

        // curl_easy_reset clears the per-request options but preserves the handle's live connections, its
        // TLS session cache and its share bindings, which is why handles are pooled. Don't recreate handles
        // on a count: that kills live connections. Any stale-connection recovery should key off an observed
        // transfer failure on this handle.
        curl_easy_reset(curl);
        InitializeCurlHandle(curl);

        // If SetPoolSize shrank the pool while this handle was out, retire it now
        if ((mActiveHandles.size() + mAvailableHandles.size()) >= (size_t)mnPoolSize.load())
        {
            curl_easy_cleanup(curl);
        }
        else
        {
            mAvailableHandles.push_back(curl);
        }

        mHandleAvailableCondition.notify_one();   // wake one waiter in AcquireHandle, if any
    }

    void ZFileHTTPSession::InitializeCurlHandle(CURL* curl)
    {
        // No default method is set here: this runs after every curl_easy_reset, and ExecuteCurlRequest
        // selects GET/HEAD/POST per request
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, mnTimeoutSeconds);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, mnConnectTimeoutSeconds);
        curl_easy_setopt(curl, CURLOPT_VERBOSE, DEBUG_ON ? 1L : 0L);

        curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 512 * 1024);

        // This handle talks to one host, one request at a time, so it needs to cache exactly one connection
        curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 1L);

        curl_easy_setopt(curl, CURLOPT_SHARE, mpCurlShare);

        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteResponseCallback);

        if (!msUsername.empty()) {
            curl_easy_setopt(curl, CURLOPT_USERNAME, msUsername.c_str());
        }
        if (!msPassword.empty()) {
            curl_easy_setopt(curl, CURLOPT_PASSWORD, msPassword.c_str());
        }

        // Both halves are set every time, since this runs on a freshly reset handle: PEER checks that the
        // certificate chains to something trusted, HOST that it was issued for the name being contacted.
        // One without the other proves little.
        const long nVerifyPeer = gbSkipCertCheck ? 0L : 1L;
        const long nVerifyHost = gbSkipCertCheck ? 0L : 2L;
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, nVerifyPeer);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, nVerifyHost);

        if (!gbSkipCertCheck)
        {
            if (!gsTrustedCAFile.empty())
            {
                curl_easy_setopt(curl, CURLOPT_CAINFO, gsTrustedCAFile.c_str());            // that file, and nothing besides
            }
            else
            {
#ifdef _WIN64
                curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);    // the OS certificate store
#else
                const CATrust& trust = DefaultCATrust();
                if (!trust.sFile.empty())
                    curl_easy_setopt(curl, CURLOPT_CAINFO, trust.sFile.c_str());
                if (!trust.sDir.empty())
                    curl_easy_setopt(curl, CURLOPT_CAPATH, trust.sDir.c_str());
#endif
            }
        }
    }

    size_t ZFileHTTPSession::WriteResponseCallback(char* buffer, size_t size, size_t nitems, void* userp)
    {
        std::string* response = static_cast<std::string*>(userp);
        response->append(buffer, size * nitems);
        return size * nitems;
    }

    // One mutex per curl_lock_data. libcurl locks the shared caches (cookie, DNS, TLS session)
    // independently and may hold one while taking another, so a single non-recursive mutex self-deadlocks:
    // a transfer that hangs before issuing a request.
    //
    // Process-wide rather than per-session: two sessions sharing a slot only ever contend, never deadlock,
    // and the callbacks need no CURLSHOPT_USERDATA.
    static std::mutex& SharedCurlMutex(curl_lock_data data)
    {
        // Sized well past the current enum so a newer libcurl adding a lock type cannot index out of bounds
        static std::mutex sMutexes[32];
        size_t nIndex = (size_t)data;
        if (nIndex >= (sizeof(sMutexes) / sizeof(sMutexes[0])))
            nIndex = 0;     // unknown type: fall back to a shared lock
        return sMutexes[nIndex];
    }

    void ZFileHTTPSession::CurlLockCallback(CURL* /*handle*/, curl_lock_data data, curl_lock_access /*access*/, void* /*userp*/)
    {
        SharedCurlMutex(data).lock();
    }

    void ZFileHTTPSession::CurlUnlockCallback(CURL* /*handle*/, curl_lock_data data, void* /*userp*/)
    {
        SharedCurlMutex(data).unlock();
    }


    // Deliberately leaked, never freed.
    //
    // A Meyers singleton would register an atexit destructor that joins the cleanup thread. In a DLL that
    // runs at detach under the loader lock, which the thread being joined needs to finish exiting: a
    // deadlock on unload. A host that wants an orderly teardown calls ShutdownAll() from its own unload
    // path, not from DllMain.
    ZFileHTTPSessionManager& ZFileHTTPSessionManager::Instance()
    {
        static ZFileHTTPSessionManager* pInstance = new ZFileHTTPSessionManager();
        return *pInstance;
    }

    ZFileHTTPSessionManager::ZFileHTTPSessionManager() :
        mnSessionTimeoutSeconds(300),
        mbShutdown(false),
        mbCleanupStarted(false),
        mbCleanupRunning(false)
    {
        // No thread here. The manager can be constructed under the loader lock (a static in a DLL touching
        // an HTTP path), where CreateThread cannot make progress. The cleanup thread starts lazily from
        // EnsureCleanupThread on the first session instead.
    }

    ZFileHTTPSessionManager::~ZFileHTTPSessionManager()
    {
        // Only reachable if someone constructs one directly; Instance()'s is leaked
        ShutdownAll();
    }

    // Starts the cleanup thread on first use, and proves it got scheduled.
    //
    // Under the loader lock the new thread cannot run its first instruction until the lock is released, so
    // an unbounded wait would hang the host. Waiting with a timeout allows detaching and carrying on:
    // without the reaper, idle sessions live until ShutdownAll rather than timing out.
    bool ZFileHTTPSessionManager::EnsureCleanupThread()
    {
        std::lock_guard<std::mutex> startLock(mCleanupStartMutex);

        if (mbCleanupStarted)
            return mbCleanupRunning;

        mbCleanupStarted = true;
        mCleanupThread = std::thread(&ZFileHTTPSessionManager::CleanupThreadFunction, this);

        std::unique_lock<std::mutex> ackLock(mCleanupAckMutex);
        if (!mCleanupAckCondition.wait_for(ackLock, std::chrono::seconds(5), [this] { return mbCleanupRunning.load(); }))
        {
            OUT_ERR(L"HTTP session cleanup thread did not start within 5s - this usually means an HTTP "
                    L"session was created under the Windows loader lock (a static initializer in a DLL, "
                    L"or DllMain). Continuing without session expiry; call ShutdownAll() to release sessions.\n");

            // Detached, since joining here would deadlock. Safe because Instance() is leaked, so `this`
            // outlives any late-starting thread.
            mCleanupThread.detach();
            return false;
        }

        return true;
    }

    // Explicit teardown for hosts that need one, notably a DLL being unloaded, which must call this from
    // its own shutdown entry point while threads can still run, never from DllMain. Idempotent, and safe to
    // skip in a process that is just exiting.
    void ZFileHTTPSessionManager::ShutdownAll()
    {
        {
            std::lock_guard<std::mutex> startLock(mCleanupStartMutex);

            mbShutdown = true;
            mCleanupCondition.notify_all();

            // Only join a thread that reached its entry point. One detached after a failed handshake is not
            // joinable.
            if (mbCleanupRunning && mCleanupThread.joinable())
                mCleanupThread.join();

            mbCleanupRunning = false;
        }

        CloseAllSessions();

        // Matches the call_once curl_global_init. Only safe once every session's handles are gone, which
        // CloseAllSessions has just guaranteed.
        if (gbCurlGlobalOK.exchange(false))
            curl_global_cleanup();
    }

    void ZFileHTTPSessionManager::CloseHTTPSession(const std::string& baseURL)
    {
        ZFileHTTPSessionManager::Instance().CloseSession(baseURL);
    }

    void ZFileHTTPSessionManager::CloseAllHTTPSessions()
    {
        ZFileHTTPSessionManager::Instance().CloseAllSessions();
    }

    void ZFileHTTPSessionManager::PrintHTTPSessionStats()
    {
        ZFileHTTPSessionManager::Instance().PrintSessionStats();
    }

    tZFileHTTPSessionPtr ZFileHTTPSessionManager::GetOrCreateSession(const std::string& url)
    {
        std::string baseURL = ZPath(url).Root().ToString();

        // The reaper starts here, not in the constructor, which may run under the loader lock. A false
        // return only means sessions don't expire, so it isn't fatal.
        (void)EnsureCleanupThread();

        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

        auto it = mSessions.find(baseURL);
        if (it != mSessions.end())
        {
            it->second->refCount++;
            it->second->lastUsed = std::chrono::steady_clock::now();

            return it->second->session;
        }

        auto session = std::make_shared<ZFileHTTPSession>(baseURL);
        if (!session->Initialize())
        {
            zout << L"Failed to initialize session for: " << SH::s2w(baseURL) << std::endl;
            return nullptr;
        }

        auto sessionInfo = std::make_shared<SessionInfo>(session);
        mSessions[baseURL] = sessionInfo;

        return session;
    }

    void ZFileHTTPSessionManager::DecrementSessionRef(const std::string& baseURL)
    {
        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

        auto it = mSessions.find(baseURL);
        if (it != mSessions.end())
        {
            --it->second->refCount;
            it->second->lastUsed = std::chrono::steady_clock::now();

            // Sessions with 0 refs are closed by the cleanup thread after a timeout
        }
    }

    void ZFileHTTPSessionManager::CloseSession(const std::string& baseURL)
    {
        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

        auto it = mSessions.find(baseURL);
        if (it != mSessions.end())
        {
            it->second->session->Shutdown();
            mSessions.erase(it);
        }
    }

    void ZFileHTTPSessionManager::CloseAllSessions()
    {
        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

        for (auto& pair : mSessions)
            pair.second->session->Shutdown();

        mSessions.clear();
    }

    void ZFileHTTPSessionManager::ApplyPoolConfigToExistingSessions()
    {
        HTTPPoolConfig config = GetHTTPPoolConfig();

        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);
        for (auto& pair : mSessions)
        {
            pair.second->session->SetPoolSize(config.nConnectionsPerHost);
            pair.second->session->SetAsyncWorkerCount(config.nAsyncWorkers);
            pair.second->session->SetTimeout(config.nTimeoutSeconds);
            pair.second->session->SetConnectTimeout(config.nConnectTimeoutSeconds);
            pair.second->session->SetUnreachableHold(config.nUnreachableHoldSeconds);
        }
    }

    uint64_t ZFileHTTPSessionManager::GetTotalHandlesCreated() const
    {
        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

        uint64_t nTotal = 0;
        for (const auto& pair : mSessions)
            nTotal += pair.second->session->GetStats().handlesCreated;

        return nTotal;
    }

    void ZFileHTTPSessionManager::CleanupExpiredSessions()
    {
        auto now = std::chrono::steady_clock::now();
        std::vector<std::string> sessionsToRemove;

        {
            std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

            for (auto& pair : mSessions)
            {
                const std::string& baseURL = pair.first;
                auto& sessionInfo = pair.second;

                auto timeSinceLastUse = std::chrono::duration_cast<std::chrono::seconds>(now - sessionInfo->lastUsed);

                if (sessionInfo->refCount == 0 && timeSinceLastUse.count() > mnSessionTimeoutSeconds)
                {
                    sessionsToRemove.push_back(baseURL);
                }
            }
        }

        // Remove expired sessions (outside the lock to avoid deadlock)
        for (const auto& baseURL : sessionsToRemove)
            CloseSession(baseURL);

        if (!sessionsToRemove.empty())
            zout << L"Cleaned up " << sessionsToRemove.size() << L" expired HTTP sessions\n";

    }

    void ZFileHTTPSessionManager::CleanupThreadFunction()
    {
        // Until this lands, EnsureCleanupThread cannot distinguish "thread is starting" from "thread will
        // never start because the loader lock is held"
        {
            std::lock_guard<std::mutex> ackLock(mCleanupAckMutex);
            mbCleanupRunning = true;
        }
        mCleanupAckCondition.notify_all();

        while (!mbShutdown)
        {
            std::unique_lock<std::mutex> lock(mCleanupMutex);
            mCleanupCondition.wait_for(lock, std::chrono::seconds(60), [this] { return mbShutdown.load(); });

            if (!mbShutdown)
                CleanupExpiredSessions();
        }
    }

    int64_t ZFileHTTPSessionManager::GetActiveSessionCount() const
    {
        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);
        return (int64_t)mSessions.size();
    }

    void ZFileHTTPSessionManager::PrintSessionStats() const
    {
        std::lock_guard<std::recursive_mutex> lock(mSessionsMutex);

        zout << L"Active HTTP Sessions: " << mSessions.size() << std::endl;
        for (const auto& pair : mSessions)
        {
            const auto& sessionInfo = pair.second;
            ZFileHTTPSession::Stats stats = sessionInfo->session->GetStats();

            zout << L"  " << SH::s2w(pair.first)
                 << L" - refs: "        << sessionInfo->refCount.load()
                 << L", pool: "         << sessionInfo->session->GetPoolSize()
                 << L", connections: "  << stats.handlesCreated
                 << L", requests: "     << stats.totalRequests
                 << L" ("               << stats.failedRequests << L" failed)\n";
        }
    }


    ZFileHTTP::ZFileHTTP() : ZFileBase()
    {
        mpSession = nullptr;
    }

    ZFileHTTP::~ZFileHTTP()
    {
        // For a writable file that was never closed this is where the upload finally POSTs, and a failure
        // has nowhere to go: callers wanting the upload result must call Close().
        (void)ZFileHTTP::Close();

        // The session is keyed by base URL (see GetOrCreateSession)
        if (mpSession && !mURL.IsEmpty())
        {
            auto& manager = ZFileHTTPSessionManager::Instance();
            manager.DecrementSessionRef(mURL.Root().ToString());
        }
    }

    #ifdef ENABLE_HTTP
    error_code ZFileHTTP::OpenInternal(const ZPath& path, uint32_t flags)
    {
        mLastError.clear();
        mOpenFlags = flags;
        mURL = path;
        mPath = path;   // so GetPath() names the file for error reporting

        if (mURL.HasCredentials())
        {
            OUT_DEBUG(L"Credentials included in URL\n");
        }

        auto& manager = ZFileHTTPSessionManager::Instance();
        mpSession = manager.GetOrCreateSession(mURL.ToString());

        // Open costs no round trip, but if a request moments ago found this host unreachable, say so now
        // rather than handing back a file whose first read (or, for a write, the upload in Close after
        // everything has been staged) is certain to fail the same way.
        if (mpSession)
        {
            mLastError = mpSession->RecentUnreachableError();
            if (mLastError)
                return mLastError;
        }

        if (IsSet(kWrite))
        {
            return {};
        }

        OUT_DEBUG(L"Opening HTTP file for read: " << mURL.ToString() << L"\n");

        // -1 marks "unknown". Open issues no blocking HEAD; GetFileSize() issues one lazily, and a GET
        // learns the size for free from Content-Length/Content-Range (see UpdateFileSizeFromHeaders).
        mnFileSize = -1;

        return {};

    }

    error_code ZFileHTTP::Close()
    {
        mLastError.clear();

        // The buffered bytes of a write are uploaded here
        if (IsSet(kWrite))
        {
            int64_t dataSize = mFileRAM.GetFileSize();
            if (dataSize > 0)
            {
                // Always through the pool, so pushing many files to a server reuses a handful of
                // connections. Synchronous: Close() has to return the real outcome, and is called from
                // ~ZFileHTTP, which an async callback would outlive.
                //
                // A file without a session was opened against a host whose session failed to initialize,
                // which is reported as a failure.
                if (!mpSession)
                {
                    mLastError = ZError::eFile::Unknown;
                    zout << L"No HTTP session for: " << mURL.ToString() << L" - upload skipped\n";
                }
                else
                {
                    mLastError = PostViaSession();
                }

                // The staged bytes get exactly one attempt. ~ZFileHTTP calls Close() again, which would
                // otherwise retry and report a failure a second time.
                (void)mFileRAM.Close();   // clearing an in-memory buffer cannot fail
            }
        }

        return mLastError;
    }

    error_code ZFileHTTP::PostViaSession()
    {
        mLastError.clear();

        if (!IsSet(kWrite))
        {
            mLastError = std::make_error_code(std::errc::not_supported);
            return mLastError;
        }

        int64_t dataSize = mFileRAM.GetFileSize();
        if (dataSize == 0)
            return mLastError;      // nothing to post is not an error

        std::vector<uint8_t> data((size_t)dataSize);
        int64_t bytesRead = 0;
        mLastError = mFileRAM.Read(0, dataSize, data.data(), bytesRead);
        if (mLastError)
            return mLastError;

        long responseCode = 0;
        std::error_code ecTransport;
        msResponse.clear();

        // Retries for transient CURL errors live inside ExecuteCurlRequest; a non-2xx status is reported,
        // not retried
        bool bSuccess = mpSession->PerformPostSync(mURL.ToStringWithCredentials(), data, "application/octet-stream", responseCode, msResponse, ecTransport);

        if (!bSuccess)
        {
            // Transport failure first (host unreachable, timeout, TLS...), then the HTTP status. Below 400
            // with no transport error is io_error, since MakeHTTPError would map it to success.
            if (ecTransport)
                mLastError = ecTransport;
            else if (responseCode >= 400)
                mLastError = ZError::MakeHTTPError(responseCode);
            else
                mLastError = std::make_error_code(std::errc::io_error);

            zout << L"HTTP POST failed for: " << mURL.ToString() << L" (" << mLastError.message() << L")\n";
            if (!msResponse.empty())
                zout << L"Response: " << SH::s2w(msResponse) << L"\n";

            return mLastError;
        }

        OUT_DEBUG(L"POST successful for: " << mURL.ToString() << L" (" << responseCode << L")\n");

        // Drop the staged bytes so a second Close() (also called from the destructor) does not upload the
        // same content twice
        (void)mFileRAM.Close();   // clearing an in-memory buffer cannot fail

        return mLastError;
    }

    bool ZFileHTTP::GetFileSizeViaSession()
    {
        if (!mpSession)
        {
            mLastError = ZError::eFile::Unknown;
            return false;
        }

        // A blocking HEAD on a pooled connection, run on this thread
        long responseCode = 0;
        std::string response;
        std::map<std::string, std::string> headers;
        std::error_code ecTransport;

        bool bSuccess = mpSession->PerformHeadSync(mURL.ToStringWithCredentials(), responseCode, response, headers, ecTransport);

        if (bSuccess && responseCode == 200)
        {
            auto it = headers.find("content-length");
            if (it != headers.end())
            {
                try
                {
                    mnFileSize = SH::ToInt(it->second);
                    return true;
                }
                catch (...)
                {
                    // Failed to parse the content length: report failure below
                }
            }
        }

        if (responseCode == 404)
        {
            // 404 is not necessarily an error when this call is used to check for file existence
            OUT_DEBUG(L"FileSize HEAD request failed. response code:" << responseCode << L" response:" << SH::s2w(response) << L"\n");
        }
        else
        {
            zout << L"FileSize HEAD request failed. response code:" << responseCode << L" response:" << SH::s2w(response) << L"\n";
        }

        // Transport, then status. A 2xx that still failed (no usable Content-Length) lands on io_error
        // rather than MakeHTTPError's "success".
        if (ecTransport)
            mLastError = ecTransport;
        else if (responseCode >= 400)
            mLastError = ZError::MakeHTTPError(responseCode);
        else
            mLastError = std::make_error_code(std::errc::io_error);
        return false;
    }

    bool ZFileHTTP::ResolveMetadata()
    {
        // -1 means no read has returned headers and no HEAD has run. GetFileSizeViaSession leaves
        // mnFileSize at -1 and sets mLastError on failure, so an absent or unreachable file stays
        // "unknown".
        if (mnFileSize < 0)
            GetFileSizeViaSession();

        return mnFileSize >= 0;
    }

    int64_t ZFileHTTP::GetFileSize()
    {
        ResolveMetadata();

        // Never hand a caller the -1 sentinel: callers assign this straight into unsigned types, where -1
        // becomes 1.8e19 and sizes a buffer or bounds a read loop. An absent or unreachable file reports 0,
        // and the reason surfaces from LastError() or the read that follows.
        return mnFileSize < 0 ? 0 : mnFileSize;
    }

    void ZFileHTTP::UpdateFileSizeFromHeaders(const std::map<std::string, std::string>& headers)
    {
        if (mnFileSize >= 0)
            return;     // already known

        // A ranged GET's Content-Range ("bytes 0-31/1763328") carries the total file size after the slash.
        // Prefer it over Content-Length, which on a ranged response only describes the range itself.
        auto itRange = headers.find("content-range");
        if (itRange != headers.end())
        {
            size_t nSlash = itRange->second.find('/');
            if (nSlash != std::string::npos && nSlash + 1 < itRange->second.size())
            {
                std::string sTotal = itRange->second.substr(nSlash + 1);
                if (sTotal != "*")     // "*" means the server doesn't know the total either
                {
                    try { mnFileSize = SH::ToInt(sTotal); }
                    catch (...) { /* leave unknown */ }
                }
                return;
            }
        }

        // No Content-Range: an unranged GET (or a HEAD) where Content-Length is the whole body.
        auto itLength = headers.find("content-length");
        if (itLength != headers.end())
        {
            try { mnFileSize = SH::ToInt(itLength->second); }
            catch (...) { /* leave unknown */ }
        }
    }

    std::error_code ZFileHTTP::ReadWholeFile(std::vector<uint8_t>& outData)
    {
        mLastError.clear();
        outData.clear();

        if (!mpSession)
        {
            mLastError = ZError::eFile::Unknown;
            return mLastError;
        }

        // One unranged GET. Bypasses mCache: there is nothing to cache when the whole file comes back at
        // once, and Read()'s cache-line path would fetch part of a large payload twice.
        long responseCode = 0;
        std::map<std::string, std::string> headers;
        std::error_code ecTransport;

        // nOffset of -1 means "no Range header"
        bool bSuccess = mpSession->PerformGetSync(mURL.ToStringWithCredentials(), -1, 0, responseCode, outData, headers, ecTransport);

        if (ecTransport)
        {
            mLastError = ecTransport;   // never got an HTTP answer: unreachable, timed out, TLS...
            outData.clear();
            return mLastError;
        }

        if (responseCode >= 400)
        {
            mLastError = ZError::MakeHTTPError(responseCode);
            outData.clear();
            return mLastError;
        }

        if (!bSuccess)
        {
            OUT_DEBUG(L"ReadWholeFile GET failed\n");
            mLastError = std::make_error_code(std::errc::io_error);
            outData.clear();
            return mLastError;
        }

        UpdateFileSizeFromHeaders(headers);
        if (mnFileSize < 0)
            mnFileSize = (int64_t)outData.size();   // server didn't send Content-Length; what arrived is authoritative

        mnReadOffset = (int64_t)outData.size();
        return mLastError;
    }

    error_code ZFileHTTP::Read(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        // Reads only ever go through the pooled session
        if (!mpSession)
        {
            nBytesRead = 0;
            mLastError = ZError::eFile::Unknown;
            return mLastError;
        }

        // The returned code is this read's own. mLastError is also recorded, but with concurrent readers it
        // is whichever read finished last.
        const error_code ec = ReadFromSessionRange(nOffset, nBytes, pDestination, nBytesRead);
        mLastError = ec;
        return ec;
    }

    // Works in a local error_code and never touches mLastError; Read() records the result. Several threads
    // read one ZFileHTTP at once, and with the member as the working variable one thread's clear() could
    // land between another's failure and its return, reporting success with 0 bytes.
    error_code ZFileHTTP::ReadFromSessionRange(int64_t nOffset, int64_t nBytes, uint8_t* pDestination, int64_t& nBytesRead)
    {
        nBytesRead = 0;
        error_code ec;

        if (nOffset < 0 || nBytes < 0 || (mnFileSize >= 0 && nOffset > mnFileSize))   // mnFileSize == -1 is "not yet known" (lazy HEAD): nothing to bound against
        {
            ec = std::make_error_code(std::errc::invalid_argument);
            return ec;
        }

        bool bUseCache = false;
        int64_t nOffsetToRequest = nOffset;
        int64_t nBytesToRequest = nBytes;
        uint8_t* pBufferWrite = pDestination;

        shared_ptr<HTTPCacheLine> cacheLine;

        if (nBytesToRequest < kHTTPCacheLineSize)
            bUseCache = true;

        if (bUseCache)
        {
            // A line found here may be one another reader is still fetching, and that fetch can fail. The
            // failed line is out of the cache by then (HTTPCache::Abandon), so another pass reserves a
            // fresh one and fetches it on this thread. Bounded, so a host that keeps failing other readers'
            // fetches still gets this read an answer.
            const int kMaxAttempts = 3;
            for (int nAttempt = 1; ; ++nAttempt)
            {
                bool bNew = mCache.CheckOrReserve(
                    nOffset, (int32_t)nBytes,
                    cacheLine);  // reserves a cache line and returns it, unless one that would contain this data has already been requested
                if (bNew)
                {
                    if (!cacheLine)
                        bUseCache = false;  // every line is mid-fetch and none could be evicted: read this one uncached
                    break;
                }

                // Clamp a request that runs past the end of the file. Get() refuses to hand back the
                // zero-filled tail beyond a line's committed length, so asking for more bytes than the file
                // holds would fail rather than read short.
                int64_t nWanted = nBytes;
                if (mnFileSize >= 0 && nOffset + nWanted > mnFileSize)
                    nWanted = std::max<int64_t>(0, mnFileSize - nOffset);

                if (nWanted > 0 && !cacheLine->Get(nOffset, (int32_t)nWanted, pDestination))  // this may block if the line is pending
                {
                    if (cacheLine->mbFailed)
                    {
                        if (nAttempt < kMaxAttempts)
                            continue;

                        ec = cacheLine->mFailure ? cacheLine->mFailure : std::make_error_code(std::errc::io_error);
                        return ec;
                    }

                    ec = ZError::eFile::Unknown;
                    ASSERT(false);
                    return ec;
                }
                nBytesRead = nWanted;
                mnReadOffset = nOffset + nBytesRead;

                return ec;
            }
        }

        if (bUseCache)
        {
            int64_t nUnfullfilledBytes = cacheLine->mUnfullfilledInterval.second - cacheLine->mUnfullfilledInterval.first;

            ASSERT(!cacheLine->mbCommitted);

            nOffsetToRequest = cacheLine->mUnfullfilledInterval.first;
            // Clamp to EOF. Skipped while the size is unknown (mnFileSize == -1): an over-request then
            // comes back short, which callers tolerate.
            if (mnFileSize >= 0 && nOffsetToRequest + nUnfullfilledBytes >= mnFileSize)
                nUnfullfilledBytes = mnFileSize - nOffsetToRequest;

            ASSERT(nUnfullfilledBytes >= 0);

            nBytesToRequest = nUnfullfilledBytes;
            int64_t nOffsetIntoCacheLine = nOffsetToRequest - cacheLine->mnBaseOffset;

            pBufferWrite = &cacheLine->mData[nOffsetIntoCacheLine];
        }

        int64_t nBytesReturned = 0;

        if (nBytesToRequest > 0)
        {
            long responseCode = 0;
            std::vector<uint8_t> data;
            std::map<std::string, std::string> headers;
            std::error_code ecTransport;

            bool bSuccess = mpSession->PerformGetSync(mURL.ToStringWithCredentials(), nOffsetToRequest, nBytesToRequest, responseCode, data, headers, ecTransport);

            // Every failure exit from here on must release the reservation taken above, or later readers of
            // its range block in Get() until its timeout.
            //
            // Released by Abandon, not Commit(0): a line committed empty would stay in the cache, failing
            // every later read of its range, and Reserve would copy its zero-filled buffer into overlapping
            // lines as file data.
            if (ecTransport)
            {
                ec = ecTransport;   // never got an HTTP answer: unreachable, timed out, TLS...
                if (bUseCache)
                    mCache.Abandon(cacheLine, ec);
                return ec;
            }

            if (responseCode >= 400)
            {
                ec = ZError::MakeHTTPError(responseCode);
                if (bUseCache)
                    mCache.Abandon(cacheLine, ec);
                return ec;
            }

            if (!bSuccess)
            {
                // The server answered below 400 but not with 206. For a 200 that means it ignored the Range
                // header and sent the whole body, which this read path can't use.
                OUT_DEBUG(L"Ranged GET failed, response code:" << responseCode << L"\n");
                ec = std::make_error_code(responseCode == 200 ? std::errc::not_supported : std::errc::io_error);
                if (bUseCache)
                    mCache.Abandon(cacheLine, ec);
                return ec;
            }

            if ((int64_t)data.size() > nBytesToRequest)
            {
                // Refuse rather than overflow the fixed-size cache line / destination buffer
                zout << L"Fatal Error! HTTP response exceeded requested range size!\n";
                ec = std::make_error_code(std::errc::io_error);
                if (bUseCache)
                    mCache.Abandon(cacheLine, ec);
                return ec;
            }

            UpdateFileSizeFromHeaders(headers);   // learns the real size from Content-Range (see GetFileSize)
            memcpy(pBufferWrite, data.data(), data.size());
            nBytesReturned = (int64_t)data.size();
        }

        if (bUseCache)
        {
            // A read that runs past the end of the file comes back short. That is end of file, not a fault:
            // report what arrived and let the caller weigh it against the file size. Unbuffered callers
            // deliberately over-request up to the next sector boundary past EOF.
            const int64_t nAvailable = (int64_t)cacheLine->mnBufferData + nBytesReturned;
            const int64_t nDelivered = std::max<int64_t>(0, std::min<int64_t>(nBytes, nAvailable));

            if (nDelivered > 0)
                memcpy(pDestination, cacheLine->mData, (size_t)nDelivered);
            cacheLine->Commit((int32_t)nBytesReturned);     // also frees any requests waiting on the line

            nBytesRead = nDelivered;
            mnReadOffset = nOffset + nBytesRead;
            return ec;
        }

        nBytesRead = std::min<int64_t>(nBytesReturned, nBytes);
        mnReadOffset = nOffset + nBytesRead;
        return ec;
    }

    #endif // ENABLE_HTTP


    error_code ZFileHTTP::Write(int64_t nOffset, int64_t nBytes, uint8_t* pSource, int64_t& nBytesWritten)
    {
        if (!IsSet(kWrite))
        {
            mLastError = std::make_error_code(std::errc::not_supported);
            return mLastError;
        }

        mLastError = mFileRAM.Write(nOffset, nBytes, pSource, nBytesWritten);

        if (mLastError)
        {
            return mLastError;
        }

        mnWriteOffset = nOffset + nBytes;
        return mLastError;
    }

    error_code ZFileHTTP::Read(uint8_t* pDestination, int64_t nBytes, int64_t& nBytesRead)
    {
        return Read(mnReadOffset, nBytes, pDestination, nBytesRead);
    }

    error_code ZFileHTTP::Write(uint8_t* pSource, int64_t nBytes, int64_t& nBytesWritten)
    {
        return Write(mnWriteOffset, nBytes, pSource, nBytesWritten);
    }

    error_code ZFileHTTP::SeekRead(int64_t offset)
    {
        if (offset < 0 || (mnFileSize >= 0 && offset > mnFileSize))   // mnFileSize == -1 means "not yet known" (lazy HEAD)
        {
            mLastError = std::make_error_code(std::errc::invalid_argument);
            return mLastError;
        }

        mnReadOffset = offset;
        mLastError.clear();
        return mLastError;
    }

    error_code ZFileHTTP::SeekWrite(int64_t offset)
    {
        if (!IsSet(kWrite))
        {
            mLastError = std::make_error_code(std::errc::not_supported);
            return mLastError;
        }

        mLastError = mFileRAM.SeekWrite(offset);
        return mLastError;
    }

};

#endif // ENABLE_HTTP