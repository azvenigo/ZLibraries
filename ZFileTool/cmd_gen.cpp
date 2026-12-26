// gen: creates one or more files in one or more folders, filled with a chosen pattern.

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include "Commands.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/RandHelpers.h"
#include "zhelpers/StringHelpers.h"

using namespace std;
using namespace CLP;
namespace fs = std::filesystem;

namespace
{
    std::wstring    gsPattern       = L"cycl";
    std::wstring    gsFilename      = L"data";
    std::wstring    gsDestPath;
    int64_t         gnFileSize      = 0;
    int64_t         gnFolders       = 1;
    int64_t         gnFilesPerFolder = 1;
    int64_t         gnFillValue     = 0;
    int64_t         gnCompressFactor = 10;
    bool            gbSkipExistingFiles = false;


    // 256k increments
    void CreateCyclFile(fs::path outFilename, int64_t nTotalSize)
    {
        OUT_ALL("Creating Cycl file size:" << nTotalSize << " path:" << outFilename.c_str() << "...\n");
        const int kBufferElements = 64 * 1024;
        vector<uint32_t> bufcycl(kBufferElements);

        std::fstream outFile;
        outFile.open(outFilename.c_str(), ios_base::out | ios::binary);
        if (outFile.fail())
        {
            zout << "Error creating file:" << errno << "\n";
            return;
        }

        for (int64_t i = 0; i < nTotalSize; i += kBufferElements * sizeof(uint32_t))
        {
            for (int64_t j = 0; j < kBufferElements; j++)
            {
                uint32_t nVal = (uint32_t)(i + (j * sizeof(uint32_t)));
                bufcycl[(size_t)j] = nVal;
            }

            int32_t nBytesToWrite = kBufferElements * sizeof(uint32_t);
            if (i + nBytesToWrite > nTotalSize)
                nBytesToWrite = (int32_t)(nTotalSize - i);

            outFile.write((char*)bufcycl.data(), nBytesToWrite);
            PROGRESS(L"generating cycl file", i + nBytesToWrite, nTotalSize, L"bytes");
        }

        OUT_ALL("done\n");
        outFile.close();
    }

    // 1MB increments
    void CreateRandFile(fs::path outFilename, int64_t nTotalSize)
    {
        OUT_ALL("Creating Rand file size:" << nTotalSize << " path:" << outFilename.c_str() << "...\n");
        const size_t kBufferElements = 256 * 1024;
        vector<uint32_t> buf(kBufferElements);

        std::fstream outFile;
        outFile.open(outFilename.c_str(), ios_base::out | ios_base::binary);
        if (outFile.fail())
        {
            zout << "Error creating file:" << errno << "\n";
            return;
        }

        for (int64_t i = 0; i < nTotalSize; i += kBufferElements * sizeof(uint32_t))
        {
            for (size_t j = 0; j < kBufferElements; j++)
                buf[j] = (uint32_t)RAND_U64(0, 0xffffffff);

            int32_t nBytesToWrite = kBufferElements * sizeof(uint32_t);
            if (i + nBytesToWrite > nTotalSize)
                nBytesToWrite = (int32_t)(nTotalSize - i);

            outFile.write((char*)buf.data(), nBytesToWrite);
            PROGRESS(L"generating rand file", i + nBytesToWrite, nTotalSize, L"bytes");
        }

        OUT_ALL("done\n");
        outFile.close();
    }

    void CreateValueFile(fs::path outFilename, int64_t nTotalSize, int64_t nFillValue)
    {
        OUT_ALL(L"Creating Value file size:" << nTotalSize << " path:" << outFilename.c_str() << "...\n");
        const int kBufferElements = 256 * 1024;
        vector<int64_t> buf(kBufferElements, nFillValue);

        std::fstream outFile;
        outFile.open(outFilename.c_str(), ios_base::out | ios_base::binary);
        if (outFile.fail())
        {
            zout << "Error creating file:" << errno << "\n";
            return;
        }

        for (int64_t i = 0; i < nTotalSize; i += kBufferElements * sizeof(int64_t))
        {
            int32_t nBytesToWrite = kBufferElements * sizeof(int64_t);
            if (i + nBytesToWrite > nTotalSize)
                nBytesToWrite = (int32_t)(nTotalSize - i);

            outFile.write((char*)buf.data(), nBytesToWrite);
            PROGRESS(L"generating value file", i + nBytesToWrite, nTotalSize, L"bytes");
        }

        OUT_ALL("done\n");
        outFile.close();
    }

