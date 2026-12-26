#include "SpeedTest.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include "curl/curl.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/RandHelpers.h"
#include "zhelpers/StringHelpers.h"

using Clock = std::chrono::steady_clock;

namespace ZNT
{
    std::atomic<bool> gbCancel{ false };

    namespace
    {
        const auto      kWarmup         = std::chrono::milliseconds(1500);
        const auto      kSampleInterval = std::chrono::milliseconds(250);
        const int64_t   kProgressWidth  = 30;
        const long      kProbeTimeoutS  = 5;
        const int64_t   kProbeSamples   = 3;
        const int64_t   kUploadBytes    = 25000000; // per POST; Cloudflare accepts this size in one request

        struct Stats
        {
            double min      = 0.0;
            double median   = 0.0;
            double average  = 0.0;
            double max      = 0.0;
        };

        struct LatencyResult
        {
            std::vector<double> samplesMS;      // in measurement order
            Stats               stats;
            double              jitterMS = 0.0; // mean absolute difference between consecutive samples
        };

        struct TransferResult
        {
            int64_t             bytes       = 0;    // moved during the timed window only
            double              elapsedS    = 0.0;
            double              mbps        = 0.0;
            double              mibPerSec   = 0.0;
            bool                bCapped     = false;
            std::vector<double> windowMbps;         // one per sample interval
            Stats               windowStats;
        };

        struct ProbeResult
        {
            TestServer  server;
            double      rttMS = 0.0;                // best of kProbeSamples round trips
            std::string sError;                     // empty if the probe succeeded
        };

        double Seconds(Clock::duration d)
        {
            return std::chrono::duration<double>(d).count();
        }

        double ToMbps(int64_t nBytes, double seconds)
        {
            return seconds > 0.0 ? static_cast<double>(nBytes) * 8.0 / seconds / 1000000.0 : 0.0;
        }

        std::string Fmt(double value, int decimals = 1)
        {
            char buf[64];
            snprintf(buf, sizeof(buf), "%.*f", decimals, value);
            return buf;
        }

        std::string ToLower(std::string s)
        {
            for (char& c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        // Options shared by every handle.
        void SetCommonOptions(CURL* curl, const std::string& url)
        {
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "ZNetTool");
            curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "identity");   // count wire bytes, not decompressed ones
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_2TLS));
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
            curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
            curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 512L * 1024L);
#ifdef _WIN64
            curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);   // Windows certificate store
