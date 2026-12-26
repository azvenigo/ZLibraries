// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include "ZipJob.h"
#include "ZZipAPI.h"
#include <iostream>
#include <iomanip>
#include <filesystem>
#include "zhelpers/Crc32Fast.h"
#include "zhelpers/FileHelpers.h"
#include "zhelpers/ThreadPool.h"
#include "zhelpers/file/ZFile.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/CLI_Common.h"

using namespace std;
using namespace ZFile;

ZipJob::~ZipJob()
{
    // wait for all workers to complete
    for (tThreadList::iterator it = mWorkers.begin(); it != mWorkers.end(); it++)
    {
        std::thread* pWorker = *it;
        pWorker->join();
        delete  pWorker;
    }
}

void ZipJob::SetBaseFolder(const wstring& sBaseFolder)
{
    if (!sBaseFolder.empty())
    {
        msBaseFolder = sBaseFolder;
        std::replace(msBaseFolder.begin(), msBaseFolder.end(), L'\\', L'/');    // Only forward slashes

        if (msBaseFolder[msBaseFolder.length() - 1] != '/')
            msBaseFolder.append(L"/");
    }
}


bool ZipJob::Run()
{
    mJobStatus.mStatus = JobStatus::kRunning;
    std::thread* pThread;
    switch (mJobType)
    {
    case kExtract:
        pThread = new std::thread(ZipJob::RunDecompressionJob, (void*)this);
        break;
    case kCompress:
        pThread = new std::thread(ZipJob::RunCompressionJob, (void*)this);
        break;
    case kDiff:
        pThread = new std::thread(ZipJob::RunDiffJob, (void*)this);
        break;
    case kList:
        pThread = new std::thread(ZipJob::RunListJob, (void*)this);
        break;
    case kNone:
    default:
        return false;
    }
    mWorkers.push_back(pThread);


    return true;
}