    void CreateCompressibleFile(fs::path outFilename, int64_t nTotalSize, int64_t nCompressFactor)
    {
        OUT_ALL("Creating Compressible file size:" << nTotalSize << "Compress factor:" << nCompressFactor << " path:" << outFilename.c_str() << "...\n");
        const int kBufferElements = 64 * 1024;
        vector<uint32_t> buf(kBufferElements);

        std::fstream outFile;
        outFile.open(outFilename.c_str(), ios_base::out | ios::binary);
        if (outFile.fail())
        {
            zout << "Error creating file:" << errno << "\n";
            return;
        }

        for (int64_t i = 0; i < nTotalSize; i += kBufferElements * sizeof(uint32_t))
        {
            for (size_t j = 0; j < kBufferElements; j++)
            {
                if (j % nCompressFactor == 0)
                    buf[j] = (uint32_t)RAND_U64(0, 0xffffffff);
                else
                    buf[j] = 0;
            }

            int32_t nBytesToWrite = kBufferElements * sizeof(uint32_t);
            if (i + nBytesToWrite > nTotalSize)
                nBytesToWrite = (int32_t)(nTotalSize - i);

            outFile.write((char*)buf.data(), nBytesToWrite);
            PROGRESS(L"generating compressible file", i + nBytesToWrite, nTotalSize, L"bytes");
        }

        OUT_ALL("done\n");
        outFile.close();
    }

    void CreateVariableFile(fs::path outFilename, int64_t nTotalSize, int64_t nCompressFactor)
    {
        OUT_ALL("Creating Variable Compressible file size:" << nTotalSize << "Compress factor:" << nCompressFactor << " path:" << outFilename.c_str() << "...\n");
        const int kBufferElements = 64 * 1024;
        vector<uint32_t> buf(kBufferElements);

        std::fstream outFile;
        outFile.open(outFilename.c_str(), ios_base::out | ios::binary);
        if (outFile.fail())
        {
            zout << "Error creating file:" << errno << "\n";
            return;
        }

        for (int64_t i = 0; i < nTotalSize; i += kBufferElements * sizeof(uint32_t))
        {
            for (size_t j = 0; j < kBufferElements; j++)
            {
                if (RAND_I64(0, 900) < (750 / nCompressFactor))
                    buf[j] = (uint32_t)RAND_U64(0, 0xffffffff);
                else
                    buf[j] = (uint32_t)i;
            }

            int32_t nBytesToWrite = kBufferElements * sizeof(uint32_t);
            if (i + nBytesToWrite > nTotalSize)
                nBytesToWrite = (int32_t)(nTotalSize - i);

            outFile.write((char*)buf.data(), nBytesToWrite);
            PROGRESS(L"generating variable file", i + nBytesToWrite, nTotalSize, L"bytes");
        }

        OUT_ALL("done\n");
        outFile.close();
    }


