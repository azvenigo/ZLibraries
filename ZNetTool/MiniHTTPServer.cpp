// winsock2.h must come before anything that might include Windows.h (which includes the older, conflicting
// winsock.h), so these two precede the project headers below
#ifdef _WIN64
    #include <winsock2.h>
    #include <ws2tcpip.h>
#endif

#include "MiniHTTPServer.h"
#include "LoggingHelpers.h"
#include "StringHelpers.h"
#include <fstream>
#include <sstream>
#include <cstring>
#include <vector>
#include <algorithm>

#ifdef _WIN64
    typedef SOCKET tSocket;
    #define ZB_INVALID_SOCKET INVALID_SOCKET
    #define ZB_CLOSESOCK closesocket
#else
    #include <unistd.h>
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <netinet/tcp.h>
    #include <arpa/inet.h>
    #include <fcntl.h>
    typedef int tSocket;
    #define ZB_INVALID_SOCKET (-1)
    #define ZB_CLOSESOCK close
#endif

using namespace std;
namespace fs = std::filesystem;

namespace
{
    tSocket ToSocket(intptr_t s) { return (tSocket)s; }

    // Reads until the socket has delivered a full "\r\n\r\n" header block, appending to sBuffer, which may
    // already hold bytes left over from the previous call
    bool RecvUntilHeadersEnd(tSocket sock, std::string& sBuffer, size_t& nHeaderEnd)
    {
        char chunk[4096];
        for (;;)
        {
            size_t nFound = sBuffer.find("\r\n\r\n");
            if (nFound != std::string::npos)
            {
                nHeaderEnd = nFound;
                return true;
            }

            if (sBuffer.size() > 64 * 1024)     // a request line + headers this large is not something this server needs to support
                return false;

            int nReceived = recv(sock, chunk, (int)sizeof(chunk), 0);
            if (nReceived <= 0)
                return false;   // closed or error

            sBuffer.append(chunk, (size_t)nReceived);
        }
    }

    std::string ToLower(std::string s)
    {
        for (char& c : s)
            c = (char)tolower((unsigned char)c);
        return s;
    }

    std::string Trim(const std::string& s)
    {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos)
            return "";
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }

    // URL-decodes %XX and leaves '+' as is (this server never sees form-encoded query strings, only path
    // segments)
    std::string UrlDecode(const std::string& s)
    {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '%' && i + 2 < s.size())
            {
                auto hex = [](char c) -> int
                {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                    return -1;
                };
                int hi = hex(s[i + 1]);
                int lo = hex(s[i + 2]);
                if (hi >= 0 && lo >= 0)
                {
                    out.push_back((char)((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            out.push_back(s[i]);
        }
        return out;
    }

    // False for a path that could leave the served folder: "..", or one that names a root of its own,
    // which operator/ would take instead of the folder ("/C:/x", "//server/share")
    bool StaysInRootDir(const std::string& sPath)
    {
        if (sPath.find("..") != std::string::npos)
            return false;

        bool bLeadingSlash = !sPath.empty() && sPath.front() == '/';
        return !fs::path(sPath.substr(bLeadingSlash ? 1 : 0)).has_root_path();
    }
}

MiniHTTPServer::MiniHTTPServer(const std::filesystem::path& rootDir, int port) :
    mRootDir(rootDir),
    mPort(port),
    mListenSocket((intptr_t)ZB_INVALID_SOCKET),
    mbRunning(false),
    mbWSAStarted(false),
    mbDiscardUploads(false),
    mbInjectFailures(false),
    mRequestsTotal(0),
    mGetRequests(0),
    mHeadRequests(0),
    mPostRequests(0),
    mRangedGetRequests(0),
    mBytesOut(0),
    mBytesIn(0),
    mConnectionsAccepted(0),
    mCurrentConnections(0),
    mPeakConnections(0)
{
}

MiniHTTPServer::~MiniHTTPServer()
{
    Stop();
}

bool MiniHTTPServer::Start()
{
#ifdef _WIN64
    // Refcounted process-wide; balanced by the WSACleanup in Stop(). curl does its own
    // init/cleanup independently, so this neither depends on nor disturbs it.
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
    {
        zout << L"MiniHTTPServer: WSAStartup failed\n";
        return false;
    }
    mbWSAStarted = true;
#endif

    tSocket listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == ZB_INVALID_SOCKET)
    {
        zout << L"MiniHTTPServer: socket() failed\n";
        CleanupWSA();
        return false;
    }

    int nReuse = 1;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, (const char*)&nReuse, (int)sizeof(nReuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)mPort);

    if (::bind(listenSock, (sockaddr*)&addr, (int)sizeof(addr)) != 0)   // ::bind, because with "using namespace std" std::bind would win overload resolution
    {
        zout << L"MiniHTTPServer: bind() failed on port " << mPort << L"\n";
        ZB_CLOSESOCK(listenSock);
        CleanupWSA();
        return false;
    }

    if (mPort == 0)
    {
        // The caller asked for an ephemeral port: read back what the OS assigned
        sockaddr_in actual{};
        socklen_t nLen = (socklen_t)sizeof(actual);
        if (getsockname(listenSock, (sockaddr*)&actual, &nLen) == 0)
            mPort = ntohs(actual.sin_port);
    }

    if (listen(listenSock, 128) != 0)
    {
        zout << L"MiniHTTPServer: listen() failed\n";
        ZB_CLOSESOCK(listenSock);
        CleanupWSA();
        return false;
    }

    mListenSocket = (intptr_t)listenSock;
    mbRunning = true;
    mAcceptThread = std::thread(&MiniHTTPServer::AcceptLoop, this);

    zout << L"MiniHTTPServer: serving " << mRootDir.wstring() << L" on port " << mPort << L"\n";
    return true;
}

