// MIT License
// Copyright 2019-2026 Alex Zvenigorodsky
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// 
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include "ZipHeaders.h"
#include <time.h>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <iomanip>
#include "zhelpers/FileHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/LoggingHelpers.h"

using namespace std;
using namespace ZFile;

#define RETURN_ON_ERROR(ec) { if (ec) { OUT_ERR(ec.message() << "\n"); return false; } }


wstring cExtensibleFieldEntry::HeaderToString()
{
    switch (mnHeader)
    {
    case 0x0001:    return L"0x01-Zip64 extended information extra field";
    case 0x0007:    return L"0x07-AV Info";
    case 0x0008:    return L"0x08-Reserved for extended language encoding data(PFS)";
    case 0x0009:    return L"0x09-OS/2";
    case 0x000a:    return L"0x0a-NTFS";
    case 0x000c:    return L"0x0c-OpenVMS";
    case 0x000d:    return L"0x0d-UNIX";
    case 0x000e:    return L"0x0e-Reserved for file stream and fork descriptors";
    case 0x000f:    return L"0x0f-Patch Descriptor";
    case 0x0014:    return L"0x14-PKCS#7 Store for X.509 Certificates";
    case 0x0015:    return L"0x15-X.509 Certificate ID and Signature for individual file";
    case 0x0016:    return L"0x16-X.509 Certificate ID for Central Directory";
    case 0x0017:    return L"0x17-Strong Encryption Header";
    case 0x0018:    return L"0x18-Record Management Controls";
    case 0x0019:    return L"0x19-PKCS#7 Encryption Recipient Certificate List";
    case 0x0065:    return L"0x65-IBM S / 390 (Z390), AS / 400 (I400)attributes-uncompressed";
    case 0x0066:    return L"0x66-Reserved for IBM S / 390 (Z390), AS / 400 (I400)attributes - compressed";
    case 0x4690:    return L"0x4690-POSZIP 4690 (reserved)";
    }

    return L"";
}

cExtensibleFieldEntry::cExtensibleFieldEntry(const cExtensibleFieldEntry& from)
{
    mnHeader = from.mnHeader;
    mnSize = from.mnSize;
    if (mnSize > 0)
    {
        mpData = from.mpData;
    }
}


wstring cExtensibleFieldEntry::ToString()
{
    return L"Header:" + HeaderToString() + L" Size:" + to_wstring(mnSize) + L" Data: [" + SH::FromBin(mpData.get(), mnSize) + L"]";
}

bool ParseExtendedFields(uint8_t* pSearch, int32_t nSize, tExtensibleFieldList& list)
{
    uint8_t* pEnd = pSearch + nSize;
    while (pSearch < pEnd)
    {
        cExtensibleFieldEntry entry;

        entry.mnHeader = *((uint16_t*)(pSearch));
        entry.mnSize = *((uint16_t*)(pSearch + 2));

        if (entry.mnSize > 0)
        {
            entry.mpData.reset(new uint8_t[entry.mnSize]);
            memcpy(entry.mpData.get(), pSearch + 4, entry.mnSize);
        }

        list.push_back(entry);
        pSearch += sizeof(uint16_t) + sizeof(uint16_t) + entry.mnSize;
    }

    return true;
}

bool cLocalFileHeader::ParseRaw(uint8_t* pBuffer, uint32_t& nNumBytesProcessed)
{
    mLocalFileTag = *((uint32_t*)pBuffer);
    if (mLocalFileTag != kZipLocalFileHeaderTag)
    {
        zout << L"Couldn't read LocalFileHeader signature.\n";
        return false;
    }

    mMinVersionToExtract = *((uint16_t*)(pBuffer + 4));
    mGeneralPurposeBitFlag = *((uint16_t*)(pBuffer + 6));
    mCompressionMethod = *((uint16_t*)(pBuffer + 8));
    mLastModificationTime = *((uint16_t*)(pBuffer + 10));
    mLastModificationDate = *((uint16_t*)(pBuffer + 12));
    mCRC32 = *((uint32_t*)(pBuffer + 14));
    mCompressedSize = *((uint32_t*)(pBuffer + 18));
    mUncompressedSize = *((uint32_t*)(pBuffer + 22));
    mFilenameLength = *((uint16_t*)(pBuffer + 26));
    mExtraFieldLength = *((uint16_t*)(pBuffer + 28));
    mFilename.assign((char*)(pBuffer + kStaticDataSize), mFilenameLength);

    uint8_t* pSearch = pBuffer + kStaticDataSize + mFilenameLength;
    ParseExtendedFields(pSearch, mExtraFieldLength, mExtensibleFieldList);

    uint8_t* pExtraFieldEnd = pSearch + mExtraFieldLength;
    while (pSearch < pExtraFieldEnd)
    {
        uint16_t nTag = *((uint16_t*)pSearch);
        if (nTag == kZipExtraFieldZip64ExtendedInfoTag)
        {
            pSearch += sizeof(uint16_t);        // skip the 16 bit tag
            pSearch += sizeof(uint16_t);        // skip the size of this extended field

            if (mUncompressedSize == 0xffffffff)
            {
                mUncompressedSize = *((uint64_t*)(pSearch));
                pSearch += sizeof(uint64_t);
            }

            if (mCompressedSize == 0xffffffff)
            {
                mCompressedSize = *((uint64_t*)(pSearch));
                pSearch += sizeof(uint64_t);
            }

            break;
        }

        uint16_t nFieldBlock = *((uint16_t*)(pSearch + sizeof(uint16_t)));
        pSearch += (nFieldBlock + sizeof(uint32_t));        // past the tag
    }

    nNumBytesProcessed = kStaticDataSize + mFilenameLength + mExtraFieldLength;
    return true;
}

