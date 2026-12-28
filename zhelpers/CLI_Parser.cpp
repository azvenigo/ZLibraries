#include "CLI_Parser.h"
#include "CLI_Common.h"
#include <assert.h>
#include <stdarg.h>
#include <iostream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include "zhelpers/FormatHelpers.h"
#include "FileHelpers.h"

#ifdef ENABLE_TALLY
    #include "ZTally.h"
#endif

// An app built with ENABLE_UPDATE_CHECK gets the background update check plus --update and
// --update_check. It needs ZAPP_ID, ZAPP_VERSION and ZAPP_UPDATE_HOST, which common_app_version() in its
// CMakeLists gives it.
#ifdef ENABLE_UPDATE_CHECK
    #ifndef ZAPP_ID
        #error "ENABLE_UPDATE_CHECK needs ZAPP_ID and ZAPP_VERSION: call common_app_version() in the app's CMakeLists"
    #endif
    #ifndef ZAPP_UPDATE_HOST
        #error "ENABLE_UPDATE_CHECK needs ZAPP_UPDATE_HOST: give common_app_version() the update host"
    #endif
    #include "ZUpdate.h"
#endif


#ifdef ENABLE_CLE
    #include "CLI_Editor.h"
    #ifdef _DEBUG
        #include <conio.h> 
    #endif
#endif // ENABLE_CLE

#ifdef _WIN64
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)

#pragma warning(disable: 4365) // for json.hpp : conversion from int to uint8_t
#pragma warning(disable: 4623) // for json.hpp : default constructor was implicitly defined as deleted
#endif // _WIN64

#include "json.hpp"
using json = nlohmann::json;

#ifdef _DEBUG
    #define PAUSE_FOR_KEY { wcout << _T("hit any key..."); _getch(); }
#else
    #define PAUSE_FOR_KEY 
#endif



using namespace std;
using namespace SH;
namespace fs = std::filesystem;

namespace CLP
{
    // Help's wrapping columns are sized so this share of their entries fit on one line; the
    // longer ones wrap. And never wider than the measure, a comfortable length for a line of prose.
    static const float   kHelpWrapPercentile = 0.8f;
    static const int64_t kHelpMaxMeasure = 100;

    // Commands can be several words ("repo list"). Any run of whitespace between the words means
    // the same thing, so a command is stored and compared lowercased with single spaces.
    static wstring NormalizeCommand(const wstring& sCommand)
    {
        wstring sIn(CLI_Parser::StripEnclosure(sCommand));
        wstring sOut;
        size_t i = 0;
        while (i < sIn.length())
        {
            while (i < sIn.length() && iswspace(sIn[i]))
                i++;

            size_t start = i;
            while (i < sIn.length() && !iswspace(sIn[i]))
                i++;

            if (i > start)
            {
                if (!sOut.empty())
                    sOut += L' ';
                sOut += sIn.substr(start, i - start);
            }
        }

        SH::make_lower(sOut);
        return sOut;
    }

    static int64_t WordCount(const wstring& sNormalized)
    {
        return sNormalized.empty() ? 0 : 1 + (int64_t)std::count(sNormalized.begin(), sNormalized.end(), L' ');
    }

    ParamDesc::ParamDesc(eParamValueType type, void* pValue, const std::wstring& sName, eBehavior behavior, const std::wstring& sUsage, std::optional<std::wstring> sAlias)
    {
        msName = sName;
        msAlias = sAlias;
        mpValue = (void*)pValue;
        mValueType = type;
        mBehaviorFlags = behavior;
        msUsage = sUsage;

#ifdef _DEBUG
        if (msAlias)
        {
            ASSERT_MSG(IsNamed(), _T("Can't register aliases for positional arguments."));
        }
#endif

    }

    ParamDesc::ParamDesc(const wstring& sName, wstring* pString, eBehavior behavior, const wstring& sUsage, const tWStringSet& allowedStrings, std::optional<std::wstring> sAlias) : ParamDesc(kWString, pString, sName, behavior, sUsage, sAlias)
    {
        mAllowedStrings = allowedStrings;
    }

    ParamDesc::ParamDesc(const wstring& sName, bool* pBool, eBehavior behavior, const wstring& sUsage, std::optional<std::wstring> sAlias) : 
        ParamDesc(kBool, pBool, sName, behavior, sUsage, sAlias) {}

    ParamDesc::ParamDesc(const wstring& sName, int64_t* pInt, eBehavior behavior, const wstring& sUsage, std::optional<int64_t> nRangeMin, std::optional<int64_t> nRangeMax, std::optional<std::wstring> sAlias) : 
        ParamDesc(kInt64, pInt, sName, behavior, sUsage, sAlias)
    {
        mnMinInt = nRangeMin;
        mnMaxInt = nRangeMax;
    }

    ParamDesc::ParamDesc(const wstring& sName, float* pFloat, eBehavior behavior, const wstring& sUsage, std::optional<float> fRangeMin, std::optional<float> fRangeMax, std::optional<std::wstring> sAlias) : 
        ParamDesc(kFloat, pFloat, sName, behavior, sUsage, sAlias)
    {
        mfMinFloat = fRangeMin;
        mfMaxFloat = fRangeMax;
    }


    ParamDesc::ParamDesc(const string& sName, float* pFloat, eBehavior behavior, const string& sUsage, std::optional<float> fRangeMin, std::optional<float> fRangeMax, std::optional<std::string> sAlias) : 
        ParamDesc(SH::s2w(sName), pFloat, behavior, SH::s2w(sUsage), fRangeMin, fRangeMax, SH::s2w(sAlias)) {}

    ParamDesc::ParamDesc(const string& sName, string* pString, eBehavior behavior, const string& sUsage, const tStringSet& allowedStrings, std::optional<std::string> sAlias) : ParamDesc(kAString, pString, SH::s2w(sName), behavior, SH::s2w(sUsage), SH::s2w(sAlias))
    {
        mAllowedStrings = SH::s2w(allowedStrings);
    }


    ParamDesc::ParamDesc(const string& sName, bool* pBool, eBehavior behavior, const string& sUsage, std::optional<std::string> sAlias) : 
        ParamDesc(kBool, pBool, SH::s2w(sName), behavior, SH::s2w(sUsage), SH::s2w(sAlias)) {}

    ParamDesc::ParamDesc(const string& sName, int64_t* pInt, eBehavior behavior, const string& sUsage, std::optional<int64_t> nRangeMin, std::optional<int64_t> nRangeMax, std::optional<std::string> sAlias) : 
        ParamDesc(kInt64, pInt, SH::s2w(sName), behavior, SH::s2w(sUsage), SH::s2w(sAlias))
    {
        mnMinInt = nRangeMin;
        mnMaxInt = nRangeMax;
    }






    std::wstring ParamDesc::ValueToString() const
    {
        switch (mValueType)
        {
        case ParamDesc::kAString:   return SH::s2w(*((string*)mpValue));
        case ParamDesc::kWString:   return *((wstring*)mpValue);
        case ParamDesc::kInt64:     return std::to_wstring(*(int64_t*)mpValue);
        case ParamDesc::kFloat:     return  std::to_wstring(*(float*)mpValue);
        case ParamDesc::kBool:
            if ((*(bool*)mpValue) == true)
                return L"true";
            else
                return L"false";
        case ParamDesc::kUnknown:
        default:
            break;
        }

        return L"unknown_value";
    }

    bool ParamDesc::IsRangeRestricted() const
    {
        // Depending on value type, if there are values set for min or max or allowed sets, then this is true
        switch (mValueType)
        {
        case ParamDesc::kAString:
        case ParamDesc::kWString:
            return !mAllowedStrings.empty();
        case ParamDesc::kInt64:
            return mnMinInt || mnMaxInt;
        case ParamDesc::kFloat:
            return mfMinFloat || mfMaxFloat;

        case ParamDesc::kBool:
        case ParamDesc::kUnknown:
        default:
            break;
        }

        return false;
    }


    Response ParamDesc::Satisfied() const
    {
        return DoesValueSatisfy(ValueToString());
    }

    Response ParamDesc::DoesValueSatisfy(const std::wstring& msValue) const
    {
        if (msValue.empty())
            return Response(Response::kErrorInput, L"No Parameter");

        // Check path requirements. The error_code forms, since a malformed or forbidden path
        // would otherwise throw.
        std::error_code ec;
        if (MustHaveAnExistingPath())
        {
            if (!FH::Exists(msValue))
            {
                return Response(Response::kErrorInput, L"Path not found");
            }
        }

        if (MustNotHaveAnExistingPath())
        {
            if (fs::exists(msValue, ec))
            {
                return Response(Response::kErrorInput, L"Must not exist but does");
            }
        }

        if (MustHaveAnExistingFilePath())
        {
            if (!fs::exists(msValue, ec))
                return Response(Response::kErrorInput, L"File not found");

            if (!fs::is_regular_file(msValue, ec))
                return Response(Response::kErrorInput, L"Path must be a file");
        }

        if (MustHaveAnExistingFolderPath())
        {
            if (!fs::exists(msValue, ec))
                return Response(Response::kErrorInput, L"Folder not found");

            if (!fs::is_directory(msValue, ec))
                return Response(Response::kErrorInput, L"Path must be a folder");
        }


        // if parameter is supposed to be a number
        if (IsANumber())
        {
            if (!SH::IsANumber(msValue))
            {
                return Response(Response::kErrorInput, L"Must be a number");
            }
        }

        if (IsRangeRestricted())
        {
            switch (mValueType)
            {
            case ParamDesc::kAString:
            case ParamDesc::kWString:
            {
                if (!mAllowedStrings.empty() && !SH::InContainer(msValue, mAllowedStrings, IsCaseSensitive()))
                {
                    return Response(Response::kErrorInput, L"Allowed values:{" + FromSet(mAllowedStrings) + L"}");
                }
                return Response::kOK;
            }
            case ParamDesc::kInt64:
            {
                int64_t nValue = SH::ToInt(msValue);
                if (mnMinInt && nValue < mnMinInt)
                {
                    return Response(Response::kErrorInput, L"Value:" + to_wstring(nValue) + L" < min:" + GetMinString());
                }
                else if (mnMaxInt && nValue > mnMaxInt)
                {
                    return Response(Response::kErrorInput, L"Value:" + to_wstring(nValue) + L" > max:" + GetMaxString());
                }
                return Response::kOK;
            }
            case ParamDesc::kFloat:
            {
                float fValue = (float)SH::ToDouble(msValue);
                if (mfMinFloat && fValue < mfMinFloat)
                {
                    return Response(Response::kErrorInput, L"Value:" + SH::FromDoubleW(fValue) + L" < min:" + GetMinString());
                }
                else if (mfMaxFloat && fValue > mfMaxFloat)
                {
                    return Response(Response::kErrorInput, L"Value:" + SH::FromDoubleW(fValue) + L" > max:" + GetMaxString());
                }

                return Response::kOK;
            }
            case ParamDesc::kBool:
            {
                return Response::kOK;
            }
            case ParamDesc::kUnknown:
            default:
                break;
            }

            return Response::kError;
        }

        // basic case of optional unrestricted
        if (IsOptional() && !IsRangeRestricted())
            return Response::kOK;


        return Response::kOK;    // not range restricted and optional
    }



    std::wstring ParamDesc::GetMinString() const
    {
        if (mValueType == ParamDesc::kInt64 && mnMinInt)
            return std::to_wstring(mnMinInt.value());
        if (mValueType == ParamDesc::kFloat && mfMinFloat)
            return SH::FromDoubleW(mfMinFloat.value(), 2);

        return L"no min";
    }

    std::wstring ParamDesc::GetMaxString() const
    {
        if (mValueType == ParamDesc::kInt64 && mnMaxInt)
                return std::to_wstring(mnMaxInt.value());
        if (mValueType == ParamDesc::kFloat && mfMaxFloat)
            return SH::FromDoubleW(mfMaxFloat.value(), 2);

        return L"no max";
    }


    void ParamDesc::GetNameAndType(std::wstring& sName, std::wstring& sType) const
    {
        sName.clear();
        sType.clear();

        if (IsNamed())
            sName = L"-";
        sName += msName;

        switch (mValueType)
        {
        case ParamDesc::kAString:
        case ParamDesc::kWString:
            if (IsNamed())
                sName += L":";
            if (IsRangeRestricted())
                sType = L"{" + FromSet(mAllowedStrings) + L"}";
            else
                sType = L"STRING";
            break;
        case ParamDesc::kInt64:
            if (IsNamed())
                sName += L":";
            if (IsRangeRestricted())
                sType = L"(" + GetMinString() + L"-" + GetMaxString() + L")";
            else
                sType = L"#";
            break;
        case ParamDesc::kFloat:
            if (IsNamed())
                sName += L":";
            if (IsRangeRestricted())
                sType = L"(" + GetMinString() + L"-" + GetMaxString() + L")";
            else
                sType = L"#.#";
            break;
        case ParamDesc::kBool:
            // a named bool is a bare flag ("-verbose") so no ':' is appended
            sType = L"BOOL";
            break;
        case ParamDesc::kUnknown:
        default:
            ASSERT(false);
            break;
        }
    }

    std::wstring ParamDesc::GetUsageToken() const
    {
        if (HideParam())
            return L"";

        wstring sName;
        wstring sType;
        GetNameAndType(sName, sType);

        // A positional parameter's name is already its placeholder ("SOURCE"), so the type would be noise.
        // A named one needs it, since "-port:" on its own doesn't say what to supply. A named bool is just the flag.
        wstring sToken = sName;
        if (IsNamed() && mValueType != ParamDesc::kBool)
            sToken += sType;

        // for unrequired params, surround with brackets
        if (IsOptional())
            sToken = L"[" + sToken + L"]";

        return sToken;
    }

    void ParamDesc::GetExample(std::wstring& sParameter, std::wstring& sType, std::wstring& sDefault, std::wstring& sUsage)
    {
        if (HideParam())
            return;

        wstring sName;
        GetNameAndType(sName, sType);

        // for unrequired params, surround with brackets
        sParameter.clear();
        if (IsOptional())
            sParameter += L"[";

        sParameter += sName;

        if (IsOptional())
            sParameter += L"]";

        if (IsNamed())
            sDefault = ValueToString();

        sUsage = GetLongDescription();
    }

    wstring ParamDesc::GetLongDescription() const
    {
        if (msUsage.empty() || msLongDescription.empty())
            return msUsage + msLongDescription;
        return msUsage + L"\n" + msLongDescription;
    }

    Response CLModeParser::RegisterParam(ParamDesc param)
    {
        if (param.HideParam())
        {
            if ((param.IsExpert() || param.IsUndocumented()) && (param.IsRequired() || param.IsPositional()))
                return Response(Response::kErrorConfig, L"Expert/undocumented parameter can not be required or positional.");
        }

        // Assign positional index based on how many have been registered
        if (param.IsPositional())
            param.mnPosition = GetNumPositionalParamsRegistered();
        else
            param.mnPosition = -1;

#ifdef _DEBUG
        // check that app isn't trying to register a parameter that's already been registered (verbose is a frequent mistake)
        for (const auto& registeredParam : mParameterDescriptors)
        {
            if (registeredParam.msName == param.msName)
            {
                return Response(Response::kErrorConfig, L"Parameter " + Style::Param.color_w() + param.msName + ANSI_RESET_W + L" is already registered!");
            }
        }
#endif

        mParameterDescriptors.emplace_back(param);

        return true;
    }

    int64_t CLModeParser::GetNumPositionalParamsRegistered()
    {
        int64_t nCount = 0;
        for (auto p : mParameterDescriptors)
        {
            if (p.IsPositional() && !p.HideParam())
                nCount++;
        }

        return nCount;
    }


    wstring CLModeParser::ResolveParam(wstring sAlias)
    {
        SH::make_lower(sAlias);

        for (const auto& p : mParameterDescriptors)
        {
            if (p.msAlias && p.msAlias.value() == sAlias)
                return p.msName;
        }

        return sAlias;
    }

    Response CLI_Parser::HandleParam(const EnteredParam& param)
    {
        Response response;

        if (!param.mpRelatedDesc)
        {
            return Response(Response::kErrorInput, Style::Err.color_w() + L"Unknown parameter '" + Style::Err.color_w() + param.msRawText + ANSI_RESET_W);
        }

        ParamDesc* pDesc = param.mpRelatedDesc;

        switch (pDesc->mValueType)
        {
        case ParamDesc::kAString:
            *((string*)pDesc->mpValue) = SH::w2s(param.msValue);
            break;
        case ParamDesc::kWString:
            *((wstring*)pDesc->mpValue) = param.msValue;
            break;
        case ParamDesc::kBool:
            *((bool*)pDesc->mpValue) = SH::ToBool(param.msValue);
            break;
        case ParamDesc::kInt64:
            *((int64_t*)pDesc->mpValue) = SH::ToInt(param.msValue);
            break;
        case ParamDesc::kFloat:
            *((float*)pDesc->mpValue) = (float)SH::ToDouble(param.msValue);
            break;
        case ParamDesc::kUnknown:
        default:
            ASSERT(false);
            break;
        }

        if (param.mProcessingState == eParamProcessingState::kSatisfied)
        {
            response.state = Response::kOK;
        }
        else
        {
            response.state = Response::kErrorConfig;
            response.details = param.msProcessingResult;
        }

        return response;
    }