void MiniHTTPServer::Stop()
{
    if (!mbRunning)
        return;

    mbRunning = false;

    tSocket sock = ToSocket(mListenSocket);
    if (sock != ZB_INVALID_SOCKET)
    {
        ZB_CLOSESOCK(sock);
        mListenSocket = (intptr_t)ZB_INVALID_SOCKET;
    }

    if (mAcceptThread.joinable())
        mAcceptThread.join();

    CleanupWSA();
}

void MiniHTTPServer::CleanupWSA()
{
#ifdef _WIN64
    if (mbWSAStarted)
    {
        WSACleanup();
        mbWSAStarted = false;
    }
#endif
}

void MiniHTTPServer::AcceptLoop()
{
    tSocket listenSock = ToSocket(mListenSocket);

    while (mbRunning)
    {
        sockaddr_in clientAddr{};
        socklen_t nLen = (socklen_t)sizeof(clientAddr);
        tSocket client = accept(listenSock, (sockaddr*)&clientAddr, &nLen);
        if (client == ZB_INVALID_SOCKET)
        {
            if (!mbRunning)
                break;      // Stop() closed the listening socket: expected
            continue;
        }

        int nOne = 1;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, (const char*)&nOne, (int)sizeof(nOne));

        int nNow = ++mCurrentConnections;
        int nPeak = mPeakConnections.load();
        while (nNow > nPeak && !mPeakConnections.compare_exchange_weak(nPeak, nNow)) {}

        std::thread(&MiniHTTPServer::HandleConnection, this, (intptr_t)client).detach();
    }
}

void MiniHTTPServer::HandleConnection(intptr_t clientSocket)
{
    tSocket sock = ToSocket(clientSocket);

    // Idle timeout so a client that vanishes mid-keep-alive doesn't pin this thread forever. 30s
    // comfortably outlives any single request this server serves.
#ifdef _WIN64
    DWORD nTimeoutMs = 30000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&nTimeoutMs, (int)sizeof(nTimeoutMs));
#else
    timeval tv{ 30, 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, (socklen_t)sizeof(tv));