wstring cLocalFileHeader::FieldNames(eToStringFormat format)
{
    return FormatStrings(format, L"MinVersionToExtract", L"GeneralPurposeBitFlag", L"CompressionMethod", L"LastModificationTime", L"LastModificationDate", L"CRC32", L"CompressedSize", L"UncompressedSize", L"FilenameLength", L"ExtraFieldLength", L"Filename", L"ExtraField");
}

wstring cLocalFileHeader::ToString(eToStringFormat format)
{
    wstring sExtendedFields;
    for (tExtensibleFieldList::iterator it = mExtensibleFieldList.begin(); it != mExtensibleFieldList.end(); it++)
        sExtendedFields += (*it).ToString() + L" ";

    return FormatStrings(format,
        to_wstring(mMinVersionToExtract),
        to_wstring(mGeneralPurposeBitFlag),
        to_wstring(mCompressionMethod),
        to_wstring(mLastModificationTime),
        to_wstring(mLastModificationDate),
        SH::ToHexString(mCRC32),
        to_wstring(mCompressedSize),
        to_wstring(mUncompressedSize),
        to_wstring(mFilenameLength),
        to_wstring(mExtraFieldLength),
        s2w(mFilename),
        sExtendedFields);
}

bool cLocalFileHeader::Read(tZFilePtr file, uint64_t nOffsetToLocalFileHeader, uint32_t& nNumBytesProcessed)
{
    // First we calculate how much data we need to read the LocalFileHeader
    // The LocalFileHeader is a static size of 30 bytes + FileNameLength + ExtraFieldLength which are stored at offset 26 and 28 respectively.
    const int64_t kOffsetToFilenameLength = 26;

    uint16_t nFilenameLength;
    uint16_t nExtraFieldLength;

    int64_t nNumRead;

    RETURN_ON_ERROR(file->Read((int64_t)nOffsetToLocalFileHeader + kOffsetToFilenameLength, 2, (uint8_t*)&nFilenameLength, nNumRead));
    RETURN_ON_ERROR(file->Read((int64_t)nOffsetToLocalFileHeader + kOffsetToFilenameLength + 2, 2, (uint8_t*)&nExtraFieldLength, nNumRead));

    uint32_t nLocalFileHeaderRawSize = kStaticDataSize + nFilenameLength + nExtraFieldLength;

    vector<uint8_t> buffer(nLocalFileHeaderRawSize);

    RETURN_ON_ERROR(file->Read((int64_t)nOffsetToLocalFileHeader, (int64_t)nLocalFileHeaderRawSize, buffer.data(), nNumRead));

    ParseRaw(buffer.data(), nNumBytesProcessed);
    return true;
}