void ZipJob::RunCompressionJob(void* pContext)
{
    ZipJob* pZipJob = (ZipJob*)pContext;
    if (!pZipJob)
    {
        zerr << L"No job context passed in to thread!\n";
        return;
    }

    zout << L"Running Compression Job.\n";
    zout << L"Package: " << pZipJob->msPackageURL << L"\n";
    zout << L"Path:    " << pZipJob->msBaseFolder << L"\n";
    zout << L"Pattern: " << pZipJob->msPattern << L"\n";


    if (!std::filesystem::exists(pZipJob->msBaseFolder))
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_NotFound, L"Folder \"" + pZipJob->msBaseFolder + L"\" not found!");
        zout << L"Folder \"" << pZipJob->msBaseFolder << L"\" not found!\n";
        return;
    }

    ZZipAPI zipAPI;
    if (!zipAPI.Init(pZipJob->msPackageURL, ZZipAPI::kZipCreate))
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_OpenFailed, L"Couldn't create package:\"" + pZipJob->msPackageURL + L"\" for compression Job!");
        return;
    }


    uint64_t nTotalFilesSkipped = 0;

    tCDFileHeaderList filesToCompress;

    // Compute files to add (so that we have the total size of the job)
    uint64_t nTotalBytes = 0;
    std::filesystem::path compressFolder(pZipJob->msBaseFolder);

    for (auto it : std::filesystem::recursive_directory_iterator(compressFolder))
    {
        if (pZipJob->mbVerbose)
            zout << L"Found:" << it;

        if (FH::FNMatch(pZipJob->msPattern, it.path().generic_wstring().c_str()))
        {
            if (pZipJob->mbVerbose)
                zout << L"...matches.\n";

            cCDFileHeader fileHeader;
            fileHeader.mFileName = it.path().generic_string();
            if (is_regular_file(it.path()))
            {
                fileHeader.mUncompressedSize = file_size(it.path());
                nTotalBytes += fileHeader.mUncompressedSize;
            }

            filesToCompress.push_back(fileHeader);
        }
        else
        {
            nTotalFilesSkipped++;
            if (pZipJob->mbVerbose)
                zout << L"...no match. Skipping.\n";
        }
    }

    if (filesToCompress.size() == 0)
    {
        zout << L"Found no matching files to compress. Aborting.\n";
        pZipJob->mJobStatus.mStatus = JobStatus::kFinished;
        return;
    }

    zout << L"Found " << filesToCompress.size() << L" files.  Total size: " << FormatFriendlyBytes((int64_t)nTotalBytes, SH::kMiB) << L" (" << nTotalBytes << L" bytes)\n";
    pZipJob->mJobProgress.Reset();
    pZipJob->mJobProgress.AddBytesToProcess(nTotalBytes);
    
    // Add files one at a time
    for (auto fileHeader : filesToCompress)
    {
        if (pZipJob->mbVerbose)
            zout << L"Adding to Zip File: " << s2w(fileHeader.mFileName) << L"\n";
        zipAPI.AddToZipFile(s2w(fileHeader.mFileName), pZipJob->msBaseFolder, &pZipJob->mJobProgress);
    }

    zout << L"Finished\n";


    cZipCD& zipCD = zipAPI.GetZipCD();

    zout << L"[==============================================================]\n";
    zout << L"Total Files Skipped:               " << nTotalFilesSkipped << L"\n";
    zout << L"Total Files Added:                 " << zipCD.GetNumTotalFiles() << L"\n";
    zout << L"Total Folders Added:               " << zipCD.GetNumTotalFolders() << L"\n";


    uint64_t nTotalUncompressed = zipCD.GetTotalUncompressedBytes();
    uint64_t nTotalCompressed = zipCD.GetTotalCompressedBytes();

    zout << L"Total Bytes Read from Disk:        " << nTotalUncompressed << L"\n";
    zout << L"Total Compressed Bytes:            " << zipCD.GetTotalCompressedBytes() << L"\n";


    if (zipCD.GetTotalUncompressedBytes() > 0)
    {
        float fCompressionRatio = ((float) (nTotalCompressed/1024) / (float) (nTotalUncompressed/1024));

        zout << L"Compression Ratio:                 " << setprecision(2) << fCompressionRatio << L"\n";
    }

    zout << L"[--------------------------------------------------------------]\n";

    zout << L"Total Time Taken:                  " << pZipJob->mJobProgress.GetElapsedTimeMS()/1000 << L"s\n";
    zout << L"Compression Speed:                 " << FormatFriendlyBytes((int64_t)pZipJob->mJobProgress.GetBytesPerSecond(), SH::kMiB) << L"/s \n";

    zout << L"[==============================================================]\n";



    pZipJob->mJobStatus.mStatus = JobStatus::kFinished;
}