#endif

    // A connection counts toward mConnectionsAccepted the first time it carries real traffic, not when it
    // is accepted. One opened only to read /__stats is not part of what the benchmark caused, and counting
    // it would make the /__stats body grow between a HEAD and the follow-up GET.
    bool bCountedThisConnection = false;

    for (;;)
    {
        ParsedRequest req;
        if (!ReadRequest(clientSocket, req))
            break;

        // The bookkeeping endpoints are not counted and add nothing to mBytesOut. Counting them would
        // pollute the measurement and change the length of the /__stats response between a HEAD and the
        // follow-up GET.
        if (req.path == "/__stats")
        {
            ServeStats(clientSocket, req);
            continue;
        }
        else if (req.path == "/__reset")
        {
            ServeReset(clientSocket, req);
            continue;
        }
        else if (req.path == "/__fail_on" || req.path == "/__fail_off")
        {
            mbInjectFailures = (req.path == "/__fail_on");
            SendBookkeepingBody(clientSocket, req, mbInjectFailures ? "{\"failing\":true}" : "{\"failing\":false}");
            continue;
        }

        if (mbInjectFailures)
        {
            const int kInjectedFailureDelayMs = 300;
            std::this_thread::sleep_for(std::chrono::milliseconds(kInjectedFailureDelayMs));

            static const char sBody[] = "injected failure";
            SendResponse(clientSocket, 503, "Service Unavailable", "", (const uint8_t*)sBody, (int64_t)strlen(sBody), req.method == "HEAD", false);
            continue;
        }

        if (!bCountedThisConnection)
        {
            mConnectionsAccepted++;
            bCountedThisConnection = true;
        }

        if (req.method == "POST" || req.method == "PUT")
        {
            mRequestsTotal++;
            ServeUpload(clientSocket, req);
        }
        else
        {
            mRequestsTotal++;
            ServeFile(clientSocket, req);
        }

        // This server never sends "Connection: close", so keep reading the next request on the same socket
    }

    ZB_CLOSESOCK(sock);
    --mCurrentConnections;
}

