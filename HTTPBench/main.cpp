// MIT License
// Copyright 2026 Alex Zvenigorodsky
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

//////////////////////////////////////////////////////////////////////////////////////////////////
// HTTPBench: benchmark and test tool for ZFileHTTP/ZFileHTTPSession.
//
//   HTTPBench serve     -dir:<folder> -port:<n>
//       Runs MiniHTTPServer, a small HTTP/1.1 keep-alive file server, foreground until killed.
//
//   HTTPBench genfiles  -dir:<folder> -count:<n> -minsize:<n> -maxsize:<n> -seed:<n>
//       Writes synthetic files (fixed header + random payload) for a server to serve.
//
//   HTTPBench bench     -server:<url> -count:<n> -threads:<n> -strategy:{split|whole|both}
//       Reads the generated files back through ZFileHTTP/ZFileHTTPSession, timing client-side
//       throughput and printing the server's own /__stats counters.
//
//   HTTPBench push      -server:<url> -count:<n> -threads:<n> -connections:<n>
//       Pushes files up through the ordinary ZFile write path (Open/Write/Close), measuring the
//       connection pool. Watch connections_accepted in the server stats: without pooling it tracks
//       the file count one-for-one, with pooling it stays near -connections regardless of count.
//
//   HTTPBench outage    -server:<file url> -seconds:<n> -threads:<n> -inject
//       Reads one large file slowly in cached pieces; stop and restart the server while it runs,
//       or pass -inject to have the server fail on cue. Then verifies that the same open file
//       reads back correctly once the server is back. -threads shares the file across readers.
//
// Typical loopback run:
//   HTTPBench genfiles -dir:d:\\temp\\httpbench -count:2000 -minsize:4096 -maxsize:65536
//   HTTPBench serve    -dir:d:\\temp\\httpbench -port:80          (leave running in one window)
//   HTTPBench bench    -server:http://127.0.0.1:80/ -count:2000 -strategy:both
//   HTTPBench push     -server:http://127.0.0.1:80/ -count:2000 -connections:16
//////////////////////////////////////////////////////////////////////////////////////////////////

#include <iostream>
#include <string>
#include <filesystem>
#include <thread>
#include <mutex>
#include <map>
#include <atomic>
#include <csignal>
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/file/ZFile.h"
#include "zhelpers/file/ZFileHTTP.h"
#include "zhelpers/FileHelpers.h"
#include "MiniHTTPServer.h"
#include "Bench.h"

using namespace std;
using namespace CLP;
namespace fs = std::filesystem;

namespace
{
    std::wstring gsDir;
    std::wstring gsServer;
    int64_t gnPort = 80;
    int64_t gnCount = 2000;
    int64_t gnMinSize = 4096;
    int64_t gnMaxSize = 65536;
    int64_t gnSeed = 1;
    int64_t gnThreads = (int64_t)std::thread::hardware_concurrency();
    int64_t gnConnections = 16;
    int64_t gnSeconds = 12;
    int64_t gnReaders = 1;              // outage mode's -threads; separate from gnThreads, whose default suits bench
    bool gbInjectFailures = false;
    std::wstring gsStrategy = L"both";
    bool gbDiscardUploads = false;

    volatile std::sig_atomic_t gbStopRequested = 0;
    void OnSigInt(int) { gbStopRequested = 1; }

    // Fetches a small server-side path (e.g. "__stats", "__reset") through ZFileHTTP's whole-file path and
    // returns the raw body. The server excludes these endpoints from its own counters, so fetching them
    // does not perturb the numbers being reported.
    std::string FetchServerPath(const std::string& sBaseURL, const std::string& sPath)
    {
        std::string sBase = sBaseURL;
        if (sBase.empty() || sBase.back() != '/')
            sBase += '/';

        ZFile::tZFilePtr pFile;
        std::error_code ec = ZFile::Open(sBase + sPath, pFile, ZFile::kRead);
        if (ec || !pFile)
            return "";

        std::vector<uint8_t> data;

#ifdef HTTPBENCH_BASELINE
        // A baseline build has no ReadWholeFile (see Bench.cpp): use a sized read off the generic interface
        int64_t nSize = pFile->GetFileSize();
        if (nSize <= 0)
            return "";
        data.resize((size_t)nSize);
        int64_t nRead = 0;
        ec = pFile->Read(0, nSize, data.data(), nRead);
        if (ec)
            return "";
        data.resize((size_t)nRead);
#else
        auto pHTTP = std::dynamic_pointer_cast<ZFile::ZFileHTTP>(pFile);
        if (!pHTTP)
            return "";

        ec = pHTTP->ReadWholeFile(data);
        if (ec)
            return "";
#endif

        return std::string((const char*)data.data(), data.size());   // explicit reinterpret, not an iterator-pair copy: uint8_t->char through std::string's range ctor trips /Wall's C4365
    }