    bool CLModeParser::GetDescriptor(const wstring& msKey, ParamDesc** pDescriptorOut)
    {
        wstring sResolvedKey(ResolveParam(msKey));
        for (auto& desc : mParameterDescriptors)
        {
            if (desc.IsNamed() && SH::Compare(desc.msName, sResolvedKey, desc.IsCaseSensitive()))
            {
                if (pDescriptorOut)
                {
                    *pDescriptorOut = &desc;
                }

                return true;
            }
        }

        return false;
    }

    bool CLModeParser::GetDescriptor(int64_t nIndex, ParamDesc** pDescriptorOut)
    {
        for (auto& desc : mParameterDescriptors)
        {
            if (desc.IsPositional() && desc.mnPosition == nIndex)
            {
                if (pDescriptorOut)
                {
                    *pDescriptorOut = &desc;
                }

                return true;
            }
        }

        return false;
    }

    int64_t CLModeParser::GetOptionalParameterCount()
    {
        int64_t nCount = 0;
        for (auto& desc : mParameterDescriptors)
        {
            if (desc.IsOptional() && !desc.HideParam())
                nCount++;
        }

        return nCount;
    }

    int64_t CLModeParser::GetOptionalNamedParameterCount()
    {
        int64_t nCount = 0;
        for (auto& desc : mParameterDescriptors)
        {
            if (desc.IsOptional() && desc.IsNamed() && !desc.HideParam())
                nCount++;
        }

        return nCount;
    }

    int64_t CLModeParser::GetRequiredParameterCount()
    {
        int64_t nCount = 0;
        for (auto& desc : mParameterDescriptors)
        {
            if (!desc.IsOptional() && !desc.HideParam())
                nCount++;
        }

        return nCount;
    }

    int64_t CLI_Parser::GetParsedParameterCount() const
    {
        return (int64_t)mParsedEntries.size();
    }


    int64_t CLI_Parser::GetParsedPositionalParameterCount() const
    {
        int64_t num = 0;
        for (const auto& p : mParsedEntries)
        {
            if (p.IsPositional())
                num++;
        }

        return num;
    }

    int64_t CLI_Parser::GetParsedOptionalParameterCount() const
    {
        int64_t num = 0;
        for (const auto& p : mParsedEntries)
        {
            if (p.mpRelatedDesc && p.mpRelatedDesc->IsOptional())
                num++;
        }

        return num;
    }

    int64_t CLI_Parser::GetParsedRequiredParameterCount() const
    {
        int64_t num = 0;
        for (const auto& p : mParsedEntries)
        {
            if (p.mpRelatedDesc && p.mpRelatedDesc->IsRequired())
                num++;
        }

        return num;
    }


    int64_t CLI_Parser::GetParsedUnknownParameterCount() const
    {
        int64_t num = 0;
        for (const auto& p : mParsedEntries)
        {
            if (!p.mpRelatedDesc)
                num++;
        }

        return num;
    }


    void CLI_Parser::GetCLI_Example(std::wstring sMode, wstring& sCLI_Example)
    {
        sMode = ResolveMode(sMode);

        sCLI_Example = appName;

        // No command given on a multi-mode app: nothing more specific can be shown
        if (IsMultiMode() && !IsRegisteredMode(sMode))
        {
            sCLI_Example += L" COMMAND";
            return;
        }

        // Everything below is keyed off sMode (the mode being documented) rather than msMode (the mode that
        // was parsed), so that help listing every command shows each one's own parameters.
        CLModeParser* pModeParser = nullptr;
        if (IsMultiMode())
        {
            sCLI_Example += L" " + sMode;
            pModeParser = &mModeToCLI_Parser[sMode];
        }

        // Positional parameters have to appear in order. General ones come first, then any mode specific ones,
        // matching how CLI_Parser::GetDescriptor(int64_t) resolves a positional index.
        for (CLModeParser* pParser : { &mGeneralCLI_Parser, pModeParser })
        {
            if (!pParser)
                continue;

            int64_t positionalParams = pParser->GetNumPositionalParamsRegistered();
            for (int64_t pos = 0; pos < positionalParams; pos++)
            {
                ParamDesc* pDescriptor = nullptr;
                if (!pParser->GetDescriptor(pos, &pDescriptor))
                {
                    ASSERT(false);
                    return;
                }

                sCLI_Example += L" " + pDescriptor->GetUsageToken();
            }
        }

        // Then required named parameters, mode specific ones first. (Optional named parameters are covered by the
        // "[Options]" hint that GetUsageTable appends.)
        for (CLModeParser* pParser : { pModeParser, &mGeneralCLI_Parser })
        {
            if (!pParser)
                continue;

            for (auto& desc : pParser->mParameterDescriptors)
            {
                if (desc.IsNamed() && desc.IsRequired() && !desc.HideParam())
                    sCLI_Example += L" " + desc.GetUsageToken();
            }
        }
    }

    bool CLModeParser::GetParamsToTable(bool bPositional, bool bRequired, Table& outTable)
    {
        for (auto& desc : mParameterDescriptors)
        {
            if (desc.HideParam())
                continue;

            wstring sName;
            wstring sType;
            wstring sDefault;
            wstring sUsage;

            desc.GetExample(sName, sType, sDefault, sUsage);
            bool bAdd = false;

            if (desc.IsPositional() && bPositional)
            {
                if (desc.IsRequired() && bRequired)
                {
                    bAdd = true;
                }
                else if (desc.IsOptional() && !bRequired)
                {
                    bAdd = true;
                }
            }
            else if (desc.IsNamed() && !bPositional)
            {
                if (desc.IsRequired() && bRequired)
                {
                    bAdd = true;
                }
                else if (desc.IsOptional() && !bRequired)
                {
                    bAdd = true;
                }
            }

            if (bAdd)
            {
                // The name's color is the cell's own rather than embedded, so a dimmed row dims it too.
                // Name, type and default are sized to fit whole; only the description wraps, between words.
                std::wstring sColor = desc.IsExpert() ? Style::Highlight.color_w() : std::wstring();
                outTable.AddRow(Cell(sName, Style(desc.IsExpert() ? sColor : Style::Param.color_w(), Style::LEFT, Style::NO_WRAP)),
                                Cell(sType, Style(sColor, Style::LEFT, Style::NO_WRAP)),
                                Cell(sDefault, Style(sColor, Style::LEFT, Style::NO_WRAP)),
                                Cell(sUsage, Style(sColor, Style::LEFT, Style::WORD_WRAP)));
            }
        }
        return true;
    }

    CLI_Parser::CLI_Parser()
    {
#ifdef _WIN64
        // enable color output on windows
        HANDLE hConsole = GetStdHandle(STD_OUTPUT_HANDLE);

        DWORD mode = 0;
        GetConsoleMode(hConsole, &mode);
        mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;

        SetConsoleMode(hConsole, mode);
#endif
    }


    void CLI_Parser::RegisterAppDescription(const wstring& sDescription)
    {
        msAppDescription = sDescription;
    }

    bool CLI_Parser::IsCurrentMode(wstring sMode)
    {
        return ResolveMode(sMode) == msMode;
    }

    bool CLI_Parser::IsRegisteredMode(wstring sMode) const
    {
        if (sMode.empty())
            return false;

        sMode = ResolveMode(sMode);
        return mModeToCLI_Parser.find(sMode) != mModeToCLI_Parser.end();
    }

    bool CLI_Parser::HasAliases()
    {
        for (const auto& m : mModeToCLI_Parser)
        {
            // if mode has alias
            if (!m.second.msAlias)
                return true;

            // if any of mode's parameters has an alias
            for (const auto& p : m.second.mParameterDescriptors)
            {
                if (p.msAlias)
                    return true;
            }
        }

        return false;
    }

    wstring CLI_Parser::ResolveParam(wstring sAlias)
    {
        SH::make_lower(sAlias);

        // if any of mode's parameters has an alias
        for (const auto& p : mGeneralCLI_Parser.mParameterDescriptors)
        {
            if (p.msAlias && p.msAlias.value() == sAlias)
                return p.msName;
        }


        for (const auto& m : mModeToCLI_Parser)
        {
            // if any of mode's parameters has an alias
            for (const auto& p : m.second.mParameterDescriptors)
            {
                if (p.msAlias && p.msAlias.value() == sAlias)
                    return p.msName;
            }
        }

        return sAlias;
    }


    bool CLI_Parser::GetParamWasFound(const wstring& sName) const
    {
        for (const auto& p : mParsedEntries)
        {
            if (p.mpRelatedDesc && p.mpRelatedDesc->msName == sName)
                return true;
        }

        return false;
    }

    Response CLI_Parser::CheckAllRequirementsMet() const
    {
        Response response;
        // check all registered required descriptors are met


        if (!msMode.empty())
        {
            tModeToParser::const_iterator modeParserIt = mModeToCLI_Parser.find(msMode);
            if (modeParserIt != mModeToCLI_Parser.end())
            {
                for (const auto& desc : (*modeParserIt).second.mParameterDescriptors)
                {
                    if (desc.IsRequired())
                    {
                        // a bound number or bool always has a value, so check that it was actually entered
                        if (!GetParamWasFound(desc.msName))
                            return Response(Response::kErrorInput, L"Missing required parameter: " + desc.msName);

                        Response valueResponse = desc.Satisfied();
                        if (valueResponse.state != 0)
                            return valueResponse;
                    }
                }
            }
        }

        for (const auto& desc : mGeneralCLI_Parser.mParameterDescriptors)
        {
            if (desc.IsRequired())
            {
                if (!GetParamWasFound(desc.msName))
                    return Response(Response::kErrorInput, L"Missing required parameter: " + desc.msName);

                Response valueResponse = desc.Satisfied();
                if (valueResponse.state != 0)
                    return valueResponse;
            }
        }

        // No unknown parameters
        for (const auto& pe : mParsedEntries)
        {
            if (!pe.IsKnown())
            {
                return Response(Response::kErrorInput, L"Unknown parameter: " + pe.msRawText);
            }
            else if (pe.mProcessingState < 0)
            {
                return Response(Response::kErrorInput, pe.msProcessingResult);
            }
        }


        return Response::kOK;
    }


    bool CLI_Parser::GetDescriptor(const std::wstring& msKey, ParamDesc** pDescriptorOut)
    {
        // if app is running in a mode, first try and find a descriptor in that mode
        if (!msMode.empty())
        {
            wstring sResolvedMode = ResolveMode(msMode);

            ASSERT(mModeToCLI_Parser.find(sResolvedMode) != mModeToCLI_Parser.end());

            CLP::CLModeParser& parser = mModeToCLI_Parser[sResolvedMode];

            if (parser.GetDescriptor(msKey, pDescriptorOut))
                return true;
            // else fallthrough to general
        }

        return mGeneralCLI_Parser.GetDescriptor(msKey, pDescriptorOut);

    }

    bool CLI_Parser::GetDescriptor(int64_t nIndex, ParamDesc** pDescriptorOut)
    {
        if (nIndex < mGeneralCLI_Parser.GetNumPositionalParamsRegistered()) // general positional parameters are first
            return mGeneralCLI_Parser.GetDescriptor(nIndex, pDescriptorOut);

        if (!msMode.empty())
        {
            nIndex -= mGeneralCLI_Parser.GetNumPositionalParamsRegistered();   // otherwise adjust the index to be relative to mode specific positionals 
            wstring sResolvedMode = ResolveMode(msMode);

            ASSERT(mModeToCLI_Parser.find(sResolvedMode) != mModeToCLI_Parser.end());

            CLP::CLModeParser& parser = mModeToCLI_Parser[sResolvedMode];
            return parser.GetDescriptor(nIndex, pDescriptorOut);
        }

        return false;
    }


    int64_t CLI_Parser::GetOptionalParameterCount()
    {
        int64_t nCount = 0;
        if (!msMode.empty())
            nCount = mModeToCLI_Parser[msMode].GetOptionalParameterCount();

        nCount += mGeneralCLI_Parser.GetOptionalParameterCount();

        return nCount;
    }

    int64_t CLI_Parser::GetRequiredParameterCount()
    {
        if (msMode.empty())
            return mGeneralCLI_Parser.GetRequiredParameterCount();

        return mModeToCLI_Parser[msMode].GetRequiredParameterCount();
    }


    int64_t CLI_Parser::GetNumPositionalParamsRegistered()
    {
        int64_t nCount = 0;
        if (!msMode.empty())
            nCount = mModeToCLI_Parser[msMode].GetNumPositionalParamsRegistered();

        nCount += mGeneralCLI_Parser.GetNumPositionalParamsRegistered();

        return nCount;
    }


    Response CLI_Parser::RegisterMode(wstring sMode, const wstring& sModeDescription, bool bExpertMode, std::optional<std::wstring> alias)
    {
        sMode = NormalizeCommand(sMode);

        // see if mode or any of the aliases has been registered
        if (IsRegisteredMode(sMode))
        {
            return Response(Response::kErrorConfig, L"Mode already registered: " + sMode);
        }

        if (alias)
        {
            alias = NormalizeCommand(alias.value());
            for (const auto& m : mModeToCLI_Parser)
            {
                if (m.second.msAlias == alias)
                {
                    return Response(Response::kErrorConfig, L"Alias " + alias.value() + L" already registered for mode " + m.first);

                    return false;
                }
            }
        }

        mModeToCLI_Parser[sMode].RegisterModeDescription(sModeDescription);
        mModeToCLI_Parser[sMode].msAlias = alias;
        mModeToCLI_Parser[sMode].mbExpertMode = bExpertMode;

        return true;
    }

    Response CLI_Parser::RegisterParam(wstring sMode, ParamDesc param)
    {
        sMode = ResolveMode(sMode);
        if (mModeToCLI_Parser.find(sMode) == mModeToCLI_Parser.end())
        {
            return Response(Response::kErrorConfig, L"Unregistered mode: " + sMode);
        }

        param.msDefault = ValueAsJson(param);
        return mModeToCLI_Parser[sMode].RegisterParam(param);
    }

    Response CLI_Parser::RegisterParam(ParamDesc param)
    {
        param.msDefault = ValueAsJson(param);
        return mGeneralCLI_Parser.RegisterParam(param);
    }

    Response CLI_Parser::AddLongDescription(const std::wstring& sLong)
    {
        return mGeneralCLI_Parser.AddLongDescription(sLong);
    }


    Response CLI_Parser::AddLongDescription(std::wstring sMode, const std::wstring& sLong)
    {
        sMode = ResolveMode(sMode);
        if (mModeToCLI_Parser.find(sMode) == mModeToCLI_Parser.end())
        {
            return Response(Response::kErrorConfig, L"Unregistered mode: " + sMode);
        }

        return mModeToCLI_Parser[sMode].AddLongDescription(sLong);
    }


    void CLI_Parser::ShowHelp()
    {
        Table helpTable;
        helpTable.SetBorderStyle(L"rounded", ANSI_BORDER);
        wstring sTitle = appName.empty() ? L"Help" : fs::path(appName).stem().wstring() + L" Help";     // "ZFileTool Help"
        helpTable.tableTitle = L"\u2524" + Style::Title.color_w() + L" " + sTitle + L" " + Style::Border.color_w() + L"\u251c";
        GetHelpTable(msMode, helpTable);
        helpTable.SetMaxRenderWidth(CLP::ScreenW());

#ifdef ZAPP_VERSION
        if (appVersion.empty())
            appVersion = L"[" + SH::s2w(ZAPP_VERSION) + L"] ";
#endif

        if (DEBUG_ON && appVersion.empty())
            appVersion = L"[BUILD " + LOG::buildDateTime() + L"] ";

        if (VERBOSE_ON)
            appVersion += L"[VERBOSE:" + SH::FromIntW(LOG::gnVerbosityLevel) + L"] ";

        if (DEBUG_ON)
        {
            appVersion += L"[DEBUG:" + SH::FromIntW(LOG::gnDebugLevel) + L"] ";
        }
        if (CLP::show_expert_parameters)
            appVersion += L"[EXPERT]";
        helpTable.tableSignature = Cell(appVersion, Style(Style::RIGHT));


        zout << helpTable.ToStringW();
    }

    void CLI_Parser::ShowCLI_Help()
    {
        Table helpTable;
        helpTable.SetBorderStyle(L"rounded", ANSI_BORDER);
        GetCLPHelp(helpTable);
        helpTable.AddSeparator();
        helpTable.AddGap();
        GetKeyTable(helpTable);
        helpTable.SetMaxRenderWidth(CLP::ScreenW());

#ifdef ZAPP_VERSION
        if (appVersion.empty())
            appVersion = L"[" + SH::s2w(ZAPP_VERSION) + L"] ";
#endif

        if (appVersion.empty() && DEBUG_ON)
            appVersion = L" build " + LOG::buildDateTime() + L" ";
        helpTable.tableSignature = Cell(appVersion, Style(Style::RIGHT));


        zout << helpTable.ToString();

    }

    bool CLI_Parser::RemoveArgument(std::wstring sArgument, tWStringList& params, std::wstring& sOutArgument, bool bCaseSensitive)
    {
        for (tWStringList::iterator paramIt = params.begin(); paramIt != params.end(); paramIt++)
        {
            if (SH::Compare(*paramIt, sArgument, bCaseSensitive))    // whole, so a file named ?oo or !x isn't a request
            {
                sOutArgument = *paramIt;
                params.erase(paramIt);
                return true;
            }
        }

        return false;
    }

