#include "NetHelpers.h"
#include <chrono>
#include <cctype>
#include <algorithm>

#ifdef _WIN32
    #include <mstcpip.h>
#endif

#ifndef _WIN32
    #include <fcntl.h>
    #include <poll.h>
    #include <errno.h>
#endif

using namespace std;

namespace
{
#ifdef _WIN32
    typedef SOCKET tSocket;
    const tSocket kInvalidSocket = INVALID_SOCKET;
    void CloseSocket(tSocket s) { closesocket(s); }
#else
    typedef int tSocket;
    const tSocket kInvalidSocket = -1;
    void CloseSocket(tSocket s) { close(s); }
#endif

    // A connect's error code as a reason.
    NH::eReach FromError(int64_t nError)
    {
#ifdef _WIN32
        switch (nError)
        {
        case WSAECONNREFUSED:   return NH::eReach::kRefused;
        case WSAETIMEDOUT:      return NH::eReach::kTimedOut;
        case WSAENETUNREACH:
        case WSAEHOSTUNREACH:   return NH::eReach::kNoRoute;
        default:                return NH::eReach::kFailed;
        }
#else
        switch (nError)
        {
        case ECONNREFUSED:      return NH::eReach::kRefused;
        case ETIMEDOUT:         return NH::eReach::kTimedOut;
        case ENETUNREACH:
        case EHOSTUNREACH:      return NH::eReach::kNoRoute;
        default:                return NH::eReach::kFailed;
        }
#endif
    }

    // Starts a non-blocking connect to one resolved address and waits up to nTimeoutMS for it to finish.
    NH::eReach ConnectWithin(const addrinfo* pAddr, int64_t nTimeoutMS)
    {
        tSocket s = socket(pAddr->ai_family, pAddr->ai_socktype, pAddr->ai_protocol);
        if (s == kInvalidSocket)
            return NH::eReach::kFailed;

        NH::eReach result = NH::eReach::kFailed;
#ifdef _WIN32
        u_long nNonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nNonBlocking);

        // Windows retries a refused connect for as long as the timeout allows, which makes a port with
        // nothing on it look like a host that is off. With no SYN retransmissions it reports the refusal at
        // once; the one SYN waits the whole timeout for an answer.
        TCP_INITIAL_RTO_PARAMETERS rto;
        rto.Rtt = (USHORT)std::clamp<int64_t>(nTimeoutMS, 1, 65535);
        rto.MaxSynRetransmissions = TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS;
        DWORD nBytes = 0;
        WSAIoctl(s, SIO_TCP_INITIAL_RTO, &rto, sizeof(rto), nullptr, 0, &nBytes, nullptr, nullptr);

        if (connect(s, pAddr->ai_addr, (int)pAddr->ai_addrlen) == 0)
        {
            result = NH::eReach::kReachable;
        }
        else if (WSAGetLastError() == WSAEWOULDBLOCK)
        {
            // Winsock reports a finished connect in the write set and a failed one in the except set
            fd_set writeSet, failSet;
            FD_ZERO(&writeSet);
            FD_ZERO(&failSet);
            FD_SET(s, &writeSet);
            FD_SET(s, &failSet);

            timeval tv;
            tv.tv_sec = (long)(nTimeoutMS / 1000);
            tv.tv_usec = (long)((nTimeoutMS % 1000) * 1000);

            const int nReady = select(0, nullptr, &writeSet, &failSet, &tv);
            if (nReady == 0)
            {
                result = NH::eReach::kTimedOut;
            }
            else if (nReady > 0 && FD_ISSET(s, &writeSet))
            {
                result = NH::eReach::kReachable;
            }
            else if (nReady > 0)
            {
                int nError = 0;
                int nLen = sizeof(nError);
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&nError, &nLen);
                result = FromError(nError);
            }
        }
        else
        {
            result = FromError(WSAGetLastError());
        }