bool cLocalFileHeader::Write(tZFilePtr file, uint64_t nOffsetToLocalFileHeader)
{
    int64_t nWritten = 0;
    RETURN_ON_ERROR(file->Write((int64_t)nOffsetToLocalFileHeader, sizeof(uint32_t), (uint8_t*)&mLocalFileTag, nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mMinVersionToExtract, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mGeneralPurposeBitFlag, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCompressionMethod, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mLastModificationTime, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mLastModificationDate, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCRC32, sizeof(uint32_t), nWritten));

    uint16_t nExtraFieldLengthToWrite = kExtendedFieldLength;
    uint16_t nExtendedFieldLengthToWrite = kExtendedFieldLength - sizeof(uint16_t) - sizeof(uint16_t);

    uint32_t nNegOne = (uint32_t)-1;
    RETURN_ON_ERROR(file->Write((uint8_t*)&nNegOne, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&nNegOne, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mFilenameLength, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&nExtraFieldLengthToWrite, sizeof(uint16_t), nWritten));

    // write the filename
    RETURN_ON_ERROR(file->Write((uint8_t*)mFilename.c_str(), mFilenameLength, nWritten));

    // now write the extra field
    RETURN_ON_ERROR(file->Write((uint8_t*)&kZipExtraFieldZip64ExtendedInfoTag, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&nExtendedFieldLengthToWrite, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mUncompressedSize, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCompressedSize, sizeof(uint64_t), nWritten));

    return true;
}

uint64_t cLocalFileHeader::Size()
{
    return kStaticDataSize + mFilenameLength + kExtendedFieldLength;
}

bool cEndOfCDRecord::ParseRaw(uint8_t* pBuffer, uint32_t& nNumBytesProcessed)
{
    mEndOfCDRecTag = *((uint32_t*)pBuffer);
    if (mEndOfCDRecTag != kZipEndofCDTag)
    {
        zout << L"Couldn't parse EndOfCDRecord\n";
        return false;
    }

    mDiskNum = *((uint16_t*)(pBuffer + 4));
    mDiskNumOfCD = *((uint16_t*)(pBuffer + 6));
    mNumCDRecordsThisDisk = *((uint16_t*)(pBuffer + 8));
    mNumTotalRecords = *((uint16_t*)(pBuffer + 10));
    mNumBytesOfCD = *((uint32_t*)(pBuffer + 12));
    mCDStartOffset = *((uint32_t*)(pBuffer + 16));
    mNumBytesOfComment = *((uint16_t*)(pBuffer + 20));
    mComment.assign((char*)(pBuffer + 22), mNumBytesOfComment);

    nNumBytesProcessed = 22 + (uint32_t)mNumBytesOfComment;   // end of comment
    return true;
}

bool cEndOfCDRecord::Write(tZFilePtr file)
{
    int64_t nWritten;
    RETURN_ON_ERROR(file->SeekWrite(file->GetFileSize()));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mEndOfCDRecTag, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mDiskNum, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mDiskNumOfCD, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumCDRecordsThisDisk, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumTotalRecords, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumBytesOfCD, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCDStartOffset, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumBytesOfComment, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)mComment.c_str(), (uint32_t)mComment.length(), nWritten));

    return true;
}


wstring cEndOfCDRecord::FieldNames(eToStringFormat format)
{
    return FormatStrings(format, L"DiskNum", L"DiskNumOfCD", L"NumCDRecordsThisDisk", L"NumTotalRecords", L"NumBytesOfCD", L"CDStartOffset", L"NumBytesOfComment", L"Comment");
}

wstring cEndOfCDRecord::ToString(eToStringFormat format)
{
    return FormatStrings(format,
        to_wstring(mDiskNum),
        to_wstring(mDiskNumOfCD),
        to_wstring(mNumCDRecordsThisDisk),
        to_wstring(mNumTotalRecords),
        to_wstring(mNumBytesOfCD),
        to_wstring(mCDStartOffset),
        to_wstring(mNumBytesOfComment),
        s2w(mComment));
}



cZip64EndOfCDRecord::~cZip64EndOfCDRecord()
{
    delete[] mpZip64ExtensibleDataSector;       // delete any allocated buffer if it exists.  Safe to do if null.
}

bool cZip64EndOfCDRecord::ParseRaw(uint8_t* pBuffer, uint32_t& nNumBytesProcessed)
{
    mZip64EndOfCDRecTag = *((uint32_t*)pBuffer);

    if (mZip64EndOfCDRecTag != kZip64EndofCDTag)
    {
        zout << L"Couldn't parse Zip64EndOfCDRecord\n";
        return false;
    }

    mSizeOfZiP64EndOfCDRecord = *((uint64_t*)(pBuffer + 4));
    mVersionMadeBy = *((uint16_t*)(pBuffer + 12));
    mMinVersionToExtract = *((uint16_t*)(pBuffer + 14));
    mDiskNum = *((uint32_t*)(pBuffer + 16));
    mDiskNumOfCD = *((uint32_t*)(pBuffer + 20));
    mNumCDRecordsThisDisk = *((uint64_t*)(pBuffer + 24));
    mNumTotalRecords = *((uint64_t*)(pBuffer + 32));
    mNumBytesOfCD = *((uint64_t*)(pBuffer + 40));
    mCDStartOffset = *((uint64_t*)(pBuffer + 48));

    mnDerivedSizeOfExtensibleDataSector = (uint32_t)(mSizeOfZiP64EndOfCDRecord + 12 - 56);
    if (mnDerivedSizeOfExtensibleDataSector > 0)
    {
        mpZip64ExtensibleDataSector = new uint8_t[mnDerivedSizeOfExtensibleDataSector];
        memcpy(mpZip64ExtensibleDataSector, pBuffer + 56, mnDerivedSizeOfExtensibleDataSector);
    }
    else
    {
        mpZip64ExtensibleDataSector = NULL;
    }

    nNumBytesProcessed = sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint16_t) + sizeof(uint16_t) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint64_t) + sizeof(uint64_t) + sizeof(uint64_t) + sizeof(uint32_t) + mnDerivedSizeOfExtensibleDataSector;

    return true;
}

