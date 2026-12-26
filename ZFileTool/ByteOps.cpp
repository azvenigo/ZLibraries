#include "ByteOps.h"

#include <filesystem>
#include <iostream>
#include <vector>
#include "zhelpers/LoggingHelpers.h"

using namespace std;
namespace fs = std::filesystem;

namespace ZFT
{

bool CopyBytes(std::ifstream& inFile, std::ofstream& outFile, int64_t nBytes)
{
    const int nBufSize = 256 * 1024;
    std::vector<char> buf(nBufSize);
    char* pBuf = buf.data();

    while (nBytes > 0)
    {
        int64_t nBytesToRead = nBufSize;
        if (nBytes < nBytesToRead)
            nBytesToRead = nBytes;

        if (!inFile.read(pBuf, nBytesToRead))
        {
            zout << "Failed to read " << nBytesToRead << " bytes from input file.\n";
            return false;
        }

        if (!outFile.write(pBuf, nBytesToRead))
        {
            zout << "Failed to write " << nBytesToRead << " bytes to output file.\n";
            return false;
        }

        nBytes -= nBytesToRead;
    }

    return true;
}

bool Overwrite(const std::wstring& sSourcePath, const std::wstring& sDestPath, int64_t nSourceOffset, int64_t nDestOffset, int64_t nBytes)
{
    OUT_VERBOSE("Overwriting " << nBytes << " from " << sSourcePath << ":" << nSourceOffset << " into " << sDestPath << ":" << nDestOffset << "\n");

    std::ifstream srcFile;
    srcFile.open(fs::path(sSourcePath), ios::binary);
    if (!srcFile)
    {
        zout << "Failed to open source file:" << sSourcePath.c_str() << "\n";
        return false;
    }

    int64_t nSourceSize = (int64_t)std::filesystem::file_size(sSourcePath);

    if (nSourceOffset + nBytes > nSourceSize)
    {
        zout << "Source range outside of source file bytes.\n";
        return false;
    }

    srcFile.seekg(nSourceOffset, std::ios::beg);


    std::fstream dstFile;
    dstFile.open(fs::path(sDestPath), ios::in | ios::out | ios::binary);
    if (!dstFile)
    {
        zout << "Failed to open dest file:" << sDestPath.c_str() << "\n";
        return false;
    }

    dstFile.seekp(nDestOffset, std::ios::beg);


    vector<char> bytesToCopy((size_t)nBytes);
    char* pBytesToCopy = bytesToCopy.data();

    srcFile.read(pBytesToCopy, nBytes);
    if (srcFile.fail())
    {
        zout << "Failed read from source\n";
        return false;
    }

    if (!dstFile.write(pBytesToCopy, nBytes))
    {
        zout << "Failed write to dest\n";
        return false;
    }

    dstFile.seekp(0, std::ios::end);

    return true;
}

bool Insert(const std::wstring& sSourcePath, const std::wstring& sDestPath, int64_t nSourceOffset, int64_t nDestOffset, int64_t nBytes)
{
    OUT_VERBOSE("Inserting " << nBytes << " from " << sSourcePath << ":" << nSourceOffset << " to " << sDestPath << ":" << nDestOffset << "\n");


    std::ifstream srcFile;
    srcFile.open(fs::path(sSourcePath), ios::binary);
    if (!srcFile)
    {
        wcerr << L"Failed to open source file:" << sSourcePath.c_str() << L"\n";
        return false;
    }

    int64_t nSourceSize = (int64_t)std::filesystem::file_size(sSourcePath);

    if (nSourceOffset + nBytes > nSourceSize)
    {
        zout << L"Source range outside of source file bytes.\n";
        return false;
    }

    srcFile.seekg(nSourceOffset, std::ios::beg);


    std::ifstream dstFileInput;
    dstFileInput.open(fs::path(sDestPath), ios::in | ios::out | ios::binary);
    if (!dstFileInput)
    {
        zout << L"Failed to open dest file:" << sDestPath.c_str() << "\n";
        return false;
    }

    int64_t nDestFileSizeBeforeInsert = (int64_t)std::filesystem::file_size(sDestPath);



    std::filesystem::path tempFilename(sDestPath + L"_tmp");

    OUT_VERBOSE(L"Creating temporary file " << tempFilename << L"\n");

    std::ofstream tmpDstFile;
    tmpDstFile.open(fs::path(tempFilename), ios::binary);
    if (!tmpDstFile)
    {
        zout << L"Failed to open temporary dest file:" << tempFilename.wstring() << L"\n";
        return false;
    }

    // copy the data from the destination file into the temporary file up until the insertion point

    OUT_VERBOSE(L"Copying " << nDestOffset << L" bytes from begining of original destination file.\n");

    dstFileInput.seekg(0, std::ios::beg);
    tmpDstFile.seekp(0, std::ios::beg);

    auto cleanupTmp = [&]()
    {
        tmpDstFile.close();
        std::filesystem::remove(tempFilename);
    };

    if (!CopyBytes(dstFileInput, tmpDstFile, nDestOffset))
    {
        cleanupTmp();
        return false;
    }


    OUT_VERBOSE(L"Copying " << nBytes << L" bytes from source file at offset " << nSourceOffset << "\n");
    srcFile.seekg(nSourceOffset, std::ios::beg);
    if (!CopyBytes(srcFile, tmpDstFile, nBytes))
    {
        cleanupTmp();
        return false;
    }


    int64_t nRemainingDestBytes = nDestFileSizeBeforeInsert - nDestOffset;

    OUT_VERBOSE(L"Copying remaining " << nRemainingDestBytes << L" from original destination file.\n");

    if (!CopyBytes(dstFileInput, tmpDstFile, nRemainingDestBytes))
    {
        cleanupTmp();
        return false;
    }

    tmpDstFile.close();
    dstFileInput.close();
    srcFile.close();

    std::filesystem::path renamedDestFilename(sDestPath + L"_old");
    std::error_code ec;

    OUT_VERBOSE(L"renaming " << sDestPath << L" to " << renamedDestFilename << L"\n");
    std::filesystem::rename(sDestPath, renamedDestFilename, ec);
    if (ec)
    {
        zout << L"Failed to rename dest file to backup: " << ec.message() << L"\n";
        std::filesystem::remove(tempFilename);
        return false;
    }

    OUT_VERBOSE(L"renaming " << tempFilename << L" to " << sDestPath << L"\n");
    std::filesystem::rename(tempFilename, sDestPath, ec);
    if (ec)
    {
        zout << L"Failed to rename temp file to dest: " << ec.message() << L"\n";
        std::filesystem::rename(renamedDestFilename, sDestPath); // attempt restore
        return false;
    }

    OUT_VERBOSE(L"removing " << renamedDestFilename << L"\n");
    std::filesystem::remove(renamedDestFilename, ec);


    return true;
}

bool Extract(const std::wstring& sSourcePath, const std::wstring& sDestPath, int64_t nSourceOffset, int64_t nBytes)
{
    OUT_VERBOSE("Extracting " << nBytes << " from " << sSourcePath << " to " << sDestPath << "\n");

    std::ifstream srcFile;
    srcFile.open(fs::path(sSourcePath), ios::binary);
    if (!srcFile)
    {
        zout << "Failed to open source file:" << sSourcePath.c_str() << "\n";
        return false;
    }

    int64_t nSourceSize = (int64_t)std::filesystem::file_size(sSourcePath);

    if (nSourceOffset + nBytes > nSourceSize)
    {
        zout << "Source range outside of source file bytes.\n";
        return false;
    }

    srcFile.seekg(nSourceOffset, std::ios::beg);


    std::ofstream dstFile;
    dstFile.open(fs::path(sDestPath), ios::binary);
    if (!dstFile)
    {
        zout << "Failed to open dest file:" << sDestPath.c_str() << "\n";
        return false;
    }

    if (!CopyBytes(srcFile, dstFile, nBytes))
    {
        zout << "Failed to extract " << nBytes << " from " << sSourcePath << "\n";
        return false;
    }

    srcFile.close();
    dstFile.close();

    return true;
}

bool Dump(const std::wstring& sSourcePath, int64_t nSourceOffset, int64_t nBytes, int64_t nColumns, bool bText)
{
    std::ifstream srcFile;
    srcFile.open(fs::path(sSourcePath), ios::binary);
    if (!srcFile)
    {
        wcerr << L"Failed to open source file:" << sSourcePath.c_str() << L"\n";
        return false;
    }

    int64_t nSourceSize = (int64_t)std::filesystem::file_size(sSourcePath);

    if (nSourceOffset > nSourceSize)
    {
        wcerr << L"Source offset:" << nSourceOffset << L" > file size:" << nSourceSize << L"\n";
        return false;
    }

    if (nBytes == 0)
        nBytes = nSourceSize;

    if (nSourceOffset + nBytes > nSourceSize)
    {
        nBytes = nSourceSize - nSourceOffset;
        OUT_VERBOSE(L"Returning " << nBytes << L" only due to reaching end of file.\n");
    }

    srcFile.seekg(nSourceOffset, std::ios::beg);

    std::vector<uint8_t> buf((size_t)nBytes);
    srcFile.read((char*)buf.data(), nBytes);
    if (srcFile.fail())
    {
        wcerr << L"Failed to read " << nBytes << L" bytes from source file.\n";
        return false;
    }

    if (bText)
    {
        std::string sText((const char*)buf.data(), buf.size());
        if (!sText.empty() && sText.back() != '\n')
            sText += '\n';
        zout << sText;
        return true;
    }

    DumpMemoryToCout(buf.data(), (uint32_t)nBytes, (uint64_t)nSourceOffset, (uint32_t)nColumns);
    return true;
}

}