#else
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);

        if (connect(s, pAddr->ai_addr, pAddr->ai_addrlen) == 0)
        {
            result = NH::eReach::kReachable;
        }
        else if (errno == EINPROGRESS)
        {
            // poll rather than select, since select breaks on descriptors past FD_SETSIZE in a busy process
            pollfd pfd;
            pfd.fd = s;
            pfd.events = POLLOUT;
            pfd.revents = 0;

            const int nReady = poll(&pfd, 1, (int)nTimeoutMS);
            if (nReady == 0)
            {
                result = NH::eReach::kTimedOut;
            }
            else if (nReady > 0)
            {
                // Writable only means the connect finished; SO_ERROR says whether it succeeded
                int nError = 0;
                socklen_t nLen = sizeof(nError);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &nError, &nLen) == 0)
                    result = nError == 0 ? NH::eReach::kReachable : FromError(nError);
            }
        }
        else
        {
            result = FromError(errno);
        }
#endif
        CloseSocket(s);
        return result;
    }

    // Pulls host and port out of "scheme://host[:port][/path]" or "host:port".
    bool ParseHostPort(const string& sURL, string& sHost, int64_t& nPort)
    {
        string sScheme;
        string sRest = sURL;
        size_t nSchemeEnd = sURL.find("://");
        if (nSchemeEnd != string::npos)
        {
            sScheme = sURL.substr(0, nSchemeEnd);
            sRest = sURL.substr(nSchemeEnd + 3);
        }

        string sAuthority = sRest.substr(0, sRest.find_first_of("/?#"));
        string sPort;
        if (!sAuthority.empty() && sAuthority[0] == '[')
        {
            // IPv6 literal: its own colons are inside the brackets
            size_t nClose = sAuthority.find(']');
            if (nClose == string::npos)
                return false;
            sHost = sAuthority.substr(1, nClose - 1);
            if (nClose + 1 < sAuthority.size())
            {
                if (sAuthority[nClose + 1] != ':')
                    return false;
                sPort = sAuthority.substr(nClose + 2);
            }
        }
        else
        {
            size_t nColon = sAuthority.find(':');
            sHost = sAuthority.substr(0, nColon);
            if (nColon != string::npos)
                sPort = sAuthority.substr(nColon + 1);
        }

        if (sHost.empty())
            return false;

        if (sPort.empty())
        {
            for (char& c : sScheme)
                c = (char)tolower((unsigned char)c);

            if (sScheme == "https")
                nPort = 443;
            else if (sScheme == "http")
                nPort = 80;
            else
                return false;
            return true;
        }

        if (sPort.size() > 5 || sPort.find_first_not_of("0123456789") != string::npos)
            return false;
        nPort = stoll(sPort);
        return true;
    }
}

namespace NH
{
    string HostnameResolver::getHostname()
    {
        char hostname[256];
        if (gethostname(hostname, sizeof(hostname)) == 0)
        {
            return string(hostname);
        }
        return "";
    }

    string HostnameResolver::getFQDN()
    {
        char hostname[256];
        if (gethostname(hostname, sizeof(hostname)) != 0)
            return "";

        struct addrinfo hints, * info = nullptr;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_CANONNAME;

        int result = getaddrinfo(hostname, nullptr, &hints, &info);
        if (result == 0 && info && info->ai_canonname)
        {
            string fqdn = info->ai_canonname;
            freeaddrinfo(info);
            return fqdn;
        }

        if (info) freeaddrinfo(info);
        return hostname; // Fallback to short hostname
    }

