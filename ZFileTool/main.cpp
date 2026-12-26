#include <exception>
#include <filesystem>
#include <iostream>
#include "Commands.h"
#include "zhelpers/FormatHelpers.h"
#include "zhelpers/LoggingHelpers.h"

using namespace CLP;

int main(int, char**)
{
    CLI_Parser parser;

    for (ZFT::Command& command : ZFT::Registry())
    {
        parser.RegisterMode(command.name, command.description, command.expert, command.alias);
        command.registerParams(parser);
    }

    parser.SetHelpGroups({
    { L"Create",  { L"gen", L"stitch" } },
    { L"Manage",   { L"copy", L"extract" } },
    { L"Inspect", { L"dump", L"diff", L"hash", L"dupes", L"usage" } },
        });

    parser.RegisterAppDescription(L"Creates, modifies and scans files.");

    try
    {
        Response response = parser.ParseCommandline();
        if (response.state != 0)
            return response.state;

        for (ZFT::Command& command : ZFT::Registry())
        {
            if (parser.IsCurrentMode(command.name))
            {
                int64_t startTime = GetUSSinceEpoch();
                int result = command.run();
                OUT_DEBUG("App Completed in " << (GetUSSinceEpoch() - startTime) / 1000 << "ms\n");
                return result;
            }
        }

        OUT_ERR("Unknown command\n");
    }
    catch (const std::filesystem::filesystem_error& e)
    {
        OUT_ERR(L"Filesystem error: " << e.what() << std::endl);
        return -2;
    }
    catch (const std::exception& e)
    {
        OUT_ERR(L"Error: " << e.what() << std::endl);
        return -2;
    }

    return -1;
}
