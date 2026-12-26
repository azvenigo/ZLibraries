// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include "ZZipAPI.h"
#include <fstream>
#include <iomanip>
#include "zlibAPI.h"
#include "zhelpers/FileHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include <filesystem>
#include <time.h>
#include <ctime>
#include <cstring>
#include <chrono>
#include "zhelpers/Crc32Fast.h"


using namespace std;
using namespace ZFile;

uint16_t zip_date_from_std_time(time_t& tt)
{
    // format
    // Bits 00 - 04: day
    // Bits 05 - 08: month
    // Bits 09-15: years from 1980

    tm* now = localtime(&tt);


    uint16_t nDay = (uint16_t)now->tm_mday;
    uint16_t nMonth = (uint16_t)now->tm_mon;
    uint16_t nYear = (uint16_t)now->tm_year;

    return (uint16_t)(nDay | nMonth << 5 | nYear << 9);
}

uint16_t zip_time_from_std_time(time_t& tt)
{
    // format
    // Bits 00 - 04: seconds divided by 2
    // Bits 05 - 10 : minute
    // Bits 11 - 15 : hour

    tm* now = localtime(&tt);

    uint16_t nSecs = (uint16_t)(now->tm_sec / 2);
    uint16_t nMins = (uint16_t)now->tm_min;
    uint16_t nHour = (uint16_t)now->tm_hour;

    return (uint16_t)(nSecs | nMins << 5 | nHour << 11);
}

ZZipAPI::ZZipAPI() : mnCompressionLevel(0)
{
    mbInitted = false;
}

ZZipAPI::~ZZipAPI()
{
    Shutdown();
}

bool ZZipAPI::Init(const wstring& sZipURL, eOpenType type, int32_t nCompressionLevel, const wstring& sName, const wstring& sPassword)
{
    if (mbInitted)
    {
        zout << L"ZZipAPI already open!  Cannot Reinitialize.\n";
        return false;
    }


    mOpenType = type;
    msZipURL = sZipURL;
    msName = sName;
    msPassword = sPassword;
    mnCompressionLevel = nCompressionLevel;

    if (mOpenType == kZipOpen)
        mbInitted = OpenForReading();
    else if (mOpenType == kZipAppend)
        mbInitted = CreateZipFile(true);
    else
        mbInitted = CreateZipFile();

    return mbInitted;
}

bool ZZipAPI::Shutdown()
{
    bool bResult = true;

    if (mbInitted)
    {
        // If we're creating a new archive then write out the CD
        if (mOpenType == ZZipAPI::kZipCreate)
        {
            std::streampos nStartOfCDOffset = mpZFile->GetFileSize();

            mZipCD.ComputeCDRecords((uint64_t)nStartOfCDOffset);
            if (!mZipCD.Write(mpZFile))
            {
                OUT_ERR(L"ZZipAPI::Shutdown - Failure to write Central Directory Headers!\n");
                bResult = false;
            }
        }

        // A close failure on a written archive means buffered bytes never reached the disk, so the file is
        // short a tail and the Central Directory points past its end
        const std::error_code ec = mpZFile->Close();
        if (ec)
        {
            OUT_ERR(L"ZZipAPI::Shutdown - Failure closing archive: " << SH::s2w(ec.message()) << L"\n");
            bResult = false;
        }

        msZipURL.clear();
        mbInitted = false;
    }

    return bResult;
}


bool ZZipAPI::OpenForReading()
{
    error_code ec = ZFile::Open(msZipURL, mpZFile, ZFile::kRead);
    if (ec)
    {
        zout << L"Couldn't open file for reading: \"" << msZipURL << L"\" error:" << ec.message() << "\n";
        return false;
    }
     
    return mZipCD.Init(mpZFile);
}

bool ZZipAPI::CreateZipFile(bool bAppend)
{
    uint32_t flags = ZFile::kWrite;
    if (!bAppend)
        flags |= ZFile::kTrunc;

    error_code ec = ZFile::Open(msZipURL, mpZFile, flags);
    if (ec)
    {
        zout << L"Couldn't open file for writing \"" << msZipURL << L"\"! error:" << ec.message() << "\n";
        return false;
    }

    return true;
}