bool MiniHTTPServer::ReadRequest(intptr_t sock, ParsedRequest& out)
{
    tSocket s = ToSocket(sock);

    std::string sBuffer;
    size_t nHeaderEnd = 0;
    if (!RecvUntilHeadersEnd(s, sBuffer, nHeaderEnd))
        return false;

    std::string sHeaderBlock = sBuffer.substr(0, nHeaderEnd);
    std::istringstream headerStream(sHeaderBlock);

    std::string sRequestLine;
    if (!std::getline(headerStream, sRequestLine))
        return false;
    if (!sRequestLine.empty() && sRequestLine.back() == '\r')
        sRequestLine.pop_back();

    std::istringstream requestLineStream(sRequestLine);
    std::string sPathAndQuery, sHttpVersion;
    if (!(requestLineStream >> out.method >> sPathAndQuery >> sHttpVersion))
        return false;

    size_t nQuery = sPathAndQuery.find('?');
    std::string sPath = (nQuery == std::string::npos) ? sPathAndQuery : sPathAndQuery.substr(0, nQuery);
    out.path = UrlDecode(sPath);

    std::string sLine;
    while (std::getline(headerStream, sLine))
    {
        if (!sLine.empty() && sLine.back() == '\r')
            sLine.pop_back();
        if (sLine.empty())
            continue;

        size_t nColon = sLine.find(':');
        if (nColon == std::string::npos)
            continue;

        std::string sKey = ToLower(Trim(sLine.substr(0, nColon)));
        std::string sValue = Trim(sLine.substr(nColon + 1));
        out.headers[sKey] = sValue;
    }

    auto itRange = out.headers.find("range");
    if (itRange != out.headers.end())
    {
        // Only the form this server's own client (ZFileHTTP) sends: "bytes=START-END".
        // "bytes=START-" (open-ended) is also accepted; the suffix form "bytes=-N" is not.
        const std::string& sRange = itRange->second;
        size_t nEq = sRange.find('=');
        size_t nDash = sRange.find('-');
        if (nEq != std::string::npos && nDash != std::string::npos && nDash > nEq)
        {
            try
            {
                std::string sStart = sRange.substr(nEq + 1, nDash - nEq - 1);
                std::string sEnd = sRange.substr(nDash + 1);
                out.bHadRangeHeader = true;
                out.rangeStart = sStart.empty() ? 0 : std::stoll(sStart);
                out.rangeEnd = sEnd.empty() ? -1 : std::stoll(sEnd);
            }
            catch (...)
            {
                out.bHadRangeHeader = false;
            }
        }
    }

    // Request body, for uploads. GET/HEAD carry no Content-Length and skip all of this.
    int64_t nContentLength = 0;
    auto itLength = out.headers.find("content-length");
    if (itLength != out.headers.end())
    {
        try { nContentLength = std::stoll(itLength->second); }
        catch (...) { return false; }
    }

    const int64_t kMaxUploadBytes = 256 * 1024 * 1024;
    if (nContentLength < 0 || nContentLength > kMaxUploadBytes)
        return false;

    if (nContentLength > 0)
    {
        // libcurl adds "Expect: 100-continue" to a larger POST and then waits for the interim response
        // before sending the body. If a server ignores it, curl gives up and sends anyway, but only after a
        // one second timeout per upload, which would swamp the measurement. Answer it immediately.
        auto itExpect = out.headers.find("expect");
        if (itExpect != out.headers.end() && ToLower(itExpect->second).find("100-continue") != std::string::npos)
        {
            static const char sContinue[] = "HTTP/1.1 100 Continue\r\n\r\n";
            send(s, sContinue, (int)(sizeof(sContinue) - 1), 0);
        }

        out.body.resize((size_t)nContentLength);

        // The header read may already have pulled body bytes into sBuffer; take those first and go back to
        // the socket for the rest
        size_t nBodyStart = nHeaderEnd + 4;     // past the "\r\n\r\n"
        size_t nHave = 0;
        if (nBodyStart < sBuffer.size())
        {
            nHave = std::min(sBuffer.size() - nBodyStart, (size_t)nContentLength);
            memcpy(out.body.data(), sBuffer.data() + nBodyStart, nHave);
        }

        while (nHave < (size_t)nContentLength)
        {
            int nWant = (int)std::min<size_t>((size_t)nContentLength - nHave, 256 * 1024);
            int nGot = recv(s, (char*)out.body.data() + nHave, nWant, 0);
            if (nGot <= 0)
                return false;       // client vanished mid-body
            nHave += (size_t)nGot;
        }
    }

    return true;
}

void MiniHTTPServer::SendResponse(intptr_t sock, int code, const char* statusText, const std::string& extraHeaders,
                                   const uint8_t* pBody, int64_t nBodyLen, bool bIsHead, bool bCountBytes)
{
    tSocket s = ToSocket(sock);

    std::ostringstream headerStream;
    headerStream << "HTTP/1.1 " << code << " " << statusText << "\r\n"
                 << "Content-Length: " << nBodyLen << "\r\n"
                 << "Connection: keep-alive\r\n"
                 << "Accept-Ranges: bytes\r\n"
                 << extraHeaders
                 << "\r\n";

    std::string sHeader = headerStream.str();
    send(s, sHeader.data(), (int)sHeader.size(), 0);

    if (!bIsHead && pBody && nBodyLen > 0)
    {
        int64_t nSent = 0;
        while (nSent < nBodyLen)
        {
            int nChunk = (int)std::min<int64_t>(nBodyLen - nSent, 256 * 1024);
            int nResult = send(s, (const char*)pBody + nSent, nChunk, 0);
            if (nResult <= 0)
                return;
            nSent += nResult;
        }
    }

    if (bCountBytes)
        mBytesOut += (uint64_t)(bIsHead ? 0 : nBodyLen);
}

