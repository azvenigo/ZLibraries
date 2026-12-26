#pragma once
#include <string>
#include <map>
#include <vector>
#include <mutex>
#include <type_traits>
#include <assert.h>

#ifdef _WIN64
    #define WIN32_LEAN_AND_MEAN
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)

#pragma warning(disable: 4365) // for json.hpp : conversion from int to uint8_t
#pragma warning(disable: 4623) // for json.hpp : default constructor was implicitly defined as deleted
#pragma warning(disable: 5039) // for json.hpp : throwing function passed to extern "C"

#endif

#include "json.hpp"

namespace REG
{
    // behavior flags

    typedef std::vector<std::string>            tStringVector;
    typedef std::map<std::string, std::string>  tStringToStringMap;

    typedef std::map<std::string, tStringToStringMap> tGroupToStringMap;

    //////////////////////////////////////////////////////////////////////////////////////////
    // Registry - persistent application settings, stored as a JSON file on disk.
    //
    // Two levels deep by convention: a group name, then a key within it. Values are whatever
    // nlohmann::json can hold, so a setting is not restricted to strings.
    //
    // Derives from nlohmann::json rather than wrapping it, which means the full json API is
    // available on a Registry - convenient, but also means nothing stops code from bypassing
    // the group/key convention and reshaping the document directly.
    //
    // The functions here may be called from any thread. The json API underneath is not guarded, so
    // reach a setting through Get and Set, not operator[], once more than one thread is running.
    //
    // Load and Save are explicit: nothing is written until Save() or SaveIfChanged() is called.
    // Use the gRegistry instance below rather than constructing one.
    class Registry : public nlohmann::json
    {
    public:
        void    SetFilename(const std::string& sFilename);   // call before Load or Save

        // False if there is no file, or it can't be used. A damaged one is copied to
        // <name>.damaged. One that is there but can't be read is never saved over.
        bool    Load();
        bool    Save();
        bool    SaveIfChanged();                            // writes only what the last Load or Save didn't have

        //--- accessors -------------------------------------------------------
        // Get returns false and leaves arg untouched when the key is absent, so a caller can
        // distinguish "not configured" from "configured to a falsy value". The same goes for a value
        // of the wrong kind, as a hand-edited file can have.

        // Sets a key that isn't in the registry yet. Returns false (and asserts) when it already is,
        // without touching arg: follow with Get() to read whichever value ended up there.
        template <typename T>
        inline bool SetDefault(const std::string& sGroup, const std::string& sKey, const T& _default)
        {
            const std::lock_guard<std::recursive_mutex> lock(mMutex);
            if (Contains(sGroup, sKey))
            {
                assert(false);
                return false;
            }

            Set(sGroup, sKey, _default);
            return true;
        }

        template <typename T>
        inline void Set(const std::string& sGroup, const std::string& sKey, const T& arg)
        {
            const std::lock_guard<std::recursive_mutex> lock(mMutex);
            nlohmann::json& group = (*this)[sGroup];
            if (!group.is_object())
                group = nlohmann::json::object();
            group[sKey] = arg;
        }

        template <typename T>
        inline bool Get(const std::string& sGroup, const std::string& sKey, T& arg)
        {
            const std::lock_guard<std::recursive_mutex> lock(mMutex);
            return Contains(sGroup, sKey) && Read((*this)[sGroup][sKey], arg);
        }

        inline void Remove(const std::string& sGroup, const std::string& sKey)
        {
            const std::lock_guard<std::recursive_mutex> lock(mMutex);
            if (Contains(sGroup, sKey))
                (*this)[sGroup].erase(sKey);
        }


        inline std::string GetValue(const std::string& sGroup, const std::string& sKey)
        {
            std::string s;
            Get(sGroup, sKey, s);
            return s;
        }

        inline bool Contains(const std::string& sGroup, const std::string& sKey)
        {
            const std::lock_guard<std::recursive_mutex> lock(mMutex);
            return ((*this).contains(sGroup) && (*this)[sGroup].contains(sKey));
        }

    protected:
        // json's own conversions throw on a value of the wrong kind, or abort where exceptions are off.
        template <typename T>
        static bool Read(const nlohmann::json& value, T& arg)
        {
            if constexpr (std::is_arithmetic_v<T>)
            {
                if (value.is_boolean())
                    arg = (T)value.template get<bool>();
                else if (!value.is_number())
                    return false;
                else if constexpr (std::is_same_v<T, bool>)
                    arg = value.template get<double>() != 0.0;
                else
                    arg = value.template get<T>();
                return true;
            }
            else
            {
                if constexpr (std::is_same_v<T, std::string>)
                {
                    if (!value.is_string())
                        return false;
                }
                value.get_to(arg);
                return true;
            }
        }

        bool                Write(bool bOnlyIfChanged);

        std::recursive_mutex mMutex;                        // the document
        std::mutex          mSaveMutex;                     // the file; taken before mMutex, never after
        std::string         msRegistryFilename;
        std::string         msSaved;                        // the text last read or written
        bool                mbUnreadable = false;           // the file is there and couldn't be read
    };





    //--- the actual Windows registry -----------------------------------------
    // Unrelated to the Registry class above, which is a JSON file. These reach into HKEY_*
    // for values owned by the OS or by other applications. Both return a Win32 error code,
    // 0 on success.

#ifdef _WIN64
    int GetWindowsRegistryString(HKEY key, const std::string& sPath, const std::string& sKey, std::string& sValue);
    int SetWindowsRegistryString(HKEY key, const std::string& sPath, const std::string& sKey, const std::string& sValue);
#endif

};  // namespace REG

// The process-wide settings store. Defined by the application, not by the library.
extern REG::Registry gRegistry;