void ZipJob::RunDiffJob(void* pContext)
{
    ZipJob* pZipJob = (ZipJob*) pContext;

    eToStringFormat stringFormat = pZipJob->mOutputFormat;

    tZFilePtr pZFile;
    error_code ec = ZFile::Open(pZipJob->msPackageURL, pZFile, ZFile::kRead);
    if (ec)
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_OpenFailed, L"Failed to open package: \"" + pZipJob->msPackageURL + L"\"");
        return;
    }

    cZipCD zipCD;
    if (!zipCD.Init(pZFile))
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_ReadFailed, L"Failed to read Zip Central Directory from package: \"" + pZipJob->msPackageURL + L"\"");
        return;
    }

    wstring sExtractPath = pZipJob->msBaseFolder + L"/";

    ThreadPool pool(pZipJob->mnThreads);
    vector<shared_future<DiffTaskResult> > diffResults;

    // Step 1) See what files in the zip archive do not exist locally
    for (auto cdHeader : zipCD.mCDFileHeaderList)
    {
        diffResults.emplace_back(pool.enqueue([=]
        {
            if (cdHeader.mFileName.length() == 0)
                return DiffTaskResult(DiffTaskResult::kError, 0, L"empty filename.");

            std::filesystem::path fullPath(pZipJob->msBaseFolder);
            fullPath.append(cdHeader.mFileName);

            // If the entry is a folder (ending in '/') see if that folder already exists
            if (cdHeader.mFileName[cdHeader.mFileName.length() - 1] == '/')
            {
                // Directory Diff Check
                if (std::filesystem::exists(fullPath) && std::filesystem::is_directory(fullPath))
                {
                    return DiffTaskResult(DiffTaskResult::kDirMatch, 0, s2w(cdHeader.mFileName));
                }
                else
                {
                    return DiffTaskResult(DiffTaskResult::kDirPackageOnly, 0, s2w(cdHeader.mFileName));
                }
            }
            else
            {
                // File Diff Check
                if (!std::filesystem::exists(fullPath))
                {
                    return DiffTaskResult(DiffTaskResult::kFilePackageOnly, cdHeader.mUncompressedSize, s2w(cdHeader.mFileName));
                }

                if (pZipJob->FileNeedsUpdate(fullPath.wstring(), cdHeader.mUncompressedSize, cdHeader.mCRC32))
                {
                    return DiffTaskResult(DiffTaskResult::kFileDifferent, cdHeader.mUncompressedSize, s2w(cdHeader.mFileName));
                }
            }

            return DiffTaskResult(DiffTaskResult::kFileMatch, cdHeader.mUncompressedSize, s2w(cdHeader.mFileName));
        }));
    }

    // Step 2) See what target files exist (local) that are not in the source (zip)
    tCDFileHeaderList localFiles;
    filesystem::path fullPath(pZipJob->msBaseFolder);

    for (auto it : filesystem::recursive_directory_iterator(fullPath))
    {
        string sRelativePath = it.path().generic_string().substr(pZipJob->msBaseFolder.length());  // get the relative path from the iterator's found path
        bool bIsDirectory = is_directory(it.path());

        if (bIsDirectory && sRelativePath[sRelativePath.length() - 1] != '/')    // if this is a directory ensure it ends in an ending '/'
            sRelativePath.append("/");


        cCDFileHeader fileHeader;
        if (!zipCD.GetFileHeader(sRelativePath, fileHeader))    // no entry found?
        {
            if (bIsDirectory)
                diffResults.emplace_back(pool.enqueue([=] { return DiffTaskResult(DiffTaskResult::kDirPathOnly, 0, s2w(sRelativePath)); }));
            else
                diffResults.emplace_back(pool.enqueue([=] { return DiffTaskResult(DiffTaskResult::kFilePathOnly, std::filesystem::file_size(it.path()), s2w(sRelativePath)); }));
        }
    }

    uint64_t nMatchDirs = 0;
    uint64_t nMatchFiles = 0;
    uint64_t nMatchFileBytes = 0;
    uint64_t nDifferentFiles = 0;
    uint64_t nDifferentFilesSourceBytes = 0;
    uint64_t nSourceOnlyDirs = 0;
    uint64_t nSourceOnlyFiles = 0;
    uint64_t nTargetOnlyDirs = 0;
    uint64_t nTargetOnlyFiles = 0;

    uint64_t nTargetOnlyFileBytes = 0;
    uint64_t nSourceOnlyFileBytes = 0;

    for (auto &resultIt : diffResults)
    {
        DiffTaskResult diffResult = resultIt.get();
        switch (diffResult.mDiffTaskStatus)
        {
        case DiffTaskResult::kDirPackageOnly: nSourceOnlyDirs++; break;
        case DiffTaskResult::kDirPathOnly: nTargetOnlyDirs++; break;
        case DiffTaskResult::kFilePackageOnly: nSourceOnlyFiles++; nSourceOnlyFileBytes += diffResult.mnSize; break;
        case DiffTaskResult::kFilePathOnly: nTargetOnlyFiles++; nTargetOnlyFileBytes += diffResult.mnSize; break;
        case DiffTaskResult::kDirMatch: nMatchDirs++; break;
        case DiffTaskResult::kFileMatch: nMatchFiles++; nMatchFileBytes += diffResult.mnSize; break;
        case DiffTaskResult::kFileDifferent: nDifferentFiles++; nDifferentFilesSourceBytes += diffResult.mnSize; break;
        case DiffTaskResult::kError:
        default: break;
        }
    }


    bool bAllMatch = (nDifferentFiles == 0 && nSourceOnlyFiles == 0 && nTargetOnlyFiles == 0);

    // Write formatted header
    zout << StartPageHeader(stringFormat);
    zout << StartSection(stringFormat);
    zout << FormatStrings(stringFormat, L"ZiP Package", L"Path");
    zout << FormatStrings(stringFormat, pZipJob->msPackageURL, pZipJob->msBaseFolder);
    zout << EndSection(stringFormat);

    // If any files are different then show a breakdown of differences
    if (!bAllMatch)
    {
        zout << StartSection(stringFormat);
        zout << FormatStrings(stringFormat, L"Package Only (Missing from destination folder)", L"Path Only (Not in package)");

        // Source Only
        for (auto &resultIt : diffResults)
        {
            DiffTaskResult diffResult = resultIt.get();
            switch (diffResult.mDiffTaskStatus)
            {
            case DiffTaskResult::kDirPackageOnly:
            case DiffTaskResult::kFilePackageOnly:
                zout << FormatStrings(stringFormat, diffResult.mFilename, L""); // second column is blank
                break;
            default: break;
            }
        }

        // Destination only
        for (auto &resultIt : diffResults)
        {
            DiffTaskResult diffResult = resultIt.get();
            switch (diffResult.mDiffTaskStatus)
            {
            case DiffTaskResult::kDirPathOnly:
            case DiffTaskResult::kFilePathOnly:
                zout << FormatStrings(stringFormat, L"", diffResult.mFilename, L""); // first column is blank
                break;
            default: break;
            }
        }

        zout << EndSection(stringFormat);
    }

    zout << StartSection(stringFormat);
    zout << StartDelimiter(stringFormat, 5) << L"Diff Summary" << EndDelimiter(stringFormat);

    zout << FormatStrings(stringFormat, L"Matching Dirs: ", to_wstring(nMatchDirs));
    zout << FormatStrings(stringFormat, L"Matching Files: ", to_wstring(nMatchFiles), L" Size:", to_wstring(nMatchFileBytes));

    if (bAllMatch)
    {
        zout << FormatStrings(stringFormat, L"** ALL MATCH **");
    }
    else
    {
        zout << FormatStrings(stringFormat, L"Different Files: ", to_wstring(nDifferentFiles), L" Size:", to_wstring(nDifferentFilesSourceBytes));

        zout << FormatStrings(stringFormat, L"Package Only Dirs: ", to_wstring(nSourceOnlyDirs));
        zout << FormatStrings(stringFormat, L"Path Only Dirs: ", to_wstring(nTargetOnlyDirs));

        zout << FormatStrings(stringFormat, L"Package Only Files: ", to_wstring(nSourceOnlyFiles), L" Size:", to_wstring(nSourceOnlyFileBytes));
        zout << FormatStrings(stringFormat, L"Path Only Files: ", to_wstring(nTargetOnlyFiles), L" Size:", to_wstring(nTargetOnlyFileBytes));
    }

    zout << EndSection(stringFormat);
    zout << EndPageFooter(stringFormat);

    pZipJob->mJobStatus.mStatus = JobStatus::kFinished;
}