void MiniHTTPServer::ServeFile(intptr_t sock, const ParsedRequest& req)
{
    bool bIsHead = (req.method == "HEAD");
    if (!bIsHead && req.method != "GET")
    {
        SendResponse(sock, 405, "Method Not Allowed", "", nullptr, 0, false);
        return;
    }

    if (!StaysInRootDir(req.path))
    {
        SendResponse(sock, 400, "Bad Request", "", nullptr, 0, bIsHead);
        return;
    }

    std::string sRelative = req.path;
    if (!sRelative.empty() && sRelative.front() == '/')
        sRelative.erase(0, 1);

    fs::path filePath = mRootDir / fs::path(sRelative);   // served filenames are always plain ASCII (see genfiles), so no wide/UTF-8 conversion is needed

    std::error_code ec;
    if (!fs::is_regular_file(filePath, ec) || ec)
    {
        Serve404(sock, req);
        return;
    }

    int64_t nFileSize = (int64_t)fs::file_size(filePath, ec);
    if (ec)
    {
        Serve404(sock, req);
        return;
    }

    if (bIsHead)
        mHeadRequests++;
    else
        mGetRequests++;

    int64_t nStart = 0, nEnd = nFileSize - 1;
    bool bPartial = false;
    if (req.bHadRangeHeader)
    {
        nStart = req.rangeStart;
        nEnd = (req.rangeEnd < 0) ? (nFileSize - 1) : req.rangeEnd;
        if (nStart < 0 || nStart >= nFileSize || nEnd < nStart)
        {
            std::ostringstream extra;
            extra << "Content-Range: bytes */" << nFileSize << "\r\n";
            SendResponse(sock, 416, "Range Not Satisfiable", extra.str(), nullptr, 0, bIsHead);
            return;
        }
        if (nEnd > nFileSize - 1)
            nEnd = nFileSize - 1;
        bPartial = true;
        mRangedGetRequests++;
    }

    int64_t nBodyLen = nEnd - nStart + 1;

    std::vector<uint8_t> buffer;
    if (!bIsHead)
    {
        buffer.resize((size_t)nBodyLen);
        std::ifstream file(filePath, std::ios::binary);
        if (!file)
        {
            Serve404(sock, req);
            return;
        }
        file.seekg(nStart, std::ios::beg);
        file.read((char*)buffer.data(), nBodyLen);
    }

    if (bPartial)
    {
        std::ostringstream extra;
        extra << "Content-Range: bytes " << nStart << "-" << nEnd << "/" << nFileSize << "\r\n";
        SendResponse(sock, 206, "Partial Content", extra.str(), buffer.data(), nBodyLen, bIsHead);
    }
    else
    {
        SendResponse(sock, 200, "OK", "", buffer.data(), nBodyLen, bIsHead);
    }
}

void MiniHTTPServer::ServeUpload(intptr_t sock, const ParsedRequest& req)
{
    mPostRequests++;
    mBytesIn += (uint64_t)req.body.size();

    if (!StaysInRootDir(req.path))
    {
        SendResponse(sock, 400, "Bad Request", "", nullptr, 0, false);
        return;
    }

    if (!mbDiscardUploads.load())
    {
        std::string sRelative = req.path;
        if (!sRelative.empty() && sRelative.front() == '/')
            sRelative.erase(0, 1);

        if (sRelative.empty())
        {
            SendResponse(sock, 400, "Bad Request", "", nullptr, 0, false);
            return;
        }

        fs::path filePath = mRootDir / fs::path(sRelative);   // filenames are always plain ASCII (see genfiles)

        std::error_code ec;
        fs::create_directories(filePath.parent_path(), ec);

        std::ofstream file(filePath, std::ios::binary | std::ios::trunc);
        if (!file)
        {
            SendResponse(sock, 500, "Internal Server Error", "", nullptr, 0, false);
            return;
        }

        if (!req.body.empty())
            file.write((const char*)req.body.data(), (std::streamsize)req.body.size());

        if (!file)
        {
            SendResponse(sock, 500, "Internal Server Error", "", nullptr, 0, false);
            return;
        }
    }

    static const char sBody[] = "{\"ok\":true}";
    SendResponse(sock, 200, "OK", "Content-Type: application/json\r\n", (const uint8_t*)sBody, (int64_t)strlen(sBody), false);
}

