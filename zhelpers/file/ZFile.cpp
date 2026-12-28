#include "ZFile.h"
#include "ZFileLocal.h"
#include "ZFileHTTP.h"
#include <cstring>
#include <regex>
#include <future>
#include <mutex>
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/DebugHelpers.h"
#include "zhelpers/FileHelpers.h"
#include "zhelpers/ZPath.h"
#include <filesystem>

#ifdef _WIN64
#else
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace std;
namespace fs = std::filesystem;

namespace ZFile
{

    // Factory
    std::error_code Open(const ZPath& path, tZFilePtr& pFile, uint32_t flags)
    {
    #ifdef ENABLE_HTTP
        if (path.IsHTTP())
        {
            pFile.reset(new ZFileHTTP());
        }
        else
    #endif
        {
            pFile.reset(new ZFileLocal());
        }

        const std::error_code ec = pFile->OpenInternal(path, flags);
        if (ec)
            pFile.reset();  // never hand back a live pointer to a file that failed to open

        return ec;
    }


    // Factory over an already-open OS handle. The handle is adopted, not owned: closing the
    // returned ZFile leaves it open and the caller stays responsible for it. Always a local file:
    // a bare handle carries no URL to dispatch on.
    std::error_code Open(file_handle_t hFile, tZFilePtr& pFile, uint32_t flags)
    {
        if (hFile == DEFAULT_HANDLE)
            return make_error_code(errc::invalid_argument);

        ZFileLocal* pLocal = new ZFileLocal();
        pFile.reset(pLocal);

        const std::error_code ec = pLocal->OpenInternal(hFile, flags);
        if (ec)
        {
            zout << L"Error opening file by handle: " << ec.message() << L"\n";
            pFile.reset();
            return ec;
        }

        return {};
    }


    ZFileBase::ZFileBase() : mOpenFlags(kRead), mnFileSize(0), mnReadOffset(0), mnWriteOffset(0)
    {
    }

    // Whole-file read that is correct for any backend: size, then one positional read. Backends where
    // asking for the size costs a round trip override it (see ZFileHTTP::ReadWholeFile).
    error_code ZFileBase::ReadWholeFile(std::vector<uint8_t>& outData)
    {
        outData.clear();

        const int64_t nSize = GetFileSize();
        if (nSize < 0)
        {
            mLastError = ZError::eFile::Unknown;
            return mLastError;
        }

        if (nSize == 0)
        {
            mLastError.clear();
            return mLastError;
        }

        outData.resize((size_t)nSize);

        int64_t nBytesRead = 0;
        mLastError = Read((int64_t)0, nSize, outData.data(), nBytesRead);
        if (!mLastError && nBytesRead != nSize)
            mLastError = std::make_error_code(std::errc::io_error);

        if (mLastError)
            outData.clear();    // never hand back a partially filled buffer alongside an error

        return mLastError;
    }

}; // end namespace ZFile