    void PrintResult(const wchar_t* sLabel, const Bench::Result& r)
    {
        zout << L"  " << sLabel << L":\n"
             << L"    files:        " << r.nFiles << L" (" << r.nFailures << L" failed)\n"
             << L"    bytes read:   " << r.nBytesRead << L"\n"
             << L"    elapsed:      " << r.fElapsedSeconds << L"s\n"
             << L"    throughput:   " << r.MiBPerSecond() << L" MiB/s\n"
             << L"    files/sec:    " << r.FilesPerSecond() << L"\n";
    }

    void RunOneStrategy(const std::string& sServer, Bench::Strategy strategy, const wchar_t* sLabel)
    {
        FetchServerPath(sServer, "__reset");

        Bench::Result r = Bench::Run(sServer, gnCount, strategy, gnThreads);

        zout << L"  server-side (from /__stats): " << SH::s2w(FetchServerPath(sServer, "__stats")) << L"\n";
        PrintResult(sLabel, r);
    }

    int ModeServe()
    {
        fs::path dir(gsDir);
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
        {
            zout << L"ERROR: -dir does not exist or is not a directory: " << gsDir << L"\n";
            return -1;
        }

        MiniHTTPServer server(dir, (int)gnPort);
        server.SetDiscardUploads(gbDiscardUploads);
        if (!server.Start())
        {
            zout << L"ERROR: failed to start server on port " << gnPort << L"\n";
            return -1;
        }

        signal(SIGINT, OnSigInt);
        zout << L"Serving. Press Ctrl+C to stop.\n";

        while (!gbStopRequested)
        {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            zout << L"[stats] " << SH::s2w(server.StatsJSON()) << L"\n";
        }

        zout << L"Shutting down...\n";
        server.Stop();
        return 0;
    }

    int ModeGenFiles()
    {
        fs::path dir(gsDir);
        zout << L"Generating " << gnCount << L" files in " << gsDir
             << L" (payload " << gnMinSize << L"-" << gnMaxSize << L" bytes, seed " << gnSeed << L")...\n";

        if (!Bench::GenerateFiles(dir, gnCount, gnMinSize, gnMaxSize, (uint32_t)gnSeed))
        {
            zout << L"ERROR: file generation failed.\n";
            return -1;
        }

        zout << L"Done.\n";
        return 0;
    }

    // Exercises the metadata path (FH::Exists / GetFileSize) against a URL and reports how many requests
    // the server saw doing it. Neither call needs the caller to know it is talking to HTTP, and a missing
    // file answers "false"/-1 rather than silently succeeding.
    int ModeProbe()
    {
        std::string sURL = SH::w2s(gsServer);
        std::string sRoot = sURL.substr(0, sURL.find('/', sURL.find("//") + 2) + 1);

        auto requestsSoFar = [&sRoot]() -> std::string
        {
            std::string sStats = FetchServerPath(sRoot, "__stats");
            size_t n = sStats.find("\"requests_total\":");
            if (n == std::string::npos)
                return "?";
            size_t nEnd = sStats.find(',', n);
            return sStats.substr(n + 17, nEnd - n - 17);
        };

        FetchServerPath(sRoot, "__reset");

        bool bExists = FH::Exists(ZPath(sURL));
        std::string sAfterExists = requestsSoFar();

        ZFile::tZFilePtr pFile;
        std::error_code ec = ZFile::Open(sURL, pFile, ZFile::kRead);
        std::string sAfterOpen = requestsSoFar();

        int64_t nSize = (!ec && pFile) ? pFile->GetFileSize() : -1;
        std::string sAfterSize = requestsSoFar();

        // Whichever step failed first, through the generic interface only
        std::error_code ecFirst = ec ? ec : (pFile ? pFile->LastError() : std::error_code());

        zout << L"Probing " << gsServer << L"\n"
             << L"  FH::Exists()      -> " << (bExists ? L"true" : L"false") << L"   (server requests so far: " << SH::s2w(sAfterExists) << L")\n"
             << L"  ZFile::Open()     -> " << (ec ? L"error: " + SH::s2w(ec.message()) : std::wstring(L"ok")) << L"   (server requests so far: " << SH::s2w(sAfterOpen) << L")\n"
             << L"  GetFileSize()     -> " << nSize << L"   (server requests so far: " << SH::s2w(sAfterSize) << L")\n"
             << L"  error            -> " << (ecFirst ? SH::s2w(ecFirst.category().name()) + L":" + std::to_wstring(ecFirst.value()) + L" " + SH::s2w(ecFirst.message()) : std::wstring(L"none"))
             << L"   host_unreachable: " << (ecFirst == std::errc::host_unreachable ? L"yes" : L"no")
             << L"   not_found: " << (ecFirst == std::errc::no_such_file_or_directory ? L"yes" : L"no") << L"\n";

        return bExists ? 0 : 1;
    }

