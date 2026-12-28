# zhelpers

The shared C++20 code behind all of the tools here, [ZAppFrame](https://github.com/azvenigo/ZAppFrame) and inPOST. Windows, Linux and macOS.

There is no library to link. Add the ZLibraries root, `external`, `external/json`, `zhelpers` and `zhelpers/file` to the include path, compile the .cpp files you need, and include them as `"zhelpers/StringHelpers.h"`. `CMakeLists_Common.txt` in the root does this for the tools.

- **Command line**: `CLI_Parser` (parameters, commands, help text), `Table` and `FormatHelpers` (aligned, colored output), `LoggingHelpers` (log levels, progress), `CLI_Editor` and `CLI_Win*` (editing the command line, windows drawn in the terminal)
- **Files**: `FileHelpers`, `ZPath`, `ZFileIndexer` (folder and drive sizes), and `file/`: `ZFile`, one interface over local files, memory mapped files, memory and HTTP
- **Data**: `StringHelpers`, `RandHelpers`, `MathHelpers`, `ZColor`, `sha`, `Crc32Fast`, `cdc/` (content defined chunking), `ZTrueType` (font files)
- **App**: `ThreadPool`, `Registry` (settings in a JSON file), `FileLogger`, `ZError`, `OSHelpers` (open or trash a file, show it in its folder), `ZUpdate` and `ZTally` (update check, usage counters)

Each header says at the top what it does. `TestApps/ZHelpersTest` has the checks.