void MiniHTTPServer::Serve404(intptr_t sock, const ParsedRequest& req)
{
    static const char sBody[] = "not found";
    SendResponse(sock, 404, "Not Found", "", (const uint8_t*)sBody, (int64_t)strlen(sBody), req.method == "HEAD");
}

void MiniHTTPServer::SendBookkeepingBody(intptr_t sock, const ParsedRequest& req, const std::string& sBody)
{
    bool bIsHead = (req.method == "HEAD");
    int64_t nTotal = (int64_t)sBody.size();

    if (!req.bHadRangeHeader)
    {
        SendResponse(sock, 200, "OK", "Content-Type: application/json\r\n", (const uint8_t*)sBody.data(), nTotal, bIsHead, false);
        return;
    }

    int64_t nStart = req.rangeStart;
    int64_t nEnd = (req.rangeEnd < 0) ? (nTotal - 1) : req.rangeEnd;

    if (nStart < 0 || nStart >= nTotal || nEnd < nStart)
    {
        std::ostringstream extra;
        extra << "Content-Range: bytes */" << nTotal << "\r\n";
        SendResponse(sock, 416, "Range Not Satisfiable", extra.str(), nullptr, 0, bIsHead, false);
        return;
    }

    if (nEnd > nTotal - 1)
        nEnd = nTotal - 1;

    std::ostringstream extra;
    extra << "Content-Type: application/json\r\n"
          << "Content-Range: bytes " << nStart << "-" << nEnd << "/" << nTotal << "\r\n";

    SendResponse(sock, 206, "Partial Content", extra.str(), (const uint8_t*)sBody.data() + nStart, nEnd - nStart + 1, bIsHead, false);
}

void MiniHTTPServer::ServeStats(intptr_t sock, const ParsedRequest& req)
{
    // Padded to a fixed width with trailing spaces (which JSON ignores) so that Content-Length is the same
    // no matter what the counters currently read. A client that HEADs for the size and then GETs the body
    // would otherwise race its own measurement: a gauge ticking over from 9 to 10 between the two requests
    // changes the body length, and the GET overruns the buffer the HEAD sized.
    const size_t kStatsResponseSize = 384;

    std::string sJSON = StatsJSON();
    if (sJSON.size() < kStatsResponseSize)
        sJSON.append(kStatsResponseSize - sJSON.size(), ' ');

    SendBookkeepingBody(sock, req, sJSON);
}

void MiniHTTPServer::ServeReset(intptr_t sock, const ParsedRequest& req)
{
    ResetStats();
    SendBookkeepingBody(sock, req, "{\"reset\":true}");
}

std::string MiniHTTPServer::StatsJSON() const
{
    std::ostringstream ss;
    ss << "{"
       << "\"requests_total\":" << mRequestsTotal.load() << ","
       << "\"get_requests\":" << mGetRequests.load() << ","
       << "\"head_requests\":" << mHeadRequests.load() << ","
       << "\"post_requests\":" << mPostRequests.load() << ","
       << "\"ranged_get_requests\":" << mRangedGetRequests.load() << ","
       << "\"bytes_out\":" << mBytesOut.load() << ","
       << "\"bytes_in\":" << mBytesIn.load() << ","
       << "\"connections_accepted\":" << mConnectionsAccepted.load() << ","
       << "\"connections_current\":" << mCurrentConnections.load() << ","
       << "\"connections_peak\":" << mPeakConnections.load()
       << "}";
    return ss.str();
}

void MiniHTTPServer::ResetStats()
{
    mRequestsTotal = 0;
    mGetRequests = 0;
    mHeadRequests = 0;
    mPostRequests = 0;
    mRangedGetRequests = 0;
    mBytesOut = 0;
    mBytesIn = 0;

    // Zeroed per phase so each bench run reports the connections it caused. Connections already established
    // stay open and serve the next phase without being re-accepted, so a pooled second phase can
    // legitimately report fewer accepts than the pool is wide.
    mConnectionsAccepted = 0;
    mPeakConnections = mCurrentConnections.load();   // connections in flight right now are the floor for the next run's peak
}