#endif
        }

        // curl's own text for an HTTP failure is "HTTP response code said error". Spell out the status, and
        // Retry-After when the server sent it.
        std::string DescribeError(CURL* curl, CURLcode rc)
        {
            long nStatus = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &nStatus);
            if (rc != CURLE_HTTP_RETURNED_ERROR || nStatus < 400)
                return curl_easy_strerror(rc);

            std::string s = "HTTP " + std::to_string(nStatus);
            if (nStatus == 429)
                s += " Too Many Requests - the server is rate-limiting this address";
            else if (nStatus == 403)
                s += " Forbidden";
            else if (nStatus == 404)
                s += " Not Found";

            curl_off_t nRetryS = 0;
            curl_easy_getinfo(curl, CURLINFO_RETRY_AFTER, &nRetryS);
            if (nRetryS > 0)
                s += ", retry after " + std::to_string(nRetryS) + " s";
            return s;
        }

        Stats CalculateStatistics(std::vector<double> values)
        {
            Stats s;
            if (values.empty())
                return s;

            std::sort(values.begin(), values.end());
            size_t n = values.size();
            s.min = values.front();
            s.max = values.back();
            s.median = (n % 2) ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2.0;

            double sum = 0.0;
            for (double v : values)
                sum += v;
            s.average = sum / static_cast<double>(n);
            return s;
        }


        //////////////////////////////////////////////////////////////////////////
        // Latency

        // Captures Cloudflare's "colo" response header (the serving data center). Compared
        // case-sensitively: Cloudflare sends it lowercase.
        size_t HeaderCallback(char* pData, size_t size, size_t nmemb, void* pUser)
        {
            size_t nBytes = size * nmemb;
            std::string sLine(pData, nBytes);
            if (sLine.rfind("colo:", 0) == 0)
            {
                size_t nFirst = sLine.find_first_not_of(" \t", 5);
                size_t nLast = sLine.find_last_not_of(" \t\r\n");
                if (nFirst != std::string::npos && nLast >= nFirst)
                    *static_cast<std::string*>(pUser) = sLine.substr(nFirst, nLast - nFirst + 1);
            }
            return nBytes;
        }

        // A HEAD request timed from the moment it is ready to send until the first response byte:
        // one HTTP round trip plus server time. DNS, TCP and TLS setup come before "ready to send",
        // so they are excluded even on a new connection.
        double TimeRequestMS(CURL* curl)
        {
            CURLcode rc = curl_easy_perform(curl);
            if (rc != CURLE_OK)
                throw std::runtime_error(DescribeError(curl, rc));

            curl_off_t nPreUS = 0;
            curl_off_t nFirstByteUS = 0;
            curl_easy_getinfo(curl, CURLINFO_PRETRANSFER_TIME_T, &nPreUS);
            curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME_T, &nFirstByteUS);
            return static_cast<double>(nFirstByteUS - nPreUS) / 1000.0;
        }

        LatencyResult MeasureLatency(const std::string& url, int64_t nSamples, std::string& sColo)
        {
            LatencyResult result;

            CURL* curl = curl_easy_init();
            if (!curl)
                throw std::runtime_error("curl_easy_init failed");

            SetCommonOptions(curl, url);
            curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
            curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCallback);
            curl_easy_setopt(curl, CURLOPT_HEADERDATA, &sColo);

            try
            {
                TimeRequestMS(curl);    // first request on a fresh connection; not counted
                for (int64_t i = 0; i < nSamples && !gbCancel; i++)
                    result.samplesMS.push_back(TimeRequestMS(curl));
            }
            catch (...)
            {
                curl_easy_cleanup(curl);
                throw;
            }
            curl_easy_cleanup(curl);

            result.stats = CalculateStatistics(result.samplesMS);
            if (result.samplesMS.size() > 1)
            {
                double sum = 0.0;
                for (size_t i = 1; i < result.samplesMS.size(); i++)
                    sum += std::fabs(result.samplesMS[i] - result.samplesMS[i - 1]);
                result.jitterMS = sum / static_cast<double>(result.samplesMS.size() - 1);
            }
            return result;
        }


        //////////////////////////////////////////////////////////////////////////
        // Server selection

        // A few HEADs per server, every server at once. The first request on a connection can pay HTTP/2
        // setup or a cold cache at the far end, so the best of the samples is the one that reflects the
        // distance. A server that is down, or already rate-limiting this address, fails here and is never
        // picked. Sorted reachable first, nearest first.
        std::vector<ProbeResult> ProbeServers()
        {
            std::vector<ProbeResult> results;
            for (const TestServer& server : kServers)
                results.push_back({ server, 0.0, {} });

            std::vector<std::thread> threads;
            for (ProbeResult& probe : results)
            {
                threads.emplace_back([&probe]()
                {
                    CURL* curl = curl_easy_init();
                    if (!curl)
                    {
                        probe.sError = "curl_easy_init failed";
                        return;
                    }
                    SetCommonOptions(curl, probe.server.url);
                    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
                    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kProbeTimeoutS);
                    try
                    {
                        // The first sample is always taken, so a cancel mid-probe still leaves a time
                        for (int64_t i = 0; i < kProbeSamples; i++)
                        {
                            double ms = TimeRequestMS(curl);
                            if (i == 0 || ms < probe.rttMS)
                                probe.rttMS = ms;
                            if (gbCancel)
                                break;
                        }
                    }
                    catch (const std::exception& e)
                    {
                        probe.sError = e.what();
                    }
                    curl_easy_cleanup(curl);
                });
            }
            for (std::thread& t : threads)
                t.join();

            std::stable_sort(results.begin(), results.end(), [](const ProbeResult& a, const ProbeResult& b)
            {
                if (a.sError.empty() != b.sError.empty())
                    return a.sError.empty();
                return a.rttMS < b.rttMS;
            });
            return results;
        }

        // How many of the leading (sorted) probes answered within twice the best round trip, or
        // within 10 ms of it for very close servers.
        size_t CountNearby(const std::vector<ProbeResult>& probes)
        {
            if (probes.empty() || !probes[0].sError.empty())
                return 0;
            double limitMS = std::max(probes[0].rttMS * 2.0, probes[0].rttMS + 10.0);
            size_t n = 0;
            while (n < probes.size() && probes[n].sError.empty() && probes[n].rttMS <= limitMS)
                n++;
            return n;
        }

        // The servers to try, in order. An explicit -url or -server gives exactly one. Otherwise the
        // nearby ones in random rotation, then the rest of the reachable ones nearest first.
        std::vector<TestServer> PickServers(const SpeedTestConfig& config)
        {
            std::vector<TestServer> servers;
            if (!config.url.empty())
            {
                servers.push_back({ "custom", config.url.c_str(), config.url.c_str() });
                return servers;
            }

            if (!config.server.empty())
            {
                std::string sName = ToLower(config.server);
                for (const TestServer& server : kServers)
                {
                    if (sName == server.name)
                        servers.push_back(server);
                }
                if (servers.empty())
                    throw std::runtime_error("unknown server '" + config.server + "'; 'ZNetTool servers' lists them");
                return servers;
            }

            std::vector<ProbeResult> probes = ProbeServers();
            size_t nNearby = CountNearby(probes);
            if (nNearby == 0)
                throw std::runtime_error("no test server answered: " + (probes.empty() ? std::string() : probes[0].sError));

            size_t nStart = static_cast<size_t>(RAND_I64(0, static_cast<int64_t>(nNearby) - 1));
            for (size_t i = 0; i < nNearby; i++)
                servers.push_back(probes[(nStart + i) % nNearby].server);
            for (size_t i = nNearby; i < probes.size() && probes[i].sError.empty(); i++)
                servers.push_back(probes[i].server);

            if (!config.bJson)
                zout << "Picked from " << nNearby << " nearby of " << std::size(kServers) << " servers ('ZNetTool servers' lists them)\n";
            return servers;
        }


        //////////////////////////////////////////////////////////////////////////
        // Download and upload

        struct TransferShared
        {
            std::atomic<int64_t>    nBytes{ 0 };
            std::atomic<int64_t>    nActiveWorkers{ 0 };
            std::atomic<bool>       bStop{ false };
            int64_t                 nCapBytes = 0;      // 0 = no cap
            std::mutex              errorMutex;
            std::string             sLastError;
        };

        // Adds to the shared count and trips the stop flag at the data cap, so every connection
        // winds down within a chunk of it.
        void CountBytes(TransferShared& shared, int64_t nBytes)
        {
            int64_t nTotal = shared.nBytes.fetch_add(nBytes, std::memory_order_relaxed) + nBytes;
            if (shared.nCapBytes > 0 && nTotal >= shared.nCapBytes)
                shared.bStop = true;
        }

        // Download: counts and discards; nothing received is kept.
        size_t DiscardCallback(char*, size_t size, size_t nmemb, void* pUser)
        {
            CountBytes(*static_cast<TransferShared*>(pUser), static_cast<int64_t>(size * nmemb));
            return size * nmemb;
        }

        // Upload: the (empty) response body is not part of the measurement.
        size_t IgnoreCallback(char*, size_t size, size_t nmemb, void*)
        {
            return size * nmemb;
        }

        struct UploadState
        {
            TransferShared* pShared = nullptr;
            int64_t         nSent   = 0;            // bytes of the current request handed to curl
        };

        // Fills curl's send buffer with zeros, up to kUploadBytes per request. The content does not matter:
        // it travels inside TLS, which nothing on the path can compress. Bytes are counted as curl takes
        // them; see the README.
        size_t UploadReadCallback(char* pBuffer, size_t size, size_t nitems, void* pUser)
        {
            UploadState* pState = static_cast<UploadState*>(pUser);
            int64_t nBytes = std::min(static_cast<int64_t>(size * nitems), kUploadBytes - pState->nSent);
            std::fill_n(pBuffer, static_cast<size_t>(nBytes), '\0');
            pState->nSent += nBytes;
            CountBytes(*pState->pShared, nBytes);
            return static_cast<size_t>(nBytes);
        }

        // curl rewinds when it has to resend a request, e.g. on a reused connection the server had
        // already closed. The body is all zeros, so only the position needs resetting.
        int UploadSeekCallback(void* pUser, curl_off_t offset, int origin)
        {
            if (origin != SEEK_SET)
                return CURL_SEEKFUNC_CANTSEEK;
            static_cast<UploadState*>(pUser)->nSent = offset;
            return CURL_SEEKFUNC_OK;
        }

        // Called by curl as data moves and at least once a second; non-zero aborts the transfer.
        int StopCallback(void* pUser, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
        {
            return static_cast<TransferShared*>(pUser)->bStop ? 1 : 0;
        }

        // Repeats the request on one easy handle until told to stop. The handle keeps its connection
        // open between requests, so only the first request pays for connection setup. A download
        // GETs the object; an upload POSTs kUploadBytes.
        void RunTransferWorker(const std::string& url, bool bUpload, TransferShared& shared)
        {
            CURL* curl = curl_easy_init();
            if (curl)
            {
                UploadState upload{ &shared, 0 };
                curl_slist* pHeaders = nullptr;

                SetCommonOptions(curl, url);
                if (bUpload)
                {
                    // Without "Expect:", curl sends Expect: 100-continue on a large POST and waits up to a
                    // second for the go-ahead before every request.
                    pHeaders = curl_slist_append(pHeaders, "Expect:");
                    pHeaders = curl_slist_append(pHeaders, "Content-Type: application/octet-stream");
                    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, pHeaders);
                    curl_easy_setopt(curl, CURLOPT_POST, 1L);
                    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(kUploadBytes));
                    curl_easy_setopt(curl, CURLOPT_READFUNCTION, UploadReadCallback);
                    curl_easy_setopt(curl, CURLOPT_READDATA, &upload);
                    curl_easy_setopt(curl, CURLOPT_SEEKFUNCTION, UploadSeekCallback);
                    curl_easy_setopt(curl, CURLOPT_SEEKDATA, &upload);
                    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, IgnoreCallback);
                }
                else
                {
                    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, DiscardCallback);
                    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &shared);
                }
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, StopCallback);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &shared);

                while (!shared.bStop)
                {
                    upload.nSent = 0;
                    CURLcode rc = curl_easy_perform(curl);
                    if (rc != CURLE_OK && !shared.bStop)
                    {
                        std::lock_guard<std::mutex> lock(shared.errorMutex);
                        shared.sLastError = DescribeError(curl, rc);
                        break;
                    }
                }
                curl_easy_cleanup(curl);
                curl_slist_free_all(pHeaders);
            }
            shared.nActiveWorkers--;
        }

        void PrintProgress(double elapsedS, double durationS, double mbps)
        {
            int64_t nFilled = std::min(kProgressWidth, static_cast<int64_t>(elapsedS / durationS * static_cast<double>(kProgressWidth)));
            std::string sBar = "[" + std::string(static_cast<size_t>(nFilled), '=') + std::string(static_cast<size_t>(kProgressWidth - nFilled), ' ') + "]";
            zout << sBar << " " << Fmt(elapsedS) << " s  " << Fmt(mbps) << " Mbps    \r" << std::flush;
        }

        TransferResult MeasureTransfer(const SpeedTestConfig& config, const std::string& url, bool bUpload)
        {
            TransferResult result;
            TransferShared shared;
            shared.nActiveWorkers = config.connections;
            shared.nCapBytes = config.maxMB * 1000000;

            std::vector<std::thread> workers;
            for (int64_t i = 0; i < config.connections; i++)
                workers.emplace_back(RunTransferWorker, std::cref(url), bUpload, std::ref(shared));

            // Warm-up: connection setup and TCP ramp-up happen here and are not measured. Its bytes do
            // count toward the cap.
            Clock::time_point tWarmupEnd = Clock::now() + kWarmup;
            while (Clock::now() < tWarmupEnd && !gbCancel && !shared.bStop && shared.nActiveWorkers > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));

            Clock::time_point tStart = Clock::now();
            int64_t nStartBytes = shared.nBytes;
            Clock::time_point tLast = tStart;
            int64_t nLastBytes = nStartBytes;
            double durationS = static_cast<double>(config.durationS);

            while (!gbCancel && !shared.bStop && shared.nActiveWorkers > 0 && Seconds(tLast - tStart) < durationS)
            {
                std::this_thread::sleep_until(tLast + kSampleInterval);
                Clock::time_point tNow = Clock::now();
                int64_t nNowBytes = shared.nBytes;

                double windowMbps = ToMbps(nNowBytes - nLastBytes, Seconds(tNow - tLast));
                result.windowMbps.push_back(windowMbps);
                tLast = tNow;
                nLastBytes = nNowBytes;

                if (!config.bJson)
                    PrintProgress(Seconds(tLast - tStart), durationS, windowMbps);
            }

            result.bCapped = shared.bStop;      // up to this point only the cap sets it
            shared.bStop = true;
            for (std::thread& t : workers)
                t.join();

            if (!config.bJson)
                zout << "\n";

            result.bytes = nLastBytes - nStartBytes;
            result.elapsedS = Seconds(tLast - tStart);
            result.mbps = ToMbps(result.bytes, result.elapsedS);
            result.mibPerSec = result.elapsedS > 0.0 ? static_cast<double>(result.bytes) / result.elapsedS / 1048576.0 : 0.0;
            result.windowStats = CalculateStatistics(result.windowMbps);

            if (result.bytes == 0 && !gbCancel)
            {
                if (result.bCapped)
                    throw std::runtime_error("data cap reached during warm-up; raise -max_mb");
                throw std::runtime_error(shared.sLastError.empty() ? std::string(bUpload ? "no data sent" : "no data received") : shared.sLastError);
            }
            if (!shared.sLastError.empty())
                zerr << "Warning: a connection failed during the test: " << shared.sLastError << "\n";

            return result;
        }


        //////////////////////////////////////////////////////////////////////////
        // Output

        std::string JsonEscape(const std::string& s)
        {
            std::string sOut;
            for (char c : s)
            {
                if (c == '"' || c == '\\')
                    sOut += '\\';
                sOut += c;
            }
            return sOut;
        }

        void PrintLatency(const LatencyResult& latency)
        {
            const Stats& s = latency.stats;
            zout << "Latency:  " << Fmt(s.median) << " ms   (min " << Fmt(s.min) << " / avg " << Fmt(s.average) << " / max " << Fmt(s.max) << ", " << latency.samplesMS.size() << " samples)\n";
            zout << "Jitter:   " << Fmt(latency.jitterMS) << " ms   (mean abs difference of consecutive samples)\n";
        }

        // pLabel is padded to the width of "Download: ".
        void PrintTransfer(const char* pLabel, const SpeedTestConfig& config, const TransferResult& result)
        {
            zout << pLabel << Fmt(result.mbps) << " Mbps\n";
            zout << "          " << Fmt(result.mibPerSec) << " MiB/s\n";
            zout << "Peak:     " << Fmt(result.windowStats.max) << " Mbps   (median " << Fmt(result.windowStats.median) << ", " << kSampleInterval.count() << " ms windows)\n";
            zout << "Data:     " << SH::FormatFriendlyBytes(result.bytes) << " in " << Fmt(result.elapsedS, 2) << " s over " << config.connections << " connections";
            if (result.bCapped)
                zout << "   (stopped at the " << config.maxMB << " MB cap)";
            zout << "\n";
        }

        struct RunResult
        {
            TestServer      server;
            std::string     sColo;
            LatencyResult   latency;
            TransferResult  download;
            TransferResult  upload;
            bool            bUploaded = false;
        };

        // Ends at the closing brace, with no comma or newline: the caller adds whatever follows.
        void PrintTransferJson(const char* pName, const TransferResult& result)
        {
            zout << "  \"" << pName << "\": {\n";
            zout << "    \"bytes\": " << result.bytes << ",\n";
            zout << "    \"duration_seconds\": " << Fmt(result.elapsedS, 3) << ",\n";
            zout << "    \"capped\": " << (result.bCapped ? "true" : "false") << ",\n";
            zout << "    \"mbps\": " << Fmt(result.mbps, 2) << ",\n";
            zout << "    \"mib_per_sec\": " << Fmt(result.mibPerSec, 2) << ",\n";
            zout << "    \"peak_mbps\": " << Fmt(result.windowStats.max, 2) << ",\n";
            zout << "    \"median_mbps\": " << Fmt(result.windowStats.median, 2) << ",\n";
            zout << "    \"sample_interval_ms\": " << kSampleInterval.count() << "\n";
            zout << "  }";
        }

        void PrintJson(const SpeedTestConfig& config, const RunResult& run)
        {
            const LatencyResult& latency = run.latency;
            zout << "{\n";
            zout << "  \"server\": \"" << JsonEscape(run.server.name) << "\",\n";
            zout << "  \"location\": \"" << JsonEscape(run.server.location) << "\",\n";
            zout << "  \"colo\": \"" << JsonEscape(run.sColo) << "\",\n";
            zout << "  \"url\": \"" << JsonEscape(run.server.url) << "\",\n";
            zout << "  \"connections\": " << config.connections << ",\n";
            zout << "  \"max_mb\": " << config.maxMB << ",\n";
            zout << "  \"cancelled\": " << (gbCancel ? "true" : "false") << ",\n";
            if (!latency.samplesMS.empty())
            {
                const Stats& s = latency.stats;
                zout << "  \"latency_ms\": {\n";
                zout << "    \"samples\": " << latency.samplesMS.size() << ",\n";
                zout << "    \"min\": " << Fmt(s.min, 3) << ",\n";
                zout << "    \"median\": " << Fmt(s.median, 3) << ",\n";
                zout << "    \"average\": " << Fmt(s.average, 3) << ",\n";
                zout << "    \"max\": " << Fmt(s.max, 3) << ",\n";
                zout << "    \"jitter\": " << Fmt(latency.jitterMS, 3) << ",\n";
                zout << "    \"jitter_method\": \"mean_abs_consecutive_difference\"\n";
                zout << "  },\n";
            }
            PrintTransferJson("download", run.download);
            if (run.bUploaded)
            {
                zout << ",\n  \"upload_url\": \"" << JsonEscape(kUploadURL) << "\",\n";
                PrintTransferJson("upload", run.upload);
            }
            zout << "\n}\n";
        }

        // Latency then download against one server. Throws if the server fails before any
        // download data arrives, so the caller can move on to the next one.
        void RunOnServer(const SpeedTestConfig& config, RunResult& run)
        {
            if (!config.bNoLatency)
                run.latency = MeasureLatency(run.server.url, config.latencySamples, run.sColo);

            if (!config.bJson)
            {
                zout << "Server:   " << run.server.name << " - " << run.server.location;
                if (!run.sColo.empty())
                    zout << " (" << run.sColo << ")";
                zout << "\n";
                if (!run.latency.samplesMS.empty())
                    PrintLatency(run.latency);
                zout << "Download test...\n";
            }

            if (!gbCancel)
                run.download = MeasureTransfer(config, run.server.url, false);

            if (!config.bJson)
                PrintTransfer("Download: ", config, run.download);
        }
    }


    int RunSpeedTest(const SpeedTestConfig& config)
    {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        {
            OUT_ERR("curl_global_init failed\n");
            return -1;
        }

        int nResult = -2;
        try
        {
            if (!config.bJson)
                zout << "Internet Speed Test\n";

            std::vector<TestServer> servers = PickServers(config);
            RunResult run;
            bool bDownloaded = false;
            for (size_t i = 0; i < servers.size() && !gbCancel; i++)
            {
                try
                {
                    run = RunResult{};
                    run.server = servers[i];
                    RunOnServer(config, run);
                    bDownloaded = true;
                    nResult = 0;
                    break;
                }
                catch (const std::exception& e)
                {
                    OUT_ERR(servers[i].name << ": " << e.what() << "\n");
                    if (i + 1 < servers.size())
                        zerr << "Trying " << servers[i + 1].name << "...\n";
                }
            }

            // Upload goes to Cloudflare whichever server the download used (see kUploadURL), with no
            // failover
            if (bDownloaded && !config.bDownloadOnly && !gbCancel)
            {
                if (!config.bJson)
                    zout << "Upload test (cloudflare)...\n";
                try
                {
                    run.upload = MeasureTransfer(config, kUploadURL, true);
                    run.bUploaded = true;
                    if (!config.bJson)
                        PrintTransfer("Upload:   ", config, run.upload);
                }
                catch (const std::exception& e)
                {
                    OUT_ERR("upload: " << e.what() << "\n");
                    nResult = -3;
                }
            }

            if (bDownloaded && config.bJson)
                PrintJson(config, run);

            if (gbCancel)
            {
                zerr << "Cancelled\n";
                nResult = 1;
            }
        }
        catch (const std::exception& e)
        {
            OUT_ERR(e.what() << "\n");
        }

        curl_global_cleanup();
        return nResult;
    }

    int ListServers()
    {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        {
            OUT_ERR("curl_global_init failed\n");
            return -1;
        }

        std::vector<ProbeResult> probes = ProbeServers();
        size_t nNearby = CountNearby(probes);

        zout << "   Name             RTT       Location\n";
        for (size_t i = 0; i < probes.size(); i++)
        {
            const ProbeResult& probe = probes[i];
            std::string sRTT = probe.sError.empty() ? Fmt(probe.rttMS) + " ms" : "-";
            char buf[256];
            snprintf(buf, sizeof(buf), "%s  %-15s  %-8s  %s", i < nNearby ? "*" : " ", probe.server.name, sRTT.c_str(), probe.server.location);
            zout << buf;
            if (!probe.sError.empty())
                zout << "   (" << probe.sError << ")";
            zout << "\n";
        }
        zout << "* nearby: the random rotation used when no -server is given\n";

        curl_global_cleanup();
        return 0;
    }
}