void ZZipAPI::DumpReport(const wstring& sOutputFilename)
{
    std::wfstream outFile;
    outFile.open(std::filesystem::path(sOutputFilename), ios_base::out | ios_base::trunc);
    if (outFile.fail())
    {
        zout << L"Failed to open " << sOutputFilename.c_str() << L" for report.\n";
        return;
    }
    outFile << L"<html><body>";
    outFile << L"Report on " << msZipURL << L"<br>";

    outFile << L"<br>";

    outFile << L"<br><table border='1'>";
    outFile << L"<tr><td>TotalFiles</td><td>" << mZipCD.GetNumTotalFiles() << L"</td></tr>";
    outFile << L"<tr><td>TotalFolders</td><td>" << mZipCD.GetNumTotalFolders() << L"</td></tr>";
    outFile << L"<tr><td>TotalCompressedBytes</td><td>" << mZipCD.GetTotalCompressedBytes() << L"</td></tr>";
    outFile << L"<tr><td>TotalUncompressedBytes</td><td>" << mZipCD.GetTotalUncompressedBytes() << L"</td></tr>";

    uint64_t nTotalK = mZipCD.GetTotalUncompressedBytes() / 1024;
    uint64_t nSavingsInK = nTotalK - (mZipCD.GetTotalCompressedBytes() / 1024);
    float fPercent = ((float)nSavingsInK / (float)nTotalK) * 100.0f;

    outFile << L"<tr><td>Percent Compression</td><td>" << setprecision(2) << fPercent << L"</td></tr>";
    outFile << L"</table>";


    outFile << L"EndOfCDRecord";
    outFile << L"<table border='1'>";
    outFile << mZipCD.mEndOfCDRecord.FieldNames().c_str();
    outFile << mZipCD.mEndOfCDRecord.ToString().c_str();
    outFile << L"</table>";

    outFile << L"<br>";

    outFile << L"\nIs64Bit=" << (mZipCD.mbIsZip64 ? L"true" : L"false") << L"<br>";
    if (mZipCD.mbIsZip64)
    {
        outFile << L"Zip64EndOfCDLocator";
        outFile << L"<table border='1'>";
        outFile << mZipCD.mZip64EndOfCDLocator.FieldNames().c_str();
        outFile << mZipCD.mZip64EndOfCDLocator.ToString().c_str();
        outFile << L"</table>";

        outFile << L"<br>";

        outFile << L"Zip64EndOfCDRecord";
        outFile << L"<table border='1'>";
        outFile << mZipCD.mZip64EndOfCDRecord.FieldNames().c_str() << L"\n";
        outFile << mZipCD.mZip64EndOfCDRecord.ToString().c_str() << L"\n";
        outFile << L"</table>";
    }

    outFile << mZipCD.DumpCD(L"*", true, eToStringFormat::kHTML);

    outFile << L"</html>";

    outFile.close();
}



bool ZZipAPI::ExtractRawStream(const string& sFilename, const wstring& sOutputFilename, Progress* pProgress)
{
    if (!mbInitted)
        return false;

    cCDFileHeader cdFileHeader;
    if (!mZipCD.GetFileHeader(sFilename, cdFileHeader))
        return false;

    cLocalFileHeader localFileHeader;

    uint32_t nHeaderBytesProcessed = 0;
    if (!localFileHeader.Read(mpZFile, cdFileHeader.mLocalFileHeaderOffset, nHeaderBytesProcessed))
    {
        zout << L"Failed to read localFileHeader.\n";
        return false;
    }

    const uint32_t kSize = 16*1024 * 1024;  
    vector<uint8_t> stream(kSize);

    tZFilePtr pOutFile;
    error_code ec = ZFile::Open(sOutputFilename, pOutFile, ZFile::kWrite | ZFile::kTrunc);
    if (ec)
    {
        zout << L"Failed to open " << sOutputFilename.c_str() << L" for extraction. Reason: " << ec.message() << L"\n";
        return false;
    }

    uint64_t nBytesProcessed = 0;
    while (nBytesProcessed < cdFileHeader.mCompressedSize)
    {
        uint64_t nReadOffset = cdFileHeader.mLocalFileHeaderOffset + nHeaderBytesProcessed + nBytesProcessed;

        // Either grab another full block of compressed data or adjust down to the remainder of the compressed stream
        int64_t nBytesToProcess = kSize;
        if (nBytesProcessed + nBytesToProcess > cdFileHeader.mCompressedSize)
            nBytesToProcess = (int64_t)cdFileHeader.mCompressedSize - (int64_t)nBytesProcessed;


        int64_t nBytesRead = 0;
        ec = mpZFile->Read((int64_t)nReadOffset, (int64_t)nBytesToProcess, stream.data(), nBytesRead);
        if (ec)
        {
            zout << L"Failed to read stream for file " << sFilename.c_str() << L" at offset " << cdFileHeader.mLocalFileHeaderOffset + nHeaderBytesProcessed + nBytesProcessed << L". Tried to read " << nBytesToProcess << L" bytes. Total compressed stream size: " << cdFileHeader.mCompressedSize << L"\n";
            return false;
        }

        int64_t nBytesWritten;
        ec = pOutFile->Write(stream.data(), nBytesToProcess, nBytesWritten);
        if (ec)
        {
            zout << L"Failed to seek to write stream for file " << sFilename.c_str() << L" to file " << sOutputFilename.c_str() << L".  Reason: " << ec.message() << L"\n";
            return false;
        }

        nBytesProcessed += nBytesToProcess;
        if (pProgress)
            pProgress->AddBytesProcessed((uint64_t)nBytesToProcess);
    }

    return true;
}

