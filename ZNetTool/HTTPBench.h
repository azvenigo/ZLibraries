#pragma once
#include <optional>
#include "zhelpers/CLI_Parser.h"

// The commands that test ZFileHTTP: serve, genfiles, bench, push, probe and outage (see HTTPBench.cpp).
namespace HTTPBench
{
    void RegisterCommands(CLP::CLI_Parser& parser);

    // Runs the command the parser found and returns its exit code, or nothing if it isn't one of these.
    std::optional<int> RunCommand(CLP::CLI_Parser& parser);
}
