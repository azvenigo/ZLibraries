// copy / extract / dump / hash: byte level operations on a single file.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include "ByteOps.h"
#include "Commands.h"
#include "zhelpers/Crc32Fast.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/sha.h"
#include "zhelpers/ThreadPool.h"
#include "ZFile.h"

using namespace std;
using namespace CLP;
using namespace ZFile;
namespace fs = std::filesystem;

namespace
{
    std::wstring    gsSourcePath;
    std::wstring    gsDestPath;
    int64_t         gnSourceOffset  = 0;
    int64_t         gnDestOffset    = 0;
    int64_t         gnBytes         = 0;
    int64_t         gnColumns       = 32;
    bool            gbOverwrite     = false;
    bool            gbDumpAfterExtract = false;
    bool            gbDumpText      = false;


    bool Hash(const ZPath& sourcePath)
    {
        tZFilePtr pFile;
        if (ZFile::Open(sourcePath, pFile, kRead | kUnbuffered))
        {
            OUT_ERR(L"Failed to open " << sourcePath.ToNativeString() << "\n");
            return false;
        }


        SHA::tSHAPtr sha3Hash = SHA::Create(SHA::ALG_SHA3);
        SHA::tSHAPtr sha256Hash = SHA::Create(SHA::ALG_SHA256);
        uint32_t crc32 = 0;

        const int64_t kBufferSize = 64 * 1024 * 1024;

        int64_t nFileSize  = pFile->GetFileSize();
        int64_t nBytesLeft = nFileSize;

        // The three digests are independent passes over the same bytes, so they run concurrently on each
        // chunk and the total is bound by the slowest, SHA3. CRC32 is the cheapest and stays on this
        // thread, so two workers are enough.
        ThreadPool hashPool(2);

        // No point reserving the full buffer for a file smaller than it
        ZRam::aligned_vector<uint8_t, 4*1024>    mBuffer((size_t)std::min(kBufferSize, nBytesLeft));
        while (nBytesLeft > 0)
        {
            int64_t nBytesToRead = kBufferSize;
            if (nBytesLeft < nBytesToRead)
                nBytesToRead = nBytesLeft;

            int64_t nBytesRead = 0;
            if (pFile->Read(mBuffer.data(), nBytesToRead, nBytesRead))
            {
                OUT_ERR(L"Failed to read " << nBytesToRead << L" bytes from input file.\n");
                return false;
            }

            // A short read isn't an error, but zero bytes back means no progress is possible.
            if (nBytesRead <= 0)
            {
                OUT_ERR(L"Unexpected end of file with " << nBytesLeft << L" bytes left to hash.\n");
                return false;
            }

            const uint8_t* pChunk  = mBuffer.data();
            const size_t   nChunk   = (size_t)nBytesRead;

            auto sha3Done   = hashPool.enqueue([&sha3Hash,   pChunk, nChunk] { sha3Hash->Compute(pChunk, nChunk); });
            auto sha256Done = hashPool.enqueue([&sha256Hash, pChunk, nChunk] { sha256Hash->Compute(pChunk, nChunk); });

            crc32 = crc32_16bytes(pChunk, nChunk, crc32);

            // Both must finish before the buffer is refilled on the next pass.
            sha3Done.get();
            sha256Done.get();

            nBytesLeft -= nBytesRead;
        }

        sha3Hash->Final();
        sha256Hash->Final();

        zout << "File \"" << sourcePath.ToNativeString() << "\":\n";
        zout << "Size:   " << SH::FormatFriendlyBytes(nFileSize, SH::kAuto, true) << "\n";
        zout << "SHA3:   0x" << sha3Hash->ToString() << "\n";
        zout << "SHA256: 0x" << sha256Hash->ToString() << "\n";
        // zout builds a fresh stream per insertion, so std::hex on it has no effect: format the value first
        zout << "CRC32:  " << SH::ToHexString(crc32) << "\n";

        return true;
    }