bool ZZipAPI::DecompressToFile(const string& sFilename, const wstring& sOutputFilename, Progress* pProgress)
{
    if (!mbInitted)
        return false;

    cCDFileHeader cdFileHeader;
    if (!mZipCD.GetFileHeader(sFilename, cdFileHeader))
        return false;

    cLocalFileHeader localFileHeader;

    uint32_t nHeaderBytesProcessed = 0;
    if (!localFileHeader.Read(mpZFile, cdFileHeader.mLocalFileHeaderOffset, nHeaderBytesProcessed))
    {
        zout << L"Failed to read localFileHeader.\n";
        return false;
    }

    // If the file is uncompressed just extract it
    if (localFileHeader.mCompressionMethod == 0)
    {
        return ExtractRawStream(sFilename, sOutputFilename);
    }
    else if (localFileHeader.mCompressionMethod != 8)
    {
        zout << L"Unsupported compression method: " << localFileHeader.mCompressionMethod;
        return false;
    }

    const uint32_t kCompressStreamProcessSize = 1024 * 1024;  // one meg at a time
    vector<uint8_t> compStream(kCompressStreamProcessSize);

    ZDecompressor decompressor;
    decompressor.Init();

    tZFilePtr pOutFile;
    error_code ec = ZFile::Open(sOutputFilename, pOutFile, ZFile::kWrite | ZFile::kTrunc);
    if (ec)
    {
        zout << L"Failed to open " << sOutputFilename.c_str() << L" for extraction. Reason: " << ec.message() << L"\n";
        return false;
    }


    uint64_t nCompressedBytesProcessed = 0;
    while (nCompressedBytesProcessed < cdFileHeader.mCompressedSize)
    {
        uint64_t nReadOffset = cdFileHeader.mLocalFileHeaderOffset + nHeaderBytesProcessed + nCompressedBytesProcessed;

        // Either grab another full block of compressed data or adjust down to the remainder of the compressed stream
        uint64_t nBytesToProcess = kCompressStreamProcessSize;
        if (nCompressedBytesProcessed + nBytesToProcess > cdFileHeader.mCompressedSize)
            nBytesToProcess = cdFileHeader.mCompressedSize - nCompressedBytesProcessed;

        int64_t nBytesRead = 0;

        ec = mpZFile->Read((int64_t)nReadOffset, (int64_t)nBytesToProcess, compStream.data(), nBytesRead);
        if (ec)
        {
            zout << L"Failed to read compression stream for file " << sFilename.c_str() << L" at offset " << cdFileHeader.mLocalFileHeaderOffset + nHeaderBytesProcessed + nCompressedBytesProcessed << L". Tried to read " << nBytesToProcess << L" bytes. Total compressed stream size: " << cdFileHeader.mCompressedSize << L"\n";
            return false;
        }

        decompressor.InitStream(compStream.data(), (int32_t)nBytesToProcess);
        int32_t nStatus = Z_OK;
        while (decompressor.HasMoreOutput())
        {
            if (nStatus == Z_OK || nStatus == Z_STREAM_END)
            {
                nStatus = decompressor.Decompress();
                int64_t nDecompressedBytes = (int64_t)decompressor.GetDecompressedBytes();
                int64_t nBytesWritten;
                ec = pOutFile->Write(decompressor.GetDecompressedBuffer(), (uint32_t)decompressor.GetDecompressedBytes(), nBytesWritten);
                if (ec)
                {
                    zout << L"Failed to seek to write decompressed stream for file " << sFilename.c_str() << L" to file " << sOutputFilename.c_str() << L".  Reason: " << ec.message() << L"\n";
                    return false;
                }

                if (pProgress)
                    pProgress->AddBytesProcessed((uint64_t)nDecompressedBytes);
            }

            if (nStatus < 0)
            {
                break;
            }
        }

        if (!(nStatus == Z_STREAM_END || nStatus == Z_OK))
        {
            zout << L"Decompress Error #:" << to_wstring(nStatus) << L"\n";
            return false;
        }

        nCompressedBytesProcessed += nBytesToProcess;
    }

    return true;
}