bool ZipJob::FileNeedsUpdate(const wstring& sPath, uint64_t nComparedFileSize, uint32_t nComparedFileCRC)
{
    if (mbVerbose)
        zout << L"Verifying file " << sPath;

    tZFilePtr pLocalFile;
    
    error_code ec = ZFile::Open(sPath, pLocalFile, ZFile::kRead);
    if (ec)	// If no local file it clearly needs to be updated
    {
        if (mbVerbose)
            zout << L"...missing. NEEDS UPDATE.\n";
        return true;
    }

    int64_t nFileSize = pLocalFile->GetFileSize();
    if (nFileSize != (int64_t)nComparedFileSize)	// if the file size is different no need to do a CRC calc
    {
        if (mbVerbose)
            zout << L"...size on disk:" << nFileSize << L" package:" << nComparedFileSize << L". NEEDS UPDATE.\n";
        return true;
    }

    uint32_t nCRC = 0;
    uint32_t kCalcBufferSize = 128 * 1024;	// 128k buffer
    vector<uint8_t> calcBuffer(kCalcBufferSize);
    int64_t nBytesProcessed = 0;

    while (nBytesProcessed < (int64_t)nFileSize)
    {
        int64_t nBytesRead;
        ec = pLocalFile->Read(calcBuffer.data(), kCalcBufferSize, nBytesRead);
        if (ec)
        {
            zout << "Error in read: " << ec.message() << "\n";
            return false;
        }
        nCRC = crc32_16bytes(calcBuffer.data(), (size_t)nBytesRead, nCRC);
        nBytesProcessed += nBytesRead;
    }

    if (nCRC != nComparedFileCRC)
    {
        if (mbVerbose)
            zout << L"...CRC on disk:" << nCRC << L" package:" << nComparedFileCRC << L". NEEDS UPDATE.\n";
        return true;
    }

    if (mbVerbose)
        zout << L"...matches.\n";

    return false;
}