    string HostnameResolver::getLocalIP()
    {
        struct addrinfo hints, * info, * p;
        char hostname[256];

        if (gethostname(hostname, sizeof(hostname)) != 0)
            return "";

        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET; // IPv4
        hints.ai_socktype = SOCK_STREAM;

        int result = getaddrinfo(hostname, nullptr, &hints, &info);
        if (result != 0)
            return "";

        for (p = info; p != nullptr; p = p->ai_next)
        {
            struct sockaddr_in* sockaddr_ipv4 = (struct sockaddr_in*)p->ai_addr;
            char ip_str[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &(sockaddr_ipv4->sin_addr), ip_str, INET_ADDRSTRLEN);

            string ip = ip_str;
            if (ip != "127.0.0.1")  // Skip loopback
            {
                freeaddrinfo(info);
                return ip;
            }
        }

        freeaddrinfo(info);
        return "";
    }

    string HostnameResolver::buildURL(int port, const string& path, bool bSecure)
    {
        // A port is only written out when it differs from the one the scheme already implies
        const int nImpliedPort = bSecure ? 443 : 80;

        string url = (bSecure ? "https://" : "http://") + getFQDN();
        if (port != nImpliedPort)
            url += ":" + std::to_string(port);
        url += path;

        return url;
    }

    string FormatRoundTrip(int64_t nUS)
    {
        if (nUS < 1000)
            return to_string(nUS) + "us";
        return to_string(nUS / 1000) + "ms";
    }

    string Reachability::ToString() const
    {
        switch (result)
        {
        case eReach::kReachable:    return "reachable in " + FormatRoundTrip(nRoundTripUS);
        case eReach::kRefused:      return "connection refused";
        case eReach::kTimedOut:     return "timed out";
        case eReach::kNoRoute:      return "no route to host";
        case eReach::kNoAddress:    return "name not found";
        case eReach::kInvalid:      return "invalid address";
        case eReach::kFailed:       break;
        }
        return "connection failed";
    }

    Reachability CheckReachable(const string& sHost, int64_t nPort, int64_t nTimeoutMS)
    {
        Reachability reach;
        if (sHost.empty() || nPort < 1 || nPort > 65535 || nTimeoutMS < 0)
            return reach;

#ifdef _WIN32
        WSADATA wsaData;
        if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
        {
            reach.result = eReach::kFailed;
            return reach;
        }
#endif

        const auto deadline = chrono::steady_clock::now() + chrono::milliseconds(nTimeoutMS);

        struct addrinfo hints, * info = nullptr;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_NUMERICSERV;

        reach.result = eReach::kNoAddress;
        if (getaddrinfo(sHost.c_str(), to_string(nPort).c_str(), &hints, &info) == 0)
        {
            // IPv4 first, IPv6 only if no IPv4 address answered. The reason reported is the first
            // address's, which says more than a fallback that was given only what time was left.
            bool bTried = false;
            for (int nFamily : { AF_INET, AF_INET6 })
            {
                for (addrinfo* p = info; p != nullptr && !reach.Reachable(); p = p->ai_next)
                {
                    if (p->ai_family != nFamily)
                        continue;

                    const auto attemptStart = chrono::steady_clock::now();
                    const int64_t nRemainingMS = chrono::duration_cast<chrono::milliseconds>(deadline - attemptStart).count();
                    if (nRemainingMS <= 0)
                        break;

                    const eReach result = ConnectWithin(p, nRemainingMS);
                    if (result == eReach::kReachable)
                    {
                        reach.result = result;
                        reach.nRoundTripUS = chrono::duration_cast<chrono::microseconds>(chrono::steady_clock::now() - attemptStart).count();
                    }
                    else if (!bTried)
                    {
                        reach.result = result;
                    }
                    bTried = true;
                }
            }

            // Resolved, but there was no time left to try anything
            if (!bTried)
                reach.result = eReach::kTimedOut;
            freeaddrinfo(info);
        }

#ifdef _WIN32
        WSACleanup();
#endif
        return reach;
    }

    Reachability CheckURLReachable(const string& sURL, int64_t nTimeoutMS)
    {
        string sHost;
        int64_t nPort = 0;
        if (!ParseHostPort(sURL, sHost, nPort))
            return Reachability();

        return CheckReachable(sHost, nPort, nTimeoutMS);
    }

};