template <typename TP>
std::time_t to_time_t(TP tp)
{
    using namespace std::chrono;
    auto sctp = time_point_cast<system_clock::duration>(tp - TP::clock::now()
        + system_clock::now());
    return system_clock::to_time_t(sctp);
}



bool ZZipAPI::AddToZipFile(const wstring& sFilename, const wstring& sBaseFolder, Progress* pProgress)
{
    // Precondition:  mZipFile seek offset should be set to where the new file should be added.

    if (!mbInitted)
    {
        zout << L"AddToZipFile - Not Initialized!\n";
        return false;
    }

    if (mOpenType != kZipCreate && mOpenType != kZipAppend)
    {
        zout << L"AddToZipFile - ZZipAPI not open for creation!\n";
        return false;
    }

    bool bInputIsFile = filesystem::is_regular_file(sFilename);

    wstring sFileOrFolder(sFilename);
    std::replace(sFileOrFolder.begin(), sFileOrFolder.end(), L'\\', L'/');    // Only forward slashes

    if (!bInputIsFile)
    {
        // If this is a folder and it doesn't end in '/' then append it
        if (sFileOrFolder[sFileOrFolder.length() - 1] != '/')
            sFileOrFolder.append(L"/");
    }


    std::streampos nOffsetToLocalFileHeader = mpZFile->GetFileSize();

    /////////////////////////////////////////////////
    // Fill in header info
    cLocalFileHeader newLocalHeader;
    tZFilePtr pInFile;
    if (bInputIsFile)
    {
        error_code ec = ZFile::Open(sFileOrFolder, pInFile, ZFile::kRead);
        if (ec)
        {
            zout << L"Failed to open " << sFileOrFolder.c_str() << L" for compression. Reason: " << ec.message() << L"\n";
            return false;
        }

        newLocalHeader.mUncompressedSize = (uint64_t)pInFile->GetFileSize();

        // Date and Time
        filesystem::file_time_type fileTime = filesystem::last_write_time(sFileOrFolder);


        time_t tt = to_time_t(fileTime);

        newLocalHeader.mLastModificationDate = zip_date_from_std_time(tt);
        newLocalHeader.mLastModificationTime = zip_time_from_std_time(tt);
        if (newLocalHeader.mUncompressedSize > 0)
            newLocalHeader.mCompressionMethod = 8;  // only deflate supported. 
    }

    newLocalHeader.mMinVersionToExtract = kDefaultMinVersionToExtract;
    newLocalHeader.mGeneralPurposeBitFlag = kDefaultGeneralPurposeFlag;

    uint16_t nRelativeLength = (uint16_t)(sFileOrFolder.length() - sBaseFolder.length());

    // relative path
    newLocalHeader.mFilename = w2s(sFileOrFolder).substr(sFileOrFolder.length() - nRelativeLength, nRelativeLength);
    newLocalHeader.mFilenameLength = nRelativeLength;


    uint64_t nOffsetOfStreamData = ((uint64_t)nOffsetToLocalFileHeader) + cLocalFileHeader::kStaticDataSize + newLocalHeader.mFilenameLength + cLocalFileHeader::kExtendedFieldLength;

    if (bInputIsFile)
    {
        const uint32_t kStreamProcessSize = 1024 * 1024;  // one meg at a time
        vector<uint8_t> stream(kStreamProcessSize);

        ZCompressor compressor;
        compressor.Init(mnCompressionLevel);

        uint32_t nCRC = 0;
        int64_t nBytesProcessed = 0;
        while (nBytesProcessed < pInFile->GetFileSize())
        {
            // Either grab another full block of compressed data or adjust down to the remainder of the compressed stream
            int64_t nBytesToProcess = kStreamProcessSize;
            if (nBytesProcessed + nBytesToProcess > pInFile->GetFileSize())
                nBytesToProcess = pInFile->GetFileSize() - nBytesProcessed;

            int64_t nBytesRead;
            error_code ec = pInFile->Read(stream.data(), nBytesToProcess, nBytesRead);

            if (ec)
            {
                zout << L"Failed to read input stream for file " << sFileOrFolder.c_str() << L" at offset " << nBytesProcessed << L". Tried to read " << nBytesToProcess << L" bytes. Total file size: " << pInFile->GetFileSize() << L"\n";
                return false;
            }

            // Update our CRC calculation
            nCRC = crc32_16bytes(stream.data(), (size_t) nBytesToProcess, nCRC);

            compressor.InitStream(stream.data(), (int32_t)nBytesToProcess);
            int32_t nStatus = Z_OK;
            while (compressor.HasMoreOutput())
            {
                if (nStatus == Z_OK)
                {
                    bool bFinalBlock = (nBytesProcessed + nBytesToProcess == pInFile->GetFileSize());
                    nStatus = compressor.Compress(bFinalBlock);
                    int64_t nCompressedBytes = (int64_t)compressor.GetCompressedBytes();

                    int64_t nNumWritten = 0;
                    ec = mpZFile->Write((int64_t)nOffsetOfStreamData, (int64_t)compressor.GetCompressedBytes(), compressor.GetCompressedBuffer(), nNumWritten);
                    if (ec)
                    {
                        zout << L"Failed to write compressed stream for file " << sFileOrFolder.c_str() << L" to file " << msZipURL.c_str() << L".  Reason: " << ec.message() << L"\n";
                        return false;
                    }

                    nOffsetOfStreamData += nCompressedBytes;
                    newLocalHeader.mCompressedSize += nCompressedBytes;
                }

                if (nStatus != Z_OK)
                {
                    break;
                }
            }

            if (!(nStatus == Z_OK || nStatus == Z_STREAM_END))
            {
                zerr << L"Compress Error #:" << nStatus << L"\n";
                return false;
            }

            nBytesProcessed += nBytesToProcess;

            if (pProgress)
                pProgress->AddBytesProcessed((uint64_t)nBytesToProcess);
        }


        // Now write the localfile header
        newLocalHeader.mCRC32 = nCRC;
    }

    // seek to start of compression stream data
    if (!newLocalHeader.Write(mpZFile, (uint64_t)nOffsetToLocalFileHeader))
    {
        return false;
    }

    // Add a new CD entry
    cCDFileHeader newCDFileHeader;
    newCDFileHeader.mLastModificationTime = newLocalHeader.mLastModificationTime;
    newCDFileHeader.mLastModificationDate = newLocalHeader.mLastModificationDate;
    newCDFileHeader.mCRC32 = newLocalHeader.mCRC32;
    newCDFileHeader.mCompressionMethod = newLocalHeader.mCompressionMethod;
    newCDFileHeader.mCompressedSize = newLocalHeader.mCompressedSize;
    newCDFileHeader.mUncompressedSize = newLocalHeader.mUncompressedSize;
    newCDFileHeader.mLocalFileHeaderOffset = (uint64_t)nOffsetToLocalFileHeader;
    newCDFileHeader.mFileName = newLocalHeader.mFilename;
    newCDFileHeader.mFilenameLength = newLocalHeader.mFilenameLength;

    mZipCD.mCDFileHeaderList.push_back(newCDFileHeader);

    return true;
}

