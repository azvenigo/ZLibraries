#pragma once

#include <cstdint>
#include <string>
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/cdc/fastcdc.h"

// FastCDC chunking shared by the "dupes" command and the -cdc form of "diff".
namespace ZFT
{
    struct CDCConfig
    {
        int64_t min     = 4 * 1024;
        int64_t ave     = 64 * 1024;
        int64_t max     = 1 * 1024 * 1024;
        int64_t threads = 0;            // 0 -> hardware_concurrency

        // Registers -min/-ave/-max/-threads on sMode. Registered per mode rather than globally so
        // they don't show up in the help for commands that don't chunk anything.
        void RegisterParams(CLP::CLI_Parser& parser, const std::wstring& sMode);

        // false (with an error printed) unless min <= ave <= max. Also resolves threads.
        bool Validate();
    };

    tChunkVector CDCFile(const std::wstring& path, const CDCConfig& config, int64_t threads);

    // Chunk level similarity report between two files.
    int CDCDiff(const std::wstring& pathA, const std::wstring& pathB, const CDCConfig& config);
}