bool cZip64EndOfCDRecord::Write(tZFilePtr file)
{
    int64_t nWritten;
    RETURN_ON_ERROR(file->SeekWrite(file->GetFileSize()));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mZip64EndOfCDRecTag, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mSizeOfZiP64EndOfCDRecord, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mVersionMadeBy, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mMinVersionToExtract, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mDiskNum, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mDiskNumOfCD, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumCDRecordsThisDisk, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumTotalRecords, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumBytesOfCD, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCDStartOffset, sizeof(uint64_t), nWritten));

    if (mpZip64ExtensibleDataSector)
    {
        RETURN_ON_ERROR(file->Write((uint8_t*)mpZip64ExtensibleDataSector, mnDerivedSizeOfExtensibleDataSector, nWritten));
    }

    return true;
}

wstring cZip64EndOfCDRecord::FieldNames(eToStringFormat format)
{
    return FormatStrings(format, L"SizeOfZiP64EndOfCDRecord", L"VersionMadeBy", L"MinVersionToExtract", L"DiskNum", L"DiskNumOfCD", L"NumCDRecordsThisDisk", L"NumTotalRecords", L"NumBytesOfCD", L"CDStartOffset", L"nDerivedSizeOfExtensibleDataSector");
}

wstring cZip64EndOfCDRecord::ToString(eToStringFormat format)
{
    return FormatStrings(format,
        to_wstring(mSizeOfZiP64EndOfCDRecord),
        to_wstring(mVersionMadeBy),
        to_wstring(mMinVersionToExtract),
        to_wstring(mDiskNum),
        to_wstring(mDiskNumOfCD),
        to_wstring(mNumCDRecordsThisDisk),
        to_wstring(mNumTotalRecords),
        to_wstring(mNumBytesOfCD),
        to_wstring(mCDStartOffset),
        to_wstring(mnDerivedSizeOfExtensibleDataSector));
}



bool cZip64EndOfCDLocator::ParseRaw(uint8_t* pBuffer, uint32_t& nNumBytesProcessed)
{
    mZip64EndOfCDLocatorTag = *((uint32_t*)pBuffer);
    if (mZip64EndOfCDLocatorTag != kZip64EndofCDLocatorTag)
    {
        zout << L"Couldn't parse CD Header Tag\n";
        return false;
    }

    mDiskNumOfCD = *((uint32_t*)(pBuffer + 4));
    mZip64EndofCDOffset = *((uint64_t*)(pBuffer + 8));
    mNumTotalDisks = *((uint32_t*)(pBuffer + 16));

    nNumBytesProcessed = sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint32_t);

    return true;
}

bool cZip64EndOfCDLocator::Write(tZFilePtr file)
{
    int64_t nWritten;
    RETURN_ON_ERROR(file->Write((uint8_t*)&mZip64EndOfCDLocatorTag, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mDiskNumOfCD, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mZip64EndofCDOffset, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mNumTotalDisks, sizeof(uint32_t), nWritten));

    return true;
}

wstring cZip64EndOfCDLocator::FieldNames(eToStringFormat format)
{
    return FormatStrings(format, L"DiskNumOfCD", L"Zip64EndofCDOffset", L"NumTotalDisks");
}

wstring cZip64EndOfCDLocator::ToString(eToStringFormat format)
{
    return FormatStrings(format, to_wstring(mDiskNumOfCD), to_wstring(mZip64EndofCDOffset), to_wstring(mNumTotalDisks));
}

