#include "Bench.h"
#include "zhelpers/file/ZFile.h"
#include "zhelpers/file/ZFileHTTP.h"
#include "zhelpers/ThreadPool.h"
#include "zhelpers/LoggingHelpers.h"
#include <fstream>
#include <random>
#include <vector>
#include <chrono>
#include <cstdio>

using namespace std;
using namespace ZFile;
namespace fs = std::filesystem;

namespace Bench
{
    std::string FileName(int64_t nIndex)
    {
        char buf[32];
        snprintf(buf, sizeof(buf), "chunk_%06lld.bin", (long long)nIndex);
        return std::string(buf);
    }

    double Result::MiBPerSecond() const
    {
        if (fElapsedSeconds <= 0.0)
            return 0.0;
        return (double)nBytesRead / (1024.0 * 1024.0) / fElapsedSeconds;
    }

    double Result::FilesPerSecond() const
    {
        if (fElapsedSeconds <= 0.0)
            return 0.0;
        return (double)nFiles / fElapsedSeconds;
    }

    bool GenerateFiles(const std::filesystem::path& outDir, int64_t nFileCount, int64_t nMinPayload, int64_t nMaxPayload, uint32_t nSeed)
    {
        std::error_code ec;
        fs::create_directories(outDir, ec);
        if (ec)
        {
            zout << L"GenerateFiles: could not create " << outDir.wstring() << L"\n";
            return false;
        }

        std::uniform_int_distribution<int64_t> sizeDist(nMinPayload, nMaxPayload);

        for (int64_t i = 0; i < nFileCount; ++i)
        {
            std::mt19937 rng(nSeed + (uint32_t)i);   // per-file seed: reproducible independent of generation order

            int64_t nPayloadSize = sizeDist(rng);

            std::vector<uint8_t> buffer((size_t)(kHeaderSize + nPayloadSize));

            // A recognizable, non-random header, so a hex dump makes it obvious where the header ends and
            // the payload begins
            for (int64_t h = 0; h < kHeaderSize; ++h)
                buffer[(size_t)h] = (uint8_t)(0xA0 + (h & 0x0F));

            std::uniform_int_distribution<int> byteDist(0, 255);
            for (int64_t p = 0; p < nPayloadSize; ++p)
                buffer[(size_t)(kHeaderSize + p)] = (uint8_t)byteDist(rng);

            fs::path filePath = outDir / FileName(i);
            std::ofstream file(filePath, std::ios::binary | std::ios::trunc);
            if (!file)
            {
                zout << L"GenerateFiles: could not create " << filePath.wstring() << L"\n";
                return false;
            }
            file.write((const char*)buffer.data(), (std::streamsize)buffer.size());
        }

        return true;
    }

    namespace
    {
        struct PerFileResult
        {
            bool bSuccess = false;
            int64_t nBytesRead = 0;
        };

        // The header-then-payload call sequence: GetFileSize() first (a blocking HEAD, since no read has
        // learned the size yet), then a stream Read for the header and a positional Read for the payload
        PerFileResult ReadSplit(const std::string& url)
        {
            PerFileResult result;

            tZFilePtr pFile;
            std::error_code ec = ZFile::Open(url, pFile, ZFile::kRead);
            if (ec || !pFile)
                return result;

            int64_t nFileSize = pFile->GetFileSize();
            if (nFileSize < kHeaderSize)
                return result;

            int64_t nPayloadSize = nFileSize - kHeaderSize;

            std::vector<uint8_t> header((size_t)kHeaderSize);
            int64_t nRead = 0;
            ec = pFile->Read(header.data(), kHeaderSize, nRead);
            if (ec || nRead != kHeaderSize)
                return result;

            std::vector<uint8_t> payload((size_t)nPayloadSize);
            ec = pFile->Read(kHeaderSize, nPayloadSize, payload.data(), nRead);
            if (ec || nRead != nPayloadSize)
                return result;

            result.bSuccess = true;
            result.nBytesRead = kHeaderSize + nRead;
            return result;
        }

        // ZFileHTTP::ReadWholeFile(): one unranged GET for the whole file, header and payload together.
        //
        // HTTPBENCH_BASELINE builds this tool against a ZFileHTTP that has no ReadWholeFile or pool
        // configuration, for comparison. The whole-file strategy then compiles to a stub that always fails,
        // so only `-strategy:split` is meaningful.
        PerFileResult ReadWhole(const std::string& url)
        {
#ifdef HTTPBENCH_BASELINE
            (void)url;
            return PerFileResult{};
#else
            PerFileResult result;

            tZFilePtr pFile;
            std::error_code ec = ZFile::Open(url, pFile, ZFile::kRead);
            if (ec || !pFile)
                return result;

            auto pHTTP = std::dynamic_pointer_cast<ZFileHTTP>(pFile);
            if (!pHTTP)
                return result;

            std::vector<uint8_t> data;
            ec = pHTTP->ReadWholeFile(data);
            if (ec || (int64_t)data.size() < kHeaderSize)
                return result;

            result.bSuccess = true;
            result.nBytesRead = (int64_t)data.size();
            return result;
#endif
        }
    }