    bool CLI_Parser::ContainsArgument(std::wstring sArgument, const tWStringList& params, bool bCaseSensitive)
    {
        for (const auto& param : params)
            if (SH::Compare(param, sArgument, bCaseSensitive))
                return true;

        return false;
    }

    std::wstring CLI_Parser::GetCommandArgument(const tWStringList& params)
    {
        // the run of positional arguments starting with the first one
        tWStringList words;
        for (const auto& p : params)
        {
            bool bPositional = !p.empty() && p[0] != L'-' && p[0] != L'?';
            if (bPositional)
                words.push_back(p);
            else if (!words.empty())
                break;
        }

        if (words.empty())
            return {};

        // the longest leading run that names a command, else just the first word
        wstring sCandidate;
        wstring sBest = words.front();
        int64_t maxWords = GetMaxCommandWords();
        int64_t count = 0;
        for (const auto& w : words)
        {
            if (++count > maxWords)
                break;

            sCandidate += (sCandidate.empty() ? L"" : L" ") + w;
            if (IsRegisteredMode(sCandidate))
                sBest = sCandidate;
        }

        return sBest;
    }

    Response CLI_Parser::ParseAppArgs(const tWStringList& originalParams)    // params without app name
    {
        msMode.clear();

        // Handle help
        // 
        // 1) Multi Mode no context
        //      list commands
        // 2) Multi Mode with context
        //      a) registered mode  -> show mode specific help
        //      b) unknown mode     -> "use help message"
        // 3) Single Mode
        //      Show general help

        mParsedEntries = ParamsFromText(ToEnclosedString(originalParams));

        bool bMultiMode = !mModeToCLI_Parser.empty();
        if (bMultiMode)
        {
            // the first positional is the command; named parameters can come before it
            auto command = std::find_if(mParsedEntries.begin(), mParsedEntries.end(), [](const EnteredParam& e) { return !e.IsNamed(); });
            if (command == mParsedEntries.end())
                return Response::kShowHelp;

            msMode = ResolveMode((*command).msValue);
            if (!IsRegisteredMode(msMode))
            {
                auto next = std::find_if(std::next(command), mParsedEntries.end(), [](const EnteredParam& e) { return !e.IsNamed(); });

                // A help group's title on its own ("repo" for the "Repo" group) lists that group's commands.
                if (next == mParsedEntries.end() && FindHelpGroup(msMode))
                    return Response::kShowHelp;

                // The first words of longer commands ("service" for "service install") aren't a
                // mistake, just incomplete, so the help lists the commands they start. A word after
                // them that doesn't finish one ("service bogus") is, though the list still helps.
                if (HasCommandsUnder(msMode))
                {
                    if (next == mParsedEntries.end())
                        return Response::kShowHelp;

                    return Response(Response::kErrorShowHelp, L" Unknown command \"" + Style::Err.color_w() + msMode + L" " + (*next).msValue + ANSI_RESET_W + L"\"\n\n");
                }

                return Response(Response::kErrorShowHelp, L" Unknown command \"" + Style::Err.color_w() + msMode + ANSI_RESET_W + L"\"\n\n");
            }

            if (mParsedEntries.size() == 1 && GetRequiredParameterCount() > 0)
            {
                return Response::kShowHelp;
            }

        }
        else
        {
            int64_t requiredCount = GetRequiredParameterCount();
            if (requiredCount > 0 && GetParsedPositionalParameterCount() < requiredCount)
                return Response::kErrorInput;
        }


        Response response;
        if (mParsedEntries.size() > 0 || bMultiMode)
        {
            // Handle Command Line

            // 1) Multi Mode for each param
            //      a) mode specific parameter  -> Mode Handle
            //      b) non mode specific        -> General Handle
            //      c) unknown parameter        -> unknown param error
            // 
            //      Check all mode reqs
            //
            // 2) Single mode for each param
            //      general handle
            //      Check all general reqs

            for (const auto& pe : mParsedEntries)
            {
                if (pe.IsKnown() && !pe.IsCLPSetting() && !pe.IsCommand())
                    HandleParam(pe);
            }
        }

        response = CheckAllRequirementsMet();

        return response;
    }


    void string_to_argc_argv(const std::wstring& input, int& argc, std::vector<std::wstring>& argv)
    {
        std::wistringstream iss(input);
        std::wstring token;

        argc = 0;
        argv.clear();
        while (iss >> token)
        {
            argv.push_back(token);
            argc++;
        }
    }

    tStringList CLI_Parser::ToList(int argc, char* argv[])
    {
        tStringList list;

        for (int i = 0; i < argc; i++)
        {
            string sParam(argv[i]);
            list.emplace_back(sParam);
        }
        return list;
    }


    tWStringList CLI_Parser::ToList(int argc, wchar_t* argv[])
    {
        tWStringList list;

        for (int i = 0; i < argc; i++)
        {
            wstring sParam(argv[i]);
            list.emplace_back(sParam);
        }
        return list;
    }

    // Quoting
    //
    // Blanks separate params and only quotes group them:
    //   "..."  anywhere in a param, with "" inside it for a literal quote
    //   '...'  only around a whole value, at the start of a param or right after "-key:", so the
    //          apostrophe in it's is just an apostrophe
    // EncloseWhitespaces writes any value so that it reads back unchanged.

    // where a '...' can open: the start of the param, or just past the ':' of "-key:"
    static size_t ValueStart(std::wstring_view s, size_t start)
    {
        if (start < s.length() && s[start] == L'-')
        {
            for (size_t i = start; i < s.length() && !iswblank(s[i]) && s[i] != L'\"'; i++)
            {
                if (s[i] == L':')
                    return i + 1;
            }
        }

        return start;
    }

    // Reads the param starting at i and returns where it ends, adding what it stands for to pValue
    static size_t ScanParam(std::wstring_view s, size_t i, std::wstring* pValue)
    {
        auto add = [pValue](wchar_t c)
        {
            if (pValue)
                *pValue += c;
        };

        size_t valueStart = ValueStart(s, i);
        while (i < s.length() && !iswblank(s[i]))
        {
            if (s[i] == L'\"')
            {
                for (i++; i < s.length(); i++)      // left open, it runs to the end of the line
                {
                    if (s[i] == L'\"')
                    {
                        i++;
                        if (i >= s.length() || s[i] != L'\"')
                            break;
                    }
                    add(s[i]);
                }
                continue;
            }

            if (s[i] == L'\'' && i == valueStart)
            {
                // closes only at the end of a param; without such a close it's a plain character
                size_t close = s.find(L'\'', i + 1);
                while (close != std::wstring_view::npos && close + 1 < s.length() && !iswblank(s[close + 1]))
                    close = s.find(L'\'', close + 1);

                if (close != std::wstring_view::npos)
                {
                    for (i++; i < close; i++)
                        add(s[i]);
                    i++;
                    continue;
                }
            }

            add(s[i++]);
        }

        return i;
    }

    std::wstring CLI_Parser::Unquote(const std::wstring& sParam)
    {
        wstring sValue;
        ScanParam(sParam, 0, &sValue);
        return sValue;
    }

    tWStringList CLI_Parser::ToList(const std::wstring& sCommandLine)
    {
        tWStringList list;

        int64_t start = 0;
        int64_t end = 0;
        while (GetNextParam(sCommandLine, start, end, end))
            list.emplace_back(Unquote(sCommandLine.substr((size_t)start, (size_t)(end - start))));

        return list;
    }

    std::wstring CLI_Parser::EncloseWhitespaces(const std::wstring& value)
    {
        if (!value.empty() && value[0] != L'\'' && value.find(L'\"') == wstring::npos && !SH::ContainsWhitespace(value))
            return value;

        return L"\"" + SH::replaceTokens(value, L"\"", L"\"\"") + L"\"";
    }

    std::wstring CLI_Parser::StripEnclosure(const std::wstring& value)
    {
        size_t len = value.length();
        if (len >= 2)
        {
            if ((value[0] == L'\"' && value[len - 1] == L'\"') ||
                (value[0] == L'\'' && value[len - 1] == L'\''))
            {
                return value.substr(1, len - 2);
            }
        }

        return value;
    }

    bool CLI_Parser::SplitNamedArg(const std::wstring& arg, std::wstring& msKey, std::wstring& msValue)
    {
        if (arg.length() < 3 || arg[0] != L'-')
            return false;

        size_t start_key = 1;
        if (SH::StartsWith(arg, L"--"))
            start_key = 2;

        size_t nIndexOfColon = arg.find(L':');
        if (nIndexOfColon == wstring::npos) // named parameter without value
        {
            msKey = arg.substr(start_key, arg.length() - start_key);
            msValue.clear();
            return true;
        }

        msKey = arg.substr(start_key, nIndexOfColon - start_key);
        msValue = arg.substr(nIndexOfColon + 1);
        return true;
    }


    void CLI_Parser::GetHelpTable(wstring sMode, Table& help)
    {
        sMode = ResolveMode(sMode);

        // help is prose: descriptions and info lines that run long break between words. Cells
        // that must not break (names, examples) carry NO_WRAP styles of their own.
        help.tableStyle.wrapping = Style::WORD_WRAP;

        // a description much longer than the rest wraps rather than widening the whole table
        help.SetBalancedWrapping(kHelpWrapPercentile, kHelpMaxMeasure);

        bool bMultiMode = !mModeToCLI_Parser.empty();
        if (bMultiMode)
        {
            bool bShowModeTable = false;
            if (sMode.empty())
            {
                GetAppDescriptionHelpTable(help);
                help.AddGap();      // closes the description's box, so the commands are a section of their own, as Additional Help is
                bShowModeTable = true;
            }
            else if (IsRegisteredMode(sMode))
            {
                // Asking for help on an expert command by name is opting in, so show it along with its expert parameters.
                // Scoped to this table only; the flag itself is persisted and must not be left on.
                bool bShowExpert = CLP::show_expert_parameters;
                if (mModeToCLI_Parser[sMode].IsExpert())
                    CLP::show_expert_parameters = true;

                GetModeHelpTable(sMode, help);
                GetUsageTable(sMode, help);
                help.AddRow(L" ");

                CLP::show_expert_parameters = bShowExpert;
            }
            else
            {
                bShowModeTable = true;
            }

            if (bShowModeTable)
            {
                // "app repo ?" where "repo" only starts commands lists just those, and where it's a
                // help group's title lists that group
                const HelpGroup* pGroup = FindHelpGroup(sMode);
                wstring sUnder = (pGroup || HasCommandsUnder(sMode)) ? sMode : wstring();

                if (!sMode.empty())     // otherwise the section's rule is the top of the box after the description
                    help.AddRow(L"");
                if (sUnder.empty() || pGroup)   // a group's own title heads its commands
                    help.AddSeparator(Style::Section, { L" Available Commands " });
                else
                    help.AddSeparator(Style::Section, { L" \"" + sUnder + L"\" Commands " });

                if (mHelpGroups.empty())
                {
                    help.AddSeparator(Style::Subsection, { L" Command ", L" Description " });
                    help.AddRow(L"", L"");
                    GetCommandsTable(help, sUnder);
                    help.AddRow(L"", L"");
                }
                else    // the group titles head the table, so no column header
                {
                    help.AddRow(L"");               // one cell: the column line starts at the first group's title
                    GetCommandsTable(help, sUnder);
                    help.AddRow(L"", L"");          // two cells: the column line runs on into the bottom rule
                }
            }
        }
        else
        {
            GetAppDescriptionHelpTable(help);
            GetModeHelpTable(L"", help);
            GetUsageTable(L"", help);
            help.AddSeparator();
        }
        
        help.AddSeparator();
        help.AddGap();

        help.AddSeparator(Style::Section, { L" Additional Help " });
        help.AddSeparator(Style::Subsection, { L" Param ", L" Description ", L" Example " });
        if (!mModeToCLI_Parser.empty())
        {
            auto it = mModeToCLI_Parser.begin();
            wstring sSampleMode = (*it).first;
            help.AddRow(Cell(L"?", Style::Param), Cell::Label(L"Help for any command", Style::Default.color_w()), Cell(appName + L" " + sSampleMode + L" ? ", Style::Param));
        }


        help.AddRow(Cell(L"??", Style::Param), Cell::Label(L"General Help", Style::Default.color_w()), Cell(appName + L" ??", Style::Param));
#ifdef ENABLE_CLE
        help.AddRow(Cell(L"!", Style::Param), Cell::Label(L"Interactive Command Editor", Style::Default.color_w()), Cell(appName + L" ! ", Style::Param));
#endif

        return;
    }


    std::wstring CLI_Parser::ToEnclosedString(const tWStringList& list)
    {
        if (list.empty())
            return {};

        wstring s;
        for (const auto& entry : list)
        {
            // A named param keeps its "-key:" outside the quotes. Wrapping the whole token would
            // bury the leading '-', and the line would read back as a positional.
            wstring sKey;
            wstring sValue;
            SplitNamedArg(entry, sKey, sValue);
            const wstring sPrefix = entry.substr(0, entry.length() - sValue.length());
            if (!sValue.empty() && EncloseWhitespaces(sPrefix) == sPrefix)
                s += sPrefix + EncloseWhitespaces(sValue) + L" ";
            else
                s += EncloseWhitespaces(entry) + L" ";
        }

        return s.substr(0, s.length() - 1); // strip last ' '
    }


    Response CLI_Parser::Parse(int argc, char* argv[])
    {

#ifdef ENABLE_CLE
        CLP::CLI_Editor editor;
#endif

        appPath = SH::s2w(string(argv[0]));
        tStringList args(ToList(argc - 1, argv + 1));

        appName = fs::path(appPath).filename().wstring();
        appPath = fs::path(appPath).parent_path().wstring();

#ifdef ENABLE_COMMAND_HISTORY
        if (enableHistory)
            LoadHistory();
#endif

        return HandleParsedArgs(SH::s2w(args));
    }

#ifndef ZCLI_STREAM_ONLY
    Response CLI_Parser::ParseCommandline()
    {
        tWStringList args = GetWideArgs();
        if (args.empty())
        {
            return Response(Response::kError, L"No arguments to parse.");
        }

        appPath = GetExecutablePath();
        args.pop_front();

#ifdef _WIN64
        // Ensure the appPath extension includes ".exe" since it can be launched without
        if (appPath.length() > 4)
        {
            if (!SH::EndsWith(appPath, L".exe", false))
                appPath += L".exe";
        }
#endif

        appName = fs::path(appPath).filename().wstring();
        appPath = fs::path(appPath).parent_path().wstring();

#ifdef ENABLE_COMMAND_HISTORY
        if (enableHistory)
            LoadHistory();
#endif

        return HandleParsedArgs(args);
    }
#endif

#ifdef ENABLE_COMMAND_HISTORY

    std::vector<CLI_Parser::ArgUnit> CLI_Parser::SplitIntoArgUnits(const std::wstring& sCommandLine)
    {
        std::vector<ArgUnit> units;

        tEnteredParams params = ParamsFromText(sCommandLine);
        for (size_t i = 0; i < params.size(); i++)
        {
            int64_t start = params[i].mRawCLI_StartIndex;
            if (start < 0)
                continue;

            // up to the next parameter, so a value taken from the following token comes along
            int64_t end = (i + 1 < params.size()) ? params[i + 1].mRawCLI_StartIndex : (int64_t)sCommandLine.length();
            if (end <= start)
                continue;

            wstring sRaw = sCommandLine.substr((size_t)start, (size_t)(end - start));
            while (!sRaw.empty() && iswspace(sRaw.back()))
                sRaw.pop_back();

            if (sRaw.empty())
                continue;

            units.push_back({ sRaw, params[i].IsNamed() ? params[i].msKey : wstring() });
        }

        return units;
    }

    std::wstring CLI_Parser::MergeCommandLines(const std::wstring& sEntered, const std::wstring& sSaved)
    {
        // The saved line is parsed first so that msMode ends up resolved from the entered line
        // when it has a command of its own, and stays on the saved one when it doesn't.
        std::vector<ArgUnit> savedUnits = SplitIntoArgUnits(sSaved);
        std::vector<ArgUnit> enteredUnits = SplitIntoArgUnits(sEntered);

        tWStringList positionals;
        tWStringList named;
        tWStringList enteredKeys;

        for (const auto& unit : enteredUnits)
        {
            if (unit.key.empty())
            {
                positionals.push_back(unit.raw);
            }
            else
            {
                named.push_back(unit.raw);
                enteredKeys.push_back(unit.key);
            }
        }

        size_t positionalsEntered = positionals.size();
        size_t savedPositional = 0;

        for (const auto& unit : savedUnits)
        {
            if (unit.key.empty())
            {
                // an entered positional wins its slot; the saved set fills only the slots left over
                if (++savedPositional > positionalsEntered)
                    positionals.push_back(unit.raw);

                continue;
            }

            // a saved set that names another set would recurse, and one that saves itself would
            // rewrite it on every use
            if (SH::Compare(unit.key, L"options", false) || SH::Compare(unit.key, L"save_options", false))
                continue;

            bool bEntered = false;
            for (const auto& key : enteredKeys)
            {
                if (SH::Compare(key, unit.key, false))
                {
                    bEntered = true;
                    break;
                }
            }

            if (!bEntered)
                named.push_back(unit.raw);
        }

        positionals.splice(positionals.end(), named);

        // the units are already in command line form, quotes and all, so they are joined as is
        wstring sMerged;
        for (const auto& unit : positionals)
            sMerged += unit + L" ";

        if (!sMerged.empty())
            sMerged.pop_back();

        return sMerged;
    }