bool cCDFileHeader::ParseRaw(uint8_t* pBuffer, uint32_t& nNumBytesProcessed)
{
    mCDTag = *((uint32_t*)pBuffer);
    if (mCDTag != kZipCDTag)
    {
        zout << L"Couldn't parse CD Header Tag\n";
        return false;
    }

    mVersionMadeBy = *((uint16_t*)(pBuffer + 4));
    mMinVersionToExtract = *((uint16_t*)(pBuffer + 6));
    mGeneralPurposeBitFlag = *((uint16_t*)(pBuffer + 8));
    mCompressionMethod = *((uint16_t*)(pBuffer + 10));
    mLastModificationTime = *((uint16_t*)(pBuffer + 12));
    mLastModificationDate = *((uint16_t*)(pBuffer + 14));
    mCRC32 = *((uint32_t*)(pBuffer + 16));
    mCompressedSize = *((uint32_t*)(pBuffer + 20));
    mUncompressedSize = *((uint32_t*)(pBuffer + 24));
    mFilenameLength = *((uint16_t*)(pBuffer + 28));
    mExtraFieldLength = *((uint16_t*)(pBuffer + 30));
    mFileCommentLength = *((uint16_t*)(pBuffer + 32));
    mDiskNumFileStart = *((uint16_t*)(pBuffer + 34));
    mInternalFileAttributes = *((uint16_t*)(pBuffer + 36));
    mExternalFileAttributes = *((uint32_t*)(pBuffer + 38));
    mLocalFileHeaderOffset = *((uint32_t*)(pBuffer + 42));
    mFileName.assign((char*)pBuffer + kStaticDataSize, mFilenameLength);
    mFileComment.assign((char*)pBuffer + kStaticDataSize + mFilenameLength + mExtraFieldLength, mFileCommentLength);

    uint8_t* pSearch = pBuffer + kStaticDataSize + mFilenameLength;

    ParseExtendedFields(pSearch, mExtraFieldLength, mExtensibleFieldList);

    uint8_t* pExtraFieldEnd = pSearch + mExtraFieldLength;
    while (pSearch < pExtraFieldEnd)
    {
        uint16_t nTag = *((uint16_t*)pSearch);
        if (nTag == kZipExtraFieldZip64ExtendedInfoTag)
        {
            pSearch += sizeof(uint16_t);        // skip the 16 bit tag
            pSearch += sizeof(uint16_t);        // skip the size of this extended field

            if (mUncompressedSize == 0xffffffff)
            {
                mUncompressedSize = *((uint64_t*)(pSearch));
                pSearch += sizeof(uint64_t);
            }

            if (mCompressedSize == 0xffffffff)
            {
                mCompressedSize = *((uint64_t*)(pSearch));
                pSearch += sizeof(uint64_t);
            }

            if (mLocalFileHeaderOffset == 0xffffffff)
            {
                mLocalFileHeaderOffset = *((uint64_t*)(pSearch));
                pSearch += sizeof(uint64_t);
            }

            break;
        }
        else if (nTag == kZipExtraFieldUnicodePathTag)
        {
            zout << L"found unicode path tag";
            // Unicode path isn't parsed
        }
        else if (nTag == kZipExtraFieldUnicodeCommentTag)
        {
            zout << L"found unicode comment tag";
            // Unicode comment isn't parsed
        }

        uint16_t nFieldBlock = *((uint16_t*)(pSearch + sizeof(uint16_t)));
        pSearch += (nFieldBlock + sizeof(uint32_t));        // past the tag
    }

    nNumBytesProcessed = 46 + (uint32_t)mFilenameLength + (uint32_t)mExtraFieldLength + (uint32_t)mFileCommentLength;
    return true;
}

bool cCDFileHeader::Write(tZFilePtr file)
{
    int64_t nWritten;
    RETURN_ON_ERROR(file->SeekWrite(file->GetFileSize()));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCDTag, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mVersionMadeBy, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mMinVersionToExtract, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mGeneralPurposeBitFlag, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCompressionMethod, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mLastModificationTime, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mLastModificationDate, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCRC32, sizeof(uint32_t), nWritten));

    uint32_t nNegOne = (uint32_t)-1;
    RETURN_ON_ERROR(file->Write((uint8_t*)&nNegOne, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&nNegOne, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mFilenameLength, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&kExtraFieldLength, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mFileCommentLength, sizeof(uint16_t), nWritten));

    uint16_t n16NegOne = 0xffff;
    RETURN_ON_ERROR(file->Write((uint8_t*)&n16NegOne, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mInternalFileAttributes, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mExternalFileAttributes, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&nNegOne, sizeof(uint32_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)mFileName.c_str(), mFilenameLength, nWritten));

    // now write the extra field
    RETURN_ON_ERROR(file->Write((uint8_t*)&kZipExtraFieldZip64ExtendedInfoTag, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&kExtendedFieldLength, sizeof(uint16_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mUncompressedSize, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mCompressedSize, sizeof(uint64_t), nWritten));
    RETURN_ON_ERROR(file->Write((uint8_t*)&mLocalFileHeaderOffset, sizeof(uint64_t), nWritten));
    uint32_t nDiskNum = mDiskNumFileStart;
    RETURN_ON_ERROR(file->Write((uint8_t*)&nDiskNum, sizeof(uint32_t), nWritten));

    RETURN_ON_ERROR(file->Write((uint8_t*)mFileComment.c_str(), mFileCommentLength, nWritten));

    return true;
}