    // Reads one remote file through a single open ZFile in small, cache-sized pieces, paced over -seconds
    // so the server can be stopped and restarted underneath it. Prints each change between working and
    // failing as it happens. Then re-reads the whole file through the same ZFile with a different,
    // unaligned piece size, landing on and overlapping any cache line that failed during the outage, and
    // compares it byte for byte against a fresh copy fetched in one uncached read.
    //
    // -threads:<n> runs both passes on n threads sharing that one ZFile. In pass 1 the threads are
    // staggered by less than a piece, so they keep arriving at the same cache line together: one fetches it
    // and the rest wait on that fetch. -inject has the server fail slowly (see MiniHTTPServer's /__fail_on)
    // for the middle third of pass 1, so those fetches fail while others are waiting on them. A stopped
    // server refuses instantly and rarely hits that path.
    //
    // Passes only if the open file fully recovered (no read errors, no wrong bytes) and every read that
    // failed during the outage reported the real cause, curl's or the server's.
    int ModeOutage()
    {
        std::string sURL = SH::w2s(gsServer);
        std::string sRoot = sURL.substr(0, sURL.find('/', sURL.find("//") + 2) + 1);
        const int64_t nThreads = gnReaders;

        ZFile::tZFilePtr pFile;
        std::error_code ec = ZFile::Open(sURL, pFile, ZFile::kRead);
        if (ec)
        {
            zout << L"ERROR: open failed: " << SH::s2w(ec.message()) << L"\n";
            return -1;
        }

        const int64_t nSize = pFile->GetFileSize();
        if (nSize <= 0)
        {
            zout << L"ERROR: could not get file size: " << SH::s2w(pFile->LastError().message()) << L"\n";
            return -1;
        }

        auto describe = [](const std::error_code& e) -> std::wstring
        {
            if (!e)
                return L"ok";
            std::wstring s = SH::s2w(e.category().name()) + L":" + std::to_wstring(e.value()) + L" " + SH::s2w(e.message());
            if (e == std::errc::host_unreachable)
                s += L" (host_unreachable)";
            return s;
        };

        std::mutex outputMutex;
        const auto start = std::chrono::steady_clock::now();

        // Pass 1: slow small reads across the outage
        const int64_t kPassOneChunk = 4096;     // under kHTTPCacheLineSize, so every read goes through HTTPCache
        const int64_t kStagger = 520;           // between threads: same cache lines, never the same request
        const int64_t nReadsPerThread = (nSize + kPassOneChunk - 1) / kPassOneChunk;
        const auto delay = std::chrono::microseconds(std::max<int64_t>(1000, gnSeconds * 1000000 / nReadsPerThread));

        zout << L"Pass 1: " << nThreads << L" thread(s), each ~" << nReadsPerThread << L" reads of " << kPassOneChunk << L" bytes over ~" << gnSeconds << L"s from "
             << gsServer << L" (" << nSize << L" bytes)" << (gbInjectFailures ? L", injecting server failures for the middle third" : L"") << L"\n";

        std::map<std::wstring, int64_t> failuresByKind;
        int64_t nPassOneReads = 0;
        const int64_t nFailedLineReadsBefore = gnTotalFailedLineReads.load();

        // Each thread sleeps between its own reads, outside the lock, so they stay roughly in step
        std::vector<std::thread> readers;
        for (int64_t t = 0; t < nThreads; t++)
        {
            readers.emplace_back([&, t]
            {
                std::vector<uint8_t> buf((size_t)kPassOneChunk);
                std::wstring sLastState;

                for (int64_t nOffset = t * kStagger; nOffset < nSize; nOffset += kPassOneChunk)
                {
                    const int64_t nWant = std::min<int64_t>(kPassOneChunk, nSize - nOffset);
                    int64_t nRead = 0;
                    std::error_code ecRead = pFile->Read(nOffset, nWant, buf.data(), nRead);
                    const bool bShortWithoutError = !ecRead && nRead != nWant;

                    std::wstring sState = bShortWithoutError ? L"short read (" + std::to_wstring(nRead) + L" of " + std::to_wstring(nWant) + L") reported as success" : describe(ecRead);
                    {
                        std::lock_guard<std::mutex> lock(outputMutex);
                        nPassOneReads++;
                        if (ecRead || bShortWithoutError)
                            failuresByKind[sState]++;
                        if (sState != sLastState)
                        {
                            double fSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                            zout << L"  [" << fSeconds << L"s] thread " << t << L" offset " << nOffset << L": " << sState << L"\n";
                            sLastState = sState;
                        }
                    }

                    std::this_thread::sleep_for(delay);
                }
            });
        }

        if (gbInjectFailures)
        {
            const auto third = std::chrono::milliseconds(gnSeconds * 1000 / 3);
            std::this_thread::sleep_for(third);
            FetchServerPath(sRoot, "__fail_on");
            { std::lock_guard<std::mutex> lock(outputMutex); zout << L"  [driver] server failing\n"; }
            std::this_thread::sleep_for(third);
            FetchServerPath(sRoot, "__fail_off");
            { std::lock_guard<std::mutex> lock(outputMutex); zout << L"  [driver] server healthy\n"; }
        }

        for (auto& reader : readers)
            reader.join();

        int64_t nPassOneFailed = 0;
        int64_t nUnexplained = 0;
        // The only valid answers during an outage are the transport's (curl) or the server's (http).
        // Anything else (a zfile error, a bare io_error, a short read claiming success) means the read path
        // lost the real cause.
        for (const auto& kind : failuresByKind)
        {
            nPassOneFailed += kind.second;
            if (kind.first.rfind(L"curl:", 0) != 0 && kind.first.rfind(L"http:", 0) != 0)
                nUnexplained += kind.second;
        }

        zout << L"  " << nPassOneFailed << L" of " << nPassOneReads << L" reads failed\n";
        for (const auto& kind : failuresByKind)
            zout << L"    " << kind.second << L" x " << kind.first << L"\n";
        zout << L"  reads that found their cache line's fetch had failed: " << (gnTotalFailedLineReads.load() - nFailedLineReadsBefore) << L"\n";

        // Reference copy: a fresh file, one read larger than a cache line, so nothing from pass 1's
        // cache can leak into it
        ZFile::tZFilePtr pReference;
        std::vector<uint8_t> reference((size_t)nSize);
        int64_t nReferenceRead = 0;
        ec = ZFile::Open(sURL, pReference, ZFile::kRead);
        if (!ec)
            ec = pReference->Read(0, nSize, reference.data(), nReferenceRead);
        if (ec || nReferenceRead != nSize)
        {
            zout << L"ERROR: reference read failed (is the server back up?): " << describe(ec) << L"\n";
            return -1;
        }

        // Pass 2: the same open file, a piece size that never lines up with pass 1's lines, with the pieces
        // dealt round-robin to the threads so neighboring pieces are read concurrently
        const int64_t kPassTwoChunk = 3000;
        const int64_t nPieces = (nSize + kPassTwoChunk - 1) / kPassTwoChunk;
        std::atomic<int64_t> nReadErrors{ 0 };
        std::atomic<int64_t> nWrongBytes{ 0 };
        std::atomic<int64_t> nFirstWrong{ -1 };

        std::vector<std::thread> verifiers;
        for (int64_t t = 0; t < nThreads; t++)
        {
            verifiers.emplace_back([&, t]
            {
                std::vector<uint8_t> buf((size_t)kPassTwoChunk);

                for (int64_t nPiece = t; nPiece < nPieces; nPiece += nThreads)
                {
                    const int64_t nOffset = nPiece * kPassTwoChunk;
                    const int64_t nWant = std::min<int64_t>(kPassTwoChunk, nSize - nOffset);
                    int64_t nRead = 0;
                    std::error_code ecRead = pFile->Read(nOffset, nWant, buf.data(), nRead);
                    if (ecRead || nRead != nWant)
                    {
                        if (nReadErrors++ == 0)
                        {
                            std::lock_guard<std::mutex> lock(outputMutex);
                            zout << L"  first pass 2 read error at offset " << nOffset << L": " << describe(ecRead) << L" (read " << nRead << L" of " << nWant << L")\n";
                        }
                        continue;
                    }

                    for (int64_t i = 0; i < nWant; i++)
                    {
                        if (buf[(size_t)i] != reference[(size_t)(nOffset + i)])
                        {
                            int64_t nExpected = -1;
                            const int64_t nHere = nOffset + i;
                            while ((nExpected < 0 || nHere < nExpected) && !nFirstWrong.compare_exchange_weak(nExpected, nHere)) {}
                            nWrongBytes++;
                        }
                    }
                }
            });
        }

        for (auto& verifier : verifiers)
            verifier.join();

        const bool bPass = nReadErrors == 0 && nWrongBytes == 0 && nUnexplained == 0;

        zout << L"Pass 2: re-read through the same open file in " << kPassTwoChunk << L" byte pieces on " << nThreads << L" thread(s)\n"
             << L"  read errors: " << nReadErrors.load() << L"\n"
             << L"  wrong bytes: " << nWrongBytes.load();
        if (nFirstWrong >= 0)
            zout << L" (first at offset " << nFirstWrong.load() << L")";
        zout << L"\n";
        if (nUnexplained > 0)
            zout << L"  " << nUnexplained << L" pass 1 failures did not carry the real cause (curl or http)\n";
        zout << (bPass ? L"PASS\n" : L"FAIL\n");

        return bPass ? 0 : 1;
    }