    // true if the value is a history entry number
    static bool IsHistoryIndex(const std::wstring& sValue)
    {
        if (sValue.empty())
            return false;

        for (wchar_t c : sValue)
        {
            if (!iswdigit(c))
                return false;
        }

        return true;
    }

    Response CLI_Parser::HandleHistoryArgs(tWStringList& params)
    {
        wstring sValue;

        if (RemoveCLPArg(L"history_delete", params, sValue) || RemoveCLPArg(L"hdelete", params, sValue))
        {
            if (!IsHistoryIndex(sValue))
            {
                return Response(Response::kErrorInput, Style::Err.color_w() + L"--history_delete needs the number of an entry. (see --history)" + ANSI_RESET_W);
            }

            if (!DeleteHistoryEntry(SH::ToInt(sValue)))
            {
                return Response(Response::kErrorInput, Style::Err.color_w() + L"No history entry " + sValue + L" to delete. (see --history)" + ANSI_RESET_W);
            }

            zout << L"Deleted history entry " << Style::Param.color_w() << sValue << ANSI_RESET_W << L"\n";
            return Response::kShowHistory;      // nothing left to run, so show what remains
        }

        if (!RemoveCLPArg(L"history", params, sValue) && !RemoveCLPArg(L"h", params, sValue))
            return Response::kOK;

        if (sValue.empty())
            return Response::kShowHistory;

        int64_t index = IsHistoryIndex(sValue) ? SH::ToInt(sValue) : 0;
        if (index < 1 || index > (int64_t)commandHistory.size())
        {
            return Response(Response::kErrorInput, Style::Err.color_w() + L"No history entry " + sValue + L". (" + SH::FromIntW((int64_t)commandHistory.size()) + L" recorded, see --history)" + ANSI_RESET_W);
        }

        auto it = commandHistory.begin();
        std::advance(it, index - 1);

        params = ToList(MergeCommandLines(ToEnclosedString(params), (*it).second));

#ifdef _WIN64
        // A recalled line is handed back to the shell rather than run, so it can be looked over and edited
        // first, as the interactive editor does. Only when stdout is a console: a redirected run wants the
        // command, not keystrokes typed into whatever window has focus. Linux has no way to fill the
        // shell's input line (see OutputCommandToShell), so there the recalled line just runs.
        if (gConsole.GetStylizedOut())
        {
            wstring sFullLine = ComposeCommandLine(ToEnclosedString(params), true);

            zout << L"\n" << Style::ANSI_PARAM << sFullLine << ANSI_RESET;
            OutputCommandToShell(sFullLine);

            return Response::kCanceled;     // nothing ran, so nothing is added to the history
        }
#endif

        return Response::kOK;
    }

#endif // ENABLE_COMMAND_HISTORY

    Response CLI_Parser::ResolveConfigPath(const std::wstring& sValue, std::wstring& sOutPath)
    {
        sOutPath = sValue;

#ifdef ENABLE_COMMAND_HISTORY
        std::error_code ec;
        if (!IsHistoryIndex(sValue) || fs::exists(ExpandEnvVars(sValue), ec))
            return Response::kOK;

        int64_t index = SH::ToInt(sValue);
        if (index < 1 || index > (int64_t)configHistory.size())
            return Response(Response::kErrorInput, Style::Err.color_w() + L"No config history entry " + sValue + L". (" + SH::FromIntW((int64_t)configHistory.size()) + L" recorded, see --config_history)" + ANSI_RESET_W);

        auto it = configHistory.begin();
        std::advance(it, index - 1);
        sOutPath = (*it).second;
#endif

        return Response::kOK;
    }

    void CLI_Parser::ShowConfigHistory()
    {
#ifdef ENABLE_COMMAND_HISTORY
        if (enableHistory && !configHistory.empty())
        {
            Table t;
            t.SetBorderStyle(L"rounded", ANSI_BORDER);
            t.tableTitle = Style::Section.color_w() + L" Config History ";

            int64_t counter = 1;
            for (const auto& [time, sPath] : configHistory)
            {
                std::error_code ec;
                wstring sFile = Style::Param.color_w() + sPath + ANSI_RESET_W;
                if (!fs::exists(sPath, ec))
                    sFile += Style::Err.color_w() + L" [file not found]" + ANSI_RESET_W;

                t.AddRow(Cell::Number(counter++), Cell(SH::FormatFriendlyRelativeTimeW(time), Style::RIGHT), Cell(sFile));
            }

            zout << t.ToStringW();
            zout << L"Run one again with " << Style::Param.color_w() << L"--config:#" << ANSI_RESET_W << L", or look it over with " << Style::Param.color_w() << L"--config_view:#" << ANSI_RESET_W << L"\n";
            return;
        }
#endif

        zout << Style::Warn.color_w() << L"No configs recorded." << ANSI_RESET_W << L"\n";
    }

    Response CLI_Parser::ConfirmConfigUnused()
    {
        wstring sList;
        for (const auto& sKey : mConfigUnused)
            sList += (sList.empty() ? L"" : L", ") + sKey;

        wstring sWho = msMode.empty() ? appName : L"the \"" + msMode + L"\" command";
        wstring sWarning = Style::Warn.color_w() + L"--config:" + msConfigPath + L" has settings " + sWho + L" doesn't take: " + ANSI_RESET_W
                         + Style::Param.color_w() + sList + ANSI_RESET_W;

        // nobody to ask, or nothing will run
        if (mbConfigView || !IsInteractive())
        {
            zerr << sWarning << Style::Warn.color_w() << L" (ignored)" << ANSI_RESET_W << L"\n" << std::flush;
            return Response::kOK;
        }

        zout << sWarning << L"\n" << L"Ignore them and continue? [y/N] " << std::flush;

        string sAnswer;
        std::getline(std::cin, sAnswer);
        SH::make_lower(sAnswer);
        sAnswer.erase(std::remove_if(sAnswer.begin(), sAnswer.end(), [](char c) { return isspace((unsigned char)c) != 0; }), sAnswer.end());

        if (sAnswer == "y" || sAnswer == "yes")
            return Response::kOK;

        zout << L"Canceled\n";
        return Response::kCanceled;
    }

    static bool IsBoolText(std::wstring s)
    {
        SH::make_lower(s);
        for (const wchar_t* b : { L"1", L"0", L"t", L"f", L"true", L"false", L"y", L"n", L"yes", L"no", L"on", L"off" })
        {
            if (s == b)
                return true;
        }

        return false;
    }

    bool CLI_Parser::IsCLPFlag(const std::wstring& sKey)
    {
        for (const wchar_t* flag : { L"verbose", L"v", L"debug", L"d", L"cols", L"bare", L"expert", L"no_history", L"config", L"config_save",
                                     L"config_view", L"config_history", L"history", L"h", L"history_delete", L"hdelete" })
        {
            if (SH::Compare(sKey, flag, false))
                return true;
        }

#ifdef ENABLE_TALLY
        if (SH::Compare(sKey, L"telemetry", false))
            return true;
#endif

#ifdef ENABLE_UPDATE_CHECK
        if (SH::Compare(sKey, L"update", false) || SH::Compare(sKey, L"update_check", false))
            return true;
#endif

        return false;
    }

    bool CLI_Parser::CLPFlagTakesValue(const std::wstring& sKey, const std::wstring& sNext)
    {
        if (sNext.empty() || sNext[0] == L'-' || sNext[0] == L'?' || sNext == L"!")
            return false;

        wstring sLowerKey(sKey);
        SH::make_lower(sLowerKey);

        if (sLowerKey == L"verbose" || sLowerKey == L"v" || sLowerKey == L"debug" || sLowerKey == L"d")
            return std::all_of(sNext.begin(), sNext.end(), [](wchar_t c) { return iswdigit(c) != 0; });

        if (sLowerKey == L"expert" || sLowerKey == L"telemetry" || sLowerKey == L"update_check")
            return IsBoolText(sNext);

        if (sLowerKey == L"cols")
        {
            if (sNext == L"bare")
                return true;

            for (const auto& scheme : Style::GetSchemes())
            {
                if (scheme.name == sNext)
                    return true;
            }

            return false;
        }

        // these always need a value
        if (sLowerKey == L"config" || sLowerKey == L"config_save" || sLowerKey == L"config_view")
            return true;

#ifdef ENABLE_COMMAND_HISTORY
        if (sLowerKey == L"history_delete" || sLowerKey == L"hdelete")
            return true;

        if (sLowerKey == L"history" || sLowerKey == L"h")
            return IsHistoryIndex(sNext);
#endif

        return false;
    }

    bool CLI_Parser::RemoveCLPArg(const std::wstring& sName, tWStringList& params, std::wstring& sOutValue)
    {
        for (auto it = params.begin(); it != params.end(); it++)
        {
            wstring sKey;
            wstring sValue;
            if (!SH::StartsWith(*it, L"--") || !SplitNamedArg(*it, sKey, sValue) || !SH::Compare(sKey, sName, false))
                continue;

            auto next = std::next(it);
            if ((*it).find(L':') == wstring::npos && next != params.end() && CLPFlagTakesValue(sName, *next))
            {
                sValue = *next;
                params.erase(next);
            }

            params.erase(it);
            sOutValue = sValue;
            return true;
        }

        return false;
    }

    // a json value as it would be typed on the command line; false for anything that can't be
    static bool ConfigValueToText(const json& value, wstring& sOut)
    {
        if (value.is_string())
            sOut = SH::s2w(value.get<string>());
        else if (value.is_boolean())
            sOut = value.get<bool>() ? L"1" : L"0";
        else if (value.is_number())
            sOut = SH::s2w(value.dump());
        else
            return false;

        return true;
    }

    // so "--v" on the command line and "--verbose" in a config file are recognized as the same flag
    static wstring CanonicalCLPFlag(wstring sKey)
    {
        SH::make_lower(sKey);
        if (sKey == L"v")
            return L"verbose";
        if (sKey == L"d")
            return L"debug";

        return sKey;
    }

    Response CLI_Parser::LoadConfig(const std::wstring& sPath, tWStringList& params)
    {
        auto configError = [&](const wstring& sMessage)
        {
            return Response(Response::kErrorInput, Style::Err.color_w() + L"--config:" + sPath + L" - " + sMessage + ANSI_RESET_W);
        };

        if (sPath.empty())
            return Response(Response::kErrorInput, Style::Err.color_w() + L"--config needs a file. (example: --config:settings.json)" + ANSI_RESET_W);

        string utf8;
        if (!SH::Load(ExpandEnvVars(sPath), utf8))
            return configError(L"can't read the file");

        json j;
        try
        {
            j = json::parse(utf8, nullptr, true, true);     // comments allowed
        }
        catch (const json::parse_error& e)
        {
            return configError(L"not valid json: " + SH::s2w(e.what()));
        }

        if (!j.is_object())
            return configError(L"should hold a json object, { \"key\": value, ... }");

        msConfigPath = sPath;
        mConfigUnused.clear();

        // the command on the line decides which section applies and which parameters are valid
        wstring sCommand;
        if (IsMultiMode())
        {
            sCommand = ResolveMode(GetCommandArgument(params));
            if (!IsRegisteredMode(sCommand))
                sCommand.clear();

            // without one, a config with a single command section runs that command
            if (sCommand.empty())
            {
                wstring sOnly;
                int64_t sections = 0;
                for (auto it = j.begin(); it != j.end(); ++it)
                {
                    wstring sSection = ResolveMode(SH::s2w(it.key()));
                    if (it.value().is_object() && IsRegisteredMode(sSection))
                    {
                        sOnly = sSection;
                        sections++;
                    }
                }

                if (sections == 1)
                    sCommand = msConfigCommand = sOnly;
            }
        }
        msMode = sCommand;

        struct ConfigSetting
        {
            wstring     sKey;           // "--verbose", or the name of the parameter it sets
            wstring     sValue;
            bool        bCLPFlag = false;
            bool        bTrue = false;  // a json true, which a "--" flag takes as the bare flag
            int64_t     slot = -1;      // positional parameters only
            bool        bDefault = false;   // the parameter's registered default, which needn't be applied
        };

        // Required parameters are applied anyway, since leaving one out is an error rather than its default
        auto isDefault = [](const ParamDesc& desc, const wstring& sValue)
        {
            wstring sDefault;
            json def = json::parse(SH::w2s(desc.msDefault), nullptr, false);
            return !desc.IsRequired() && !def.is_discarded() && ConfigValueToText(def, sDefault) && sDefault == sValue;
        };
        std::vector<ConfigSetting> settings;

        auto addSettings = [&](const json& obj, const wstring& sSection) -> Response
        {
            wstring sWhere = sSection.empty() ? L"" : L" (in \"" + sSection + L"\")";

            for (auto it = obj.begin(); it != obj.end(); ++it)
            {
                wstring sRawKey = SH::s2w(it.key());
                const json& value = it.value();

                if (value.is_object())
                {
                    if (!sSection.empty())
                        return configError(L"\"" + sRawKey + L"\"" + sWhere + L" - command sections can't be nested");

                    if (!IsRegisteredMode(ResolveMode(sRawKey)))
                        return configError(L"\"" + sRawKey + L"\" isn't a command");

                    continue;   // applied after the top level
                }

                ConfigSetting setting;
                if (!ConfigValueToText(value, setting.sValue))
                    return configError(L"\"" + sRawKey + L"\"" + sWhere + L" should be a string, number or true/false");

                if (SH::StartsWith(sRawKey, L"--"))
                {
                    wstring sFlag = CanonicalCLPFlag(sRawKey.substr(2));
                    bool bHistoryFlag = sFlag == L"history" || sFlag == L"h" || sFlag == L"history_delete" || sFlag == L"hdelete";
                    bool bConfigFlag = sFlag == L"config" || sFlag == L"config_save" || sFlag == L"config_view" || sFlag == L"config_history";
                    if (!IsCLPFlag(sFlag) || bConfigFlag || sFlag == L"update" || bHistoryFlag)
                        return configError(L"\"" + sRawKey + L"\"" + sWhere + L" isn't a flag a config file can set");

                    setting.sKey = L"--" + sFlag;
                    setting.bCLPFlag = true;
                    setting.bTrue = value.is_boolean() && value.get<bool>();

                    // flags are off unless given, except these which persist between runs
                    setting.bDefault = value.is_boolean() && !setting.bTrue && sFlag != L"expert" && sFlag != L"telemetry" && sFlag != L"update_check";
                }
                else
                {
                    // without a command there's nothing to check against; ParseAppArgs reports that
                    if (IsMultiMode() && sCommand.empty())
                        continue;

                    ParamDesc* pDesc = nullptr;
                    if (GetDescriptor(sRawKey, &pDesc))
                    {
                        setting.sKey = pDesc->msName;
                        setting.bDefault = isDefault(*pDesc, setting.sValue);
                    }
                    else
                    {
                        // positionals are set by their registered name, "SOURCE"
                        for (const auto& desc : mGeneralCLI_Parser.mParameterDescriptors)
                        {
                            if (desc.IsPositional() && SH::Compare(desc.msName, sRawKey, false))
                            {
                                setting.sKey = desc.msName;
                                setting.slot = desc.mnPosition;
                                setting.bDefault = isDefault(desc, setting.sValue);
                            }
                        }

                        if (setting.slot < 0 && !sCommand.empty())
                        {
                            for (const auto& desc : mModeToCLI_Parser[sCommand].mParameterDescriptors)
                            {
                                if (desc.IsPositional() && SH::Compare(desc.msName, sRawKey, false))
                                {
                                    setting.sKey = desc.msName;
                                    setting.slot = mGeneralCLI_Parser.GetNumPositionalParamsRegistered() + desc.mnPosition;
                                    setting.bDefault = isDefault(desc, setting.sValue);
                                }
                            }
                        }

                        // one the command doesn't take is skipped, and ConfirmConfigUnused says so
                        if (setting.slot < 0)
                        {
                            mConfigUnused.push_back(sSection.empty() ? sRawKey : sSection + L"." + sRawKey);
                            continue;
                        }
                    }
                }

                // a command's section replaces a top level setting of the same parameter
                auto existing = std::find_if(settings.begin(), settings.end(), [&](const ConfigSetting& s) { return SH::Compare(s.sKey, setting.sKey, false); });
                if (existing != settings.end())
                    *existing = setting;
                else
                    settings.push_back(setting);
            }

            return Response::kOK;
        };

        Response response = addSettings(j, L"");
        if (response.state != Response::kOK)
            return response;

        if (!sCommand.empty())
        {
            for (auto it = j.begin(); it != j.end(); ++it)
            {
                if (it.value().is_object() && ResolveMode(SH::s2w(it.key())) == sCommand)
                {
                    response = addSettings(it.value(), SH::s2w(it.key()));
                    if (response.state != Response::kOK)
                        return response;
                }
            }
        }

        // what the command line already specifies, with the config's command in front when it
        // supplies one, so a positional on the line isn't taken for the command
        wstring sLine = ToEnclosedString(params);
        if (!msConfigCommand.empty())
            sLine = msConfigCommand + L" " + sLine;
        tEnteredParams entered = ParamsFromText(sLine);
        msMode = sCommand;

        tWStringList enteredKeys;
        int64_t enteredPositionals = 0;
        for (const auto& e : entered)
        {
            if (e.IsCLPSetting())
                enteredKeys.push_back(L"--" + CanonicalCLPFlag(e.msKey));
            else if (e.IsNamed())
                enteredKeys.push_back(e.mpRelatedDesc ? e.mpRelatedDesc->msName : e.msKey);
            else if (e.IsPositional())
                enteredPositionals++;
        }

        auto isEntered = [&](const wstring& sKey)
        {
            return std::any_of(enteredKeys.begin(), enteredKeys.end(), [&](const wstring& k) { return SH::Compare(k, sKey, false); });
        };

        // An entered positional wins its slot. The config fills the slots after those, and has to
        // fill them in order - a value for the 3rd with the 2nd open would land in the 2nd.
        std::sort(settings.begin(), settings.end(), [](const ConfigSetting& a, const ConfigSetting& b) { return a.slot < b.slot; });

        // A default is held back, and only applied when a later positional needs its slot filled
        int64_t nextSlot = enteredPositionals;
        std::vector<ConfigSetting*> heldDefaults;
        for (auto& setting : settings)
        {
            if (setting.slot < 0)
                continue;

            if (setting.sValue.empty())     // empty means "not set"
                continue;

            if (setting.slot < enteredPositionals)
                continue;   // the command line wins

            if (setting.slot != nextSlot)
                return configError(L"sets " + setting.sKey + L", but nothing fills the positional parameter before it");

            if (setting.sValue[0] == L'-')
                return configError(L"the value for " + setting.sKey + L" starts with '-' and would be read as a named parameter");

            nextSlot++;
            if (setting.bDefault)
            {
                heldDefaults.push_back(&setting);
                continue;
            }

            for (ConfigSetting* pHeld : heldDefaults)
            {
                mConfigAppArgs.push_back(pHeld->sValue);
                mConfigApplied.push_back(pHeld->sKey);
            }
            heldDefaults.clear();

            mConfigAppArgs.push_back(setting.sValue);
            mConfigApplied.push_back(setting.sKey);
        }

        for (auto& setting : settings)
        {
            if (setting.slot >= 0)
                continue;

            if (setting.sValue.empty() || setting.bDefault)
                continue;

            if (isEntered(setting.sKey))
                continue;   // the command line wins

            if (setting.bCLPFlag)
                params.push_back(setting.bTrue ? setting.sKey : setting.sKey + L":" + setting.sValue);   // handled by the rest of ParseCLPArgs
            else
                mConfigAppArgs.push_back(L"-" + setting.sKey + L":" + setting.sValue);

            mConfigApplied.push_back(setting.sKey);
        }

        return Response::kOK;
    }