void ZipJob::RunDecompressionJob(void* pContext)
{
    ZipJob* pZipJob = (ZipJob*) pContext;


    if (pZipJob->mbVerbose)
    {
        zout << L"Running Deompression Job.\n";
        zout << L"Package: " << pZipJob->msPackageURL << L"\n";
        zout << L"Path:    " << pZipJob->msBaseFolder << L"\n";
        zout << L"Pattern: " << pZipJob->msPattern << L"\n";
        zout << L"Threads: " << pZipJob->mnThreads << L"\n";
    }


    pZipJob->mJobStatus.mStatus = JobStatus::eJobStatus::kRunning;
    int64_t startTime = CLP::GetUSSinceEpoch();

    ZZipAPI zipAPI;
    if (!zipAPI.Init(pZipJob->msPackageURL))
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_OpenFailed, L"Couldn't Open package:\"" + pZipJob->msPackageURL + L"\" for Decompression Job!");
        return;
    }

    wstring sExtractPath = pZipJob->msBaseFolder + L"/";

    cZipCD& zipCD = zipAPI.GetZipCD();

    pZipJob->mJobProgress.Reset();

    tCDFileHeaderList filesToDecompress;
    int64_t nTotalFilesSkipped = 0;
    int64_t nTotalTimeOnFileVerification = 0;
    int64_t nTotalBytesVerified = 0;

    wstring sPattern = pZipJob->msPattern;

    // Create folder structure and build list of files that match pattern
    zout << L"Creating Folders.\n";
    for (tCDFileHeaderList::iterator it = zipCD.mCDFileHeaderList.begin(); it != zipCD.mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& cdFileHeader = *it;

        if (FH::FNMatch(sPattern, s2w(cdFileHeader.mFileName)))
        {
            if (pZipJob->mbVerbose)
                zout << L"Pattern: \"" << sPattern.c_str() << L"\" File: \"" << cdFileHeader.mFileName.c_str() << L"\" matches. \n";

            std::filesystem::path fullPath(pZipJob->msBaseFolder);
            fullPath.append(cdFileHeader.mFileName);

            // If the path ends in '/' it's a folder and shouldn't be processed for decompression
            if (cdFileHeader.mFileName[cdFileHeader.mFileName.length() - 1] != '/')
                filesToDecompress.push_back(cdFileHeader);

            pZipJob->mJobProgress.AddBytesToProcess(cdFileHeader.mUncompressedSize);
        }
        else
        {
            if (pZipJob->mbVerbose)
                zout << L"File Skipped: \"" << cdFileHeader.mFileName.c_str() << L"\"\n";
            nTotalFilesSkipped++;
        }
    }

    ThreadPool pool(pZipJob->mnThreads);
    vector<shared_future<DecompressTaskResult> > decompResults;

    for (auto cdHeader : filesToDecompress)
    {
        decompResults.emplace_back(pool.enqueue([=, &zipAPI, &nTotalTimeOnFileVerification, &nTotalBytesVerified]
        {
            if (cdHeader.mFileName.length() == 0)
                return DecompressTaskResult(DecompressTaskResult::kAlreadyUpToDate, 0, 0, 0, 0, L"", L"empty filename.");

            std::filesystem::path fullPath(pZipJob->msBaseFolder);
            fullPath.append(cdHeader.mFileName);


            // decompress
            if (!filesystem::is_directory(fullPath.parent_path()))
            {
                if (pZipJob->mbVerbose)
                    zout << L"Creating Path: \"" << fullPath.parent_path() << L"\"\n";
                std::filesystem::create_directories(fullPath.parent_path());
            }

            // If the path ends in '/' it's a folder and shouldn't be processed for decompression
            if (cdHeader.mFileName[cdHeader.mFileName.length() - 1] != '/')
            {
                if (!pZipJob->mbSkipCRC)	// If doing CRC checking
                {
                    int64_t verificationStartTime = CLP::GetUSSinceEpoch();

                    bool bNeedsUpdate = pZipJob->FileNeedsUpdate(fullPath.wstring(), cdHeader.mUncompressedSize, cdHeader.mCRC32);

                    int64_t verificationEndTime = CLP::GetUSSinceEpoch();

                    int64_t verificationDelta = verificationEndTime - verificationStartTime;

                    nTotalTimeOnFileVerification += verificationDelta;
                    nTotalBytesVerified += cdHeader.mUncompressedSize;   // in reality it's the size of the file on the drive but this should be good enough for tracking purposes


                    if (!bNeedsUpdate)
                    {
                        pZipJob->mJobProgress.AddBytesProcessed(cdHeader.mUncompressedSize);
                        return DecompressTaskResult(DecompressTaskResult::kAlreadyUpToDate, 0, 0, 0, 0, s2w(cdHeader.mFileName), L"already matches target.");
                    }
                }

                    if (zipAPI.DecompressToFile(cdHeader.mFileName, fullPath.generic_wstring(), &pZipJob->mJobProgress))
                    {
                        return DecompressTaskResult(DecompressTaskResult::kExtracted, 0, cdHeader.mCompressedSize, cdHeader.mUncompressedSize, 0, s2w(cdHeader.mFileName), L"Extracted File");
                    }
                    else
                    {
                        return DecompressTaskResult(DecompressTaskResult::kError, 0, 0, 0, 0, s2w(cdHeader.mFileName), L"Error Decompressing to File");
                    }
            }

          return DecompressTaskResult(DecompressTaskResult::kFolderCreated, 0, 0, 0, 0, s2w(cdHeader.mFileName), L"Created Folder");
        }));
    }

    int64_t nTotalBytesDownloaded = 0;
    int64_t nTotalWrittenToDisk = 0;
    int64_t nTotalFoldersCreated = 0;
    int64_t nTotalErrors = 0;
    int64_t nTotalFilesUpToDate = 0;
    int64_t nTotalFilesUpdated = 0;
    for (auto &result : decompResults)
    {
        DecompressTaskResult taskResult = result.get();
        if (taskResult.mDecompressTaskStatus == DecompressTaskResult::kError)
            nTotalErrors++;
        else if (taskResult.mDecompressTaskStatus == DecompressTaskResult::kAlreadyUpToDate)
            nTotalFilesUpToDate++;
        else if (taskResult.mDecompressTaskStatus == DecompressTaskResult::kExtracted)
            nTotalFilesUpdated++;
        else if (taskResult.mDecompressTaskStatus == DecompressTaskResult::kFolderCreated)
            nTotalFoldersCreated++;

        nTotalBytesDownloaded += taskResult.mBytesDownloaded;
        nTotalWrittenToDisk += taskResult.mBytesWrittenToDisk;
    }



    int64_t endTime = CLP::GetUSSinceEpoch();
    int64_t diffMS = (endTime - startTime)/1000;

    if (nTotalErrors == 0)
        pZipJob->mJobStatus.mStatus = JobStatus::eJobStatus::kFinished;
    else 
        pZipJob->mJobStatus.mStatus = JobStatus::eJobStatus::kError;

        
    zout << L"[==============================================================]\n";
    zout << L"Total Files Skipped:               " << nTotalFilesSkipped << L"\n";

    if (!pZipJob->mbSkipCRC)
    {
        zout << L"Total Files Verified:              " << nTotalFilesUpToDate << L"\n";
        zout << L"Total Bytes Verified:              " << FormatFriendlyBytes(nTotalBytesVerified);
        if (nTotalTimeOnFileVerification > 0)
            zout << L" (Rate:" << (nTotalBytesVerified / 1024) / (nTotalTimeOnFileVerification / 1000) << L"MB/s)";
        zout << L"\n";
    }

    bool bIsHTTPJob = (pZipJob->msPackageURL.substr(0, 4) == L"http");  // if the url starts with L"http" then we're downloading 


    if (nTotalBytesDownloaded > 0 || nTotalFilesUpdated > 0)
    {

        zout << L"Total Files Extracted:             " << nTotalFilesUpdated << L"\n";
        zout << L"Total Folders Created:             " << nTotalFoldersCreated << L"\n";
        zout << L"Total Errors:                      " << nTotalErrors << L"\n";

        if (bIsHTTPJob)
            zout << L"Total Downloaded:                  ";
        else
            zout << L"Total Bytes Extracted:             ";

        zout << FormatFriendlyBytes(nTotalBytesDownloaded);
        
        if (diffMS > 0)
            zout << L" (Rate:" << (nTotalBytesDownloaded / 1024) / (diffMS) << L"MB/s)";

        zout << L"\n";


        zout << L"Total Uncompressed Bytes Written:  " << FormatFriendlyBytes(nTotalWrittenToDisk);
        
        if (diffMS > 0)
            zout << L" (Rate:" << (nTotalWrittenToDisk / 1024) / (diffMS) << L"MB/s)";

        zout << L"\n";
    }
    else
    {
        if (bIsHTTPJob)
            zout << L"No files needed to be downloaded.\n";
        else
            zout << L"No files needed to be extracted.\n";
    }

    if (pZipJob->mbVerbose)
    {
        zout << L"[--------------------------------------------------------------]\n";
        zout << L"Total Job Time:                    " << diffMS << L"\n";
        zout << L"Threads:                           " << pZipJob->mnThreads << L"\n";
        zout << L"[==============================================================]\n";
    }

    pZipJob->mJobStatus.mStatus = JobStatus::kFinished;
}

