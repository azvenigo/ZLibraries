#pragma once
#include <string>
#include <vector>
#include <cstring>
#include <cstdint>

#ifdef _WIN64
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #pragma comment(lib, "ws2_32.lib")
#else
    #include <unistd.h>
    #include <netdb.h>
    #include <sys/socket.h>
    #include <arpa/inet.h> 
#endif

namespace NH
{
    //////////////////////////////////////////////////////////////////////////////////////////
    // HostnameResolver: this machine's name on the network, for building a URL that another machine can
    // reach.
    //
    // The constructor and destructor own Winsock startup/shutdown on Windows, so the object's lifetime must
    // enclose every call. WSAStartup/WSACleanup are reference counted process-wide: keep a single
    // long-lived instance rather than destroying one while another part of the program is still using
    // sockets.
    class HostnameResolver
    {
    public:
        HostnameResolver()
        {
#ifdef _WIN32
            WSADATA wsaData;
            WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif
        }

        ~HostnameResolver() 
        {
#ifdef _WIN32
            WSACleanup();
#endif
        }

        std::string getHostname();  // short name, e.g. "workstation"
        std::string getFQDN();      // fully qualified, e.g. "workstation.corp.example.com"
        std::string getLocalIP();   // first non-loopback address; ambiguous on multi-homed machines

        // "http://<host>:<port>/<path>" (https when bSecure), preferring the FQDN and falling back to the IP.
        std::string buildURL(int port, const std::string& path = "", bool bSecure = false);
    };

    //////////////////////////////////////////////////////////////////////////////////////////
    // Reachability - answers "can I open a TCP connection to this server right now?", for failing
    // fast with a clear message instead of letting a real request hang on a server that is off.
    //
    // This is a TCP connect, not a ping: it proves something is listening on the port, which is
    // what a caller actually needs, and it needs no raw sockets. Both functions handle Winsock
    // startup themselves.
    //
    // IPv4 addresses are tried first; IPv6 only if none of them answered, with whatever time is
    // left. nTimeoutMS bounds the connect attempts, not the name lookup: getaddrinfo has no
    // timeout, though it is normally answered from cache.
    enum class eReach
    {
        kReachable,     // something accepted the connection
        kRefused,       // the host answered, but nothing listens on the port
        kTimedOut,      // no answer within the timeout: host off, or a firewall dropping it
        kNoRoute,       // network or host unreachable
        kNoAddress,     // the name didn't resolve
        kInvalid,       // bad host, port, URL or timeout
        kFailed,        // any other socket error
    };

    struct Reachability
    {
        eReach      result = eReach::kInvalid;
        int64_t     nRoundTripUS = 0;   // the TCP handshake, when kReachable

        bool        Reachable() const { return result == eReach::kReachable; }
        std::string ToString() const;   // "reachable in 12ms" / "reachable in 350us" / "connection refused" ...
    };

    // In milliseconds, or microseconds when under one: "12ms", "350us".
    std::string FormatRoundTrip(int64_t nUS);

    Reachability CheckReachable(const std::string& sHost, int64_t nPort, int64_t nTimeoutMS);

    // Same, for "scheme://host[:port][/path]". The port defaults from the scheme (http 80, https 443);
    // any other scheme, or a bare "host:port", needs it spelled out. IPv6 literals go in brackets.
    Reachability CheckURLReachable(const std::string& sURL, int64_t nTimeoutMS);

}