bool ZZipAPI::AddToZipFileFromBuffer(uint8_t* pInputBuffer, uint32_t nInputBufferSize, const wstring& sFilename, Progress* pProgress)
{
    // Precondition:  mZipFile seek offset should be set to where the new file should be added.

    if (!mbInitted)
    {
        zout << L"AddToZipFile - Not Initialized!\n";
        return false;
    }

    if (mOpenType != kZipCreate)
    {
        zout << L"AddToZipFile - ZZipAPI not open for creation!\n";
        return false;
    }

    std::streampos nOffsetToLocalFileHeader = mpZFile->GetFileSize();

    /////////////////////////////////////////////////
    // Fill in header info
    cLocalFileHeader newLocalHeader;
    newLocalHeader.mUncompressedSize = nInputBufferSize;

    // Date and Time
    const std::chrono::time_point<std::chrono::system_clock> now = std::chrono::system_clock::now();
  
    time_t tt = to_time_t(now);

    newLocalHeader.mLastModificationDate = zip_date_from_std_time(tt);
    newLocalHeader.mLastModificationTime = zip_time_from_std_time(tt);
    newLocalHeader.mCompressionMethod = 8;  // only deflate supported. 

    newLocalHeader.mMinVersionToExtract = kDefaultMinVersionToExtract;
    newLocalHeader.mGeneralPurposeBitFlag = kDefaultGeneralPurposeFlag;

    // relative path
    newLocalHeader.mFilename = w2s(sFilename);
    newLocalHeader.mFilenameLength = (uint16_t)sFilename.length();


    uint64_t nOffsetOfStreamData = ((uint64_t)nOffsetToLocalFileHeader) + cLocalFileHeader::kStaticDataSize + newLocalHeader.mFilenameLength + cLocalFileHeader::kExtendedFieldLength;

    ZCompressor compressor;
    compressor.Init(mnCompressionLevel);
    compressor.InitStream(pInputBuffer, (int32_t)nInputBufferSize);
    int32_t nStatus = Z_OK;
    while (compressor.HasMoreOutput())
    {
        if (nStatus == Z_OK)
        {
            nStatus = compressor.Compress(true);    // true for final block since we're giving it the entire buffer
            int64_t nCompressedBytes = (int64_t)compressor.GetCompressedBytes();
            int64_t nNumWritten = 0;
            error_code ec = mpZFile->Write((int64_t)nOffsetOfStreamData, (int64_t)nCompressedBytes, compressor.GetCompressedBuffer(), nNumWritten);
            if (ec)
            {
                zout << L"Failed to write compressed stream for memory buffer " << sFilename.c_str() << L" to file " << msZipURL.c_str() << L".  Reason: " << ec.message() << L"\n";
                return false;
            }

            nOffsetOfStreamData += nCompressedBytes;
            newLocalHeader.mCompressedSize += nCompressedBytes;
        }

        if (nStatus != Z_OK)
        {
            break;
        }
    }

    if (!(nStatus == Z_OK || nStatus == Z_STREAM_END))
    {
        zerr << L"Compress Error #:" << nStatus << L"\n";
        return false;
    }

    if (pProgress)
        pProgress->AddBytesProcessed(nInputBufferSize);


    // Now write the localfile header
    newLocalHeader.mCRC32 = crc32_16bytes(pInputBuffer, nInputBufferSize, 0);

    // seek to start of compression stream data
    if (!newLocalHeader.Write(mpZFile, (uint64_t)nOffsetToLocalFileHeader))
    {
        return false;
    }

    // Add a new CD entry
    cCDFileHeader newCDFileHeader;
    newCDFileHeader.mLastModificationTime = newLocalHeader.mLastModificationTime;
    newCDFileHeader.mLastModificationDate = newLocalHeader.mLastModificationDate;
    newCDFileHeader.mCRC32 = newLocalHeader.mCRC32;
    newCDFileHeader.mCompressionMethod = newLocalHeader.mCompressionMethod;
    newCDFileHeader.mCompressedSize = newLocalHeader.mCompressedSize;
    newCDFileHeader.mUncompressedSize = newLocalHeader.mUncompressedSize;
    newCDFileHeader.mLocalFileHeaderOffset = (uint64_t)nOffsetToLocalFileHeader;
    newCDFileHeader.mFileName = newLocalHeader.mFilename;
    newCDFileHeader.mFilenameLength = newLocalHeader.mFilenameLength;

    mZipCD.mCDFileHeaderList.push_back(newCDFileHeader);

    return true;
}


