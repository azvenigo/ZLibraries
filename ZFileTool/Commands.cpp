#include "Commands.h"

namespace ZFT
{
    tCommandList& Registry()
    {
        // Function local so the list exists before the first Registrar runs, whatever order the
        // translation units happen to initialize in.
        static tCommandList commands;
        return commands;
    }

    Registrar::Registrar(Command command)
    {
        Registry().push_back(std::move(command));
    }
}