    // A parameter value from ValueAsJson as it reads on a command line: "true" for a bool and
    // 1.5 rather than 1.500000
    static wstring JsonLiteralToText(const wstring& sJsonLiteral)
    {
        json value = json::parse(SH::w2s(sJsonLiteral), nullptr, false);
        if (value.is_boolean())
            return value.get<bool>() ? L"true" : L"false";

        wstring sText;
        if (value.is_discarded() || !ConfigValueToText(value, sText))
            return {};

        return sText;
    }

    bool CLI_Parser::ShowRunningConfig(bool bDetail)
    {
        // a parameter is the command line's when the typed line names it, the file's when
        // LoadConfig supplied it, and otherwise at its default
        auto fromLine = [&](const ParamDesc* pDesc)
        {
            return std::any_of(mParsedEntries.begin(), mParsedEntries.end(), [&](const EnteredParam& e) { return e.mpRelatedDesc == pDesc; });
        };
        auto fromFile = [&](const ParamDesc& desc)
        {
            return std::any_of(mConfigApplied.begin(), mConfigApplied.end(), [&](const wstring& k) { return SH::Compare(k, desc.msName, false); });
        };

        Table t;
        t.SetBorderStyle(L"rounded", ANSI_BORDER);
        t.tableTitle = Style::Section.color_w() + (mbConfigView ? L" Config: " : L" Running with config: ") + ExpandEnvVars(msConfigPath) + L" ";

        // the command heads the table, above the parameters it takes
        if (IsMultiMode() && !msMode.empty())
        {
            wstring sCommand(msMode);
            SH::make_upper(sCommand);
            // one cell, so it spans the table rather than taking the parameter columns
            t.AddRow(Cell(L"Command: " + Style::Param.color_w() + sCommand + ANSI_RESET_W, Style(Style::Title.col(), Style::LEFT, Style::NO_WRAP)));
        }

        if (bDetail)
            t.AddSeparator(Style::Subsection, { L" Parameter ", L" Value ", L" From " });
        else
            t.AddSeparator(Style::Subsection, { L" Parameter ", L" Value " });

        auto addRow = [&](const wstring& sName, const wstring& sValue, const wstring& sFrom)
        {
            // a parameter left at its default is subtle across the whole row
            bool bDefault = sFrom == L"default";
            Style nameStyle = bDefault ? Style::Subtle : Style::Param;
            Style valueStyle = bDefault ? Style::Subtle : Style::Default;
            if (bDetail)
                t.AddRow(Cell(sName, nameStyle), Cell(sValue, valueStyle), Cell(sFrom, Style::Subtle));
            else
                t.AddRow(Cell(sName, nameStyle), Cell(sValue, valueStyle));
        };

        bool bFlagged = false;

        CLModeParser* pModeParser = IsRegisteredMode(msMode) ? &mModeToCLI_Parser[msMode] : nullptr;

        // positionals in the order they're filled, then the named ones
        for (bool bPositional : { true, false })
        {
            for (CLModeParser* pParser : { &mGeneralCLI_Parser, pModeParser })
            {
                if (!pParser)
                    continue;

                for (const auto& desc : pParser->mParameterDescriptors)
                {
                    if (desc.IsPositional() != bPositional)
                        continue;

                    wstring sFrom = fromLine(&desc) ? (fromFile(desc) ? L"file" : L"command line") : L"default";
                    wstring sValue = JsonLiteralToText(ValueAsJson(desc));

                    // without detail, only what was set; an unset parameter runs at its default
                    if (!bDetail && (sFrom == L"default" || sValue.empty()))
                        continue;
                    if (desc.HideParam() && sFrom == L"default")
                        continue;

                    // a set value that wouldn't be accepted says why on its own row, e.g. [FILE NOT FOUND]
                    if (sFrom != L"default" && !sValue.empty())
                    {
                        Response satisfied = desc.Satisfied();
                        if (satisfied.state != Response::kOK)
                        {
                            wstring sWhy(satisfied.details);
                            SH::make_upper(sWhy);
                            sValue += Style::Err.color_w() + L" [" + sWhy + L"]" + ANSI_RESET_W;
                            bFlagged = true;
                        }
                    }

                    wstring sName = desc.IsNamed() ? L"-" + desc.msName : desc.msName;
                    addRow(sName, sValue, sFrom);
                }
            }
        }

        zout << t.ToStringW();
        return bFlagged;
    }

    std::wstring CLI_Parser::ValueAsJson(const ParamDesc& param)
    {
        json value;
        switch (param.mValueType)
        {
        case ParamDesc::kAString:   value = *(string*)param.mpValue;                break;
        case ParamDesc::kWString:   value = SH::w2s(*(wstring*)param.mpValue);      break;
        case ParamDesc::kInt64:     value = *(int64_t*)param.mpValue;               break;
        case ParamDesc::kBool:      value = *(bool*)param.mpValue;                  break;
        case ParamDesc::kFloat:
        {
            // through float's own precision, so 1.2f is written as 1.2 rather than 1.2000000476837158
            char buf[32];
            snprintf(buf, sizeof(buf), "%.7g", *(float*)param.mpValue);
            value = std::stod(buf);
            break;
        }
        case ParamDesc::kUnknown:
        default:
            return L"null";
        }

        return SH::s2w(value.dump(-1, ' ', false, json::error_handler_t::replace));
    }

    std::wstring ParamDesc::DefaultText() const
    {
        return JsonLiteralToText(msDefault);
    }

    Response CLI_Parser::SaveConfig(const std::wstring& sPath)
    {
        auto comment = [](const wstring& sIndent, const wstring& sText)
        {
            wstring sOut;
            std::wistringstream lines(sText);
            wstring sLine;
            while (std::getline(lines, sLine))
                sOut += sIndent + L"// " + sLine + L"\n";
            return sOut;
        };

        auto jsonKey = [](const wstring& sKey) { return SH::s2w(json(SH::w2s(sKey)).dump(-1, ' ', false, json::error_handler_t::replace)); };

        // A "key": value line, with any comment lines above it, a blank line before it, and a comment after it
        struct Entry
        {
            wstring sAbove;
            bool    bGap = false;
            wstring sCode;
            wstring sComment;
        };

        // Lays out entries with commas between, lining up the comments after the values in one column.
        // A line too long for the column just puts its comment after it, rather than pushing all of them out.
        auto join = [](const std::vector<Entry>& entries)
        {
            const size_t kMaxColumn = 48;

            std::vector<wstring> codes;
            size_t column = 0;
            for (size_t i = 0; i < entries.size(); i++)
            {
                codes.push_back(entries[i].sCode + (i + 1 < entries.size() ? L"," : L""));
                if (!entries[i].sComment.empty() && codes.back().length() <= kMaxColumn)
                    column = std::max(column, codes.back().length());
            }

            wstring sOut;
            for (size_t i = 0; i < entries.size(); i++)
            {
                const Entry& entry = entries[i];
                if (i > 0 && (entry.bGap || !entry.sAbove.empty()))
                    sOut += L"\n";
                sOut += entry.sAbove + codes[i];

                std::wistringstream lines(entry.sComment);
                wstring sLine;
                for (bool bFirst = true; std::getline(lines, sLine); bFirst = false)
                {
                    if (bFirst)
                        sOut += wstring(column > codes[i].length() ? column - codes[i].length() + 2 : 2, L' ');
                    else
                        sOut += L"\n" + wstring(std::max(column, codes[i].length()) + 2, L' ');
                    sOut += L"// " + sLine;
                }
                sOut += L"\n";
            }

            return sOut;
        };

        auto paramEntries = [&](const std::vector<ParamDesc>& descs, const wstring& sIndent)
        {
            std::vector<Entry> entries;
            for (const auto& desc : descs)
            {
                if (desc.IsUndocumented())
                    continue;

                wstring sName;
                wstring sType;
                desc.GetNameAndType(sName, sType);
                if (desc.mValueType == ParamDesc::kBool)
                {
                    sType = L"true/false";
                }
                else if (!desc.mAllowedStrings.empty())
                {
                    sType.clear();
                    for (const auto& sAllowed : desc.mAllowedStrings)
                        sType += (sType.empty() ? L"" : L"|") + sAllowed;
                }

                wstring sInfo = sType;
                if (desc.IsRequired())
                    sInfo += L", required";
                if (desc.IsExpert())
                    sInfo += L", expert";
                if (!desc.msDefault.empty())
                    sInfo += L", default " + desc.msDefault;
                if (!desc.GetShortDescription().empty())
                    sInfo += L" - " + desc.GetShortDescription();

                Entry entry;
                entry.sCode = sIndent + jsonKey(desc.msName) + L": " + ValueAsJson(desc);
                entry.sComment = sInfo;
                entries.push_back(entry);
            }

            return entries;
        };

        std::vector<Entry> topEntries;

        // the flags given this run, so the file reproduces the same output
        for (const auto& sFlag : mCLPFlagsSet)
        {
            wstring sKey;
            wstring sValue;
            SplitNamedArg(sFlag, sKey, sValue);

            wstring sJsonValue = L"true";
            if (!sValue.empty())
            {
                bool bNumber = std::all_of(sValue.begin(), sValue.end(), [](wchar_t c) { return iswdigit(c) != 0; });
                sJsonValue = bNumber ? sValue : jsonKey(sValue);
            }

            Entry entry;
            if (topEntries.empty())
                entry.sAbove = comment(L"  ", L"Output flags, see ?? for help");
            entry.sCode = L"  " + jsonKey(L"--" + sKey) + L": " + sJsonValue;
            topEntries.push_back(entry);
        }

        std::vector<Entry> generalEntries = paramEntries(mGeneralCLI_Parser.mParameterDescriptors, L"  ");
        if (!generalEntries.empty())
            generalEntries.front().bGap = true;
        topEntries.insert(topEntries.end(), generalEntries.begin(), generalEntries.end());

        for (auto& [sCommand, modeParser] : mModeToCLI_Parser)
        {
            if (sCommand != msMode)
                continue;

            Entry section;
            section.bGap = true;
            wstring sDescription = modeParser.GetModeDescription();
            if (modeParser.IsExpert())
                sDescription += L" (expert)";
            if (!sDescription.empty())
                section.sAbove = comment(L"  ", sDescription);

            std::vector<Entry> entries = paramEntries(modeParser.mParameterDescriptors, L"    ");
            if (entries.empty())
                section.sCode = L"  " + jsonKey(sCommand) + L": {}";
            else
                section.sCode = L"  " + jsonKey(sCommand) + L": {\n" + join(entries) + L"  }";

            topEntries.push_back(section);
        }

        wstring sText = comment(L"", appName + L" config. Load it with --config:FILE - anything given on the command line wins over it.");
        if (!msAppDescription.empty())
            sText += comment(L"", msAppDescription);
        sText += L"{\n" + join(topEntries) + L"}\n";

        wstring sFile(ExpandEnvVars(sPath));
        if (!SH::Save(sFile, sText))
            return Response(Response::kError, Style::Err.color_w() + L"--config_save:" + sPath + L" - can't write the file" + ANSI_RESET_W);

#ifdef ENABLE_COMMAND_HISTORY
        // a saved file goes in the config history as a run one does, by its full path
        if (enableHistory)
        {
            std::error_code ec;
            fs::path fullPath = fs::absolute(sFile, ec);
            CLP::AddToConfigHistory(ec ? sFile : fullPath.lexically_normal().wstring());
        }
#endif

        return Response::kOK;
    }

    Response CLI_Parser::ApplyConfigToLine(const std::wstring& sLine, const std::wstring& sPath, std::wstring& sOutLine)
    {
        auto clearConfigState = [this]()
        {
            msConfigPath.clear();
            mConfigAppArgs.clear();
            mConfigApplied.clear();
            mConfigUnused.clear();
            msConfigCommand.clear();
        };

        clearConfigState();

        tWStringList params = ToList(sLine);
        Response response = LoadConfig(sPath, params);
        if (response.state == Response::kOK)
        {
            // laid out as HandleParsedArgs runs it: the config's command in front, its parameters after the line's
            if (!msConfigCommand.empty())
            {
                tWStringList words = ToList(msConfigCommand);
                params.splice(params.begin(), words);
            }
            params.insert(params.end(), mConfigAppArgs.begin(), mConfigAppArgs.end());
            sOutLine = ToEnclosedString(params);

#ifdef ENABLE_COMMAND_HISTORY
            // a loaded file goes in the config history as a run or saved one does, which is where
            // the editor's next load starts from
            if (enableHistory)
            {
                std::error_code ec;
                wstring sFile(ExpandEnvVars(sPath));
                fs::path fullPath = fs::absolute(sFile, ec);
                CLP::AddToConfigHistory(ec ? sFile : fullPath.lexically_normal().wstring());
            }
#endif
        }

        clearConfigState();
        return response;
    }