    // Applies the requested connection-pool width process-wide. This has to happen before the first HTTP
    // file is opened: sessions are created inside ZFile::Open and take their pool size at construction.
    //
    // A baseline build has no HTTPPoolConfig to set.
    void ApplyPoolConfig()
    {
#ifdef HTTPBENCH_BASELINE
        zout << L"(baseline build: -connections has no effect, uploads do not use the pool)\n";
#else
        ZFile::HTTPPoolConfig config = ZFile::GetHTTPPoolConfig();
        config.nConnectionsPerHost = (int)gnConnections;
        ZFile::SetHTTPPoolConfig(config);
#endif
    }

    // Client-side count of pooled connections opened. Not available in a baseline build.
    void PrintClientPoolStats()
    {
#ifndef HTTPBENCH_BASELINE
        zout << L"  pooled connections opened (client side): "
             << ZFile::ZFileHTTPSessionManager::Instance().GetTotalHandlesCreated() << L"\n";
#endif
        ZFile::ZFileHTTPSessionManager::Instance().PrintSessionStats();
    }

    int ModePush()
    {
        std::string sServer = SH::w2s(gsServer);

        ApplyPoolConfig();

        zout << L"Pushing to " << gsServer << L" (" << gnCount << L" files, " << gnThreads
             << L" client threads, pool " << gnConnections << L" connections/host)\n\n";

        FetchServerPath(sServer, "__reset");

        Bench::Result r = Bench::RunPush(sServer, gnCount, gnMinSize, gnMaxSize, (uint32_t)gnSeed, gnThreads);

        zout << L"  server-side (from /__stats): " << SH::s2w(FetchServerPath(sServer, "__stats")) << L"\n";
        PrintResult(L"push", r);

        // The client's own view of the pool, which should agree with the server's connections_accepted.
        // Disagreement means connections are being opened somewhere other than the pool.
        PrintClientPoolStats();

        return r.nFailures == 0 ? 0 : 1;
    }