    namespace
    {
        // Builds the same bytes GenerateFiles would have written for this index, so a push run
        // moves an identical payload to what a read run of the same count/seed pulls back.
        std::vector<uint8_t> MakeFileContent(int64_t nIndex, int64_t nMinPayload, int64_t nMaxPayload, uint32_t nSeed)
        {
            std::mt19937 rng(nSeed + (uint32_t)nIndex);
            std::uniform_int_distribution<int64_t> sizeDist(nMinPayload, nMaxPayload);
            int64_t nPayloadSize = sizeDist(rng);

            std::vector<uint8_t> buffer((size_t)(kHeaderSize + nPayloadSize));

            for (int64_t h = 0; h < kHeaderSize; ++h)
                buffer[(size_t)h] = (uint8_t)(0xA0 + (h & 0x0F));

            std::uniform_int_distribution<int> byteDist(0, 255);
            for (int64_t p = 0; p < nPayloadSize; ++p)
                buffer[(size_t)(kHeaderSize + p)] = (uint8_t)byteDist(rng);

            return buffer;
        }

        // One file up, through the ordinary ZFile write path. Close() is where the POST happens.
        PerFileResult PushOne(const std::string& url, const std::vector<uint8_t>& content)
        {
            PerFileResult result;

            tZFilePtr pFile;
            std::error_code ec = ZFile::Open(url, pFile, ZFile::kWrite);
            if (ec || !pFile)
                return result;

            int64_t nWritten = 0;
            ec = pFile->Write(0, (int64_t)content.size(), const_cast<uint8_t*>(content.data()), nWritten);
            if (ec || nWritten != (int64_t)content.size())
                return result;

            ec = pFile->Close();      // the upload itself
            if (ec)
                return result;

            result.bSuccess = true;
            result.nBytesRead = (int64_t)content.size();   // bytes moved; the field is named for the read case
            return result;
        }
    }

    Result RunPush(const std::string& serverBaseURL, int64_t nFileCount, int64_t nMinPayload, int64_t nMaxPayload,
                   uint32_t nSeed, int64_t nThreads)
    {
        Result result;

        std::string sBase = serverBaseURL;
        if (sBase.empty() || sBase.back() != '/')
            sBase += '/';

        // Content is built up front, outside the timed section, which measures only the upload
        std::vector<std::vector<uint8_t>> contents((size_t)nFileCount);
        for (int64_t i = 0; i < nFileCount; ++i)
            contents[(size_t)i] = MakeFileContent(i, nMinPayload, nMaxPayload, nSeed);

        ThreadPool pool((size_t)std::max<int64_t>(1, nThreads));
        std::vector<std::future<PerFileResult>> futures;
        futures.reserve((size_t)nFileCount);

        auto startTime = std::chrono::steady_clock::now();

        for (int64_t i = 0; i < nFileCount; ++i)
        {
            std::string url = sBase + "uploaded_" + FileName(i);
            const std::vector<uint8_t>& content = contents[(size_t)i];
            futures.push_back(pool.enqueue([url, &content]() -> PerFileResult
                {
                    return PushOne(url, content);
                }));
        }

        for (auto& f : futures)
        {
            PerFileResult r = f.get();
            result.nFiles++;
            if (r.bSuccess)
                result.nBytesRead += r.nBytesRead;
            else
                result.nFailures++;
        }

        auto endTime = std::chrono::steady_clock::now();
        result.fElapsedSeconds = std::chrono::duration<double>(endTime - startTime).count();

        return result;
    }

    Result Run(const std::string& serverBaseURL, int64_t nFileCount, Strategy strategy, int64_t nThreads)
    {
        Result result;

        std::string sBase = serverBaseURL;
        if (sBase.empty() || sBase.back() != '/')
            sBase += '/';

        ThreadPool pool((size_t)std::max<int64_t>(1, nThreads));
        std::vector<std::future<PerFileResult>> futures;
        futures.reserve((size_t)nFileCount);

        auto startTime = std::chrono::steady_clock::now();

        for (int64_t i = 0; i < nFileCount; ++i)
        {
            std::string url = sBase + FileName(i);
            futures.push_back(pool.enqueue([url, strategy]() -> PerFileResult
                {
                    return (strategy == Strategy::Split) ? ReadSplit(url) : ReadWhole(url);
                }));
        }

        for (auto& f : futures)
        {
            PerFileResult r = f.get();
            result.nFiles++;
            if (r.bSuccess)
                result.nBytesRead += r.nBytesRead;
            else
                result.nFailures++;
        }

        auto endTime = std::chrono::steady_clock::now();
        result.fElapsedSeconds = std::chrono::duration<double>(endTime - startTime).count();

        return result;
    }
}