    Response CLI_Parser::SaveConfigForLine(const std::wstring& sLine, const std::wstring& sPath)
    {
        if (sPath.empty())
            return Response(Response::kErrorInput, Style::Err.color_w() + L"Saving a config needs a file. (example: settings.json)" + ANSI_RESET_W);

        // a --config on the line supplies values as it would when the line runs
        wstring sFullLine(sLine);
        tWStringList params = ToList(sLine);
        wstring sConfig;
        if (RemoveCLPArg(L"config", params, sConfig))
        {
            Response response = ApplyConfigToLine(ToEnclosedString(params), sConfig, sFullLine);
            if (response.state != Response::kOK)
                return response;
        }

        tEnteredParams entries = ParamsFromText(sFullLine);
        if (IsMultiMode() && !IsRegisteredMode(msMode))
            return Response(Response::kErrorInput, Style::Err.color_w() + L"Saving a config needs a command on the line, since a config holds one command's settings" + ANSI_RESET_W);

        // every parameter's value as it is, to put back after the write
        struct SavedValue
        {
            ParamDesc*  pDesc;
            string      sA;
            wstring     sW;
            int64_t     n = 0;
            bool        b = false;
            float       f = 0.0f;
        };
        std::vector<SavedValue> saved;

        auto snapshot = [&saved](CLModeParser& parser)
        {
            for (auto& desc : parser.mParameterDescriptors)
            {
                SavedValue value;
                value.pDesc = &desc;
                switch (desc.mValueType)
                {
                case ParamDesc::kAString:   value.sA = *(string*)desc.mpValue;     break;
                case ParamDesc::kWString:   value.sW = *(wstring*)desc.mpValue;    break;
                case ParamDesc::kInt64:     value.n = *(int64_t*)desc.mpValue;     break;
                case ParamDesc::kBool:      value.b = *(bool*)desc.mpValue;        break;
                case ParamDesc::kFloat:     value.f = *(float*)desc.mpValue;       break;
                case ParamDesc::kUnknown:
                default:                    continue;
                }
                saved.push_back(value);
            }
        };

        snapshot(mGeneralCLI_Parser);
        for (auto& [sCommand, modeParser] : mModeToCLI_Parser)
            snapshot(modeParser);

        for (const auto& entry : entries)
        {
            if (entry.mpRelatedDesc)
                HandleParam(entry);     // a value that doesn't satisfy is written anyway, as --config_save does, to be fixed in the file
        }

        // the output flags on the line, as ParseCLPArgs notes them for --config_save
        tWStringList savedFlags(mCLPFlagsSet);
        mCLPFlagsSet.clear();
        for (const auto& entry : entries)
        {
            if (!entry.IsCLPSetting())
                continue;

            wstring sKey = CanonicalCLPFlag(entry.msKey);
            if (sKey == L"verbose" || sKey == L"debug" || sKey == L"cols" || sKey == L"bare" || sKey == L"expert")
                mCLPFlagsSet.push_back(entry.msValue.empty() ? L"--" + sKey : L"--" + sKey + L":" + entry.msValue);
        }

        Response response = SaveConfig(sPath);

        mCLPFlagsSet = savedFlags;
        for (const auto& value : saved)
        {
            switch (value.pDesc->mValueType)
            {
            case ParamDesc::kAString:   *(string*)value.pDesc->mpValue = value.sA;     break;
            case ParamDesc::kWString:   *(wstring*)value.pDesc->mpValue = value.sW;    break;
            case ParamDesc::kInt64:     *(int64_t*)value.pDesc->mpValue = value.n;     break;
            case ParamDesc::kBool:      *(bool*)value.pDesc->mpValue = value.b;        break;
            case ParamDesc::kFloat:     *(float*)value.pDesc->mpValue = value.f;       break;
            case ParamDesc::kUnknown:
            default:                                                                    break;
            }
        }

        return response;
    }

#ifdef ENABLE_UPDATE_CHECK
    // Replaces this exe with the latest release, then stops: the command line isn't run.
    Response CLI_Parser::RunUpdate()
    {
        const wstring sCurrent(SH::s2w(ZAPP_VERSION));
        zout << L"Checking for a newer " << appName << L"...\n";

        ZUpdate::Release release;
        std::string sError;
        if (!ZUpdate::Check(ZAPP_ID, ZAPP_VERSION, release, sError))
            return Response(Response::kError, Style::Err.color_w() + L"--update: " + SH::s2w(sError) + ANSI_RESET_W);

        const wstring sLatest(SH::s2w(release.sLatest));
        if (!ZUpdate::IsNewer(release.sLatest, ZAPP_VERSION))
        {
            zout << appName << L" " << Style::Param.color_w() << sCurrent << ANSI_RESET_W << L" is the latest.\n";
            return Response::kCanceled;
        }

        zout << L"Downloading " << Style::Param.color_w() << sLatest << ANSI_RESET_W << L" (" << SH::FromIntW(release.nSize / 1024) << L" KB)...\n";
        if (ZUpdate::Apply(release, sError) != ZUpdate::kUpdated)
            return Response(Response::kError, Style::Err.color_w() + L"--update: " + SH::s2w(sError) + ANSI_RESET_W);

        zout << L"Updated " << appName << L" " << sCurrent << L" -> " << Style::Param.color_w() << sLatest << ANSI_RESET_W << L"\n";
        return Response::kCanceled;
    }
#endif

    Response CLI_Parser::ParseCLPArgs(tWStringList& params)
    {
        std::wstring sOutArg;

#ifdef ENABLE_COMMAND_HISTORY
        if (enableHistory)
        {
            // first, so that anything a recalled line carries is handled by the rest of this function
            Response historyResponse = HandleHistoryArgs(params);
            if (historyResponse.state != Response::kOK)
                return historyResponse;
        }
#endif

        wstring msValue;

        // before the other flags, since the config file can set those too
        msConfigPath.clear();
        mConfigAppArgs.clear();
        mConfigApplied.clear();
        mConfigUnused.clear();
        msConfigCommand.clear();
        mbConfigView = false;

        if (RemoveCLPArg(L"config_history", params, msValue))
        {
            ShowConfigHistory();
            return Response::kCanceled;     // a listing, nothing to run
        }

        // --config_view loads the config as --config does, then shows it instead of running
        bool bConfig = RemoveCLPArg(L"config", params, msValue);
        wstring sViewValue;
        if (RemoveCLPArg(L"config_view", params, sViewValue))
        {
            if (bConfig)
                return Response(Response::kErrorInput, Style::Err.color_w() + L"--config and --config_view each name a config. Use one." + ANSI_RESET_W);

            bConfig = mbConfigView = true;
            msValue = sViewValue;
        }

        if (bConfig)
        {
            wstring sConfigPath;
            Response configResponse = ResolveConfigPath(msValue, sConfigPath);
            if (configResponse.state != Response::kOK)
                return configResponse;

            if (sConfigPath.empty())    // without a file, the ones run before
            {
                ShowConfigHistory();
                return Response::kCanceled;
            }

            configResponse = LoadConfig(sConfigPath, params);
            if (configResponse.state != Response::kOK)
                return configResponse;

            // the editor shows the line as the config fills it in, so it isn't asked about
            if (!mConfigUnused.empty() && !ContainsArgument(L"!", params))
            {
                configResponse = ConfirmConfigUnused();
                if (configResponse.state != Response::kOK)
                    return configResponse;
            }
        }

        msConfigSavePath.clear();
        if (RemoveCLPArg(L"config_save", params, msValue))
        {
            msConfigSavePath = msValue;
            if (msConfigSavePath.empty())
                return Response(Response::kErrorInput, Style::Err.color_w() + L"--config_save needs a file. (example: --config_save:settings.json)" + ANSI_RESET_W);
        }

        // The flags worth carrying in a config file, noted before the handling below removes them.
        // A "--" flag from --config is among them, since LoadConfig added it to params.
        mCLPFlagsSet.clear();
        for (auto it = params.begin(); it != params.end(); it++)
        {
            wstring sKey;
            wstring sValue;
            if (!SH::StartsWith(*it, L"--") || !SplitNamedArg(*it, sKey, sValue))
                continue;

            sKey = CanonicalCLPFlag(sKey);
            if (sKey != L"verbose" && sKey != L"debug" && sKey != L"cols" && sKey != L"bare" && sKey != L"expert")
                continue;

            auto next = std::next(it);
            if ((*it).find(L':') == wstring::npos && next != params.end() && CLPFlagTakesValue(sKey, *next))
                sValue = *next;

            mCLPFlagsSet.push_back(sValue.empty() ? L"--" + sKey : L"--" + sKey + L":" + sValue);
        }

        // this and --bare take a value so a config file can turn them back off, "--bare:0"
        CLP::block_history_save = RemoveCLPArg(L"no_history", params, msValue) && (msValue.empty() || SH::ToBool(msValue));

        // The sticky flags below persist as soon as they're set. --config_view only looks, so the
        // config's (or the line's) expert, update_check and cols apply to this run's output alone,
        // and telemetry isn't touched at all, since turning it off discards what was collected.
        const bool bPersistSticky = !mbConfigView;
        (void)bPersistSticky;   // unused in builds without history or tally

        if (RemoveCLPArg(L"expert", params, msValue))
        {
            CLP::show_expert_parameters = (msValue.empty() || SH::ToBool(msValue));    // empty value means implicitly enable
#ifdef ENABLE_COMMAND_HISTORY
            if (bPersistSticky)
                SaveHistory();
#endif
        }

#ifdef ENABLE_TALLY
        if (RemoveCLPArg(L"telemetry", params, msValue) && bPersistSticky)
        {
            ZTally::SetEnabled(msValue.empty() || SH::ToBool(msValue));    // off also discards what was collected
#ifdef ENABLE_COMMAND_HISTORY
            SaveHistory();
#endif
        }
#endif

#ifdef ENABLE_UPDATE_CHECK
        if (RemoveCLPArg(L"update_check", params, msValue))
        {
            CLP::update_check = msValue.empty() || SH::ToBool(msValue);
#ifdef ENABLE_COMMAND_HISTORY
            if (bPersistSticky)
                SaveHistory();
#endif
        }

        ZUpdate::SetHost(ZAPP_UPDATE_HOST);

        if (RemoveCLPArg(L"update", params, msValue))
            return RunUpdate();

        if (CLP::update_check)
            ZUpdate::Start(ZAPP_ID, ZAPP_VERSION, true);    // once per run; reports at exit, if at all
#endif

        bool bBare = RemoveCLPArg(L"bare", params, msValue) && (msValue.empty() || SH::ToBool(msValue));

        if (bBare)
            gConsole.SetStylizedOut(false); // explicitly set to false...otherwise leave it as auto configured


        bool bShowCLPHelp = RemoveArgument(L"??", params, sOutArg);
        bool bShowHelp = RemoveArgument(L"?", params, sOutArg);

        // handle verbosity
        if (RemoveCLPArg(L"verbose", params, msValue) || RemoveCLPArg(L"v", params, msValue))
        {
            if (msValue.empty())
                LOG::gnVerbosityLevel = LVL_VERBOSE;
            else
                LOG::gnVerbosityLevel = SH::ToInt(msValue);
        }

        if (RemoveCLPArg(L"debug", params, msValue) || RemoveCLPArg(L"d", params, msValue))
        {
            if (msValue.empty())
                LOG::gnDebugLevel = LVL_DEFAULT;
            else
                LOG::gnDebugLevel = SH::ToInt(msValue);
        }


        if (RemoveCLPArg(L"cols", params, msValue))
        {

            if (msValue == L"bare")
                gConsole.SetStylizedOut(false);
            else
                gConsole.SetStylizedOut(true);

            if (msValue.empty())
            {
                const auto& schemes = Style::GetSchemes();


                Table t;
                t.tableTitle = L" Color Schemes ";
                t.SetBorderStyle(L"dashed", Style(ANSI_WHITE)); 


                for (const auto& scheme : schemes)
                {
                    t.AddRow(Cell(scheme.name, Style(scheme.param, Style::CENTER, Style::NO_WRAP)), Cell(L" ### ", Style(scheme.border, Style::CENTER, Style::NO_WRAP)), Cell(L" *** ", Style(scheme.section, Style::CENTER, Style::NO_WRAP)), Cell(L" %%% ", Style(scheme.subsection, Style::CENTER, Style::NO_WRAP)));
                }

                zout << t.ToStringW();

                return Response::kCanceled;
            }

            Style::ApplyScheme(Style::FindScheme(msValue));

#ifdef ENABLE_COMMAND_HISTORY
            if (bPersistSticky)
                SaveHistory();
#endif
        }



#ifdef ENABLE_CLE
        bool bShowEditor = RemoveArgument(L"!", params, sOutArg);
        if (bShowEditor)
        {
            gConsole.SetStylizedOut(true);
            return Response::kShowEdit;
        }
#endif        

        if (bShowCLPHelp)
        {
            msMode = ResolveMode(GetCommandArgument(params));
            return Response::kShowCLPHelp;
        }

        if (bShowHelp)
        {
            msMode = ResolveMode(GetCommandArgument(params));
            return Response::kShowHelp;
        }


        // the history family is handled by HandleHistoryArgs() at the top of this function

        return Response::kOK;
    }

    Style CLI_Parser::EnteredParamStyle(const std::wstring& sRaw) const
    {
        for (const auto& ep : mParsedEntries)
        {
            if (SH::Compare(sRaw, ep.msRawText, false))
            {
                if (ep.mProcessingState == kCommand)
                    return ANSI_PARAM;
                if (ep.mProcessingState > 0)
                    return ANSI_GOOD;
                if (ep.mProcessingState == kUnknown)
                    return ANSI_WARNING;
                if (ep.mProcessingState < 0)
                    return ANSI_ERROR;
            }
        }

        return ANSI_DEFAULT;
    }

