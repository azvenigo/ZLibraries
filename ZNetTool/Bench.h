#pragma once

#include <string>
#include <filesystem>
#include <cstdint>

//////////////////////////////////////////////////////////////////////////////////////////////////
// Bench: the client half of the ZFileHTTP benchmark. Generates a directory of synthetic files (fixed-size
// header + payload), and reads them back over HTTP through ZFileHTTP/ZFileHTTPSession under one of two
// strategies:
//
//   Split  GetFileSize() then two Reads (header, then payload): the call sequence of a reader that
//          learns the payload from the header. A HEAD plus ranged GETs per file, in whole cache lines.
//
//   Whole  ZFileHTTP::ReadWholeFile(), one unranged GET per file.
//
// Point both strategies at a MiniHTTPServer serving the directory GenerateFiles wrote to, then compare
// client-side throughput and the server's own /__stats counters (request count, bytes sent) between runs.
// See main.cpp's "bench" mode.
//////////////////////////////////////////////////////////////////////////////////////////////////
namespace Bench
{
    // Every generated/read file has this fixed-size header ahead of its randomly-sized payload
    constexpr int64_t kHeaderSize = 32;

    // Deterministic filename for file index i, shared by GenerateFiles and Run so a bench run doesn't need
    // a directory listing
    std::string FileName(int64_t nIndex);

    // Writes nFileCount files into outDir, each kHeaderSize bytes of header followed by a
    // pseudo-random payload sized uniformly in [nMinPayload, nMaxPayload]. Deterministic for a
    // given nSeed, so a bench run and the files it reads can be regenerated identically.
    bool GenerateFiles(const std::filesystem::path& outDir, int64_t nFileCount, int64_t nMinPayload, int64_t nMaxPayload, uint32_t nSeed);

    enum class Strategy
    {
        Split,
        Whole,
    };

    struct Result
    {
        int64_t nFiles = 0;
        int64_t nFailures = 0;
        int64_t nBytesRead = 0;
        double  fElapsedSeconds = 0;

        double MiBPerSecond() const;
        double FilesPerSecond() const;
    };

    // Reads back nFileCount files (FileName(0)..FileName(nFileCount-1)) from serverBaseURL
    // (e.g. "http://127.0.0.1:80/") using nThreads worker threads, one file per task.
    Result Run(const std::string& serverBaseURL, int64_t nFileCount, Strategy strategy, int64_t nThreads);

    // Pushes nFileCount synthetic files up to serverBaseURL, one per task across nThreads, each through the
    // ordinary ZFile write path: Open(kWrite), Write, Close, where Close performs the POST.
    //
    // This is the connection-pooling benchmark. The number to watch is the server's connections_accepted:
    // with pooling it stays near the pool width no matter how many files are pushed, without it it tracks
    // nFileCount.
    //
    // Payload sizes are drawn the same way GenerateFiles draws them, so a push run and a read run of the
    // same count and seed move the same number of bytes.
    Result RunPush(const std::string& serverBaseURL, int64_t nFileCount, int64_t nMinPayload, int64_t nMaxPayload,
                   uint32_t nSeed, int64_t nThreads);
}
