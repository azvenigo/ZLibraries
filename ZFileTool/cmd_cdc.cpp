// dupes: self-search a file for blocks that appear more than once, plus the shared FastCDC
// plumbing the -cdc form of "diff" uses.

#include "CDC.h"

#include <filesystem>
#include <future>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "Commands.h"
#include "zhelpers/FormatHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/Table.h"
#include "zhelpers/file/ZFileMMIO.h"

using namespace std;
using namespace CLP;
namespace fs = std::filesystem;

namespace ZFT
{

void CDCConfig::RegisterParams(CLI_Parser& parser, const std::wstring& sMode)
{
    parser.RegisterParam(sMode, ParamDesc(L"threads", &threads, CLP::kNamed | CLP::kNumber, L"Number of threads. 0 uses all cores.", 0, 256));
    parser.RegisterParam(sMode, ParamDesc(L"min",     &min,     CLP::kNamed | CLP::kNumber, L"Smallest chunk FastCDC will cut.", 16, 256 * 1024 * 1024));
    parser.RegisterParam(sMode, ParamDesc(L"ave",     &ave,     CLP::kNamed | CLP::kNumber, L"Target average chunk size. Smaller finds more matches but hashes more chunks.", 16, 256 * 1024 * 1024)
                                .AddLongDescription(L"Requires -min <= -ave <= -max."));
    parser.RegisterParam(sMode, ParamDesc(L"max",     &max,     CLP::kNamed | CLP::kNumber, L"Largest chunk. A cut is forced here.", 16, 256 * 1024 * 1024));
}

bool CDCConfig::Validate()
{
    if (min > ave || ave > max)
    {
        OUT_ERR("CDC configuration must be min <= ave <= max\n");
        return false;
    }

    if (threads <= 0)
        threads = (int64_t)std::thread::hardware_concurrency();

    return true;
}


tChunkVector CDCFile(const std::wstring& path, const CDCConfig& config, int64_t threads)
{
    ZFile::ZFileMMIO file;
    error_code ec = file.OpenInternal(path, ZFile::kRead);
    if (ec)
    {
        OUT_ERR(L"Failed to open file: " << path << L" reason: " << SH::s2w(ec.message()));
        return {};
    }

    int64_t totalLength = file.GetFileSize();

    fcdc_ctx ctx = fastcdc_init((uint32_t)config.min, (uint32_t)config.ave, (uint32_t)config.max);
    size_t predicted_chunks = (size_t)totalLength / (size_t)config.ave;

    tChunkVector cuts;
    cuts.reserve(predicted_chunks);

    cuts = ParallelCDC(file.GetBuffer(), totalLength, ctx, threads);

    return cuts;
}


int CDCDiff(const std::wstring& pathA, const std::wstring& pathB, const CDCConfig& config)
{
    Table configTable;

    configTable.SetBorderStyle(L"", Style(ANSI_YELLOW));
    configTable.tableTitle = L"Diffing Files";
    configTable.AddSeparator({ Cell(L"file", Style(ANSI_ORANGE)), Cell(L"size", Style(ANSI_ORANGE)) });
    configTable.AddRow(pathA, SH::FormatFriendlyBytes((int64_t)fs::file_size(pathA), 0, true));
    configTable.AddRow(pathB, SH::FormatFriendlyBytes((int64_t)fs::file_size(pathB), 0, true));
    configTable.AddSeparator();
    configTable.AddRow(L"Threads:    " ANSI_YELLOW + SH::FromInt(config.threads));
    configTable.AddRow(L"CDC Config: " ANSI_YELLOW + SH::FromInt(config.min) + L" / " + SH::FromInt(config.ave) + L" / " + SH::FromInt(config.max));

    OUT_VERBOSE(configTable.ToString());

    OUT_VERBOSE("\nScanning files\n");

    int64_t threadsPerJob = std::max<int64_t>(1, config.threads / 2);
    std::future<tChunkVector> vecA = std::async(std::launch::async, [=]() { return CDCFile(pathA, config, threadsPerJob); });
    std::future<tChunkVector> vecB = std::async(std::launch::async, [=]() { return CDCFile(pathB, config, threadsPerJob); });

    const tChunkVector listA = vecA.get();
    const tChunkVector listB = vecB.get();

    int64_t bytesMatch = 0;
    int64_t bytesUniqueA = 0;
    int64_t bytesUniqueB = 0;

    int64_t blocksMatch = 0;
    int64_t blocksUniqueA = 0;
    int64_t blocksUniqueB = 0;

    std::unordered_set<SHA::tSHAPtr, SHA::SHAPtrHash, SHA::SHAPtrEqual> hashesA;
    std::unordered_set<SHA::tSHAPtr, SHA::SHAPtrHash, SHA::SHAPtrEqual> hashesB;
    for (const auto& chunk : listA)
        hashesA.insert(chunk.hash);

    for (const auto& chunk : listB)
        hashesB.insert(chunk.hash);

    for (const auto& chunk : listB)
    {
        if (hashesA.find(chunk.hash) == hashesA.end())
        {
            bytesUniqueB += chunk.length;
            blocksUniqueB++;
        }
        else
        {
            bytesMatch += chunk.length;
            blocksMatch++;
        }
    }

    // also add no match info in the other direction
    for (const auto& chunk : listA)
    {
        if (hashesB.find(chunk.hash) == hashesB.end())
        {
            bytesUniqueA += chunk.length;
            blocksUniqueA++;
        }
    }

    int64_t total = bytesMatch + bytesUniqueA + bytesUniqueB;
    int64_t totalBlocks = blocksMatch + blocksUniqueA + blocksUniqueB;

    Table results;
    results.SetBorderStyle(L"", Style(ANSI_ORANGE));

    results.tableTitle = ANSI_WHITE + wstring(L" Results ");

    results.SetColStyle(3, 1, Style(Style::RIGHT));
    results.SetColStyle(3, 2, Style(Style::RIGHT));

    bool with_bytes = VERBOSE_ON;

    results.AddSeparator({ L" Same " });

    if (VERBOSE_ON)
        results.AddRow(Cell::Label(L"Block Matches", ANSI_GREEN),      Cell::Number(blocksMatch, ANSI_GREEN),                  Cell::Percent(blocksMatch, totalBlocks, ANSI_GREEN));
    results.AddRow(Cell::Label(L"Bytes Matched", ANSI_GREEN),          Cell::Bytes(bytesMatch, with_bytes, ANSI_GREEN),        Cell::Percent(bytesMatch, total, ANSI_GREEN));

    results.AddRow(" ", " ", " ");

    results.AddSeparator({ L" Different " });

    if (VERBOSE_ON)
        results.AddRow(Cell::Label(L"A Blocks Unique", ANSI_ORANGE),   Cell::Number(blocksUniqueA, ANSI_ORANGE),               Cell::Percent(blocksUniqueA, totalBlocks, ANSI_ORANGE));
    results.AddRow(Cell::Label(L"A Bytes Unique", ANSI_ORANGE),        Cell::Bytes(bytesUniqueA, with_bytes, ANSI_ORANGE),     Cell::Percent(bytesUniqueA, total, ANSI_ORANGE));

    results.AddRow(" ", " ", " ");

    if (VERBOSE_ON)
        results.AddRow(Cell::Label(L"B Blocks Unique", ANSI_ORANGE),   Cell::Number(blocksUniqueB, ANSI_ORANGE),               Cell::Percent(blocksUniqueB, totalBlocks, ANSI_ORANGE));
    results.AddRow(Cell::Label(L"B Bytes Unique", ANSI_ORANGE),        Cell::Bytes(bytesUniqueB, with_bytes, ANSI_ORANGE),     Cell::Percent(bytesUniqueB, total, ANSI_ORANGE));

    zout << results.ToString();

    return 0;
}

}


