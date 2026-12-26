// stitch: builds a file out of random pieces of other files, or splices those pieces into an existing file

#include <filesystem>
#include <string>
#include <vector>
#include "ByteOps.h"
#include "Commands.h"
#include "zhelpers/FileHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/RandHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/file/ZFile.h"

using namespace std;
using namespace CLP;
using namespace ZFile;
namespace fs = std::filesystem;

namespace
{
    std::wstring    gsSourcePath;
    std::wstring    gsDestPath;
    int64_t         gnFileSize      = 0;
    int64_t         gnCount         = 1;
    int64_t         gnMinPieceSize  = 1;
    int64_t         gnMaxPieceSize  = 2 * 1024 * 1024;
    int64_t         gnAlignPieceSize = 1;
    bool            gbInto          = false;


    // SOURCE may be a single file or a folder to draw from.
    bool CollectSourceFiles(const std::wstring& sSrcPath, tWStringArray& files)
    {
        if (fs::is_regular_file(sSrcPath))
        {
            files.push_back(sSrcPath);
            return true;
        }

        tWStringList fileList;
        int64_t total_bytes = 0;
        if (!FH::ScanFolder(sSrcPath, fileList, total_bytes, true) || fileList.empty())
        {
            OUT_ERR("Failed to scan folder: " << sSrcPath << "\n");
            return false;
        }

        files.assign(fileList.begin(), fileList.end());
        return true;
    }

    const std::wstring& PickFile(const tWStringArray& files)
    {
        return files[(size_t)RAND::getRandI64(0, (int64_t)files.size() - 1)];
    }


    // Creates DEST and fills it to nFileSize bytes with random pieces of the source files.
    int StitchNew(const tWStringArray& files, const std::wstring& sDestPath, int64_t nFileSize)
    {
        tZFilePtr outFile;
        error_code ec = ZFile::Open(sDestPath, outFile, ZFile::kWrite);
        if (ec)
        {
            OUT_ERR("Failed to open dest file: " << sDestPath << " error:" << ec.message() << "\n");
            return -1;
        }

        vector<uint8_t> buf((size_t)gnMaxPieceSize);

        int64_t bytes_copied = 0;
        while (bytes_copied < nFileSize)
        {
            int64_t bytes_to_copy = RAND_ALIGNED(gnMinPieceSize, gnMaxPieceSize, gnAlignPieceSize);

            const wstring& sRandFile = PickFile(files);

            tZFilePtr inFile;
            ec = ZFile::Open(sRandFile, inFile, ZFile::kRead);
            if (ec)
            {
                OUT_ERR("Failed to open src file: " << sRandFile << " error:" << ec.message() << "\n");
                return -1;
            }

            int64_t randOffset = 0;
            if (bytes_to_copy > inFile->GetFileSize())
                bytes_to_copy = inFile->GetFileSize();
            else
                randOffset = RAND_ALIGNED(0, (int64_t)inFile->GetFileSize() - bytes_to_copy, gnAlignPieceSize);

            int64_t bytes_read;
            ec = inFile->Read(randOffset, bytes_to_copy, buf.data(), bytes_read);
            if (ec)
            {
                OUT_ERR("read error: " << ec.message() << "\n");
                return -1;
            }

            int64_t bytes_written;
            ec = outFile->Write(buf.data(), bytes_to_copy, bytes_written);
            if (ec)
            {
                OUT_ERR("write error: " << ec.message() << "\n");
                return -1;
            }

            bytes_copied += bytes_to_copy;
            OUT_VERBOSE("Copied:" << bytes_to_copy << " bytes from " << sRandFile << " offset:" << randOffset << "\n");
        }

        return 0;
    }


