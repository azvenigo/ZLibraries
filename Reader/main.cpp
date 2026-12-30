#include "ReaderWin.h"
#include "BinaryWin.h"
#include "DiffWin.h"
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/DebugHelpers.h"
#include "zhelpers/FileHelpers.h"
#include "zhelpers/file/ZFile.h"
#include "zhelpers/file/ZFileMMIO.h"
#include <filesystem>

using namespace CLP;
using namespace std;
using namespace LOG;

bool bVerbose = false;

ReaderWin readerWin;
BinaryWin binaryWin;

namespace fs = std::filesystem;

typedef std::vector<ZPath> tZPathVector;
tZPathVector curFolderFiles;

enum class FileKind
{
    kBinary,
    kText8,
    kUtf16LE,
    kUtf16BE
};

FileKind DetectFileKind(const uint8_t* data, size_t size)
{
    // A byte order mark settles it. FF FE 00 00 is left out: that one is UTF-32.
    if (size >= 2)
    {
        if (data[0] == 0xFF && data[1] == 0xFE && !(size >= 4 && data[2] == 0 && data[3] == 0))
            return FileKind::kUtf16LE;
        if (data[0] == 0xFE && data[1] == 0xFF)
            return FileKind::kUtf16BE;
    }

    if (size < 4)
        return FileKind::kText8;

    size_t evenZero = 0, oddZero = 0;
    size_t evenCount = 0, oddCount = 0;
    size_t evenPrintable = 0, oddPrintable = 0;

    for (size_t i = 0; i < size; ++i)
    {
        uint8_t c = data[i];
        bool printable =
            (c >= 0x20 && c <= 0x7E) ||
            c == '\n' || c == '\r' || c == '\t';

        if ((i & 1) == 0)
        {
            evenCount++;
            if (c == 0) evenZero++;
            if (printable) evenPrintable++;
        }
        else
        {
            oddCount++;
            if (c == 0) oddZero++;
            if (printable) oddPrintable++;
        }
    }

    double evenZeroRatio = double(evenZero) / (double)evenCount;
    double oddZeroRatio = double(oddZero) / (double)oddCount;

    double evenPrintableRatio = double(evenPrintable) / (double)evenCount;
    double oddPrintableRatio = double(oddPrintable) / (double)oddCount;

    constexpr double kZeroThresh = 0.6;
    constexpr double kPrintThresh = 0.5;

    // UTF-16 LE: odd bytes mostly zero, even bytes printable
    if (oddZeroRatio > kZeroThresh && evenPrintableRatio > kPrintThresh)
        return FileKind::kUtf16LE;

    // UTF-16 BE: even bytes mostly zero, odd bytes printable
    if (evenZeroRatio > kZeroThresh && oddPrintableRatio > kPrintThresh)
        return FileKind::kUtf16BE;

    // Otherwise fall back to simple binary detection
    if ((evenZero + oddZero) > 0)
        return FileKind::kBinary;

    return FileKind::kText8;
}

// Judged from the first 16K. Too little to judge is taken as binary.
FileKind DetectFileKind(const ZFile::tZFileRAMBasePtr& pFile)
{
    const int64_t kSampleSize = 16 * 1024;
    int64_t sampleSize = pFile->GetFileSize();
    if (sampleSize > kSampleSize)
        sampleSize = kSampleSize;

    if (sampleSize > 8)
        return DetectFileKind(pFile->GetBuffer(), (size_t)sampleSize);

    return FileKind::kBinary;
}

// What the text view reads a file as: 8-bit unless it is UTF-16
FileKind TextKind(FileKind kind)
{
    if (kind == FileKind::kBinary)
        return FileKind::kText8;

    return kind;
}

ReaderWin::Encoding ToEncoding(FileKind kind)
{
    if (kind == FileKind::kUtf16LE)
        return ReaderWin::kUtf16LE;
    if (kind == FileKind::kUtf16BE)
        return ReaderWin::kUtf16BE;

    return ReaderWin::k8Bit;
}

bool ScanFolder(ZPath folder, tZPathVector& paths)
{
    paths.clear();
    for (const auto& entry : fs::directory_iterator(folder.ToFSPath()))
    {
        try
        {
            if (FH::HasPermission(entry.path().wstring()))
            {
                wstring sEntry(FH::CanonicalizeW(entry.path().wstring()));
                if (entry.is_regular_file())
                    paths.push_back(sEntry);
            }
        }
        catch (const std::filesystem::filesystem_error& /*e*/)
        {
            // skip what can't be read
        }
        catch (const std::exception& e)
        {
            zout << "Error: " << e.what() << std::endl;
        }
    }

    return true;
}

