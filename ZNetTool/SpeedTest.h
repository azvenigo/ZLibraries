#pragma once

// Internet speed test: HTTP latency and multi-connection download and upload bandwidth against
// public test servers. See README.md for the methodology.

#include <atomic>
#include <cstdint>
#include <string>

namespace ZNT
{
    struct TestServer
    {
        const char* name        = "";
        const char* location    = "";
        const char* url         = "";   // downloaded repeatedly; also the target of latency HEAD requests
    };

    // Public test objects that answer HEAD and GET. With no -server or -url, each run probes these and
    // picks one of the nearest at random, spreading the load.
    inline constexpr TestServer kServers[] =
    {
        { "cachefly",       "CacheFly CDN (anycast)",   "https://cachefly.cachefly.net/100mb.test" },
        // Sized per request, sent with Cache-Control: no-store. Refuses 100 MB or more (403) and
        // rate-limits heavy use per address (429).
        { "cloudflare",     "Cloudflare CDN (anycast)", "https://speed.cloudflare.com/__down?bytes=25000000" },
        { "vultr-sjo",      "Vultr, San Jose CA",       "https://sjo-ca-us-ping.vultr.com/vultr.com.100MB.bin" },
        { "vultr-lax",      "Vultr, Los Angeles CA",    "https://lax-ca-us-ping.vultr.com/vultr.com.100MB.bin" },
        { "linode-fremont", "Linode, Fremont CA",       "https://speedtest.fremont.linode.com/100MB-fremont.bin" },
        { "ovh-ca",         "OVH, Beauharnois QC",      "https://proof.ovh.ca/files/100Mb.dat" },
        { "ovh-fr",         "OVH, Roubaix France",      "https://proof.ovh.net/files/100Mb.dat" },
    };

    // Upload always goes here: the servers above are static file hosts that take no uploads. An
    // undocumented endpoint, used by speed.cloudflare.com. It answers a POST with 200 and an empty body.
    inline constexpr const char* kUploadURL = "https://speed.cloudflare.com/__up";

    struct SpeedTestConfig
    {
        std::string server;                     // a kServers name; empty picks one
        std::string url;                        // overrides server when set
        int64_t     durationS       = 10;
        int64_t     connections     = 8;
        int64_t     latencySamples  = 10;
        int64_t     maxMB           = 500;      // per direction: stop once this much has moved, 0 = no cap
        bool        bNoLatency      = false;
        bool        bDownloadOnly   = false;
        bool        bJson           = false;
    };

    extern std::atomic<bool> gbCancel;          // set from the Ctrl+C handler

    // Runs the whole test and prints the result. Returns the process exit code.
    int RunSpeedTest(const SpeedTestConfig& config);

    // Probes every server in kServers and prints them nearest first.
    int ListServers();
}
