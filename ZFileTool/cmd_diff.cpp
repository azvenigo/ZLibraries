// diff: compares two paths. Two folders compare by name and size; two files compare byte for byte
// by default, or by FastCDC chunk similarity with -cdc.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>
#include "CDC.h"
#include "Commands.h"
#include "zhelpers/FormatHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/Table.h"

using namespace std;
using namespace CLP;
namespace fs = std::filesystem;

namespace
{
    std::wstring    gsPathA;
    std::wstring    gsPathB;
    int64_t         gnContextRows   = 3;
    int64_t         gnColumns       = 16;
    bool            gbCDC           = false;
    bool            gbRecurse       = true;
    bool            gbShowIdentical = false;
    ZFT::CDCConfig  gConfig;


    void DiffFolders(fs::path pathA, fs::path pathB, bool bRecurse, bool showIdentical)
    {
        auto collectRelative = [bRecurse](const fs::path& base) -> std::map<fs::path, uintmax_t>
            {
                std::map<fs::path, uintmax_t> files;
                auto process = [&](const fs::directory_entry& entry)
                    {
                        if (fs::is_regular_file(entry))
                            files[fs::relative(entry.path(), base)] = fs::file_size(entry);
                    };
                if (bRecurse)
                    for (auto& entry : fs::recursive_directory_iterator(base)) process(entry);
                else
                    for (auto& entry : fs::directory_iterator(base))           process(entry);
                return files;
            };

        std::map<fs::path, uintmax_t> filesA = collectRelative(pathA);
        std::map<fs::path, uintmax_t> filesB = collectRelative(pathB);

        struct Entry
        {
            enum Kind { Same = 0, Diff = 1, OnlyA = 2, OnlyB = 3 };
            fs::path  rel;
            uintmax_t sizeA = 0;
            uintmax_t sizeB = 0;
            Kind      kind;
        };

        std::vector<Entry> entries;
        uintmax_t sameSize = 0, diffSizeA = 0, diffSizeB = 0, onlyASize = 0, onlyBSize = 0;
        size_t    sameCount = 0, diffCount = 0, onlyACount = 0, onlyBCount = 0;

        for (auto& [rel, sz] : filesA)
        {
            auto it = filesB.find(rel);
            if (it == filesB.end()) { entries.push_back({ rel, sz, 0,         Entry::OnlyA }); onlyASize += sz;                            onlyACount++; }
            else if (it->second == sz) { entries.push_back({ rel, sz, sz,        Entry::Same }); sameSize += sz;                            sameCount++; }
            else { entries.push_back({ rel, sz, it->second,Entry::Diff }); diffSizeA += sz; diffSizeB += it->second;  diffCount++; }
        }
        for (auto& [rel, sz] : filesB)
            if (!filesA.count(rel)) { entries.push_back({ rel, 0,  sz,        Entry::OnlyB }); onlyBSize += sz;                            onlyBCount++; }

        // Group by kind (Same -> Diff -> OnlyA -> OnlyB), then alphabetical within group
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b)
            { return a.kind != b.kind ? a.kind < b.kind : a.rel < b.rel; });


        bool with_bytes = VERBOSE_ON;


        // --- Summary table ---
        Table summary;
        summary.tableTitle = ANSI_WHITE L" Summary ";
        summary.SetBorderStyle(L"", Style(ANSI_BLUE));
        summary.tableStyle.color = AnsiBG(0x22, 0x22, 0x22);
        summary.tableStyle.zebraRows = Style::ENABLED;
        summary.SetColStyles({ Style(Style::LEFT), Style(Style::RIGHT), Style(Style::RIGHT) });

        summary.AddSeparator({ L"", L" pathA ", L" pathB " });

        summary.AddRow(Cell::Label(L"Identical Files", ANSI_GREEN),     Cell::Number(sameCount, ANSI_GREEN),                            Cell::Number(sameCount, ANSI_GREEN));
        summary.AddRow(Cell::Label(L"Identical Size", ANSI_GREEN),      Cell::Bytes(sameSize, with_bytes, ANSI_GREEN),                  Cell::Bytes(sameSize, with_bytes, ANSI_GREEN));

        summary.AddRow(Cell::Label(L"Different Files", ANSI_ORANGE),    Cell::Number(diffCount, ANSI_ORANGE),                           Cell::Number(diffCount, ANSI_ORANGE));
        summary.AddRow(Cell::Label(L"Different Size", ANSI_ORANGE),     Cell::Bytes(diffSizeA, with_bytes ,ANSI_ORANGE),                Cell::Bytes(diffSizeB, with_bytes, ANSI_ORANGE));

        summary.AddRow(Cell::Label(L"Unique Files", ANSI_RED),          Cell::Number(onlyACount, ANSI_RED),                             Cell::Number(onlyBCount, ANSI_RED));
        summary.AddRow(Cell::Label(L"Unique Size", ANSI_RED),           Cell::Bytes(onlyASize, with_bytes, ANSI_RED),                   Cell::Bytes(onlyBSize, with_bytes, ANSI_RED));

        summary.AddSeparator();

        summary.AddRow(L"Total Files",                                  Cell::Number(filesA.size(), ANSI_WHITE),                        Cell::Number(filesB.size(), ANSI_WHITE));
        summary.AddRow(L"Total Size",                                   Cell::Number((sameSize + diffSizeA + onlyASize), ANSI_WHITE),   Cell::Number((sameSize + diffSizeB + onlyBSize), ANSI_WHITE));


        // --- Detail table ---
        Table detail;
        detail.tableTitle = ANSI_WHITE L" Details ";
        detail.SetBorderStyle(L"", Style(ANSI_CYAN));
        detail.tableStyle.color = AnsiBG(0x22, 0x22, 0x22);
        detail.tableStyle.zebraRows = Style::ENABLED;
        detail.SetColStyles({ Style(Style::LEFT), Style(Style::RIGHT), Style(Style::LEFT), Style(Style::RIGHT) });
        detail.AddSeparator({ L" pathA ", L" size ", L" pathB ", L" size " });
        detail.AddRow(pathA.wstring(), L"", pathB.wstring(), L"");

        const Cell MISSING(L"---MISSING---", Style(ANSI_RED));
        const Cell MISSING_SIZE(L"---", Style(ANSI_RED, Style::RIGHT));

        for (auto& e : entries)
        {
            if (e.kind == Entry::Same && !showIdentical)
                continue;

            std::wstring relStr = e.rel.wstring();

            switch (e.kind)
            {
            case Entry::Same:
            case Entry::Diff:
            {
                const std::wstring& col = (e.kind == Entry::Same) ? ANSI_GREEN : ANSI_ORANGE;
                detail.AddRow(Cell::Label(relStr, col),                         Cell::Bytes(e.sizeA, with_bytes, col),          Cell::Label(relStr, col),           Cell::Bytes(e.sizeB, with_bytes, col));
                break;
            }
            case Entry::OnlyA:
                detail.AddRow(Cell::Label(relStr, ANSI_WHITE),                  Cell::Bytes(e.sizeA, with_bytes, ANSI_WHITE),   MISSING,                            MISSING_SIZE);
                break;
            case Entry::OnlyB:
                detail.AddRow(MISSING,                                          MISSING_SIZE,                                   Cell::Label(relStr, ANSI_WHITE),    Cell::Bytes(e.sizeB, with_bytes, ANSI_WHITE));
                break;
            }
        }

        if (!showIdentical && sameCount > 0)
        {
            detail.AddSeparator();
            detail.AddRow(Cell::Label(L"identical files hidden", ANSI_YELLOW), "", "", "");
        }

        zout << detail.ToString() << L"\n" << summary.ToString();
    }


    // Reads up to nBytes at nOffset, fewer if the file ends first.
    std::vector<uint8_t> ReadRange(std::ifstream& file, int64_t nFileSize, int64_t nOffset, int64_t nBytes)
    {
        std::vector<uint8_t> buf;
        if (nOffset >= nFileSize)
            return buf;

        buf.resize((size_t)std::min(nBytes, nFileSize - nOffset));
        file.clear();
        file.seekg(nOffset, std::ios::beg);
        file.read((char*)buf.data(), (std::streamsize)buf.size());
        buf.resize((size_t)file.gcount());
        return buf;
    }

    // Dumps nContextRows rows either side of the row holding nOffset (the first difference), each row
    // as FILE1 over FILE2, with differing bytes highlighted.
    void DumpDiffWindow(std::ifstream& file1, int64_t nFile1Size, std::ifstream& file2, int64_t nFile2Size, int64_t nOffset, int64_t nContextRows, int64_t nColumns)
    {
        int64_t nOffsetRow = (nOffset / nColumns) * nColumns;
        int64_t nStart = std::max<int64_t>(0, nOffsetRow - nContextRows * nColumns);
        int64_t nEnd = std::min(std::max(nFile1Size, nFile2Size), nOffsetRow + (nContextRows + 1) * nColumns);

        std::vector<uint8_t> buf1 = ReadRange(file1, nFile1Size, nStart, nEnd - nStart);
        std::vector<uint8_t> buf2 = ReadRange(file2, nFile2Size, nStart, nEnd - nStart);

        // FILE2 and marker rows go under FILE1's "0x...: " offset
        std::wstring sIndent(SH::ToHexString((uint64_t)0).length() + 2, L' ');

        // two soft tints tell the FILE1 and FILE2 lines of a pair apart; differing bytes stay red
        const std::wstring sFile1Col = AnsiFG(150, 190, 230);
        const std::wstring sFile2Col = AnsiFG(225, 205, 160);

        for (int64_t nRow = nStart; nRow < nEnd; nRow += nColumns)
        {
            size_t nRowIndex = (size_t)(nRow - nStart);
            size_t n1 = buf1.size() > nRowIndex ? std::min(buf1.size() - nRowIndex, (size_t)nColumns) : 0;
            size_t n2 = buf2.size() > nRowIndex ? std::min(buf2.size() - nRowIndex, (size_t)nColumns) : 0;

            // Highlight every byte that differs, including bytes only one file has. Mark only the ones both
            // files have, plus the first difference: past the shorter file's end the blank row shows it.
            std::vector<bool> differs((size_t)nColumns);
            std::vector<bool> marked((size_t)nColumns);
            bool bRowMarked = false;
            for (size_t i = 0; i < (size_t)nColumns; i++)
            {
                bool bIn1 = i < n1;
                bool bIn2 = i < n2;
                bool bBothDiffer = bIn1 && bIn2 && buf1[nRowIndex + i] != buf2[nRowIndex + i];
                differs[i] = bBothDiffer || bIn1 != bIn2;
                marked[i] = bBothDiffer || nRow + (int64_t)i == nOffset;
                bRowMarked |= marked[i];
            }

            const uint8_t* pRow1 = buf1.data() + std::min(nRowIndex, buf1.size());
            const uint8_t* pRow2 = buf2.data() + std::min(nRowIndex, buf2.size());

            zout << sFile1Col << L"FILE1 " << SH::ToHexString((uint64_t)nRow) << L": " << HexDumpRow(pRow1, (uint32_t)n1, (uint32_t)nColumns, differs, ANSI_RED_W, sFile1Col) << L"\n";
            zout << sFile2Col << L"FILE2 " << sIndent << HexDumpRow(pRow2, (uint32_t)n2, (uint32_t)nColumns, differs, ANSI_RED_W, sFile2Col) << L"\n";
            if (bRowMarked)
                zout << L"      " << sIndent << HexDumpMarkerRow(marked, (uint32_t)nColumns) << L"\n";
        }
    }

    bool DiffFiles(const std::wstring& sFile1, const std::wstring& sFile2, int64_t nContextRows, int64_t nColumns)
    {
        OUT_VERBOSE(L"Diffing FILE1:" << sFile1 << L" vs FILE2:" << sFile2 << L"\n");

        std::ifstream file1;
        file1.open(fs::path(sFile1), ios::binary);
        if (!file1)
        {
            zout << L"ERROR Opening: " << sFile1 << strerror(errno) << "(" << errno << ")\n";
            return false;
        }


        std::ifstream file2;
        file2.open(fs::path(sFile2), ios::binary);
        if (!file2)
        {
            zout << L"ERROR Opening: " << sFile2 << strerror(errno) << "(" << errno << ")\n";
            return false;
        }

        int64_t nFile1Size = (int64_t)std::filesystem::file_size(sFile1);
        int64_t nFile2Size = (int64_t)std::filesystem::file_size(sFile2);

        // Scan the bytes both files have; if they all match but the sizes differ, the first
        // difference is where the shorter file ends.
        int64_t nCommonSize = std::min(nFile1Size, nFile2Size);

        const size_t nBufferSize = 1024 * 1024;
        std::vector<uint8_t> buf1(nBufferSize);
        std::vector<uint8_t> buf2(nBufferSize);
        uint8_t* pBuf1 = buf1.data();
        uint8_t* pBuf2 = buf2.data();

        int64_t nFirstDiff = -1;
        int64_t nOffset = 0;

        while (nOffset < nCommonSize)
        {
            size_t nBytesToRead = (size_t)std::min<int64_t>(nBufferSize, nCommonSize - nOffset);

            if (!file1.read((char*)pBuf1, (int64_t)nBytesToRead))
            {
                wcerr << L"Failed to read " << nBytesToRead << L" bytes from FILE1.\n";
                return false;
            }

            if (!file2.read((char*)pBuf2, (int64_t)nBytesToRead))
            {
                wcerr << L"Failed to read " << nBytesToRead << L" bytes from FILE2.\n";
                return false;
            }

            OUT_LEVEL(LVL_VERY_VERBOSE, L"Comparing offset: " << nOffset << L"\n");

            if (memcmp(pBuf1, pBuf2, nBytesToRead) != 0)
            {
                nFirstDiff = nOffset + (std::mismatch(pBuf1, pBuf1 + nBytesToRead, pBuf2).first - pBuf1);
                break;
            }

            nOffset += nBytesToRead;
        }

        if (nFirstDiff < 0 && nFile1Size != nFile2Size)
            nFirstDiff = nCommonSize;

        if (nFile1Size != nFile2Size)
        {
            zout << L"FILE1 Size: " << nFile1Size << L"\n";
            zout << L"FILE2 Size: " << nFile2Size << L"\n";
        }

        if (nFirstDiff < 0)
        {
            zout << L"Result: SAME\n";
            OUT_VERBOSE(L"All " << nFile1Size << L" bytes match.\n");
            return true;
        }

        zout << L"First difference at offset: " << SH::ToHexString((uint64_t)nFirstDiff, true) << L"\n";
        if (nFirstDiff == nCommonSize)
            zout << L"First " << nCommonSize << L" bytes identical, then " << (nFile1Size < nFile2Size ? L"FILE1" : L"FILE2") << L" ends.\n";

        DumpDiffWindow(file1, nFile1Size, file2, nFile2Size, nFirstDiff, nContextRows, nColumns);

        zout << L"Result: DIFFERENT\n";
        return true;
    }


    int Diff()
    {
        std::replace(gsPathA.begin(), gsPathA.end(), L'\\', L'/');
        std::replace(gsPathB.begin(), gsPathB.end(), L'\\', L'/');

        if (fs::is_regular_file(gsPathA) && fs::is_regular_file(gsPathB))
        {
            if (gbCDC)
            {
                if (!gConfig.Validate())
                    return -1;

                return ZFT::CDCDiff(gsPathA, gsPathB, gConfig);
            }

            return DiffFiles(gsPathA, gsPathB, gnContextRows, gnColumns) ? 0 : -1;
        }

        if (fs::is_directory(gsPathA) && fs::is_directory(gsPathB))
        {
            if (gbCDC)
                OUT_ERR("-cdc only applies when both paths are files. Comparing the folders by name and size.\n");

            DiffFolders(gsPathA, gsPathB, gbRecurse, gbShowIdentical);
            return 0;
        }

        if (fs::is_regular_file(gsPathA))
            OUT_ALL("Found file:   " << Style::ANSI_PARAM + gsPathA + Style::Default.col() << "\n")
        else
            OUT_ALL("Found folder: " << Style::ANSI_PARAM + gsPathA + Style::Default.col() << "\n");

        if (fs::is_regular_file(gsPathB))
            OUT_ALL("Found file:   " << Style::ANSI_PARAM + gsPathB + Style::Default.col() << "\n")
        else
            OUT_ALL("Found folder: " << Style::ANSI_PARAM + gsPathB + Style::Default.col() << "\n");

        OUT_ERR("Can only compare folders to folders or files to files.\n");
        return -1;
    }


    ZFT::Registrar gDiff({ L"diff", L"Compares two files or two folders.", NO_STRING, false,
        [](CLI_Parser& parser)
        {
            parser.RegisterParam(L"diff", ParamDesc(L"PATH_A",         &gsPathA,         CLP::kPositional | CLP::kRequired | CLP::kExistingPath, L"First file or folder."));
            parser.RegisterParam(L"diff", ParamDesc(L"PATH_B",         &gsPathB,         CLP::kPositional | CLP::kRequired | CLP::kExistingPath, L"Second file or folder, the same kind as PATH_A."));

            parser.RegisterParam(L"diff", ParamDesc(L"cdc",            &gbCDC,           CLP::kNamed, L"(files) Report how many bytes the two files share, by FastCDC chunk, instead of the first difference."));
            parser.RegisterParam(L"diff", ParamDesc(L"CONTEXT",        &gnContextRows,   CLP::kNamed | CLP::kNumber, L"(files) Rows to dump before and after the first difference", 0, 4096));
            parser.RegisterParam(L"diff", ParamDesc(L"COLUMNS",        &gnColumns,       CLP::kNamed | CLP::kNumber, L"(files) Bytes per dumped row", 1, 256, L"c"));

            parser.RegisterParam(L"diff", ParamDesc(L"recurse",        &gbRecurse,       CLP::kNamed, L"(folders) Walk subfolders."));
            parser.RegisterParam(L"diff", ParamDesc(L"show_identical", &gbShowIdentical, CLP::kNamed, L"(folders) Also list files that match."));

            gConfig.RegisterParams(parser, L"diff");

            parser.AddLongDescription(L"diff", L"Two folders are compared by relative name and size.\n"
                                    L"Two files are compared byte for byte, reporting the first differing offset and a hex\n"
                                    L"window around it from both. With -cdc they are chunked with FastCDC instead and\n"
                                    L"reported as how many bytes the two have in common.\n"
                                    L"-min/-ave/-max/-threads only apply with -cdc.");
        },
        []() -> int
        {
            return Diff();
        } });
}