int64_t pathInFolderIndex(ZPath file, tZPathVector& paths)
{
    int64_t index = 0;
    tZPathVector::iterator it = paths.begin();
    while (it != paths.end())
    {
        if (file == *it)
            return index;
        index++;
        it++;
    }

    return -1;
}

bool loadNextFile(ZPath filePath, tZPathVector& paths, ZFile::ZFileMMIO& file, int64_t dir = 1)
{
    int64_t curFileIndex = pathInFolderIndex(filePath, paths) + dir;

    if (curFileIndex < 0 || curFileIndex >= (int64_t)paths.size())
        return false;

    ZPath newFilePath = paths[(size_t)curFileIndex];

    (void)file.Close();   // read-only view being swapped: a close failure here says nothing about the new open
    error_code ec = file.OpenInternal(newFilePath, ZFile::eOpenFlags::kRead);
    if (ec)
    {
        OUT_ERR(L"Failed to open file: " + newFilePath.ToWString() + L" reason: " + SH::s2w(ec.message()));
        return false;
    }

    return true;
}


int main(int /*argc*/, char** /*argv*/)
{
    CLI_Parser parser;
    wstring sFilename;
    wstring sCurFilterText;

    wstring sFilename2;

    parser.RegisterAppDescription(L"Reader application for scrolling through or searching text files or piped input.\nPass two paths to diff/compare them side by side.\nBinary files open in a hex view.");
    parser.RegisterParam(ParamDesc(L"PATH", &sFilename, CLP::kOptional | CLP::kExistingFilePath, L"Path to read, or first file for diff."));
    parser.RegisterParam(ParamDesc(L"PATH2", &sFilename2, CLP::kOptional | CLP::kExistingFilePath, L"Second file for side-by-side diff."));
    parser.RegisterParam(ParamDesc(L"FILTER", &sCurFilterText, CLP::kNamed | CLP::kOptional, L"Show only lines containing this text."));

    ZFile::tZFileRAMBasePtr pFile;

    Response response = parser.ParseCommandline();
    if (response.state != 0)
        return response.state;

    gConsole.Init();

    // ── Diff mode: two files provided ─────────────────────────────────────────
    if (!sFilename.empty() && !sFilename2.empty()) {
        ZFile::tZFilePtr pLeft(new ZFile::ZFileMMIO);
        ZFile::tZFilePtr pRight(new ZFile::ZFileMMIO);

        auto* mL = static_cast<ZFile::ZFileMMIO*>(pLeft.get());
        auto* mR = static_cast<ZFile::ZFileMMIO*>(pRight.get());

        error_code ecL = mL->OpenInternal(sFilename, ZFile::eOpenFlags::kRead);
        if (ecL) {
            OUT_ERR(L"Failed to open: " + sFilename + L" reason: " + SH::s2w(ecL.message()));
            return -1;
        }
        error_code ecR = mR->OpenInternal(sFilename2, ZFile::eOpenFlags::kRead);
        if (ecR) {
            OUT_ERR(L"Failed to open: " + sFilename2 + L" reason: " + SH::s2w(ecR.message()));
            return -1;
        }

        DiffWin diffWin;
        Rect r(0, 0, gConsole.Width(), gConsole.Height());
        diffWin.Init(r);
        diffWin.positionCaption[WinBase::Position::LT] = sFilename;
        diffWin.positionCaption[WinBase::Position::RT] = sFilename2;

        diffWin.SetFiles(pLeft, pRight);
        diffWin.Execute();
        return 0;
    }
    // ──────────────────────────────────────────────────────────────────────────

    Rect r(0, 0, gConsole.Width(), gConsole.Height());

    binaryWin.Init(r);
    readerWin.Init(r);

    pFile = gConsole.GetPipedInput();

    bool bPiped = false;
    FileKind kind = FileKind::kBinary;
    FileKind textKind = FileKind::kText8;   // what the text view reads the current file as

    int64_t curFileIndex = -1;

    if (pFile)
    {
        bPiped = true;
        // Piped input always opens as text. It is only looked at for UTF-16, so that a stray zero
        // byte doesn't send it to the hex view.
        textKind = TextKind(DetectFileKind(pFile));
        kind = textKind;
    }
    else
    {
        if (sFilename.empty())
        {
            parser.ShowHelp();
            return 0;
        }


        pFile.reset(new ZFile::ZFileMMIO);

        ZFile::ZFileMMIO* pMMIOFile = static_cast<ZFile::ZFileMMIO*>(pFile.get());

        error_code ec = pMMIOFile->OpenInternal(sFilename, ZFile::eOpenFlags::kRead);
        if (ec)
        {
            OUT_ERR(L"Failed to open file: " + sFilename + L" reason: " + SH::s2w(ec.message()));
            return -1;
        }

        ScanFolder(pFile->GetPath().ToFSPath().parent_path(), curFolderFiles);

        kind = DetectFileKind(pFile);
        textKind = TextKind(kind);
    }



    while (1)
    {
        if (kind == FileKind::kBinary)
        {
            binaryWin.SetFile(pFile);

            if (bPiped)
            {
                binaryWin.positionCaption[WinBase::Position::LT] = L"Piped Text";
            }
            else
            {
                curFileIndex = pathInFolderIndex(pFile->GetPath(), curFolderFiles);
                binaryWin.positionCaption[WinBase::Position::LT] = pFile->GetPath().Parent().ToWString();
                binaryWin.positionCaption[WinBase::Position::RT] = L"(file " + SH::FromInt(curFileIndex+1) + L"/" + SH::FromInt((int64_t)curFolderFiles.size()) + L") " + pFile->GetPath().FilenameW() + L" Size:" + SH::FormatFriendlyBytesW(pFile->GetFileSize(), SH::kAuto, true);
            }



            BinaryWin::ExitCode ret = binaryWin.Execute();
            if (ret == BinaryWin::kShowText)
            {
                kind = textKind;
            }
            else if (ret == BinaryWin::kNextFile)
            {
                ZFile::ZFileMMIO* pMMIOFile = static_cast<ZFile::ZFileMMIO*>(pFile.get());
                if (loadNextFile(pFile->GetPath(), curFolderFiles, *pMMIOFile, 1))
                    textKind = TextKind(DetectFileKind(pFile));
            }
            else if (ret == BinaryWin::kPrevFile)
            {
                ZFile::ZFileMMIO* pMMIOFile = static_cast<ZFile::ZFileMMIO*>(pFile.get());
                if (loadNextFile(pFile->GetPath(), curFolderFiles, *pMMIOFile, -1))
                    textKind = TextKind(DetectFileKind(pFile));
            }
            else
                break;
        }
        else
        {
            readerWin.SetEncoding(ToEncoding(kind));
            readerWin.SetFile(pFile);

            if (bPiped)
            {
                readerWin.positionCaption[WinBase::Position::LT] = L"Piped Text";
            }
            else
            {
                curFileIndex = pathInFolderIndex(pFile->GetPath(), curFolderFiles);
                readerWin.positionCaption[WinBase::Position::LT] = pFile->GetPath().Parent().ToWString();
                readerWin.positionCaption[WinBase::Position::RT] = L"(file " + SH::FromInt(curFileIndex + 1) + L"/" + SH::FromInt((int64_t)curFolderFiles.size()) + L") " + pFile->GetPath().FilenameW() + L" Size:" + SH::FormatFriendlyBytesW(pFile->GetFileSize(), SH::kAuto, true);
            }



            ReaderWin::ExitCode ret = readerWin.Execute();
            if (ret == ReaderWin::kShowHex)
            {
                kind = FileKind::kBinary;
            }
            else if (ret == ReaderWin::kNextFile)
            {
                ZFile::ZFileMMIO* pMMIOFile = static_cast<ZFile::ZFileMMIO*>(pFile.get());
                if (loadNextFile(pFile->GetPath(), curFolderFiles, *pMMIOFile, 1))
                    kind = textKind = TextKind(DetectFileKind(pFile));
            }
            else if (ret == ReaderWin::kPrevFile)
            {
                ZFile::ZFileMMIO* pMMIOFile = static_cast<ZFile::ZFileMMIO*>(pFile.get());
                if (loadNextFile(pFile->GetPath(), curFolderFiles, *pMMIOFile, -1))
                    kind = textKind = TextKind(DetectFileKind(pFile));
            }
            else
                break;
        }
    }
    
    return 0;
}