uint64_t cCDFileHeader::Size()
{
    return kStaticDataSize + mFilenameLength + mFileCommentLength + kExtraFieldLength;
}


wstring cCDFileHeader::FieldNames(eToStringFormat format)
{
    return FormatStrings(format, L"FileName", L"CompressedSize", L"UncompressedSize", L"LocalFileHeaderOffset", L"CRC32", L"VersionMadeBy", L"MinVersionToExtract", L"GeneralPurposeBitFlag", L"CompressionMethod", L"LastModificationTime", L"LastModificationDate", L"FilenameLength", L"ExtraFieldLength", L"FileCommentLength", L"DiskNumFileStart", L"InternalFileAttributes", L"ExternalFileAttributes", L"ExtraField", L"FileComment");
}

wstring cCDFileHeader::ToString(eToStringFormat format)
{
    wstring sExtendedFields;
    for (tExtensibleFieldList::iterator it = mExtensibleFieldList.begin(); it != mExtensibleFieldList.end(); it++)
        sExtendedFields += (*it).ToString() + L" ";

    return FormatStrings(format, wstring(L"\"" + s2w(mFileName) + L"\""),
        to_wstring(mCompressedSize),
        to_wstring(mUncompressedSize),
        to_wstring(mLocalFileHeaderOffset),
        SH::ToHexString(mCRC32),
        to_wstring(mVersionMadeBy),
        to_wstring(mMinVersionToExtract),
        to_wstring(mGeneralPurposeBitFlag),
        to_wstring(mCompressionMethod),
        to_wstring(mLastModificationTime),
        to_wstring(mLastModificationDate),
        to_wstring(mFilenameLength),
        to_wstring(mExtraFieldLength),
        to_wstring(mFileCommentLength),
        to_wstring(mDiskNumFileStart),
        to_wstring(mInternalFileAttributes),
        to_wstring(mExternalFileAttributes),
        sExtendedFields,
        wstring(L"\"" + s2w(mFileComment) + L"\""));
}



cZipCD::cZipCD()
{
    mbInitted = false;
    mbIsZip64 = false;
}

cZipCD::~cZipCD()
{
}