    // Overwrites nCount random blocks of an existing DEST with random pieces of the source files.
    int StitchInto(const tWStringArray& files, const std::wstring& sDestPath, int64_t nCount)
    {
        int64_t dst_size = (int64_t)fs::file_size(sDestPath);

        for (int64_t i = 0; i < nCount; i++)
        {
            const wstring& sRandFile = PickFile(files);
            int64_t src_size = (int64_t)fs::file_size(sRandFile);

            int64_t bytes_to_copy = RAND_ALIGNED(gnMinPieceSize, gnMaxPieceSize, gnAlignPieceSize);

            int64_t randInOffset = 0;
            if (bytes_to_copy > src_size)
                bytes_to_copy = src_size;
            else
                randInOffset = RAND_ALIGNED(0, src_size - bytes_to_copy, gnAlignPieceSize);

            if (bytes_to_copy > dst_size)
            {
                OUT_ERR("Piece size " << bytes_to_copy << " is larger than the destination file.\n");
                return -1;
            }

            int64_t randOutOffset = RAND_ALIGNED(0, dst_size - bytes_to_copy, gnAlignPieceSize);

            if (!ZFT::Overwrite(sRandFile, sDestPath, randInOffset, randOutOffset, bytes_to_copy))
                return -1;
        }

        return 0;
    }


    int Stitch()
    {
        if (gbInto)
        {
            if (!fs::is_regular_file(gsDestPath))
            {
                OUT_ERR("-into requires DEST to be an existing file: " << gsDestPath << "\n");
                return -1;
            }
        }
        else if (gnFileSize <= 0)
        {
            OUT_ERR("-size is required when creating a new DEST. (use -into to splice into an existing file instead)\n");
            return -1;
        }

        if (gnMinPieceSize > gnMaxPieceSize)
        {
            OUT_ERR("-min must be <= -max\n");
            return -1;
        }

        tWStringArray files;
        if (!CollectSourceFiles(gsSourcePath, files))
            return -1;

        if (gbInto)
            return StitchInto(files, gsDestPath, gnCount);

        return StitchNew(files, gsDestPath, gnFileSize);
    }


    ZFT::Registrar gStitch({ L"stitch", L"Creates a file out of random pieces of other files, or splices those pieces into an existing one.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"stitch", ParamDesc(L"SOURCE", &gsSourcePath,     CLP::kRequired | CLP::kExistingPath, L"File or folder to randomly draw pieces from."));
            parser.RegisterParam(L"stitch", ParamDesc(L"DEST",   &gsDestPath,       CLP::kRequired | CLP::kPath, L"File to create, or (with -into) the existing file to splice into."));

            parser.RegisterParam(L"stitch", ParamDesc(L"size",   &gnFileSize,       CLP::kNamed | CLP::kNumber, L"Size of the DEST file to create. Required unless -into.", 0));
            parser.RegisterParam(L"stitch", ParamDesc(L"into",   &gbInto,           CLP::kNamed, L"Overwrite pieces of an existing DEST in place rather than creating it. DEST keeps its size."));
            parser.RegisterParam(L"stitch", ParamDesc(L"count",  &gnCount,          CLP::kNamed | CLP::kNumber, L"-into - number of pieces to splice in.", 1));

            parser.RegisterParam(L"stitch", ParamDesc(L"min",    &gnMinPieceSize,   CLP::kNamed | CLP::kNumber, L"Smallest piece to copy.", 1));
            parser.RegisterParam(L"stitch", ParamDesc(L"max",    &gnMaxPieceSize,   CLP::kNamed | CLP::kNumber, L"Largest piece to copy.", 1));
            parser.RegisterParam(L"stitch", ParamDesc(L"align",  &gnAlignPieceSize, CLP::kNamed | CLP::kNumber, L"Piece sizes and offsets are multiples of this.", 1));

            parser.AddLongDescription(L"stitch", L"Each piece comes from a random SOURCE file (folders are recursed) at a random offset.\n"
                                      L"Without -into, DEST is created and filled to -size. With -into, -count pieces overwrite\n"
                                      L"random spots in DEST. Useful for test data that partly matches other files, for\n"
                                      L"diff -cdc and dupes.");
        },
        []() -> int
        {
            return Stitch();
        } });
}
