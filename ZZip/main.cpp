// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include <stdio.h>
#include <iostream>
#include <locale>
#include <string>
#include "ZipHeaders.h"
#include "zlibAPI.h"
#include "zhelpers/file/ZFileHTTP.h"
#include <filesystem>
#include "ZipJob.h"
#include "zhelpers/CLI_Parser.h"

using namespace std;

// App Globals for reading command line
ZipJob::eJobType    gCommand        = ZipJob::eJobType::kNone;
wstring             gsPackageURL;	                            // source package URL
wstring             gsBaseFolder;                               // base folder. (default is the folder of ZZip.exe)
wstring             gsPattern(L"*");                              // wildcard pattern to match (example "*base*/*.exe"  matches all directories that have the string "base" in them and in those directories all files that end in .exe)
bool                gbSkipCRC		= false;                    // Whether to bypass CRC checks when doing sync
int64_t            gNumThreads		= std::thread::hardware_concurrency();;	                    // Multithreaded sync/extraction
wstring              gsOutputFormat(L"plain");
eToStringFormat     gOutputFormat	= kTabs;                    // For lists or diff operations, output in various formats


using namespace CLP;

int main(int /*argc*/, char* /*argv[]*/)
{
    CLI_Parser parser;

    parser.RegisterAppDescription(L"Performs various operations on ZIP archives whether local or remote.");

    const wstring sZipFileUsage(L"Local path or http(s) URL of a ZIP archive.");
    const wstring sPatternExample(L"*base*/*.exe matches .exe files in any folder whose name contains \"base\".");

    parser.RegisterMode(L"list", L"Lists the content of a zip file.");
    parser.RegisterParam(L"list", ParamDesc(L"ZIPFILE", &gsPackageURL, CLP::kPositional | CLP::kRequired, sZipFileUsage));
    parser.RegisterParam(L"list", ParamDesc(L"output_format", &gsOutputFormat, CLP::kNamed | CLP::kOptional, L"Report format.", tWStringSet{ L"plain", L"html", L"tabs", L"commas" }));

    parser.RegisterMode(L"create", L"Creates a ZIP archive from a given folder or file.");
    parser.RegisterParam(L"create", ParamDesc(L"ZIPFILE", &gsPackageURL, CLP::kPositional | CLP::kRequired, L"Path of the ZIP archive to create."));
    parser.RegisterParam(L"create", ParamDesc(L"FOLDER", &gsBaseFolder, CLP::kPositional | CLP::kRequired | CLP::kExistingPath, L"Folder whose contents go into the archive."));

    parser.RegisterMode(L"diff", L"Compares the contents of a ZIP archive with a local folder and reports the differences." );
    parser.RegisterParam(L"diff", ParamDesc(L"ZIPFILE", &gsPackageURL, CLP::kPositional | CLP::kRequired, sZipFileUsage));
    parser.RegisterParam(L"diff", ParamDesc(L"FOLDER", &gsBaseFolder, CLP::kPositional | CLP::kRequired | CLP::kExistingPath, L"Base folder to diff against"));

    parser.RegisterMode(L"update", L"Compares the contents of a ZIP archive with a local folder and extracts all files that are new or different.");
    parser.AddLongDescription(L"update", L"Files whose CRC already matches are skipped and everything else is extracted.\n"
                                L"-skipcrc makes it the same as extract.");
    parser.RegisterParam(L"update", ParamDesc(L"ZIPFILE", &gsPackageURL, CLP::kPositional | CLP::kRequired, sZipFileUsage));
    parser.RegisterParam(L"update", ParamDesc(L"FOLDER", &gsBaseFolder, CLP::kPositional | CLP::kRequired | CLP::kExistingPath, L"Base folder to update"));
    parser.RegisterParam(L"update", ParamDesc(L"skipcrc", &gbSkipCRC, CLP::kNamed | CLP::kOptional, L"Skip CRC checks for matching files and overwrite everything when doing an update. (Same behavior as extract.)"));

    parser.RegisterMode(L"extract", L"Extracts files from a ZIP archive.");
    parser.RegisterParam(L"extract", ParamDesc(L"ZIPFILE", &gsPackageURL, CLP::kPositional | CLP::kRequired, sZipFileUsage));
    parser.RegisterParam(L"extract", ParamDesc(L"FOLDER", &gsBaseFolder, CLP::kPositional | CLP::kRequired | CLP::kPath, L"Base folder to extract to"));
    parser.RegisterParam(L"extract", ParamDesc(L"pattern", &gsPattern, CLP::kPositional | CLP::kOptional, L"Wildcard pattern to use when filtering filenames").AddLongDescription(sPatternExample));

    parser.RegisterParam(ParamDesc(L"pattern", &gsPattern, CLP::kNamed | CLP::kOptional, L"Wildcard pattern to use when filtering filenames").AddLongDescription(sPatternExample));

    parser.RegisterParam(ParamDesc(L"threads", &gNumThreads, CLP::kNamed | CLP::kOptional, L"Number of threads to use when updating or extracting. Defaults to number of CPU cores.", 1, 256));
#ifdef ENABLE_HTTP
    parser.RegisterParam(ParamDesc(L"skip_cert_check", &ZFile::gbSkipCertCheck, CLP::kNamed | CLP::kOptional, L"Bypass certificate verification on secure connections. (Careful!)"));
#endif

    Response response = parser.ParseCommandline();
    if (response.state != 0)
        return response.state;


    if (gsPackageURL.find(L"*") != std::string::npos)
    {
        zout << L"ERROR: URL \"" << gsPackageURL << L"\" includes illegal wildcards.\n";
        return -1;
    }

    if (gsBaseFolder.find(L"?") != std::string::npos ||
        gsBaseFolder.find(L"*") != std::string::npos)
    {
        zout << L"ERROR: Folder \"" << gsBaseFolder << L"\" includes illegal wildcards.\n";
        return -1;
    }

    if (gsOutputFormat == L"html")
        gOutputFormat = kHTML;
    else if (gsOutputFormat == L"tabs")
        gOutputFormat = kTabs;
    else if (gsOutputFormat == L"commas")
        gOutputFormat = kCommas;
    else
        gOutputFormat = eToStringFormat::kUnknown;


    if (parser.GetAppModeW() == L"list")
        gCommand = ZipJob::kList;
    else if (parser.GetAppModeW() == L"diff")
        gCommand = ZipJob::kDiff;
    else if (parser.GetAppModeW() == L"create")
        gCommand = ZipJob::kCompress;
    else if (parser.GetAppModeW() == L"update")
    {
        gCommand = ZipJob::kExtract;
        gbSkipCRC = false;
    }
    else if (parser.GetAppModeW() == L"extract")
    {
        gCommand = ZipJob::kExtract;
        gbSkipCRC = true;
    }
    else
    {
        zout << L"ERROR: Unknown operation mode:" << parser.GetAppModeW() << L"\n";
        return -1;
    }



    ZipJob newJob(gCommand);
    newJob.SetBaseFolder(gsBaseFolder);
    newJob.SetURL(gsPackageURL);
    newJob.SetSkipCRC(gbSkipCRC);
    newJob.SetNumThreads((uint32_t) gNumThreads);
    newJob.SetOutputFormat(gOutputFormat);
    newJob.SetPattern(gsPattern);
    newJob.SetVerbose(VERBOSE_ON);

    newJob.Run();
    newJob.Join();  // will output progress to zout until completed

    zout << std::flush;
    wcout << std::flush;

	return 0;

}