    Response CLI_Parser::HandleParsedArgs(tWStringList args)
    {
#ifdef ENABLE_CLE
        CLP::CLI_Editor editor;
#endif

        CLP::Response response;

        response = ParseCLPArgs(args);
        if (response.state == Response::kError || response.state == Response::kErrorConfig || response.state == Response::kErrorInput || response.state == Response::kCanceled)
        {
            // otherwise a bad CLP argument falls through into app parsing and its details are lost
            if (response.state < 0 && !response.details.empty())
                OUT_ERR(response.details << L"\n");

            return response;
        }

        if (response.state == Response::kShowCLPHelp)
        {
            ShowCLI_Help();
            return response;
        }
        else if (response.state == Response::kShowHelp || response.state == Response::kErrorShowHelp)
        {
            ShowHelp();
            return response;
        }
#ifdef ENABLE_COMMAND_HISTORY
        else if (response.state == Response::kShowHistory && enableHistory)
        {
            // config runs are recorded apart from these, so point to them
            wstring sConfigNote;
            if (!configHistory.empty())
                sConfigNote = L"[" + SH::FromIntW((int64_t)configHistory.size()) + (configHistory.size() == 1 ? L" item" : L" items") + L" in config history. Use \"--config\" to list]";

            if (commandHistory.empty())
            {
                zout << ANSI_WARNING << L"No history recorded." << ANSI_RESET << "\n";
                if (!sConfigNote.empty())
                    zout << Style::Subtle.color_w() << sConfigNote << ANSI_RESET_W << L"\n";
            }
            else
            {
                Table history;
                history.SetBorderStyle(L"rounded", ANSI_BORDER);
                history.tableTitle = Style::Section.color_w() + L" Command History ";
                history.AddRow(Style::Section, { L"file: \"" + Style::Param.color_w() + CLP::HistoryPath() + Style::Section.color_w() + L"\"" });
                history.AddSeparator();

                int counter = 1;
                for (const auto& it : commandHistory)
                {
                    wstring s = it.second;
                    wstring label = SH::FormatFriendlyRelativeTimeW(it.first);
                    history.AddRow(Cell::Number(counter++), Cell(label, Style::RIGHT), Cell(s, Style::ANSI_PARAM));
                    history.AddRow(L"", L"", L"");
                }

                if (!sConfigNote.empty())
                    history.AddRow(Style::Subtle, { sConfigNote });

                int64_t tableWidth = history.GetTableFullWidth();
                if (tableWidth <= CLP::ScreenW())
                {
                    zout << history.ToStringW();
                    return Response::kShowHistory;
                }

                // simple history
                zout << ANSI_TITLE << L"-HISTORY-" << ANSI_RESET << "\n\n";

                counter = 1;
                for (const auto& it : commandHistory)
                {
                    wstring s = it.second;
                    wstring label = SH::FormatFriendlyRelativeTimeW(it.first);
                    zout << counter++ << L" " << label << L"\n";
                    zout << ANSI_PARAM << s << ANSI_RESET << "\n\n";
                }

                if (!sConfigNote.empty())
                    zout << Style::Subtle.color_w() << sConfigNote << ANSI_RESET_W << L"\n";
            }
            return Response::kShowHistory;
        }
#endif
#ifdef ENABLE_CLE
        else if (response.state == Response::kShowEdit)
        {
            editor.SetConfiguredCLP(this);


            if (!msConfigPath.empty())
                args.push_back(L"--config:" + msConfigPath);

            wstring sEdited;
            CLP::Response editResponse = editor.Edit(ToEnclosedString(args), sEdited);   // this will output the edited commandline back out to shell 
            if (editResponse.state == Response::kOK)
            {
#ifdef ENABLE_COMMAND_HISTORY
                // a line with a config goes in the config history when it runs, not here
                tWStringList editedArgs = ToList(sEdited);
                wstring sEditedConfig;
                if (enableHistory && !RemoveCLPArg(L"config", editedArgs, sEditedConfig))
                    CLP::AddToHistory(sEdited);
#endif
            }
            return editResponse;   // false to exit the app
        }
#endif



        // the command from the config goes in front, a word at a time like a typed one
        if (!msConfigCommand.empty())
        {
            tWStringList words = ToList(msConfigCommand);
            args.splice(args.begin(), words);
        }

        if (!msConfigPath.empty())
            args.insert(args.end(), mConfigAppArgs.begin(), mConfigAppArgs.end());

        // Now parse the application configured Args
        response = ParseAppArgs(args);

        // --config_view shows every setting and where it comes from, then stops. Nothing runs, so
        // nothing is saved or added to the history.
        if (mbConfigView)
        {
            bool bFlagged = ShowRunningConfig(true);
            if (IsMultiMode() && !IsRegisteredMode(msMode))
                zout << Style::Warn.color_w() << L"Name a command to see its settings." << ANSI_RESET_W << L"\n";
            else if (response.state < 0 && !response.details.empty() && !bFlagged)     // a flagged row already says why
                zout << Style::Warn.color_w() << L"As it stands it wouldn't run: " << ANSI_RESET_W << response.details << L"\n";

            return Response::kCanceled;
        }

        // Saved once the line names a complete command, whether or not it can run yet, so missing
        // or wrong values can be filled in in the file. Without one there's no telling which
        // command's settings to write, so nothing is saved and the commands are listed instead.
        if (!msConfigSavePath.empty() && (!IsMultiMode() || IsRegisteredMode(msMode)))
        {
            Response saveResponse = SaveConfig(msConfigSavePath);
            if (saveResponse.state != Response::kOK)
            {
                OUT_ERR(saveResponse.details << L"\n");
                return saveResponse;
            }

            zout << L"Wrote config \"" << Style::Param.color_w() << ExpandEnvVars(msConfigSavePath) << ANSI_RESET_W << L"\" (load with " << Style::Param.color_w() << L"--config:" << msConfigSavePath << ANSI_RESET_W << L")\n";
        }

        // what a config run is going ahead with; with --debug, also what a failing one had
        if (!msConfigPath.empty() && (response.state == Response::kOK || DEBUG_ON))
            ShowRunningConfig(DEBUG_ON);

        if (response.state == Response::kOK)
        {
#ifdef ENABLE_COMMAND_HISTORY
            // A config run goes only in the config history, which keeps full paths so it can say
            // whether each file is still there
            if (enableHistory && !msConfigPath.empty())
            {
                std::error_code ec;
                fs::path fullPath = fs::absolute(ExpandEnvVars(msConfigPath), ec);
                CLP::AddToConfigHistory(ec ? msConfigPath : fullPath.lexically_normal().wstring());
            }
            else if (enableHistory)
            {
                CLP::AddToHistory(ToEnclosedString(args));
            }
#endif
            return response;
        }

        if (response.state == Response::kErrorShowHelp)
        {
            OUT_ERR(response.details);
            ShowHelp();
            return response;
        }

        if (response.state == Response::kShowHelp)
        {
            ShowHelp();
            return response;
        }

        if (response.state == Response::kCanceled)
        {
            zout << L"Canceled\n";
            return response;
        }
        else if (response.state < 0)
        {
            Table parsedState;
            wstring sColoredEnteredArgs;

            tCellArray paramNames;
            tCellArray enteredArgs;
            tCellArray processingResults;

            parsedState.SetBorderStyle(L"dotted", ANSI_SUBTLE);

            // named parameters keep their leading '-' so they read as named in the headings
            auto headingName = [](const ParamDesc& desc) { return desc.IsNamed() ? L"-" + desc.msName : desc.msName; };

            for (const auto& p : mParsedEntries)
            {
                wstring sParamName;
                if (p.mpRelatedDesc)
                    sParamName = headingName(*p.mpRelatedDesc);

                if (!p.IsKnown())
                {
                    paramNames.push_back(Cell::Label(L"UNKNOWN", Style::Warn.color_w()));
                    enteredArgs.push_back(Cell::Label(p.msRawText, Style::Warn.color_w()));
                    processingResults.push_back(Cell());
                }
                else if (p.mProcessingState < 0)
                {
                    paramNames.push_back(Cell::Label(sParamName, Style::Err.color_w()));
                    enteredArgs.push_back(Cell::Label(p.msRawText, Style::Err.color_w()));
                    processingResults.push_back(Cell::Label(p.msProcessingResult, Style::Err.color_w()));
                }
                else if (p.IsSatisfied())
                {
                    paramNames.push_back(Cell::Label(sParamName, Style::Good.color_w()));
                    enteredArgs.push_back(Cell::Label(p.msRawText, Style::Good.color_w()));
                    processingResults.push_back(Cell());
                }
                else if (p.IsRequired())
                {
                    paramNames.push_back(Cell::Label(sParamName, Style::Err.color_w()));
                    enteredArgs.push_back(Cell::Label(p.msRawText, Style::Err.color_w()));
                    processingResults.push_back(Cell::Label(p.msProcessingResult, Style::Err.color_w()));
                }
                else if (p.IsCommand())
                {
                    paramNames.push_back(Cell());
                    enteredArgs.push_back(Cell::Label(appName + L" " + p.msRawText, Style::Param.color_w()));
                    processingResults.push_back(Cell());
                }
            }

            if (IsMultiMode())
            {
                for (const auto& pd : mModeToCLI_Parser[msMode].mParameterDescriptors)
                {
                    if (pd.IsRequired() && !GetParamWasFound(pd.msName))
                    {
                        paramNames.push_back(Cell::Label(headingName(pd), Style::Err.color_w()));
                        enteredArgs.push_back(Cell());
                        processingResults.push_back(Cell::Label(L"MISSING", Style::Err.color_w()));
                    }
                }
            }

            for (const auto& pd : mGeneralCLI_Parser.mParameterDescriptors)
            {
                if (pd.IsRequired() && !GetParamWasFound(pd.msName))
                {
                    paramNames.push_back(Cell::Label(headingName(pd), Style::Err.color_w()));
                    enteredArgs.push_back(Cell());
                    processingResults.push_back(Cell::Label(L"MISSING", Style::Err.color_w()));
                }
            }

            // param names head their columns and results sit under them, both inlaid in the rules.
            // Spaced off the rule so a named parameter's '-' stands out, even when output is ascii.
            for (tCellArray* pLabels : { &paramNames, &processingResults })
            {
                for (auto& cell : *pLabels)
                {
                    if (!cell.s.empty())
                        cell.s = L" " + cell.s + L" ";
                    if (cell.style)
                        cell.style->alignment = Style::CENTER;
                }
            }

            // may need to split these columns if the entered argument rendering is wider than the console


            size_t col_count = enteredArgs.size();
            ASSERT(paramNames.size() == col_count && processingResults.size() == col_count);  // must have all the same column counts

            // Fixed border overhead that is present regardless of how many columns a block holds,
            // plus the per-column center border charged as each column is added below.
            const int64_t fixed_border_width = (int64_t)(parsedState.BorderSize(Style::LEFT) + parsedState.BorderSize(Style::RIGHT));
            const int64_t center_border_width = (int64_t)parsedState.BorderSize(Style::CENTER);

            // Greedily pack as many columns as fit per row-block. Each block emits a heading
            // (param name) separator, the entered value row, and the status row. A block always
            // contains at least one column -- even if that single column is wider than the screen --
            // otherwise an over-wide column would make no progress and loop forever.
            for (size_t colStart = 0; colStart < col_count; )
            {
                int64_t tableWidthSoFar = fixed_border_width;
                size_t colEnd = colStart;
                while (colEnd < col_count)
                {
                    // compute the widest column of the three fields
                    int64_t widestCol = 0;
                    widestCol = std::max<int64_t>(paramNames[colEnd].MinWidth(), widestCol);
                    widestCol = std::max<int64_t>(enteredArgs[colEnd].MinWidth(), widestCol);
                    widestCol = std::max<int64_t>(processingResults[colEnd].MinWidth(), widestCol);

                    int64_t colWidth = center_border_width + widestCol;

                    // Stop before overflowing, but always take at least one column per block.
                    if (colEnd > colStart && tableWidthSoFar + colWidth > ScreenW())
                        break;

                    tableWidthSoFar += colWidth;
                    colEnd++;
                }

                tCellArray fitParamNames(paramNames.begin() + (int64_t)colStart, paramNames.begin() + (int64_t)colEnd);
                tCellArray fitEnteredArgs(enteredArgs.begin() + (int64_t)colStart, enteredArgs.begin() + (int64_t)colEnd);
                tCellArray fitProcessingResult(processingResults.begin() + (int64_t)colStart, processingResults.begin() + (int64_t)colEnd);

                parsedState.AddSeparator(fitParamNames);
                parsedState.AddRow(fitEnteredArgs);
                parsedState.AddSeparator(fitProcessingResult);

                colStart = colEnd;

                // Divider between blocks. The first block's names and the last block's results are
                // the table's top and bottom edges.
                if (colStart < col_count)
                    parsedState.AddSeparator();
            }

            zout << parsedState.ToString();

            zout << "\n";
            wstring sCLI_Example;
            GetCLI_Example(msMode, sCLI_Example);
            zout << ANSI_RESET << "Usage: " << ANSI_GRAY << sCLI_Example << ANSI_RESET << L"\n";
            zout << ANSI_GRAY << "\n\nFor additional help add a '?'\n" << ANSI_RESET;
            return response;
        }


        return Response::kOK;
    }


    // Optional parameters draw 35% darker than required ones, from their section's rule down.
    static void DimRows(Table& help, int64_t firstRow)
    {
        const float kOptionalBrightness = 0.65f;
        for (int64_t row = firstRow; row < help.GetRowCount(); row++)
            help.SetRowBrightness(row, kOptionalBrightness);
    }

    void CLI_Parser::GetModeHelpTable(std::wstring sMode, Table& help)
    {
        bool bHasRequiredParameters = false;
        bool bHasOptionalParameters = false;

        sMode = ResolveMode(sMode);

        wstring sCommand(sMode);
        SH::make_upper(sCommand);

        // the short description, then the long one under it after a blank row
        auto addDescription = [&](CLModeParser& modeParser)
        {
            if (!modeParser.msModeDescription.empty())
                help.AddMultilineRowW(modeParser.msModeDescription);
            if (!modeParser.msModeDescription.empty() && !modeParser.msLongDescription.empty())
                help.AddRow(L" ");
            if (!modeParser.msLongDescription.empty())
                help.AddMultilineRowW(modeParser.msLongDescription);
        };

        auto& gen_clp = mGeneralCLI_Parser;
        if (IsRegisteredMode(sMode))
        {
            auto& clp = mModeToCLI_Parser[sMode];

            if (clp.HideMode())  // if hidden, add no information to table
                return;

            if (!clp.GetModeDescription().empty())
            {
                help.tableTitle = L"\u2524 " + to_wide(Style::ANSI_PARAM) + sCommand + to_wide(Style::ANSI_BORDER) + L" \u251c";
                help.AddRow(L" ");
                addDescription(clp);
            }

            bHasRequiredParameters = mGeneralCLI_Parser.GetRequiredParameterCount() + mModeToCLI_Parser[sMode].GetRequiredParameterCount() > 0;
            bHasOptionalParameters = mGeneralCLI_Parser.GetOptionalParameterCount() + mModeToCLI_Parser[sMode].GetOptionalParameterCount() > 0;

            help.AddRow(L"");
            help.AddSeparator(Style::Section, { L" Parameters " });
            if (bHasRequiredParameters)
            {
                help.AddSeparator(Style::Subsection, { L" Required ", L" Type ", L" Default ", L" Description " });

                gen_clp.GetParamsToTable(true, true, help);
                clp.GetParamsToTable(true, true, help);
                gen_clp.GetParamsToTable(false, true, help);
                clp.GetParamsToTable(false, true, help);
            }



            if (bHasOptionalParameters)
            {
                help.AddRow(L"", L"", L"", L"");
                int64_t firstOptionalRow = help.GetRowCount();
                help.AddSeparator(Style::Subsection, {L" [Optional] ", L" Type ", L" Default ", L" Description "});

                gen_clp.GetParamsToTable(true, false, help);
                clp.GetParamsToTable(true, false, help);
                gen_clp.GetParamsToTable(false, false, help);
                clp.GetParamsToTable(false, false, help);
                DimRows(help, firstOptionalRow);
            }
            help.AddSeparator();

        }
        else
        {
            if (!gen_clp.GetModeDescription().empty())
            {
                help.AddRow("Help");
                help.AddRow(" ");
                addDescription(gen_clp);
            }

            bHasRequiredParameters = mGeneralCLI_Parser.GetRequiredParameterCount()>0;
            bHasOptionalParameters = mGeneralCLI_Parser.GetOptionalParameterCount()>0;

            if (gen_clp.GetRequiredParameterCount() > 0)
            {
                help.AddSeparator(Style::Subsection, { L" Required ", L" Type ", L" Default ", L" Description " });
                gen_clp.GetParamsToTable(true, true, help);
            }

            if (bHasOptionalParameters)
            {
                int64_t firstOptionalRow = help.GetRowCount();
                help.AddSeparator(Style::Subsection, { L" [Optional] ", L" Type ", L" Default ", L" Description " });
                gen_clp.GetParamsToTable(true, false, help);
                DimRows(help, firstOptionalRow);
            }
        }
    }

    void CLI_Parser::GetUsageTable(wstring sMode, Table& table)
    {
        sMode = ResolveMode(sMode);

        wstring sCLI_Example;

        // Only optional *named* parameters are folded into "[Options]". Optional positionals are spelled out on the
        // usage line itself (as "[NAME]") because their order matters.
        int64_t optionalCount = mGeneralCLI_Parser.GetOptionalNamedParameterCount();
        if (IsRegisteredMode(sMode))
        {
            optionalCount += mModeToCLI_Parser[sMode].GetOptionalNamedParameterCount();
        }

        GetCLI_Example(sMode, sCLI_Example);

        if (optionalCount > 0)
            sCLI_Example += L" [Options]";

        table.AddRow(" ");
        table.AddSeparator(Style::Section, { L" Usage " });
        table.AddRow(" ");
        table.AddRow(Style::Param, { sCLI_Example });
    }

    bool CLI_Parser::GetCLPHelp([[maybe_unused]] Table& outTable)
    {
        Style col2_style;
        col2_style.wrapping = Style::NO_WRAP;


        outTable.tableTitle = Style::Title.color_w() + L" General Command Line Help ";
        outTable.AddRow(L"The application takes a COMMAND followed by PARAMETERS.");
        outTable.AddRow(L"Run with no parameters to get a list of available commands.");
        outTable.AddRow(L" ");
        outTable.AddRow(L"Parameters can be " + Style::Param.color_w() + L"required" + ANSI_RESET_W + L" or " + Style::Param.color_w() + L"optional" + ANSI_RESET_W + L".\nThey can be " + Style::Param.color_w() + L"positional" + ANSI_RESET_W + L" or " + Style::Param.color_w() + L"named" + ANSI_RESET_W + L".");
        outTable.AddRow(L" ");

        outTable.AddSeparator(Style::Subsection, { L" Type ", L" Description ", L" Example " });
        outTable.AddRow(Cell(L"POSITIONAL", Style::Param), Cell(L"1st, 2nd, 3rd, etc.", col2_style), Cell(L"App.exe P1 P2 P3", Style::Param));
        outTable.AddRow(L"", L"", L"");
        outTable.AddRow(Cell(L"NAMED", Style::Param), Cell(L"key:value pairs", col2_style), Cell(L"App.exe -key1:value1 -key2:value2", Style::Param));
        outTable.AddRow(L" ");
        outTable.AddRow(L"Named parameters can be anywhere on the commandline and in any order.");
        outTable.AddRow(L"Example: " + Style::Param.color_w() + L"App.exe -key2:value2 P1 P2 -key1:value1 P3");

        outTable.AddRow(L" ");
        outTable.AddRow(L"You can get general or command specific help by adding \'?\'");
        outTable.AddRow(L"Example: " + Style::Param.color_w() + L"App.exe here are 4 -parameters ?");
        outTable.AddSeparator();

        outTable.AddGap();

        outTable.AddSeparator(Style::Section, { L" Additional Flags " });
        outTable.AddSeparator(Style::Subsection, { L" Flag ", L" Description " });
        outTable.AddRow(Cell(L"--cols", Style::Param), L"List available color scheme names");
        outTable.AddRow(Cell(L"--cols:NAME", Style::Param), L"Switch to color scheme");
        outTable.AddRow(Cell(L"--bare", Style::Param), L"Forces unstyled output");


#ifdef ENABLE_COMMAND_HISTORY
        outTable.AddRow(Cell(L"--history (or --h)", Style::Param), L"Show this app's command line history, saved entries first");
        outTable.AddRow(Cell(L"--history:#", Style::Param), L"Fill in anything this command line doesn't specify from that history entry");
        outTable.AddRow(Cell(L"--history_delete:#", Style::Param), L"Delete a history entry. (or --hdelete:#)");
        outTable.AddRow(Cell(L"--no_history", Style::Param), L"Disables saving history for this app session");
#ifdef ENABLE_TALLY
        outTable.AddRow(Cell(L"--telemetry:on|off", Style::Param), L"Send usage counts with the version check. Off discards them and the install id. (sticky)");
#endif
#endif

#ifdef ENABLE_UPDATE_CHECK
        outTable.AddRow(Cell(L"--update", Style::Param), L"Replace this exe with the latest release, then exit");
        outTable.AddRow(Cell(L"--update_check:on|off", Style::Param), L"Look for a newer release in the background and mention it on exit. (sticky)");
#endif

        outTable.AddRow(Cell(L"--verbose:# (or --v:#)", Style::Param), L"Output Verbosity. 0-silent, 1-default, etc.");
        outTable.AddRow(Cell(L"--debug:# (or --d:#)", Style::Param), L"Debug level. 0-disabled, 1-basic, 2-full");
        outTable.AddRow(Cell(L"--config:FILE", Style::Param), L"Fill in anything this command line doesn't specify from a json file.\nTop level keys apply to any command, an object named for a command only to it,\nand \"--\" keys set the flags above. Settings the command doesn't take are skipped,\nafter asking whether to go on. (a redirected run warns and goes on) Example:");
        outTable.AddRow(L"", Cell(L"{ \"threads\": 8, \"copy\": { \"recursive\": true }, \"--cols\": \"dark\" }", Style::Param));
        outTable.AddRow(Cell(L"--config_view:FILE", Style::Param), L"Show every setting this command line's command would run with and where it comes from:\nthe file, the command line or its default. Runs nothing.");
        outTable.AddRow(Cell(L"--config_save:FILE", Style::Param), L"Write every parameter of this command line's command to a config file, then run it if\nnothing's missing. Needs a complete command; one config file holds one command's settings.");
#ifdef ENABLE_COMMAND_HISTORY
        outTable.AddRow(Cell(L"--config_history", Style::Param), L"List the config files run before. (or --config with no file)\n--config:# and --config_view:# take a number from the list.");
#endif

        return true;
    }