bool cZipCD::Init(tZFilePtr file)
{
    // Find the end of CD Record
    const int32_t kMaxSizeOfCDRec = 1024;

    std::streampos nZipFileSize = file->GetFileSize();

    int32_t nReadSizeofCDRec = kMaxSizeOfCDRec;
    if (nReadSizeofCDRec > nZipFileSize)
        nReadSizeofCDRec = (int32_t)nZipFileSize;

    int64_t nSeekPosition = nZipFileSize - std::streampos(nReadSizeofCDRec);

    vector<uint8_t> buf((size_t)nReadSizeofCDRec);

                                                       // fill the buffer with the end of the zip file
    int64_t nBytesRead = 0;
    error_code ec = file->Read(nSeekPosition, nReadSizeofCDRec, buf.data(), nBytesRead);
    if (ec)
    {
        zout << L"Failed to read " << nReadSizeofCDRec << L" bytes for End of CD Record.\n";
        return false;
    }

    bool bFoundEndOfCDRecord = false;
    for (int64_t nSeek = (int64_t)nReadSizeofCDRec - (int64_t)sizeof(kZipEndofCDTag); nSeek >= 0; nSeek--)
    {
        uint32_t* pTag = (uint32_t*)(buf.data() + nSeek);
        if (*pTag == kZipEndofCDTag)
        {
            // Found a 32 bit tag
            uint32_t nNumBytesProcessed = 0;
            mEndOfCDRecord.ParseRaw(buf.data() + nSeek, nNumBytesProcessed);
            bFoundEndOfCDRecord = true;
            break;
        }
    }

    if (!bFoundEndOfCDRecord)
    {
        zout << L"Couldn't find End of CD Tag\n";
        return false;
    }


    // Now look for ZiP64 End of CD Directory Locator
    bool bFoundZip64EndOfCDLocator = false;
    for (int64_t nSeek = (int64_t)nReadSizeofCDRec - (int64_t)sizeof(kZip64EndofCDLocatorTag); nSeek >= 0; nSeek--)
    {
        uint32_t* pTag = (uint32_t*)(buf.data() + nSeek);
        if (*pTag == kZip64EndofCDLocatorTag)
        {
            // Found
            uint32_t nNumBytesProcessed = 0;
            mZip64EndOfCDLocator.ParseRaw(buf.data() + nSeek, nNumBytesProcessed);
            bFoundZip64EndOfCDLocator = true;
            break;
        }
    }

    // Found a Zip64 locator, now read zip64 end of CD record
    if (bFoundZip64EndOfCDLocator)
    {
        for (int64_t nSeek = (int64_t)nReadSizeofCDRec - (int64_t)sizeof(kZip64EndofCDTag); nSeek >= 0; nSeek--)
        {
            uint32_t* pTag = (uint32_t*)(buf.data() + nSeek);
            if (*pTag == kZip64EndofCDTag)
            {
                uint32_t nNumBytesProcessed = 0;
                mZip64EndOfCDRecord.ParseRaw(buf.data() + nSeek, nNumBytesProcessed);

                mbIsZip64 = true;       // Treat archive as zip64
                break;
            }
        }
    }


    uint64_t nOffsetOfCD = mEndOfCDRecord.mCDStartOffset;
    uint64_t nCDBytes = mEndOfCDRecord.mNumBytesOfCD;       // central directory
    uint64_t nCDRecords = mEndOfCDRecord.mNumTotalRecords;
    if (mbIsZip64)
    {
        nOffsetOfCD = mZip64EndOfCDRecord.mCDStartOffset;
        nCDBytes = (uint32_t)mZip64EndOfCDRecord.mNumBytesOfCD;
        nCDRecords = mZip64EndOfCDRecord.mNumTotalRecords;
    }


    const uint32_t kMaxReasonableCDBytes = 64 * 1024 * 1024;    // 64 megs is far beyond any reasonable central directory
    if ((uint32_t)nCDBytes > kMaxReasonableCDBytes)
    {
        zout << L"CD Size read as " << nCDBytes << L" which exceeds the maximum accepted of " << kMaxReasonableCDBytes << L".  If this assumpiton was unreasonable then the author of this code humbly apologizes.\n";
        return false;
    }

    ///////////////////////

    buf.resize(nCDBytes);
    // fill the buffer with the raw CD data
    if (file->Read((int64_t)nOffsetOfCD, (int64_t)nCDBytes, buf.data(), nBytesRead))
    {
        zout << L"Failed to read " << nCDBytes << L" bytes for the CD.\n";
        return false;
    }



    int32_t nBufOffset = 0;
    for (size_t i = 0; i < nCDRecords; i++)
    {
        cCDFileHeader fileHeader;
        uint32_t nNumBytesProcessed = 0;

        fileHeader.ParseRaw(buf.data() + nBufOffset, nNumBytesProcessed);
        nBufOffset += nNumBytesProcessed;

        mCDFileHeaderList.push_back(fileHeader);
    }

    mbInitted = true;
    return true;
}


uint64_t cZipCD::GetNumTotalFiles()
{
    uint64_t nTotal = 0;
    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& file = *it;
        if (file.mUncompressedSize > 0)
            nTotal++;
    }

    return nTotal;
}

uint64_t cZipCD::GetNumTotalFolders()
{
    uint64_t nTotal = 0;
    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& file = *it;
        if (file.mUncompressedSize == 0 && file.mCompressedSize == 0)
            nTotal++;
    }

    return nTotal;
}

uint64_t cZipCD::GetTotalCompressedBytes()
{
    uint64_t nTotal = 0;
    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& file = *it;
        nTotal += file.mCompressedSize;
    }

    return nTotal;
}

uint64_t cZipCD::GetTotalUncompressedBytes()
{
    uint64_t nTotal = 0;
    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& file = *it;
        nTotal += file.mUncompressedSize;
    }

    return nTotal;
}



