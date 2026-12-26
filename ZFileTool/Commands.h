#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "zhelpers/CLI_Parser.h"

namespace ZFT
{
    // One Command is one CLI_Parser mode. Each cmd_*.cpp declares its commands at static init time through
    // a Registrar, and main.cpp walks the registry.
    struct Command
    {
        std::wstring                            name;
        std::wstring                            description;
        std::optional<std::wstring>             alias;
        bool                                    expert;         // hidden from help unless --expert is passed
        std::function<void(CLP::CLI_Parser&)>   registerParams;
        std::function<int()>                    run;
    };

    typedef std::vector<Command> tCommandList;

    // Order doesn't matter: CLI_Parser keys modes by name
    tCommandList& Registry();

    struct Registrar
    {
        Registrar(Command command);
    };
}
