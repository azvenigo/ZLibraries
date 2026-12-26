# ZLibraries

[![Linux build](https://github.com/azvenigo/ZLibraries/actions/workflows/linux-build.yml/badge.svg)](https://github.com/azvenigo/ZLibraries/actions/workflows/linux-build.yml)

My collection of general purpose, cross platform command line tools and the reusable code that backs them.

Most of the shared functionality (command line parsing, styled table output, file helpers, threading, hashing, etc.) lives in `Common` and is used by all of the tools below.

## Building

Run `cmake .` in the root folder to generate the build files (a Visual Studio solution on Windows) for all of the projects.

`ZFileTool` and `Reader` are cross platform and build with any CMake generator (see the Linux build badge above). `ZZip` currently builds only under MSVC.

The repo also contains a few small internal test/validation projects (`AnsiStringTest`, `CLTest`, `VS_Launcher`) used to exercise `Common` code — not general purpose tools in their own right.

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
`cmake -S ZHelpersTest -B build/test-stream -DZCLI_STREAM_ONLY=ON` and build the result.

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

### ZZip
A tool for creating, exploring, diffing, extracting and updating files from ZIP archives, both local and hosted on remote HTTP/HTTPS servers — without downloading the whole archive first. It is multithreaded, supports ZIP64 and Deflate, and can `update` a local folder against a published archive by transferring only the files that differ (useful for fast application self-updates). Currently builds only under MSVC (Windows). See the README in the `ZZip` folder for full details and usage examples.
