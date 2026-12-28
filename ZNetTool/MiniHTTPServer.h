#pragma once

#include <string>
#include <filesystem>
#include <atomic>
#include <thread>
#include <cstdint>
#include <map>
#include <vector>

// No winsock/Windows.h here. Sockets are held as opaque intptr_t and every winsock header lives in the
// .cpp, because anything that includes this alongside ZFile.h would otherwise hit the
// winsock.h-vs-winsock2.h redefinition errors (Windows.h pulls in winsock.h first, and winsock2.h then
// collides with it).

//////////////////////////////////////////////////////////////////////////////////////////////////
// MiniHTTPServer: a small HTTP/1.1 file server for the ZFileHTTP benchmark (see Bench.h). Serves plain
// files out of one directory over GET (ranged or whole) and HEAD, accepts POST uploads into that same
// directory, and exposes bookkeeping endpoints. No directory listing, no chunked transfer-encoding.
//
// Every connection is kept alive (HTTP/1.1 default) across multiple requests, so the server holds its end
// open for a client that pools connections.
//
// Request and byte counts show protocol overhead; connections_accepted shows whether pooling works. An
// unpooled client pushing N files produces N accepted connections. A pooled one produces about as many as
// the pool is wide, no matter how large N gets.
//
// GET/HEAD /__stats    JSON snapshot of request/byte counters and the connection gauges
// GET      /__reset    zeroes the counters (not the live connection gauge) so several runs can share one
//                      server instance
// GET      /__fail_on  every file request after this waits kInjectedFailureDelayMs, then answers 503.
//                      The delay leaves time for other readers to be waiting on the failing fetch.
// GET      /__fail_off back to serving normally
//////////////////////////////////////////////////////////////////////////////////////////////////
class MiniHTTPServer
{
public:
    MiniHTTPServer(const std::filesystem::path& rootDir, int port);
    ~MiniHTTPServer();

    // When true, POSTed bodies are counted and discarded rather than written to disk, so that uploads
    // measure client-side connection overhead rather than disk throughput
    void SetDiscardUploads(bool bDiscard) { mbDiscardUploads = bDiscard; }

    MiniHTTPServer(const MiniHTTPServer&) = delete;
    MiniHTTPServer& operator=(const MiniHTTPServer&) = delete;

    // Binds and starts accepting on a background thread. Returns once listening (or on failure).
    bool Start();

    // Stops accepting new connections. In-flight connections are left to finish/time out on their own.
    void Stop();

    int Port() const { return mPort; }

    std::string StatsJSON() const;
    void ResetStats();

private:
    void AcceptLoop();
    void HandleConnection(intptr_t clientSocket);
    void CleanupWSA();   // balances Start()'s WSAStartup, no-op if it never ran or already cleaned up

    struct ParsedRequest
    {
        std::string method;
        std::string path;                                    // decoded, leading '/', no query string
        std::map<std::string, std::string> headers;           // lowercase keys
        std::vector<uint8_t> body;                            // POST payload, already fully received
        bool bHadRangeHeader = false;
        int64_t rangeStart = -1;
        int64_t rangeEnd = -1;                                // inclusive; -1 with bHadRangeHeader true means "to EOF"
    };

    // Returns false on a closed/broken connection (caller should stop reading further requests).
    bool ReadRequest(intptr_t sock, ParsedRequest& out);

    // bCountBytes=false for the bookkeeping endpoints, so measuring never perturbs the measurement.
    void SendResponse(intptr_t sock, int code, const char* statusText, const std::string& extraHeaders,
                       const uint8_t* pBody, int64_t nBodyLen, bool bIsHead, bool bCountBytes = true);
    // Sends a bookkeeping endpoint's body, honoring a Range header if the request carried one: a client
    // that reads the file as HEAD then ranged GET rejects anything but a 206
    void SendBookkeepingBody(intptr_t sock, const ParsedRequest& req, const std::string& sBody);

    void ServeFile(intptr_t sock, const ParsedRequest& req);
    void ServeUpload(intptr_t sock, const ParsedRequest& req);
    void ServeStats(intptr_t sock, const ParsedRequest& req);
    void ServeReset(intptr_t sock, const ParsedRequest& req);
    void Serve404(intptr_t sock, const ParsedRequest& req);

    std::filesystem::path mRootDir;
    int mPort;
    intptr_t mListenSocket;
    std::atomic<bool> mbRunning;
    std::thread mAcceptThread;
    bool mbWSAStarted;                // Windows only: whether Start() successfully called WSAStartup, so Stop() knows to balance it with WSACleanup
    std::atomic<bool> mbDiscardUploads;
    std::atomic<bool> mbInjectFailures;   // set by /__fail_on, cleared by /__fail_off

    // Stats. mPeakConnections uses compare_exchange since "set if greater" isn't a single atomic op.
    std::atomic<uint64_t> mRequestsTotal;
    std::atomic<uint64_t> mGetRequests;
    std::atomic<uint64_t> mHeadRequests;
    std::atomic<uint64_t> mPostRequests;
    std::atomic<uint64_t> mRangedGetRequests;
    std::atomic<uint64_t> mBytesOut;
    std::atomic<uint64_t> mBytesIn;              // POST payload bytes received
    std::atomic<uint64_t> mConnectionsAccepted;  // cumulative
    std::atomic<int>      mCurrentConnections;
    std::atomic<int>      mPeakConnections;
};