bool cZipCD::ComputeCDRecords(uint64_t nStartOfCDOffset)
{
    // Only single "disk" archives are supported
    mEndOfCDRecord.mComment = "Test comment!";
    mEndOfCDRecord.mNumBytesOfComment = 13;
    mEndOfCDRecord.mNumBytesOfCD = (uint32_t)Size();
    mEndOfCDRecord.mNumTotalRecords = (uint16_t)mCDFileHeaderList.size();
    mEndOfCDRecord.mNumCDRecordsThisDisk = mEndOfCDRecord.mNumTotalRecords;
    mEndOfCDRecord.mCDStartOffset = 0xffffffff;

    mZip64EndOfCDRecord.mSizeOfZiP64EndOfCDRecord = mZip64EndOfCDRecord.Size();
    mZip64EndOfCDRecord.mNumCDRecordsThisDisk = mCDFileHeaderList.size();
    mZip64EndOfCDRecord.mNumTotalRecords = mCDFileHeaderList.size();
    mZip64EndOfCDRecord.mNumBytesOfCD = Size();
    mZip64EndOfCDRecord.mCDStartOffset = nStartOfCDOffset;

    return true;
}


uint64_t cZipCD::Size()
{
    uint64_t nSize = 0;
    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& cdFileHeader = *it;
        nSize += cdFileHeader.Size();
    }

    nSize += mEndOfCDRecord.Size();
    nSize += mZip64EndOfCDLocator.Size();
    nSize += mZip64EndOfCDRecord.Size();

    return nSize;
}

wstring cZipCD::DumpCD(const wstring& sPattern, bool bVerbose, eToStringFormat format)
{
    wostringstream out;
    int32_t nIndex = 0;
    if (bVerbose)
    {
        out << NextLine(format);
        out << L"Package Central Directory";
        out << NextLine(format);
    }

    out << NextLine(format);

    uint32_t nPatternMatchingFiles = 0;

    // CD Entries
    if (bVerbose)
    {
        out << NextLine(format);
        out << L"List of Files";
    }

    if (format == kHTML)
        out << L"<table border='1'>\n";
    if (bVerbose)
    {
        out << cCDFileHeader::FieldNames(format).c_str();
        out << NextLine(format);
    }

    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& cdFileHeader = *it;

        if (FH::FNMatch(sPattern, s2w(cdFileHeader.mFileName).c_str()))
        {
            nPatternMatchingFiles++;
            if (bVerbose)
                out << cdFileHeader.ToString(format).c_str();
            else
                out << cdFileHeader.mFileName.c_str() << NextLine(format);
        }

        nIndex++;
    }

    if (format == kHTML)
        out << L"</table>\n";

    out << NextLine(format);

    if (bVerbose)
    {
        // CD Stats
        if (format == kHTML)
            out << L"<table border='1'>\n";

        out << FormatStrings(format, L"Total Files", L"Total Folders", L"Total Compressed Size", L"Total Uncompressed Size", L"Compression Ratio");
        out << FormatStrings(format, to_wstring(GetNumTotalFiles()), to_wstring(GetNumTotalFolders()), to_wstring(GetTotalCompressedBytes()), to_wstring(GetTotalUncompressedBytes()), to_wstring((double)GetTotalCompressedBytes() / (double)GetTotalUncompressedBytes()));

        if (format == kHTML)
            out << L"</table>\n";
    }

    // If a pattern was specified then provide stats
    if (!sPattern.empty())
    {
        out << L"Found " << nPatternMatchingFiles << L" out of " << GetNumTotalFiles() + GetNumTotalFolders() << L" matching pattern: \"" << sPattern.c_str() << L"\"\n";
    }


    out << NextLine(format);
    return out.str();
}

bool cZipCD::GetFileHeader(const string& sFilename, cCDFileHeader& fileHeader)
{
    if (!mbInitted)
        return false;

    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& cdFileHeader = *it;
        if (cdFileHeader.mFileName == sFilename)
        {
            fileHeader = *it;
            return true;
        }
    }

    return false;
}

bool cZipCD::Write(tZFilePtr file)
{
    bool bSuccess = true;

    for (tCDFileHeaderList::iterator it = mCDFileHeaderList.begin(); it != mCDFileHeaderList.end(); it++)
    {
        cCDFileHeader& cdFileHeader = *it;
        bSuccess &= cdFileHeader.Write(file);
    }

    // Write Zip64 End of CD Record
    // but first record the offset to it
    mZip64EndOfCDLocator.mZip64EndofCDOffset = (uint64_t)file->GetFileSize();

    bSuccess &= mZip64EndOfCDRecord.Write(file);

    // Write Zip64 End of CD Locator
    bSuccess &= mZip64EndOfCDLocator.Write(file);

    // Write End of CD Record
    bSuccess &= mEndOfCDRecord.Write(file);

    return bSuccess;
}