bool ZZipAPI::DecompressToFolder(const wstring& sPattern, const wstring& sOutputFolder, Progress* pProgress)
{
    uint64_t nFilesDecompressed = 0;
    uint64_t nFoldersCreated = 0;
    uint64_t nFilesSkipped = 0;
    uint64_t nCompressedBytesProcessed = 0;
    uint64_t nDecompressedBytesWritten = 0;
    std::chrono::time_point<std::chrono::system_clock> start, end;

    start = std::chrono::system_clock::now();

    tCDFileHeaderList filesToDecompress;

    // Create folder structure and build list of files that match pattern
    zout << L"Creating Folders.\n";
    for (tCDFileHeaderList::iterator it = mZipCD.mCDFileHeaderList.begin(); it != mZipCD.mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& cdFileHeader = *it;

        if (FH::FNMatch(sPattern, s2w(cdFileHeader.mFileName).c_str()))
        {
            std::filesystem::path fullPath(sOutputFolder);
            fullPath.append(cdFileHeader.mFileName);

            // decompress
            if (!std::filesystem::is_directory(fullPath.parent_path()))
            {
                if (!std::filesystem::create_directories(fullPath.parent_path()))
                {
                    zout << L"Failed to create path! :" << fullPath.parent_path() << L"\n";
                    return false;
                }

                nFoldersCreated++;
            }

            // If the path ends in '/' it's a folder and shouldn't be processed for decompression
            if (cdFileHeader.mFileName[cdFileHeader.mFileName.length() - 1] != '/')
                filesToDecompress.push_back(cdFileHeader);

            nFilesDecompressed++;
            nCompressedBytesProcessed += cdFileHeader.mCompressedSize;
            nDecompressedBytesWritten += cdFileHeader.mUncompressedSize;
        }
        else
        {
            nFilesSkipped++;
        }
    }

    for (auto header : filesToDecompress)
    {
        std::filesystem::path fullPath(sOutputFolder);
        fullPath.append(header.mFileName);

        DecompressToFile(header.mFileName, fullPath.wstring(), pProgress);
    }


    end = std::chrono::system_clock::now();
    std::chrono::milliseconds elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds> (end - start);

    zout << L"***DecompressToFolder Summary***\n";
    zout << L"Pattern: \"" << sPattern.c_str() << L"\"\n";
    zout << L"Output Folder: \"" << sOutputFolder.c_str() << L"\"\n";
    zout << L"Files Decompressed: " << nFilesDecompressed << L"\n";
    zout << L"Folder Created: " << nFoldersCreated << L"\n";
    zout << L"Files Skipped: " << nFilesSkipped << L"\n";
    zout << L"Compressed Bytes Processed: " << nCompressedBytesProcessed << L"\n";
    zout << L"Decompressed Bytes Written: " << nDecompressedBytesWritten << L"\n";
    zout << L"Duration: " << elapsed_ms.count() << L"\n";

    return true;
}