    int ModeBench()
    {
        std::string sServer = SH::w2s(gsServer);

        ApplyPoolConfig();

        zout << L"Benchmarking " << gsServer << L" (" << gnCount << L" files, " << gnThreads
             << L" threads, pool " << gnConnections << L" connections/host)\n\n";

        if (gsStrategy == L"split" || gsStrategy == L"both")
        {
            zout << L"[split] GetFileSize() + header Read + payload Read - today's real Chunk.cpp call sequence:\n";
            RunOneStrategy(sServer, Bench::Strategy::Split, L"split");
            zout << L"\n";
        }

        if (gsStrategy == L"whole" || gsStrategy == L"both")
        {
            zout << L"[whole] ReadWholeFile() - one unranged GET per file:\n";
            RunOneStrategy(sServer, Bench::Strategy::Whole, L"whole");
            zout << L"\n";
        }

        return 0;
    }
}

int main(int /*argc*/, char* /*argv*/[])
{
    CLI_Parser parser;
    parser.RegisterAppDescription(L"Bootstrap for testing ZFileHTTP sync-performance fixes: serves and reads back synthetic chunk files over real ZFileHTTP/ZFileHTTPSession code, entirely within ZLibraries.\n"
                                  L"\n"
                                  L"Typical loopback run:\n"
                                  L"  HTTPBench genfiles -dir:d:\\temp\\httpbench -count:2000 -minsize:4096 -maxsize:65536\n"
                                  L"  HTTPBench serve    -dir:d:\\temp\\httpbench -port:80          (leave running in one window)\n"
                                  L"  HTTPBench bench    -server:http://127.0.0.1:80/ -count:2000 -strategy:both\n"
                                  L"  HTTPBench push     -server:http://127.0.0.1:80/ -count:2000 -connections:16");

    parser.RegisterMode(L"serve", L"Runs a small HTTP/1.1 keep-alive file server over a local directory.");
    parser.RegisterParam(L"serve", ParamDesc(L"dir", &gsDir, CLP::kRequired | CLP::kExistingPath, L"Directory to serve."));
    parser.RegisterParam(L"serve", ParamDesc(L"port", &gnPort, CLP::kNamed | CLP::kOptional, L"TCP port to listen on.", 1, 65535));
    parser.RegisterParam(L"serve", ParamDesc(L"discard_uploads", &gbDiscardUploads, CLP::kNamed | CLP::kOptional, L"Count POSTed bodies but don't write them, so upload benchmarks aren't measuring disk write speed."));

    parser.RegisterMode(L"genfiles", L"Generates synthetic chunk-shaped test files (fixed header + random payload).");
    parser.RegisterParam(L"genfiles", ParamDesc(L"dir", &gsDir, CLP::kRequired, L"Output directory (created if missing)."));
    parser.RegisterParam(L"genfiles", ParamDesc(L"count", &gnCount, CLP::kNamed | CLP::kOptional, L"Number of files to generate.", 1, 10000000));
    parser.RegisterParam(L"genfiles", ParamDesc(L"minsize", &gnMinSize, CLP::kNamed | CLP::kOptional, L"Minimum payload size in bytes.", 0, NO_MAX));
    parser.RegisterParam(L"genfiles", ParamDesc(L"maxsize", &gnMaxSize, CLP::kNamed | CLP::kOptional, L"Maximum payload size in bytes.", 0, NO_MAX));
    parser.RegisterParam(L"genfiles", ParamDesc(L"seed", &gnSeed, CLP::kNamed | CLP::kOptional, L"RNG seed, for reproducible file contents.", NO_MIN, NO_MAX));

    parser.RegisterMode(L"probe", L"Reports FH::Exists()/GetFileSize() for one URL, and how many requests answering them cost.");
    parser.RegisterParam(L"probe", ParamDesc(L"server", &gsServer, CLP::kNamed | CLP::kRequired, L"Full URL of the file to probe, e.g. http://127.0.0.1:80/chunk_000000.bin"));

    parser.RegisterMode(L"outage", L"Reads one file slowly through the cache while the server is stopped and restarted, then verifies the same open file reads back correctly.");
    parser.RegisterParam(L"outage", ParamDesc(L"server", &gsServer, CLP::kNamed | CLP::kRequired, L"Full URL of a large file, e.g. http://127.0.0.1:80/chunk_000000.bin"));
    parser.RegisterParam(L"outage", ParamDesc(L"seconds", &gnSeconds, CLP::kNamed | CLP::kOptional, L"How long the first, slow pass should take.", 1, 3600));
    parser.RegisterParam(L"outage", ParamDesc(L"threads", &gnReaders, CLP::kNamed | CLP::kOptional, L"Threads reading the one open file at once.", 1, 256));
    parser.RegisterParam(L"outage", ParamDesc(L"inject", &gbInjectFailures, CLP::kNamed | CLP::kOptional, L"Have the server fail slowly (503 after 300ms) for the middle third of pass 1, instead of stopping it by hand."));

    parser.RegisterMode(L"bench", L"Reads generated files back over HTTP through the real ZFileHTTP code and reports timing.");
    parser.RegisterParam(L"bench", ParamDesc(L"server", &gsServer, CLP::kRequired, L"Base server URL, e.g. http://127.0.0.1:80/"));
    parser.RegisterParam(L"bench", ParamDesc(L"count", &gnCount, CLP::kNamed | CLP::kOptional, L"Number of files to read (must match what genfiles produced).", 1, 10000000));
    parser.RegisterParam(L"bench", ParamDesc(L"threads", &gnThreads, CLP::kNamed | CLP::kOptional, L"Client-side concurrency.", 1, 4096));
    parser.RegisterParam(L"bench", ParamDesc(L"strategy", &gsStrategy, CLP::kNamed | CLP::kOptional, L"Which read strategy(ies) to run.", tWStringSet{ L"split", L"whole", L"both" })
                                .AddLongDescription(L"split: GetFileSize() + header Read + payload Read, the Chunk.cpp call sequence.\n"
                                                    L"whole: one unranged GET per file. both: split then whole."));
    parser.RegisterParam(L"bench", ParamDesc(L"connections", &gnConnections, CLP::kNamed | CLP::kOptional, L"Connection pool width per host.", 1, 4096));

    parser.RegisterMode(L"push", L"Pushes files up through the ZFile write path and reports how many connections it cost.");
    parser.AddLongDescription(L"push", L"Watch connections_accepted in the server stats. Without pooling it tracks the file count;\n"
                                L"with pooling it stays near -connections.");
    parser.RegisterParam(L"push", ParamDesc(L"server", &gsServer, CLP::kRequired, L"Base server URL, e.g. http://127.0.0.1:80/"));
    parser.RegisterParam(L"push", ParamDesc(L"count", &gnCount, CLP::kNamed | CLP::kOptional, L"Number of files to push.", 1, 10000000));
    parser.RegisterParam(L"push", ParamDesc(L"threads", &gnThreads, CLP::kNamed | CLP::kOptional, L"Client-side concurrency.", 1, 4096));
    parser.RegisterParam(L"push", ParamDesc(L"connections", &gnConnections, CLP::kNamed | CLP::kOptional, L"Connection pool width per host.", 1, 4096));
    parser.RegisterParam(L"push", ParamDesc(L"minsize", &gnMinSize, CLP::kNamed | CLP::kOptional, L"Minimum payload size in bytes.", 0, NO_MAX));
    parser.RegisterParam(L"push", ParamDesc(L"maxsize", &gnMaxSize, CLP::kNamed | CLP::kOptional, L"Maximum payload size in bytes.", 0, NO_MAX));
    parser.RegisterParam(L"push", ParamDesc(L"seed", &gnSeed, CLP::kNamed | CLP::kOptional, L"RNG seed for payload contents.", NO_MIN, NO_MAX));

#ifdef ENABLE_HTTP
    parser.RegisterParam(ParamDesc(L"skip_cert_check", &ZFile::gbSkipCertCheck, CLP::kNamed | CLP::kOptional, L"If true, bypasses certificate verification on secure connections."));
#endif

    Response response = parser.ParseCommandline();
    if (response.state < 0)
        return response.state;

    if (parser.GetAppModeW() == L"serve")
        return ModeServe();
    else if (parser.GetAppModeW() == L"genfiles")
        return ModeGenFiles();
    else if (parser.GetAppModeW() == L"bench")
        return ModeBench();
    else if (parser.GetAppModeW() == L"push")
        return ModePush();
    else if (parser.GetAppModeW() == L"probe")
        return ModeProbe();
    else if (parser.GetAppModeW() == L"outage")
        return ModeOutage();

    zout << L"ERROR: no mode specified. Use 'serve', 'genfiles', 'bench', 'push', 'probe' or 'outage'.\n";
    return -1;
}