    int Gen()
    {
        wstring sFilename = gsFilename;
        wstring sExtension(L"bin");
        wstring sDestPath = gsDestPath;

        size_t nLastDot = sFilename.find_last_of('.');
        if (nLastDot != wstring::npos)
        {
            sExtension = sFilename.substr(nLastDot + 1);    // everything after the .
            sFilename = sFilename.substr(0, nLastDot);      // everything before the .
        }

        if (gnFilesPerFolder > 1 || gnFolders > 1)
        {
            if (!sDestPath.empty())
            {
                wchar_t lastChar = sDestPath[sDestPath.length() - 1];
                if (lastChar != L'/' && lastChar != L'\\')
                    sDestPath += L"/";
            }
            else
                sDestPath = L"./";
        }

        for (int64_t folderIdx = 0; folderIdx < gnFolders; folderIdx++)
        {
            wstring sPath;

            if (gnFolders > 1)
                sPath = sDestPath + to_wstring(folderIdx) + L"/";
            else
                sPath = sDestPath;

            if (!sPath.empty())
                filesystem::create_directories(sPath);

            for (int64_t fileIdx = 0; fileIdx < gnFilesPerFolder; fileIdx++)
            {
                wstring sGeneratedFilename;
                if (gnFilesPerFolder > 1)
                    sGeneratedFilename = sPath + sFilename + to_wstring(fileIdx) + L"." + sExtension;
                else
                    sGeneratedFilename = sPath + sFilename + L"." + sExtension;

                if (gbSkipExistingFiles && filesystem::exists(sGeneratedFilename))
                    continue;

                if (SH::Compare(gsPattern, L"rand", false))
                    CreateRandFile(sGeneratedFilename, gnFileSize);
                else if (SH::Compare(gsPattern, L"value", false))
                    CreateValueFile(sGeneratedFilename, gnFileSize, gnFillValue);
                else if (SH::Compare(gsPattern, L"compressible", false))
                    CreateCompressibleFile(sGeneratedFilename, gnFileSize, gnCompressFactor);
                else if (SH::Compare(gsPattern, L"variable", false))
                    CreateVariableFile(sGeneratedFilename, gnFileSize, gnCompressFactor);
                else
                    CreateCyclFile(sGeneratedFilename, gnFileSize);
            }
        }

        return 0;
    }


    ZFT::Registrar gGen({ L"gen", L"Creates one or more files in one or more folders, filled with the chosen pattern.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"gen", ParamDesc(L"FILENAME",     &gsFilename,          CLP::kRequired | CLP::kPath, L"Name of the file to create. Numbered when -files > 1."));
            parser.RegisterParam(L"gen", ParamDesc(L"SIZE",         &gnFileSize,          CLP::kRequired | CLP::kNumber, L"Size of file(s) to create."));

            parser.RegisterParam(L"gen", ParamDesc(L"pattern",      &gsPattern,           CLP::kNamed, L"Data to fill the file with.", { L"cycl", L"rand", L"value", L"compressible", L"variable" }, L"p"));
            parser.RegisterParam(L"gen", ParamDesc(L"fillvalue",    &gnFillValue,         CLP::kNamed | CLP::kNumber, L"-pattern:value - the 64-bit value to repeat."));
            parser.RegisterParam(L"gen", ParamDesc(L"factor",       &gnCompressFactor,    CLP::kNamed | CLP::kNumber, L"-pattern:compressible/variable - rough target compression ratio.", 1));

            parser.RegisterParam(L"gen", ParamDesc(L"dest",         &gsDestPath,          CLP::kNamed | CLP::kPath, L"Folder to create files in. Defaults to the working directory."));
            parser.RegisterParam(L"gen", ParamDesc(L"folders",      &gnFolders,           CLP::kNamed | CLP::kNumber, L"Number of numbered subfolders (0, 1, ...) to create under -dest.", 1));
            parser.RegisterParam(L"gen", ParamDesc(L"files",        &gnFilesPerFolder,    CLP::kNamed | CLP::kNumber, L"Files per folder.", 1));
            parser.RegisterParam(L"gen", ParamDesc(L"skipexisting", &gbSkipExistingFiles, CLP::kNamed, L"Leave files that already exist untouched, whatever their size or content."));

            parser.AddLongDescription(L"gen", L"Patterns:\n"
                                   L"  cycl         - each 32bit offset into the file holds that offset as its value.\n"
                                   L"  rand         - random, uncompressible.\n"
                                   L"  value        - repeats -fillvalue.\n"
                                   L"  compressible - a random value every -factor'th 32bits, zero elsewhere.\n"
                                   L"  variable     - random values at a rate driven by -factor, cyclical elsewhere.\n"
                                   L"\n"
                                   L"With -folders > 1 files go in -dest/0, -dest/1, ... With -files > 1 they're numbered\n"
                                   L"(data0.bin, data1.bin, ...). A FILENAME without an extension gets .bin.");
        },
        []() -> int
        {
            return Gen();
        } });
}
