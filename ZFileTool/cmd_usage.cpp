// usage: size of a drive or folder.

#include <chrono>
#include <string>
#include <thread>
#include "Commands.h"
#include "zhelpers/FileHelpers.h"
#include "zhelpers/FormatHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/Table.h"
#include "zhelpers/ZFileIndexer.h"

using namespace std;
using namespace CLP;

namespace
{
    std::wstring    gsPath;
    bool            gbForceFolderScan = false;
    int64_t         gnIndexThreads    = 0;        // 0 -> FileIndex::defaultThreadCount()
    bool            gbIncludeSystem   = false;    // include OS/system paths (/proc, $Recycle.Bin, ...)


    int Usage()
    {
        int64_t start = GetUSSinceEpoch();

        FH::FileIndex::Options opts;
        opts.async = true;
        opts.forceFilesystem = gbForceFolderScan;
        opts.threads = static_cast<unsigned>(gnIndexThreads);
        opts.skipSystemPaths = !gbIncludeSystem;

        FH::FileIndex index(gsPath, opts);

        FH::FileIndex::Progress p;
        zout << "\n";
        do
        {
            p = index.progress();
            OUT_ALL("Indexing Files: " << SH::with_commas(p.files) << " / " << SH::with_commas(p.totalFiles) << "         Folders: " << SH::with_commas(p.folders) << " " << SH::with_commas(p.totalFolders) << "         Size: " << SH::FormatFriendlyBytes(p.bytes) << "        \r" << std::flush);
            if (!p.complete)
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
        } while (!p.complete);
        OUT_ALL("                                                                                                                                                                  \n");

        p = index.progress();
        const wchar_t* backendUsed = FH::FileIndex::backendName(index.backend());

        int64_t end = GetUSSinceEpoch();

        Style folderStyle(Style::Param.col(), Style::LEFT, Style::NO_WRAP);
        Style bytesStyle(Style::Default.col(), Style::RIGHT, Style::NO_WRAP);
        Style totalStyle(Style::Param.col(), Style::RIGHT, Style::NO_WRAP);

        Table results;
        results.tableTitle = Style::Title.col() + L" " + gsPath + L" ";
        results.SetBorderStyle(L"", Style::Border);
        results.AddSeparator({ L" Path ", L" Files ", L" Size ", L" Size " });

        for (const auto& iterator : index.iterate(gsPath))
        {
            if (iterator.is_directory())
            {
                FH::FileIndex::Aggregate a;
                if (index.aggregate(iterator.path(), a))
                {
                    results.AddRow(Cell(iterator.path(), folderStyle),
                        Cell(SH::with_commas(a.fileCount), bytesStyle),
                        Cell(SH::with_commas(a.totalBytes), bytesStyle),
                        Cell(SH::FormatFriendlyBytes(a.totalBytes, 0, false), bytesStyle));
                }
            }
        }

        results.AddSeparator({ Cell(L" Folders "), "", "", "" });

        results.AddRow({ Cell(SH::with_commas(p.totalFolders), totalStyle), Cell(SH::with_commas(p.totalFiles), totalStyle), Cell(SH::with_commas(p.totalBytes), totalStyle), Cell(SH::FormatFriendlyBytes(p.totalBytes, 0, false), totalStyle) });

        if (LOG::gnDebugLevel > 1)
        {
            results.AddSeparator();
            results.AddRow(Style(Style::Border.col(), Style::LEFT), { L"Backend", backendUsed });
            results.AddRow(Style(Style::Border.col(), Style::LEFT), { L"Time taken", SH::FormatFriendlyElapsedTime(end - start, 4) + L"s" });
        }

        zout << results.ToString();

        return 0;
    }


    ZFT::Registrar gUsage({ L"usage", L"Reports the size of a drive or folder, broken down by folder.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"usage", ParamDesc(L"PATH",           &gsPath,            CLP::kPositional | CLP::kRequired | CLP::kExistingPath, L"Drive or folder to report."));
            parser.RegisterParam(L"usage", ParamDesc(L"scan_folders",   &gbForceFolderScan, CLP::kNamed, L"Walk the folder tree instead of parsing the whole drive's MFT. Faster for a small subtree of a large drive."));
            parser.RegisterParam(L"usage", ParamDesc(L"index_threads",  &gnIndexThreads,    CLP::kNamed | CLP::kNumber, L"Indexing threads. 0 uses ~90% of the cores, leaving one for this reporting loop.", 0, 256));
            parser.RegisterParam(L"usage", ParamDesc(L"include_system", &gbIncludeSystem,   CLP::kNamed, L"Include OS/system paths that are skipped by default (Linux /proc, /sys, /dev, /run; Windows $Recycle.Bin, System Volume Information, pagefile.sys, ...)."));

            parser.AddLongDescription(L"usage", L"Lists every folder under PATH with its file count and size. On NTFS the drive's MFT is\n"
                                     L"parsed; -scan_folders walks the tree instead. --debug:2 adds the backend used and the time taken.");
        },
        []() -> int
        {
            return Usage();
        } });
}
