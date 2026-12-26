#pragma once

#include <cstdint>
#include <fstream>
#include <string>

// Raw byte moving shared by the "copy"/"extract"/"dump" commands and the in place form of "stitch".
namespace ZFT
{
    bool CopyBytes(std::ifstream& inFile, std::ofstream& outFile, int64_t nBytes);

    // Replaces nBytes in the destination file, leaving its size unchanged
    bool Overwrite(const std::wstring& sSourcePath, const std::wstring& sDestPath, int64_t nSourceOffset, int64_t nDestOffset, int64_t nBytes);

    // Splices nBytes into the destination file, growing it by that much. Writes through a temporary
    // file next to the destination and swaps it in.
    bool Insert(const std::wstring& sSourcePath, const std::wstring& sDestPath, int64_t nSourceOffset, int64_t nDestOffset, int64_t nBytes);

    bool Extract(const std::wstring& sSourcePath, const std::wstring& sDestPath, int64_t nSourceOffset, int64_t nBytes);

    // nBytes of 0 dumps to the end of the file. bText prints the bytes as text rather than hex.
    bool Dump(const std::wstring& sSourcePath, int64_t nSourceOffset, int64_t nBytes, int64_t nColumns, bool bText = false);
}
