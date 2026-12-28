#include "Registry.h"
#include <assert.h>
#include <iostream>
#include <chrono>
#include <filesystem>
#include <thread>
#include "zhelpers/FileHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/LoggingHelpers.h"

using namespace std;

namespace REG
{
    void Registry::SetFilename(const std::string& sFilename)
    {
        const std::lock_guard<std::mutex> saveLock(mSaveMutex);
        msRegistryFilename = sFilename;
    }

    bool Registry::Load()
    {
        const std::lock_guard<std::mutex> saveLock(mSaveMutex);
        const std::filesystem::path path(msRegistryFilename);

        std::error_code ec;
        const std::filesystem::file_status status = std::filesystem::status(path, ec);
        if (status.type() == std::filesystem::file_type::not_found)
        {
            mbUnreadable = false;
            zout << L"WARNING: No registry file:" << SH::s2w(msRegistryFilename) << L"\n";
            return false;
        }

        std::vector<uint8_t> data;
        mbUnreadable = !FH::ReadWholeFile(path, data);
        for (int i = 0; mbUnreadable && i < 5; i++)     // a backup or a virus scan may have it for a moment
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            mbUnreadable = !FH::ReadWholeFile(path, data);
        }
        if (mbUnreadable)
        {
            zerr << L"ERROR: Cannot read registry file:" << SH::s2w(msRegistryFilename) << L"\n";
            return false;
        }

        nlohmann::json loaded = nlohmann::json::parse(data.begin(), data.end(), nullptr, false);
        if (!loaded.is_object())
        {
            std::filesystem::path damaged(path);
            damaged += ".damaged";
            std::filesystem::copy_file(path, damaged, std::filesystem::copy_options::overwrite_existing, ec);
            zerr << L"ERROR: Failed to parse registry file: " << SH::s2w(msRegistryFilename) << L"\n";
            return false;
        }

        const std::lock_guard<std::recursive_mutex> lock(mMutex);
        static_cast<nlohmann::json&>(*this) = std::move(loaded);
        msSaved.assign(data.begin(), data.end());
        return true;
    }

    bool Registry::Save()
    {
        return Write(false);
    }

    bool Registry::SaveIfChanged()
    {
        return Write(true);
    }

    bool Registry::Write(bool bOnlyIfChanged)
    {
        const std::lock_guard<std::mutex> saveLock(mSaveMutex);
        if (mbUnreadable || msRegistryFilename.empty())
            return false;

        std::string sText;
        {
            // Text that isn't valid UTF-8, as a file name can hold, is saved with those bytes replaced.
            const std::lock_guard<std::recursive_mutex> lock(mMutex);
            sText = dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        }
        if (bOnlyIfChanged && sText == msSaved)
            return true;

        const std::error_code ec = FH::WriteFileAtomic(msRegistryFilename, std::vector<uint8_t>(sText.begin(), sText.end()));
        if (ec)
        {
            zerr << L"ERROR: Cannot write registry file:" << SH::s2w(msRegistryFilename) << L"\n";
            return false;
        }

        msSaved = std::move(sText);
        return true;
    }


#ifdef _WIN64

int GetWindowsRegistryString(HKEY key, const string& sPath, const string& sKey, string& sValue)
{
    HKEY hKey;
    LRESULT result = RegOpenKeyExA(key, sPath.c_str(), 0, KEY_READ, &hKey);

    if (result == ERROR_SUCCESS)
    {
        DWORD nDataSize = 2048;
        char buffer[2048] = {};
        DWORD dataType;

        result = RegQueryValueExA(hKey, sKey.c_str(), nullptr, &dataType, (LPBYTE)buffer, &nDataSize);
        RegCloseKey(hKey);

        if (result == ERROR_SUCCESS)
        {
            sValue.assign(buffer, nDataSize);
            if (!sValue.empty() && sValue.back() == '\0')
                sValue.resize(sValue.size() - 1);
            return 0;
        }
    }

    return (int)result;
}

int SetWindowsRegistryString(HKEY key, const string& sPath, const string& sKey, const string& sValue)
{
    HKEY hKey;
    LRESULT result = RegCreateKeyExA(key, sPath.c_str(), 0, NULL, REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &hKey, NULL);
    if (result == ERROR_SUCCESS)
    {
        result = RegSetValueExA(hKey, sKey.c_str(), 0, REG_SZ, (uint8_t*)sValue.c_str(), (DWORD)(sValue.length() + 1));
        RegCloseKey(hKey);
        if (result == ERROR_SUCCESS)
            return 0;
    }

    string section;
    if (key == HKEY_CURRENT_USER)
        section = "HKEY_CURRENT_USER";
    else if (key == HKEY_LOCAL_MACHINE)
        section = "HKEY_LOCAL_MACHINE";
    else if (key == HKEY_CLASSES_ROOT)
        section = "HKEY_CLASSES_ROOT";
    else
        section = "unknown section:" + to_string((int64_t)key);

    cerr << "Failed to set registry path:" << section << "\\" << sPath << " key:" << sKey << " value:" << sValue << " error code:" << to_string(result) << "\n";
    return (int)result;
}
#endif






};  // namespace REG