bool ZZipAPI::DecompressToBuffer(const string& sFilename, uint8_t* pOutputBuffer, Progress* pProgress)
{
    if (!mbInitted)
        return false;

    cCDFileHeader cdFileHeader;
    if (!mZipCD.GetFileHeader(sFilename, cdFileHeader))
        return false;

    cLocalFileHeader localFileHeader;

    uint32_t nNumBytesProcessed = 0;
    if (!localFileHeader.Read(mpZFile, cdFileHeader.mLocalFileHeaderOffset, nNumBytesProcessed))
    {
        zout << L"Failed to read localFileHeader.\n";
        return false;
    }

    uint64_t nStreamOffset = cdFileHeader.mLocalFileHeaderOffset + nNumBytesProcessed;
    vector<uint8_t> compStream(cdFileHeader.mCompressedSize);

    int64_t nBytesRead = 0;
    error_code ec = mpZFile->Read((int64_t)nStreamOffset, (int64_t)cdFileHeader.mCompressedSize, compStream.data(), nBytesRead);
    if (ec)
    {
        zout << L"Failed to seek to read compression stream\n";
        return false;
    }

    ZDecompressor decompressor;
    decompressor.Init();

    decompressor.InitStream(compStream.data(), (int32_t)cdFileHeader.mCompressedSize);
    int32_t nStatus = decompressor.Decompress();
    int32_t nOutIndex = 0;
    while (decompressor.HasMoreOutput())
    {
        if (nStatus == Z_OK || nStatus == Z_STREAM_END)
        {
            uint32_t nDecompressedBytes = (uint32_t)decompressor.GetDecompressedBytes();
            memcpy(pOutputBuffer + nOutIndex, decompressor.GetDecompressedBuffer(), nDecompressedBytes);
            nOutIndex += nDecompressedBytes;

            if (pProgress)
                pProgress->AddBytesProcessed(nDecompressedBytes);
        }

        if (nStatus < 0)
        {
            break;
        }
    }

    if (nStatus != Z_STREAM_END)
    {
        zout << L"Decompress Error #:" << nStatus << L"\n";
        return false;
    }

    return true;
}