    bool CLI_Parser::GetCommandsTable(Table& outTable, std::wstring sUnder, bool bBrief)
    {
        sUnder = NormalizeCommand(sUnder);

        // a help group's title lists that group alone
        const HelpGroup* pOnlyGroup = FindHelpGroup(sUnder);
        if (pOnlyGroup)
            sUnder.clear();

        // hidden modes and those outside sUnder are left out of the table
        auto isShown = [&](tModeToParser::value_type& mode)
        {
            return !mode.second.HideMode() && (sUnder.empty() || SH::StartsWith(mode.first, sUnder + L" "));
        };

        auto addRow = [&](tModeToParser::value_type& mode)
        {
            wstring sCommand = mode.first;
            if (mode.second.msAlias)
                sCommand += L" (or \"" + mode.second.msAlias.value() + L"\")";
            wstring sModeDescription = mode.second.GetModeDescription();
            if (bBrief)     // up to the end of the first sentence
            {
                size_t end = std::min(sModeDescription.find(L". "), sModeDescription.find(L'\n'));
                if (end != wstring::npos)
                    sModeDescription.resize(sModeDescription[end] == L'.' ? end + 1 : end);
            }

            if (mode.second.IsExpert())
                outTable.AddRow(Cell(sCommand, Style(Style::Subtle.col(), Style::LEFT, Style::NO_WRAP)), Cell(sModeDescription, Style(Style::WORD_WRAP)));
            else
                outTable.AddRow(Cell(sCommand, Style(Style::Param.col(), Style::LEFT, Style::NO_WRAP)), Cell(sModeDescription, Style(Style::WORD_WRAP)));
        };

        if (mHelpGroups.empty())
        {
            for (auto& mode : mModeToCLI_Parser)
            {
                if (isShown(mode))
                    addRow(mode);
            }
            return true;
        }

        std::set<wstring> grouped;
        bool bRowsAbove = false;    // a blank row, not a rule, sets each block apart from the one above
        for (const HelpGroup& group : mHelpGroups)
        {
            if (pOnlyGroup && &group != pOnlyGroup)
                continue;

            std::vector<tModeToParser::value_type*> rows;
            for (const wstring& sListed : group.commands)
            {
                auto it = mModeToCLI_Parser.find(ResolveMode(sListed));
                ASSERT_MSG(it != mModeToCLI_Parser.end(), _T("SetHelpGroups lists a command that isn't registered."));
                if (it == mModeToCLI_Parser.end())
                    continue;

                grouped.insert(it->first);
                if (isShown(*it))
                    rows.push_back(&*it);
            }

            if (rows.empty())   // no section title over nothing
                continue;

            // two blank cells keep the column line running down through the gap
            if (bRowsAbove)
                outTable.AddRow(L"", L"");

            // the title sits in a short rule from the left border that turns down into the column line
            outTable.AddRow(tCellArray{ Cell(L" " + group.title + L" ", Style::Subsection, Cell::Type::SEPARATOR), Cell(L"") });
            if (!bBrief)
                outTable.AddRow(L"", L"");      // space under the title
            for (size_t i = 0; i < rows.size(); i++)
            {
                if (i > 0 && !bBrief)
                    outTable.AddRow(L"", L"");  // blank row between commands
                addRow(*rows[i]);
            }
            bRowsAbove = true;
        }

        if (pOnlyGroup)
            return true;

        // commands no group lists follow the last group, untitled
        bool bUnlistedStarted = false;
        for (auto& mode : mModeToCLI_Parser)
        {
            if (grouped.count(mode.first) || !isShown(mode))
                continue;

            if (bUnlistedStarted ? !bBrief : bRowsAbove)
                outTable.AddRow(L"", L"");      // blank row between commands, and after the last group
            bUnlistedStarted = true;
            addRow(mode);
        }
        return true;
    }


    bool CLI_Parser::GetKeyTable(Table& outTable)
    {
        outTable.AddSeparator(Style::Section, { L" Key Table " });
        outTable.AddSeparator(Style::Subsection, { L" Key ", L" Description " });
        outTable.AddRow(Style::Param, { L"[] ", Style::Default.color_w() + L"Optional parameter" });
        outTable.AddSeparator();
        outTable.AddRow(Style::Param, { L"- ", Style::Default.color_w() + L"Named '-key:value' pair. (examples: -size:1KB  -enabled)" });
        outTable.AddRow(Style::Param, { L"", Style::Default.color_w() + L"Can be anywhere on command line, in any order." });
        outTable.AddSeparator();
        outTable.AddRow(Style::Param, { L"# ", Style::Default.color_w() + L"NUMBER" });
        outTable.AddRow(Style::Param, { L"", Style::Default.color_w() + L"Can be hex (0x05) or decimal or floating point." });
        outTable.AddRow(Style::Param, { L"", Style::Default.color_w() + L"Can include commas (1,000)" });
        outTable.AddRow(Style::Param, { L"", Style::Default.color_w() + L"Can include scale labels (10k, 64KiB, etc.)" });
        outTable.AddSeparator();
        outTable.AddRow(Style::Param, { L"BOOL", Style::Default.color_w() + L"Boolean value can be 1/0, t/f, y/n, yes/no. Presence of the flag means true." });

        return true; 
    }

    std::wstring CLI_Parser::EnteredParamsToText(const tEnteredParams& params) const
    {
        std::wstring sText;
        for (size_t i = 0; i < params.size(); i++)
        {
            sText += params[i].msRawText + L" ";
        }

        if (!sText.empty())
            sText = sText.substr(0, sText.length() - 1);    // strip last space

        return sText;
    }



    bool CLI_Parser::GetNextParam(const std::wstring& sText, int64_t& outStart, int64_t& outEnd, int64_t startIndex)
    {
        int64_t length = (int64_t)sText.length();
        int64_t i = startIndex;

        // find start of param
        while (i < length && iswblank(sText[(size_t)i])) // skip whitespace
            i++;
        outStart = i;

        // find end of param, which blanks inside quotes don't end
        if (i < length)
            i = (int64_t)ScanParam(sText, (size_t)i, nullptr);

        outEnd = i;
        return outEnd > outStart;
    }

    int64_t EnteredParam::Parse(const std::wstring& sRawCLI_, int64_t rawCLI_Index, int64_t paramIndex, class CLI_Parser& clp)
    {
        mProcessingState = kUnknown;

        if (sRawCLI_.empty())
            return -1;

        if (rawCLI_Index >= (int64_t)sRawCLI_.length())
            return -1;


        int64_t startParam;
        int64_t endParam;

        if (!clp.GetNextParam(sRawCLI_, startParam, endParam, rawCLI_Index))
        {
            // failed to get next param
            return -1;
        }

        mRawCLI_StartIndex = startParam;
        msRawText = sRawCLI_.substr((size_t)startParam, (size_t)(endParam - startParam));

        if (msRawText.empty())
            return - 1;

        mpRelatedDesc = nullptr;

        const wstring sUnquoted = CLI_Parser::Unquote(msRawText);   // msRawText stays as typed
        mbEmptyGiven = false;

        // a negative number in a numeric positional's slot is its value, unless a parameter has that name
        bool bNegativeNumber = false;
        if (paramIndex >= 0 && msRawText.length() > 1 && msRawText[0] == L'-' && (iswdigit(msRawText[1]) || msRawText[1] == L'.') && SH::IsANumber(msRawText))
        {
            ParamDesc* pPositional = nullptr;
            ParamDesc* pNamed = nullptr;
            bNegativeNumber = clp.GetDescriptor(paramIndex, &pPositional) && pPositional && pPositional->IsANumber() &&
                !clp.GetDescriptor(msRawText.substr(1), &pNamed);
        }

        if (msRawText.length() > 2 && msRawText[0] == L'-' && msRawText[1] == L'-') // CLP setting
        {
            size_t nIndexOfColon = sUnquoted.find(L':', 2);
            if (nIndexOfColon != wstring::npos)
            {
                msKey = clp.ResolveParam(sUnquoted.substr(2, nIndexOfColon - 2));    // everything after the "--" up to the colon
                msValue = ExpandEnvVars(sUnquoted.substr(nIndexOfColon + 1)); // everything after the colon
            }
            else
            {
                // flag with no value is the same as -flag:true
                msKey = clp.ResolveParam(sUnquoted.substr(2)).c_str();

                // or its value is the next token, as in "--v 3"
                int64_t startNext;
                int64_t endNext;
                if (clp.GetNextParam(sRawCLI_, startNext, endNext, endParam))
                {
                    wstring sNext = CLI_Parser::Unquote(sRawCLI_.substr((size_t)startNext, (size_t)(endNext - startNext)));
                    if (CLI_Parser::CLPFlagTakesValue(msKey, sNext))
                    {
                        msValue = ExpandEnvVars(sNext);
                        endParam = endNext;
                    }
                }
            }

            // a flag the parser handles is done here; anything else falls through and is unknown
            if (CLI_Parser::IsCLPFlag(msKey))
            {
                mProcessingState = kCLPSetting;
                return endParam - rawCLI_Index;  // number of chars consumed
            }
        }
        else if (msRawText[0] == L'-' && !bNegativeNumber)    // kNamed
        {
            bool bValueGiven = false;   // something follows the ':', even if only ""
            size_t nIndexOfColon = sUnquoted.find(L':');
            if (nIndexOfColon != wstring::npos)
            {
                msKey = clp.ResolveParam(sUnquoted.substr(1, nIndexOfColon - 1));    // everything from first char to colon
                msValue = ExpandEnvVars(sUnquoted.substr(nIndexOfColon + 1)); // everything after the colon
                bValueGiven = msRawText.find(L':') + 1 < msRawText.length();
            }
            else
            {
                // flag with no value is the same as -flag:true
                msKey = clp.ResolveParam(sUnquoted.substr(1)).c_str();
            }

            clp.GetDescriptor(msKey, &mpRelatedDesc);

            // If no value was parsed may need the next parameter
            if (mpRelatedDesc && msValue.empty())
            {
                if (mpRelatedDesc->mValueType == ParamDesc::kBool)
                {
                    msValue = L"1";  // bool flag can be simply -key which assumes value is true
                }
                else if (bValueGiven)
                {
                    mbEmptyGiven = true;
                }
                else
                {
                    int64_t startNext;
                    int64_t endNext;
                    if (!clp.GetNextParam(sRawCLI_, startNext, endNext, endParam)) // find the next parameter starting at endParam
                    {
                        // failed to get next param
                        mProcessingState = eParamProcessingState::kError;
                        msProcessingResult = L"Key/value parameter was not able to determine value from:" + msRawText;

                        return endParam - rawCLI_Index;
                    }

                    wstring sNext = sRawCLI_.substr((size_t)startNext, (size_t)(endNext - startNext));
                    msValue = ExpandEnvVars(CLI_Parser::Unquote(sNext));
                    mbEmptyGiven = msValue.empty();
                    endParam = endNext; // set the entirety of this parameter to both consumed parameters
                }
            }
        }
        else
        {
            msValue = sUnquoted;
            mbEmptyGiven = msValue.empty();
            mPositionalIndex = paramIndex;

            if (paramIndex == -1)
            {
                mProcessingState = kCommand;
                return endParam - rawCLI_Index;  // number of chars consumed
            }
            else
            {
                clp.GetDescriptor(paramIndex, &mpRelatedDesc);
            }
        }



        if (mpRelatedDesc)
        {
            Response resp = mpRelatedDesc->DoesValueSatisfy(ValueToCheck());

            if (resp.state == 0)
            {
                mProcessingState = eParamProcessingState::kSatisfied;
            }
            else
            {
                msProcessingResult = resp.details;
                mProcessingState = eParamProcessingState::kError;
            }
        }
        else
        {
            mProcessingState = eParamProcessingState::kUnknown;
        }

        return endParam - rawCLI_Index;  // number of chars consumed
    }

    bool EnteredParam::IsKnown() const 
    { 
        if (mProcessingState == kCLPSetting || mProcessingState == kCommand)
            return true;

        return mpRelatedDesc != nullptr; 
    }


    std::wstring EnteredParam::ValueToString() const
    {
        if (!mpRelatedDesc)
            return msValue;

        return mpRelatedDesc->ValueToString();
    }



    tEnteredParams CLI_Parser::ParamsFromText(const std::wstring& sText)
    {
        tEnteredParams params;
        wstring sModeWhileParsing;

        const int64_t kModePosition = -1;
        int mPositionalIndex = 0;
        if (IsMultiMode())
        {
            mPositionalIndex = kModePosition;

            // known up front, so a command's named parameter ahead of the command still finds its descriptor
            wstring sCommand = ResolveMode(GetCommandArgument(ToList(sText)));
            msMode = IsRegisteredMode(sCommand) ? sCommand : wstring();
        }

        for (int64_t i = 0; i < (int64_t)sText.length(); i++)
        {

            EnteredParam param;
            int64_t result = param.Parse(sText, i, mPositionalIndex, *this);
            if (result < 0)
            {
                // something went wrong parsing
                break;
            }

            // only a positional can be the command; a named parameter or "--" flag ahead of it is
            // just that, and leaves the command position for the next positional
            if (mPositionalIndex == kModePosition && !param.IsNamed())
            {
                // A command can run over several words ("repo list"); the longest run that names a
                // registered one becomes the single command entry.
                if (param.IsCommand())
                {
                    int64_t maxWords = GetMaxCommandWords();
                    wstring sCandidate = param.msValue;
                    int64_t scan = i + result;
                    for (int64_t words = 2; words <= maxWords; words++)
                    {
                        int64_t startNext;
                        int64_t endNext;
                        if (!GetNextParam(sText, startNext, endNext, scan))
                            break;

                        wstring sWord = sText.substr((size_t)startNext, (size_t)(endNext - startNext));
                        if (sWord[0] == L'-')
                            break;

                        sCandidate += L" " + sWord;
                        scan = endNext;

                        if (IsRegisteredMode(sCandidate))
                        {
                            param.msValue = NormalizeCommand(sCandidate);
                            param.msRawText = sText.substr((size_t)param.mRawCLI_StartIndex, (size_t)(endNext - param.mRawCLI_StartIndex));
                            result = endNext - i;
                        }
                    }
                }

                sModeWhileParsing = param.msValue;
                bool bModePermitted = mModeToCLI_Parser.empty() || IsRegisteredMode(sModeWhileParsing); // if no modes registered or (if there are) if the first param matches one
                if (bModePermitted)
                {
                    msMode = ResolveMode(param.msValue);
                }
                else
                {
                    param.mProcessingState = eParamProcessingState::kUnknown;
                }
                mPositionalIndex++;
            }
            else
            {
                if (param.mPositionalIndex > kModePosition)
                    mPositionalIndex++;
            }

            param.mRawCLI_EndIndex = i + result;
            params.push_back(param);

            i += result;    // past the consumed
        }

        return params;
    }


    wstring CLI_Parser::GetModeDescription(std::wstring sMode)
    {
        // if no mode specified or if no modes registered, default to general
        if (sMode.empty() || mModeToCLI_Parser.empty())
            return mGeneralCLI_Parser.GetModeDescription();

        sMode = ResolveMode(sMode);
        if (!IsRegisteredMode(sMode))
            return {};

        return mModeToCLI_Parser[sMode].GetModeDescription();
    }

    wstring CLI_Parser::GetModeLongDescription(std::wstring sMode)
    {
        if (sMode.empty() || mModeToCLI_Parser.empty())
            return mGeneralCLI_Parser.GetLongDescription();

        sMode = ResolveMode(sMode);
        if (!IsRegisteredMode(sMode))
            return {};

        return mModeToCLI_Parser[sMode].GetLongDescription();
    }

    wstring CLI_Parser::ResolveMode(std::wstring name) const
    {
        name = NormalizeCommand(name);
        for (const auto& m : mModeToCLI_Parser)
        {
            if (m.first == name || m.second.msAlias == name)
                return m.first;
        }

        return name;
    }

    int64_t CLI_Parser::GetMaxCommandWords() const
    {
        int64_t nMax = 0;
        for (const auto& m : mModeToCLI_Parser)
        {
            nMax = std::max(nMax, WordCount(m.first));
            if (m.second.msAlias)
                nMax = std::max(nMax, WordCount(m.second.msAlias.value()));
        }

        return nMax;
    }

    bool CLI_Parser::HasCommandsUnder(std::wstring sPrefix) const
    {
        sPrefix = NormalizeCommand(sPrefix);
        if (sPrefix.empty())
            return false;

        for (const auto& m : mModeToCLI_Parser)
        {
            bool bHidden = m.second.mbExpertMode && !CLP::show_expert_parameters;
            if (!bHidden && SH::StartsWith(m.first, sPrefix + L" "))
                return true;
        }

        return false;
    }

    const HelpGroup* CLI_Parser::FindHelpGroup(const std::wstring& sTitle) const
    {
        for (const HelpGroup& group : mHelpGroups)
        {
            if (SH::Compare(group.title, sTitle, false))
                return &group;
        }

        return nullptr;
    }


    void CLI_Parser::GetAppDescriptionHelpTable(Table& table)
    {
        // the app's name is in the table's title (see ShowHelp)
        if (DEBUG_ON)
        {
            if (!appPath.empty())
                table.AddRow(Style::Subtle.color_w() + L"App Location  " + Style::Title.color_w() + appPath);
            table.AddRow(Style::Subtle.color_w() + L"Current Path  " + Style::Title.color_w() + std::filesystem::current_path().wstring());
        }

        table.AddSeparator(Style::Section, { L" App Description " });
        table.AddMultilineRowW(msAppDescription);
        table.AddSeparator();
    }
}; // namespace CLP