    ZFT::Registrar gCopy({ L"copy", L"Copies a byte range from one file into another, inserting by default.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"copy", ParamDesc(L"SOURCE_FILE",   &gsSourcePath,   CLP::kRequired | CLP::kExistingFilePath, L"File to read from."));
            parser.RegisterParam(L"copy", ParamDesc(L"DEST_FILE",     &gsDestPath,     CLP::kRequired | CLP::kPath, L"Existing file to copy into."));
            parser.RegisterParam(L"copy", ParamDesc(L"SOURCE_OFFSET", &gnSourceOffset, CLP::kRequired | CLP::kNumber, L"Offset in SOURCE_FILE to read from."));
            parser.RegisterParam(L"copy", ParamDesc(L"DEST_OFFSET",   &gnDestOffset,   CLP::kRequired | CLP::kNumber, L"Offset in DEST_FILE to insert or overwrite at."));
            parser.RegisterParam(L"copy", ParamDesc(L"BYTES",         &gnBytes,        CLP::kRequired | CLP::kNumber, L"Number of bytes to copy."));
            parser.RegisterParam(L"copy", ParamDesc(L"overwrite",     &gbOverwrite,    CLP::kNamed, L"Overwrite bytes in DEST_FILE instead of inserting."));

            parser.AddLongDescription(L"copy", L"Without -overwrite the bytes are inserted: DEST_FILE is rebuilt through DEST_FILE_tmp\n"
                                    L"and grows by BYTES. With -overwrite they replace DEST_FILE's bytes in place.");
        },
        []() -> int
        {
            if (gbOverwrite)
                return ZFT::Overwrite(gsSourcePath, gsDestPath, gnSourceOffset, gnDestOffset, gnBytes) ? 0 : -1;

            return ZFT::Insert(gsSourcePath, gsDestPath, gnSourceOffset, gnDestOffset, gnBytes) ? 0 : -1;
        } });


    ZFT::Registrar gExtract({ L"extract", L"Extracts bytes from a file into a new file.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"extract", ParamDesc(L"SOURCE_FILE",   &gsSourcePath,       CLP::kRequired | CLP::kExistingFilePath, L"File to read from"));
            parser.RegisterParam(L"extract", ParamDesc(L"SOURCE_OFFSET", &gnSourceOffset,     CLP::kRequired | CLP::kNumber, L"Source offset"));
            parser.RegisterParam(L"extract", ParamDesc(L"DEST_FILE",     &gsDestPath,         CLP::kRequired | CLP::kPath, L"File to create (replaced if it exists)."));
            parser.RegisterParam(L"extract", ParamDesc(L"BYTES",         &gnBytes,            CLP::kRequired | CLP::kNumber, L"Number of bytes to extract"));
            parser.RegisterParam(L"extract", ParamDesc(L"dump",          &gbDumpAfterExtract, CLP::kNamed, L"Hex dump the extracted bytes afterwards."));
        },
        []() -> int
        {
            if (!ZFT::Extract(gsSourcePath, gsDestPath, gnSourceOffset, gnBytes))
                return -1;

            if (gbDumpAfterExtract)
                ZFT::Dump(gsDestPath, 0, gnBytes, gnColumns);

            return 0;
        } });


    ZFT::Registrar gDump({ L"dump", L"Prints a byte range of a file as hex (or text).", nullopt, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"dump", ParamDesc(L"FILE",    &gsSourcePath,   CLP::kRequired | CLP::kExistingFilePath, L"File to read from", {}));
            parser.RegisterParam(L"dump", ParamDesc(L"OFFSET",  &gnSourceOffset, CLP::kNamed | CLP::kRequired | CLP::kNumber, L"Starting offset"));
            parser.RegisterParam(L"dump", ParamDesc(L"BYTES",   &gnBytes,        CLP::kNamed | CLP::kRequired | CLP::kNumber, L"Number of bytes to dump. 0 dumps to end of file."));
            parser.RegisterParam(L"dump", ParamDesc(L"COLUMNS", &gnColumns,      CLP::kNamed | CLP::kNumber, L"Bytes per row.", {}, {}, L"c"));
            parser.RegisterParam(L"dump", ParamDesc(L"text",    &gbDumpText,     CLP::kNamed, L"Print the bytes as text instead of hex."));
        },
        []() -> int
        {
            return ZFT::Dump(gsSourcePath, gnSourceOffset, gnBytes, gnColumns, gbDumpText) ? 0 : -1;
        } });


    ZFT::Registrar gHash({ L"hash", L"Computes SHA3, SHA256 and CRC32 hashes of a file.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"hash", ParamDesc(L"FILE", &gsSourcePath, CLP::kRequired | CLP::kExistingFilePath, L"File to hash"));
        },
        []() -> int
        {
            return Hash(gsSourcePath) ? 0 : -1;
        } });
}
