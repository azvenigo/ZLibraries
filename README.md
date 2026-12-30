# ZLibraries

[![Linux build](https://github.com/azvenigo/ZLibraries/actions/workflows/linux-build.yml/badge.svg)](https://github.com/azvenigo/ZLibraries/actions/workflows/linux-build.yml)

`zhelpers` is my shared C++ code: command line parsing, colored tables, file access, threading, hashing and more. The rest of the repo is the command line tools built on it.

- [zhelpers](zhelpers/README.md): the shared code
- [ZFileTool](ZFileTool/README.md): makes, changes and scans files
- [Reader](Reader/README.md): file viewer for the terminal
- [ZNetTool](ZNetTool/README.md): Internet speed test, and a small HTTP server for testing
- [ZZip](ZZip/README.md): ZIP files, local or on a web server
- [external](external/README.md): code by others
- `TestApps`: small programs that try out `zhelpers`
  - [AnsiStringTest](TestApps/AnsiStringTest/README.md): checks that it builds without `UNICODE`
  - [CLTest](TestApps/CLTest/README.md): command line parser, progress and logging in a real console
  - [ZHelpersTest](TestApps/ZHelpersTest/README.md): checks for the functions
  - [VS_Launcher](TestApps/VS_Launcher/README.md): opens a solution in Visual Studio

## Building

```
git clone --recursive https://github.com/azvenigo/ZLibraries
cd ZLibraries
cmake -S . -B build
cmake --build build --config Release
```

On Windows `cmake_build.bat all -build` does the same. `ZFileTool`, `Reader` and `ZNetTool` also build on Linux, where `ZNetTool` needs the libcurl development package. `ZZip` and `CLTest` build only with Visual Studio.

`ZFileTool`, `Reader` and `ZNetTool` can check a server for a newer build of themselves. That is off unless the server is named when configuring, with `-DZUPDATE_HOST=<host>` or a `ZUPDATE_HOST` environment variable.

To use `zhelpers` in another project, add this repo as a git submodule and see [zhelpers](zhelpers/README.md).

## Stream-only CLI consumers

For targets that only need standard stream output, compile the shared helpers with
`ZCLI_STREAM_ONLY=1`. This selects the lightweight console backend and excludes native terminal
controls. Keep `ENABLE_CLE` and `ENABLE_COMMAND_HISTORY` disabled for that consumer. Pass
arguments with `CLI_Parser::Parse(argc, argv)`. Windows and Linux native consoles remain the default.

For example, in a downstream CMake project:

```cmake
target_compile_definitions(your_target PUBLIC ZCLI_STREAM_ONLY=1)
```

Exception handling follows the compiler's exception capability independently. Define
`Z_NO_EXCEPTIONS` if the target requires the no-exceptions helper macros. On a platform that
supplies a page size without `sysconf`, define `MIO_PAGE_SIZE_OVERRIDE` to its allocation
page size.

To exercise the stream backend with the helper tests, configure
`cmake -S TestApps/ZHelpersTest -B build/test-stream -DZCLI_STREAM_ONLY=ON` and build the result.

## Tools

### ZFileTool
Creates, modifies and scans files. Commands:
* `gen` — generate one or many files, across one or many folders, filled with a chosen `-pattern`: `cycl` (each 32-bit offset equals the 32-bit value stored there), `rand` (incompressible), `value` (a repeated `-fillvalue`), or `compressible` / `variable` (data targeting a rough fixed or varying compression ratio, set with `-factor`). Useful for building test data sets.
* `stitch` — assemble a file from random pieces of other files, or with `-into` splice those pieces into an existing file in place. Handy for generating test corruption/variation.
* `copy` — copy a byte range from a source file into a destination file, either inserting (growing the file) or overwriting in place (`-overwrite`).
* `extract` — pull a byte range out of a file into a new file (optionally hex dumping the result).
* `dump` — print a readable hex/ASCII dump of a byte range to the console.
* `hash` — compute the SHA256 and CRC32 of a file.
* `diff` — compare two paths. Two folders compare by relative name and size; two files compare byte for byte, reporting the first differing offset and a hex window around it from both. With `-cdc` the two files are chunked with a multithreaded FastCDC instead (tunable `-min`/`-ave`/`-max`) and reported as how many bytes they have in common.
* `dupes` — scan a file for blocks of data that appear more than once and report how much space the duplicates occupy.
* `usage` — fast folder/drive size reporting (uses the NTFS MFT fast path where available).

### Reader
A terminal file viewer/pager. Scrolls through and searches text files or piped input, auto-detecting text (UTF-8 / UTF-16 LE / BE) versus binary and switching between a text view and a hex view on the fly. It can page through the other files in the same folder, filter lines by text, and diff two files side by side when given two paths.

### ZNetTool
`speed` measures latency, download and upload against public servers. `serve` runs a small HTTP server, and `bench`, `push`, `probe` and `outage` test the HTTP file access in `zhelpers` against it. See the README in the `ZNetTool` folder.

### ZZip
A tool for creating, exploring, diffing, extracting and updating files from ZIP archives, both local and hosted on remote HTTP/HTTPS servers — without downloading the whole archive first. It is multithreaded, supports ZIP64 and Deflate, and can `update` a local folder against a published archive by transferring only the files that differ (useful for fast application self-updates). Currently builds only under MSVC (Windows). See the README in the `ZZip` folder for full details and usage examples.