void ZipJob::RunListJob(void* pContext)
{
    ZipJob* pZipJob = (ZipJob*)pContext;

    wstring sURL = pZipJob->msPackageURL;

    zout << L"List files in Package: " << sURL << L"\n";
    if (!pZipJob->msPattern.empty())
        zout << L"Files that match pattern: \"" << pZipJob->msPattern << L"\"\n";

    tZFilePtr pZFile;
    error_code ec = ZFile::Open(sURL, pZFile, ZFile::kRead);
    if (ec)
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_OpenFailed, L"Failed to open package: \"" + sURL + L"\" error:" + SH::s2w(ec.message()));
        return;
    }

    cZipCD zipCD;
    if (!zipCD.Init(pZFile))
    {
        pZipJob->mJobStatus.SetError(JobStatus::kError_ReadFailed, L"Failed to read Zip Central Directory from package: \"" + sURL + L"\"");
        return;
    }

    zout << zipCD.DumpCD(pZipJob->msPattern, pZipJob->mbVerbose, pZipJob->mOutputFormat);



    pZipJob->mJobStatus.mStatus = JobStatus::kFinished;
}

bool ZipJob::Join()
{
    const uint64_t kMSBetweenReports = 2000;

    std::chrono::time_point<std::chrono::system_clock> timeOfLastReport = std::chrono::system_clock::now();
    while (!IsDone())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        std::chrono::milliseconds elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now() - timeOfLastReport);
        if ((uint64_t)elapsed_ms.count() > kMSBetweenReports && mJobProgress.GetEstimatedSecondsRemaining() > kMSBetweenReports/1000) // don't report any more if there's less than 2 seconds remaining
        {
            zout << mJobProgress.GetPercentageComplete() << L"% Completed. Elapsed:" << mJobProgress.GetElapsedTimeMS() / 1000 << L"s Remaining:~" << mJobProgress.GetEstimatedSecondsRemaining() << L"s Rate:" << FormatFriendlyBytes((int64_t)mJobProgress.GetBytesPerSecond(), SH::kMiB) << L"/s Completed:" << FormatFriendlyBytes((int64_t)mJobProgress.GetBytesProcessed(), SH::kMiB) << L" of " << FormatFriendlyBytes((int64_t)mJobProgress.GetBytesToProcess(), SH::kMiB) << L" \n";
            timeOfLastReport = std::chrono::system_clock::now();
        }
    }

    for (tThreadList::iterator it = mWorkers.begin(); it != mWorkers.end(); it++)
    {
        std::thread* pThread = *it;
        pThread->join();
        delete pThread;
    }

    if (mbVerbose || mJobStatus.mStatus == JobStatus::kError)
        zout << mJobStatus << L"\n";

    mWorkers.clear();

    return true;
}