namespace
{
    std::wstring    gsPath;
    ZFT::CDCConfig  gConfig;


    int Dupes()
    {
        if (!gConfig.Validate())
            return -1;

        tChunkVector vec = ZFT::CDCFile(gsPath, gConfig, gConfig.threads);

        struct sCountNBytes
        {
            int64_t count = 0;
            int64_t bytes = 0;
        };

        int64_t totalBytesScanned = 0;
        std::unordered_map<SHA::tSHAPtr, sCountNBytes, SHA::SHAPtrHash, SHA::SHAPtrEqual> hashes;
        for (const auto& chunk : vec)
        {
            hashes[chunk.hash].count++;
            hashes[chunk.hash].bytes += chunk.length;
            totalBytesScanned += chunk.length;
        }

        int64_t uniqueBytes = 0;
        int64_t duplicateBytes = 0;
        for (const auto& countnbytes : hashes)
        {
            int64_t count = countnbytes.second.count;
            if (count == 1)
                uniqueBytes += countnbytes.second.bytes;
            else
                duplicateBytes += countnbytes.second.bytes * (count - 1);    // one of the blocks is unique, the others are duplicates
        }


        Table results;

        results.SetBorderStyle(L"", Style(ANSI_YELLOW));
        results.tableTitle = ANSI_WHITE + wstring(L" Dupe Scan ");
        results.AddSeparator({ Cell(L"file", Style(ANSI_ORANGE)), Cell(L"size", Style(ANSI_ORANGE)) });
        results.AddRow(gsPath, SH::FormatFriendlyBytes((int64_t)fs::file_size(gsPath), 0, true));
        results.AddSeparator();

        if (VERBOSE_ON)
        {
            results.AddRow(L"Threads:    " ANSI_YELLOW + SH::FromInt(gConfig.threads));
            results.AddRow(L"CDC Config: " ANSI_YELLOW + SH::FromInt(gConfig.min) + L" / " + SH::FromInt(gConfig.ave) + L" / " + SH::FromInt(gConfig.max));
            results.AddSeparator();
        }

        results.AddRow("Total Bytes",       Cell::Number(totalBytesScanned, ANSI_WHITE), "");
        results.AddRow("Total Blocks",      Cell::Number(vec.size(), ANSI_WHITE), "");

        results.AddRow("Unique Blocks",     Cell::Number(hashes.size(), ANSI_WHITE), "");
        results.AddRow("Unique Bytes",      Cell::Number(uniqueBytes),                   Cell::Percent(uniqueBytes, totalBytesScanned, ANSI_YELLOW));

        if (duplicateBytes > 0)
        {
            results.AddRow("Duplicate Blocks", Cell::Number(vec.size() - hashes.size()));
            results.AddRow("Duplicate Bytes", Cell::Bytes(duplicateBytes));
        }

        zout << results.ToString();

        return 0;
    }


    ZFT::Registrar gDupes({ L"dupes", L"Searches a file for blocks of data that occur more than once in it.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"dupes", ParamDesc(L"PATH", &gsPath, CLP::kPositional | CLP::kRequired | CLP::kExistingFilePath, L"File to scan for repeated chunks."));
            gConfig.RegisterParams(parser, L"dupes");

            parser.AddLongDescription(L"dupes", L"The file is split into content-defined chunks with FastCDC and each chunk is hashed.\n"
                                    L"Repeats count as duplicate bytes. A quick estimate of how well the file would dedupe.");
        },
        []() -> int
        {
            return Dupes();
        } });
}
