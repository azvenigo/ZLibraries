#pragma once
#include <string>
#include <map>
#include <vector>
#include "LoggingHelpers.h"
#include "Table.h"
#include "StringHelpers.h"
#include "CLI_Common.h"

// /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// CommandlineParser Class to make command line parsing as simple (but flexible) as possible. Simplest use
// case example: (parses a filename from a commandline. If one isn't provided it shows that the parameter is
// missing and returns false.) string fileName; CLI_Parser parser;
// parser.RegisterParam(ParamDesc("FILENAME", &fileName, ParamDesc::kPositional | ParamDesc::kRequired,
// "This is a description of the parameter.")); if (!parser.Parse(argc, argv)) return false;
// /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Two modes of operation: "single mode" command line > Example: "APP.EXE file1.txt" "multi mode" command
// line where first parameter is a command with different parameter schemes > Example: "APP.EXE print
// file1.txt" "APP.EXE concat file1.txt file2.txt -verbose:2" "APP.EXE list file1.txt -maxlines:3k" A
// command can be several words, registered as such: RegisterMode("repo list", ...) is entered as "APP.EXE
// repo list". Any whitespace between the words matches, and the longest run of words that names a
// registered command wins. "APP.EXE repo ?" lists the commands that start with "repo".
// /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Additional Details: > Handles required and optional parameters. > Is able to check that numbers fall
// within specified ranges or strings are from a specified set > Shows descriptive error messages if any
// required parameters are missing, unrecognized or are outside of acceptable ranges > Can parse human
// readable number input such as 12MiB, 1KB, 2GB, etc. Named parameters start with '-' and map a key to a
// value separated by a ':' or whitespaces simple flags such as "-run" is treated as a boolean. > Example:
// "-threads:4" "-verbose:1" "-filter none" The parser's own "--" flags work the same way ("--v:3" or "--v
// 3"), except that where the value is optional the next token is only taken when it's a valid value, so
// "--v FILE" leaves FILE alone. Named parameters can have an alias > Example: "-threads" can be just "-t"
// Named parameters can be anywhere on the command line, in any order, including before, between or after
// positional parameters Positional parameters have to be in order, but not necessarily together (note the
// "-validate" named parameter in the middle) > Example: APP.EXE c:\sample.txt -validate c:\sample2.txt
// Parameters that include whitespaces can be enclosed in quotes > Example: APP.EXE "C:\Program Files\"
// /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Single Mode Example: 1) Instantiate an instance of CLI_Parser 2) Provide an optional description for what
// this application does. 3) Register your variables that will receive the results of parsing 4) Parse Usage
// Example: string sourcePath; int64_t nThreads; int64_t nBlockSize; bool bCaseSensitive; CLI_Parser parser;
// parser.RegisterParam(ParamDesc("SOURCE", &sourcePath, ParamDesc::kPositional | ParamDesc::kRequired,
// "File/folder to index by blocks.")); parser.RegisterParam(ParamDesc("threads", &nThreads,
// ParamDesc::kNamed | ParamDesc::kOptional | ParamDesc::kRangeRestricted, "Number of threads to spawn.", 1,
// 256)); parser.RegisterParam(ParamDesc("blocksize", &nBlockSize, ParamDesc::kNamed | ParamDesc::kOptional
// | ParamDesc::kRangeRestricted, "Granularity of blocks to use for scanning.", 16, 32*1024*1024));
// parser.RegisterParam(ParamDesc("case", &bCaseSensitive, ParamDesc::kNamed | ParamDesc::kOptional));
// parser.RegisterAppDescription("Searches the source file for lines that include searchString and copies
// those lines to the destination file."); if (!parser.Parse(argc, argv)) return false;
// /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Multi Mode Example: 1) Instantiate an instance of CLI_Parser 2) Provide an optional description for what
// this application does. 3) Register your modes 4) Register variables that will receive the results of
// parsing for each mode 5) Parse Usage Example: string path1; string path2; bool bVerbose; CLI_Parser
// parser; // print mode parser.RegisterMode("print"); parser.RegisterParam("print", ParamDesc("PATH",
// &path1, ParamDesc::kPositional | ParamDesc::kRequired, "Prints the specified file.")); // concat mode
// parser.RegisterMode("concat"); parser.RegisterParam("concat", ParamDesc("PATH1", &path1,
// ParamDesc::kPositional | ParamDesc::kRequired, "First file")); parser.RegisterParam("concat",
// ParamDesc("PATH2", &path2, ParamDesc::kPositional | ParamDesc::kRequired, "File to append to first
// file.")); // common optional parameter parser.RegisterParam(ParamDesc("verbose", &bVerbose,
// ParamDesc::kNamed | ParamDesc::kOptional)); parser.RegisterAppDescription("This app prints and
// concatenates files for some reason."); if (!parser.Parse(argc, argv)) return false;


namespace CLP
{
    extern bool show_expert_parameters;
    extern bool block_history_save;
    extern bool update_check;           // look for a newer build in the background (apps built with ENABLE_UPDATE_CHECK)
    extern bool cle_tooltip;            // the editor's auto-complete popup shows on its own, not only on TAB

    // behavior flags
    using eBehavior = uint32_t;

    // for clarity in declarations
    #define NO_MIN      std::nullopt
    #define NO_MAX      std::nullopt
    #define NO_STRING   std::nullopt

    const static uint32_t kPositional           = 0;        // default
    const static uint32_t kNamed                = 1;        // if set the parameter is named (example -name:value)

    const static uint32_t kOptional             = 0;        // default
    const static uint32_t kRequired             = 2;        // if set the parameter is required or the parser shows an error

    const static uint32_t kCaseInsensitive      = 0;        // default
    const static uint32_t kCaseSensitive        = 4;        // if set the named key must match case 

    const static uint32_t kPath                 = 1 << 3;   // value should be a path
    const static uint32_t kExistingPath         = 1 << 4;   // must be able to find an existing file/folder
    const static uint32_t kNoExistingPath       = 1 << 5;   // must not have existing file/folder at this location

    const static uint32_t kExistingFilePath     = 1 << 6;   // must be able to find an existing file
    const static uint32_t kExistingFolderPath   = 1 << 7;   // must be able to find an existing folder


    const static uint32_t kNumber               = 1 << 8;   // value should be a number

    const static uint32_t kExpert               = 1 << 9;   // parameter documentation is hidden without "--expert" flag

    const static uint32_t kUndocumented         = 1 << 10;  // parameter documentation is always hidden

    class ParamDesc
    {
    public:
        friend class CLModeParser;
        friend class CLI_Parser;
        friend class EnteredParam;

#ifdef ENABLE_CLE
        friend class CLI_Editor;
        friend class ParamListWin;
#endif

    private:
        enum eParamValueType
        {
            // kValue Types
            kUnknown = 0,
            kInt64 = 1,
            kBool = 2,
            kAString = 3,
            kWString = 4,
            kFloat = 5
        };

        ParamDesc(eParamValueType type, void* pValue, const std::wstring& sName, eBehavior behavior, const std::wstring& sUsage, std::optional<std::wstring> sAlias);

    public:
        ParamDesc(const std::wstring& sName, std::wstring* pString, eBehavior behavior, const std::wstring& sUsage = L"", const tWStringSet& allowedStrings = {}, std::optional<std::wstring> sAlias = NO_STRING);
        ParamDesc(const std::wstring& sName, bool* pBool, eBehavior behavior, const std::wstring& sUsage = L"", std::optional<std::wstring> sAlias = NO_STRING);
        ParamDesc(const std::wstring& sName, int64_t* pInt, eBehavior behavior, const std::wstring& sUsage = L"", std::optional<int64_t> nRangeMin = NO_MIN, std::optional<int64_t> nRangeMax = NO_MAX, std::optional<std::wstring> sAlias = NO_STRING);
        ParamDesc(const std::wstring& sName, float* pFloat, eBehavior behavior, const std::wstring& sUsage = L"", std::optional<float> fRangeMin = NO_MIN, std::optional<float> fRangeMax = NO_MAX, std::optional<std::wstring> sAlias = NO_STRING);

        ParamDesc(const std::string& sName, std::string* pString, eBehavior behavior, const std::string& sUsage = "", const tStringSet& allowedStrings = {}, std::optional<std::string> sAlias = NO_STRING);
        ParamDesc(const std::string& sName, bool* pBool, eBehavior behavior, const std::string& sUsage = "", std::optional<std::string> sAlias = NO_STRING);
        ParamDesc(const std::string& sName, int64_t* pInt, eBehavior behavior, const std::string& sUsage = "", std::optional<int64_t> nRangeMin = std::nullopt, std::optional<int64_t> nRangeMax = std::nullopt, std::optional<std::string> sAlias = NO_STRING);
        ParamDesc(const std::string& sName, float* pFloat, eBehavior behavior, const std::string& sUsage = "", std::optional<float> fRangeMin = std::nullopt, std::optional<float> fRangeMax = std::nullopt, std::optional<std::string> sAlias = NO_STRING);



        // Behavior Accessors
        bool        IsNamed()                           const { return mBehaviorFlags & kNamed; }
        bool        IsPositional()                      const { return !IsNamed(); }

        bool        IsRequired()                        const { return mBehaviorFlags & kRequired; }
        bool        IsOptional()                        const { return !IsRequired(); }

        bool        IsCaseSensitive()                   const { return mBehaviorFlags & kCaseSensitive; }
        bool        IsCaseInsensitive()                 const { return !IsCaseSensitive(); }

        bool        IsAPath()                           const { return mBehaviorFlags & (kPath|kExistingFilePath|kExistingFolderPath|kExistingPath|kNoExistingPath); }
        bool        MustHaveAnExistingPath()            const { return mBehaviorFlags & kExistingPath; }
        bool        MustNotHaveAnExistingPath()         const { return mBehaviorFlags & kNoExistingPath; }

        bool        MustHaveAnExistingFilePath()        const { return mBehaviorFlags & kExistingFilePath; }
        bool        MustHaveAnExistingFolderPath()      const { return mBehaviorFlags & kExistingFolderPath; }

        bool        IsANumber()                         const { return mBehaviorFlags & kNumber; }

        bool        IsExpert()                           const { return mBehaviorFlags & kExpert; }
        bool        IsUndocumented()                     const { return mBehaviorFlags & kUndocumented; }
        bool        HideParam()                          const { return IsUndocumented() || (mBehaviorFlags & kExpert && !CLP::show_expert_parameters); } 

        bool        IsRangeRestricted()                 const;

        Response    Satisfied() const;                                                                    // If value is required and set and (if appropriate) within required range
        Response    DoesValueSatisfy(const std::wstring& msValue) const;

        std::wstring DefaultText() const;   // the value at registration as it reads on a command line, "true" for a set bool and "" for an empty string

        // Optional detail shown under the usage in the command's help. Compact lists (the editor's form,
        // --config_save comments) show the usage alone. Each call adds a line.
        // > Example: parser.RegisterParam(ParamDesc("threads", &threads, kNamed, "Worker threads", 1, 256).AddLongDescription("More than the core count only helps when..."));
        ParamDesc&   AddLongDescription(const std::wstring& sLong) { msLongDescription += (msLongDescription.empty() ? L"" : L"\n") + sLong; return *this; }
        ParamDesc&   AddLongDescription(const std::string& sLong) { return AddLongDescription(SH::s2w(sLong)); }
        std::wstring GetShortDescription() const { return msUsage.empty() ? msLongDescription : msUsage; }   // either one stands in when the other isn't set
        std::wstring GetLongDescription() const;    // the usage with the long description under it

    private:

        void        GetExample(std::wstring& sParameter, std::wstring& sType, std::wstring& sDefault, std::wstring& sUsage);

        // Renders the name and value type separately for the help table columns.
        // sName is "-port:" for named parameters, "SOURCE" for positional. sType is "(1-65535)", "STRING", etc.
        void        GetNameAndType(std::wstring& sName, std::wstring& sType) const;

        // Renders as a single unstyled token for the "Usage" line, for example "[-port:(1-65535)]" or "SOURCE"
        std::wstring GetUsageToken() const;

        std::wstring ValueToString() const;
        std::wstring GetMinString() const;
        std::wstring GetMaxString() const;

        eParamValueType             mValueType;
        void*                       mpValue;        // Memory location of value to be filled in

        std::wstring                msName;         // For named parameters like "-catlives:9" or "-NOISY".  Also used for help text for all parameters
        std::optional<std::wstring> msAlias;        // Alternate name for parameter like "-cl:9" for "-catlives:9"
        int64_t                     mnPosition;     // positional parameter index.  For unnamed (i.e. positional) parameters
        eBehavior                   mBehaviorFlags;

        // range restricted parameters
        std::optional<int64_t>      mnMinInt;
        std::optional<int64_t>      mnMaxInt;
        std::optional<float>        mfMinFloat;
        std::optional<float>        mfMaxFloat;

        tWStringSet                 mAllowedStrings;

        // Parameter usage for help text
        std::wstring                msUsage;
        std::wstring                msLongDescription;  // optional, for the command's help

        std::wstring                msDefault;      // value at registration as a json literal, for --config_save comments
    };


    enum eParamProcessingState
    {
        kMissing        = -3,
        kUnknown        = -2,
        kError          = -1,
        kUnprocessed    = 0,
        kCommand        = 1,    // in first "command" position
        kSatisfied      = 2,
        kCLPSetting     = 3     // params with double --
    };

    // for processing entered parameters
    const int64_t kNamedParameterValue = -1;
    class EnteredParam
    {
    public:
        int64_t                     Parse(const std::wstring& sRawCLI_, int64_t rawCLI_Index, int64_t commandPosition, class CLI_Parser& clp); // returns number of chars consumed after rawCLI_Index

        bool                        IsKnown() const;

        bool                        IsOptional() const { return mpRelatedDesc && mpRelatedDesc->IsOptional(); }
        bool                        IsRequired() const { return mpRelatedDesc && mpRelatedDesc->IsRequired(); }

        bool                        IsPositional() const { return mPositionalIndex > kNamedParameterValue; }
        bool                        IsNamed() const { return !msRawText.empty() && msRawText[0] == L'-' && !IsPositional(); }    // "-5" can be a positional
        std::wstring                ValueToCheck() const { return mbEmptyGiven ? std::wstring(L"\"\"") : msValue; }    // a typed "" is a value, not a missing one

        bool                        IsSatisfied() const { return mpRelatedDesc && mpRelatedDesc->Satisfied().state == 0; }

        bool                        IsCommand() const { return mProcessingState == kCommand; }
        bool                        IsCLPSetting() const { return mProcessingState == kCLPSetting; }

        std::wstring                ValueToString() const; // processed, for example "16384" not "16kib"

        int64_t                     mPositionalIndex = kNamedParameterValue;
        std::wstring                msRawText;                                 // raw parameter text

        std::wstring                msKey;           // if named key value pair
        std::wstring                msValue;         // the value with its quotes resolved. unprocessed, for example "16kib" not "16384"
        bool                        mbEmptyGiven = false;   // msValue is empty because "" was typed

        ParamDesc*                  mpRelatedDesc = nullptr;                     // associated param descriptor if available

        int64_t                     mRawCLI_StartIndex = -1;
        int64_t                     mRawCLI_EndIndex = -1;  // one past the last char, so it covers a value taken from the following token ("-filter none")

        eParamProcessingState       mProcessingState = kUnprocessed;
        std::wstring                msProcessingResult; // if processing is in error, this will contain the details
    };
    typedef std::vector<EnteredParam> tEnteredParams;


    ///////////////////////////////////////////////////////////////////////////////////////////////////
    // Helper class used by CLI_Parser
    class CLModeParser
    {
        friend class CLI_Parser;
#ifdef ENABLE_CLE
        friend class CLI_Editor;
#endif

    public:
        // Registration Functions

        Response        RegisterParam(ParamDesc param);
        Response        AddLongDescription(const std::wstring& sLong) { msLongDescription += (msLongDescription.empty() ? L"" : L"\n") + sLong; return Response::kOK; }

        Response        RegisterModeDescription(const std::wstring& sModeDescription) { msModeDescription = sModeDescription; return Response::kOK; }

        bool            IsExpert() { return mbExpertMode; }
        bool            HideMode() { return mbExpertMode && !CLP::show_expert_parameters; }

        // the short description, or the long one when that's all there is
        std::wstring    GetModeDescription() { return msModeDescription.empty() ? msLongDescription : msModeDescription; }
        std::wstring    GetLongDescription() { return msLongDescription; }

        int64_t         GetOptionalParameterCount();
        int64_t         GetOptionalNamedParameterCount();   // subset of the above that the "[Options]" usage hint stands in for
        int64_t         GetRequiredParameterCount();

        int64_t         GetNumPositionalParamsRegistered();

        std::wstring    ResolveParam(std::wstring sAlias);

    protected:

        bool            GetDescriptor(const std::wstring& msKey, ParamDesc** pDescriptorOut);
        bool            GetDescriptor(int64_t nIndex, ParamDesc** pDescriptorOut);

        bool            GetParamsToTable(bool bPositional, bool bRequired, Table& outTable);

        std::optional<std::wstring> msAlias;        // an optional alternate name for the mode (for example "x" for "extract")
        std::wstring                msModeDescription;      // short, for the commands list
        std::wstring                msLongDescription;      // optional detail shown under it in the command's help

    private:
        bool                        mbExpertMode = false;

        // Parameters
        std::vector<ParamDesc>      mParameterDescriptors;
    };


    typedef  std::map<std::wstring, CLModeParser> tModeToParser;

    // A titled section of the commands table. Commands are listed in the order they should appear.
    struct HelpGroup
    {
        std::wstring    title;
        tWStringArray   commands;
    };
    typedef std::vector<HelpGroup> tHelpGroups;

    // /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // CLI_Parser For applications that have different primary commands, the parameters may have different
    // requirements. For example: APP.EXE list PATH <- "list" is primary command, 1 positional PATH
    // parameter APP.EXE copy SOURCE_PATH DEST_PATH [-recursive] <- "copy" is primary command, 2 positional
    // PATHs and one optional named parameter APP.EXE -version <- no primary command, uses
    // mDefaultCLI_Parser
    class CLI_Parser
    {
    public:
#ifdef ENABLE_CLE
        friend class CLI_Editor;
#endif

        CLI_Parser();

        // Registration Functions
        void                RegisterAppDescription(const std::wstring& sDescription);

        // Help lists commands alphabetically. To show them in titled sections instead, declare the sections
        // once; registration order doesn't matter. Commands no section lists follow the last one.
        // > Example: parser.SetHelpGroups({ { L"Bytes", { L"copy", L"extract" } }, { L"Folders", { L"usage", L"diff" } } });
        void                SetHelpGroups(const tHelpGroups& groups) { mHelpGroups = groups; }
#ifndef ZCLI_STREAM_ONLY
        Response            ParseCommandline();
#endif
        Response            Parse(int argc, char* argv[]);
        bool                GetCLPHelp(Table& outTable);
        // sUnder limits to commands starting with those words ("repo" -> "repo list", "repo validate"), or to the help group with that title.
        // bBrief is one line per command for an at-a-glance list: each description cut at its first sentence, and no spacing rows.
        bool                GetCommandsTable(Table& outTable, std::wstring sUnder = L"", bool bBrief = false);
        bool                GetKeyTable(Table& outTable);


        std::wstring        EnteredParamsToText(const tEnteredParams& params) const;
        tEnteredParams      ParamsFromText(const std::wstring& sText);

        // Accessors
        std::wstring        GetAppModeW() { return msMode; }         // empty string if default mode
        inline std::string  GetAppMode() { return SH::w2s(msMode); }         // empty string if default mode

        std::wstring        GetModeDescription(std::wstring sMode);         // the short description, from RegisterMode
        std::string         GetModeDescription(std::string sMode) { return SH::w2s(GetModeDescription(SH::s2w(sMode))); }
        std::wstring        GetModeLongDescription(std::wstring sMode);     // the detail from AddLongDescription
        std::string         GetModeLongDescription(std::string sMode) { return SH::w2s(GetModeLongDescription(SH::s2w(sMode))); }

        std::wstring        ResolveMode(std::wstring sAlias) const;
        inline std::string  ResolveMode(std::string sAlias) const { return SH::w2s(ResolveMode(SH::s2w(sAlias))); }

        bool                IsCurrentMode(std::wstring sMode);           // true if current mode matches (case insensitive)

        bool                IsMultiMode() const { return !mModeToCLI_Parser.empty(); }
        bool                IsRegisteredMode(std::wstring sMode) const;        // true if this mode has been registered
        bool                HasCommandsUnder(std::wstring sPrefix) const;      // true if registered commands start with these words ("repo" for "repo list")
        const HelpGroup*    FindHelpGroup(const std::wstring& sTitle) const;   // the help group with this title (case insensitive), or nullptr
        int64_t             GetMaxCommandWords() const;                        // most words in any registered command or alias

        // Whether a bare CLP flag ("--v") takes the following token as its value ("--v 3" for "--v:3").
        // A flag whose value is optional only takes a token that is valid for it, so "--v FILE" leaves FILE alone.
        static bool         CLPFlagTakesValue(const std::wstring& sKey, const std::wstring& sNext);
        static bool         IsCLPFlag(const std::wstring& sKey);               // "v", "history", ... - the "--" flags the parser itself handles
        bool                HasAliases();   // true if any mode or parameter has aliases

        bool                GetDescriptor(const std::wstring& msKey, ParamDesc** pDescriptorOut);
        bool                GetDescriptor(int64_t nIndex, ParamDesc** pDescriptorOut);
        Response            CheckAllRequirementsMet() const;                  // true if all registered parameters that are required were handled

        std::wstring        ResolveParam(std::wstring sParam);

        int64_t             GetOptionalParameterCount();
        int64_t             GetRequiredParameterCount();
        int64_t             GetNumPositionalParamsRegistered();


        int64_t             GetParsedParameterCount() const;
        int64_t             GetParsedPositionalParameterCount() const;
        int64_t             GetParsedOptionalParameterCount() const;
        int64_t             GetParsedRequiredParameterCount() const;
        int64_t             GetParsedUnknownParameterCount() const;

        bool                GetParamWasFound(const std::wstring& sName) const;  // returns true if the parameter was found when parsing



        // multi-mode behavior registration
        Response            RegisterMode(std::wstring sMode, const std::wstring& sModeDescription, bool bExpertMode = false, std::optional<std::wstring> sAlias = std::nullopt);
        Response            RegisterParam(std::wstring sMode, ParamDesc param);    // will return false if sMode hasn't been registered yet

        // default mode (i.e. no command specified)
        Response            RegisterParam(ParamDesc param);         // default mode parameter

        // Optional detail for a command's own help, shown under the description RegisterMode gave it. The
        // commands list shows that description alone. Each call adds a line. Without sMode, for the default mode.
        // > Example: parser.AddLongDescription(L"diff", L"Two folders are compared by relative name and size.\n...");
        Response            AddLongDescription(std::wstring sMode, const std::wstring& sLong);
        Response            AddLongDescription(const std::wstring& sLong);

        // Same as AddLongDescription
        Response            AddInfo(std::wstring sMode, const std::wstring& sInfo) { return AddLongDescription(sMode, sInfo); }
        Response            AddInfo(const std::wstring& sInfo) { return AddLongDescription(sInfo); }


        // Show Help
        void                ShowHelp();
        void                ShowCLI_Help();


        // utility functions
        static tStringList  ToList(int argc, char* argv[]);
        static tWStringList ToList(int argc, wchar_t* argv[]);
        static tWStringList ToList(const std::wstring& sCommandLine);
        static std::wstring ToEnclosedString(const tWStringList& enclosedStringList);
        static std::wstring EncloseWhitespaces(const std::wstring& value);     // quoted if needed to read back as one param, unchanged
        static std::wstring Unquote(const std::wstring& sParam);               // what a param from a command line stands for
        static std::wstring StripEnclosure(const std::wstring& value);         // remove surrounding quotes, as from a pasted path
        static bool         SplitNamedArg(const std::wstring& arg, std::wstring& msKey, std::wstring& msValue);
        static bool         GetNextParam(const std::wstring& sText, int64_t& outStart, int64_t& outEnd, int64_t startIndex = 0);


        // ASCII string helpers
        inline void         RegisterAppDescription(const std::string& sDescription) { RegisterAppDescription(SH::s2w(sDescription)); }
        inline bool         IsCurrentMode(std::string sMode) { return IsCurrentMode(SH::s2w(sMode)); }
        inline bool         IsRegisteredMode(std::string sMode) const { return IsRegisteredMode(SH::s2w(sMode)); }
        inline bool         GetParamWasFound(const std::string& msKey) { return GetParamWasFound(SH::s2w(msKey)); }
        inline Response     RegisterMode(std::string sMode, const std::string& sModeDescription, bool bHidden = false) { return RegisterMode(SH::s2w(sMode), SH::s2w(sModeDescription), bHidden); }
        inline Response     RegisterParam(std::string sMode, ParamDesc param) { return RegisterParam(SH::s2w(sMode), param); }
        inline Response     AddLongDescription(std::string sMode, const std::string& sLong) { return AddLongDescription(SH::s2w(sMode), SH::s2w(sLong)); }
        inline Response     AddLongDescription(const std::string& sLong) { return AddLongDescription(SH::s2w(sLong)); }
        inline Response     AddInfo(const std::string& sInfo) { return AddInfo(SH::s2w(sInfo)); }
        inline Response     AddInfo(std::string sMode, const std::string& sInfo) { return AddInfo(SH::s2w(sMode), SH::s2w(sInfo)); }



        // Configuration
#ifdef ENABLE_COMMAND_HISTORY
        bool                enableHistory = true;
#endif

    protected:
        void                GetAppDescriptionHelpTable(Table& outTable);
        void                GetModeHelpTable(std::wstring sMode, Table& outTable);
        void                GetCLI_Example(std::wstring sMode, std::wstring& sCLI_Example);
        void                GetUsageTable(std::wstring sMode, Table& outTable);
        void                GetHelpTable(std::wstring sMode, Table& outTable);

        Response            ParseCLPArgs(tWStringList& args);  // CLP configuration related... handles and removes
        Response            RunUpdate();                        // --update
        Response            ParseAppArgs(const tWStringList& params);    // params not including app exe in element 0
        Response            HandleParsedArgs(tWStringList args);
        Response            HandleParam(const EnteredParam& param);    // returns false if there's an error

        // "--config:FILE" fills in from a json file whatever the command line doesn't specify.
        // Top level keys apply to any command, an object keyed by a command name applies only to
        // that command (and wins over the top level), and "--" keys are the parser's own flags:
        //
        //   { "threads": 8, "SOURCE": "c:/data", "copy": { "recursive": true }, "--cols": "dark" }
        //
        // A line with no command runs the config's command when it has exactly one section, as a
        // --config_save file does.
        //
        // The "--" flags are added to params straight away so the rest of ParseCLPArgs handles
        // them; the app parameters are held in mConfigAppArgs until the CLP flags are gone.
        //
        // A setting the command doesn't take is skipped and noted in mConfigUnused, for
        // ConfirmConfigUnused to report.
        Response            LoadConfig(const std::wstring& sPath, tWStringList& params);

        // Reports the settings LoadConfig skipped. Asks whether to go on when someone is there to
        // answer; a redirected run, or --config_view, warns and goes on.
        Response            ConfirmConfigUnused();

        // "--config:#" names a --config_history entry, unless a file has that name. Anything
        // else is a path, returned as is.
        Response            ResolveConfigPath(const std::wstring& sValue, std::wstring& sOutPath);
        void                ShowConfigHistory();

        // With --config, what the app is running with once the line is parsed, command line
        // overrides included: the command, then positional and named parameters. Only what's set,
        // unless bDetail (--debug) adds where each came from and the ones left at their defaults.
        bool                ShowRunningConfig(bool bDetail);    // true when a row was flagged as one that wouldn't be accepted

        // Writes the current value of every documented parameter in the same layout, each with a
        // comment from its usage text, range and default: the top level and the section for the
        // line's command. Only ever one command, so it's clear which settings to edit; a line
        // without a complete command saves nothing and gets the commands listed instead.
        Response            SaveConfig(const std::wstring& sPath);

        // For the editor's load and save, which act on the line without running it:
        // the line with what the config at sPath supplies written onto it, filled in as --config
        // would (what the line already sets wins), and SaveConfig's file for the line as it
        // stands, its values set only for the write and put back after.
        Response            ApplyConfigToLine(const std::wstring& sLine, const std::wstring& sPath, std::wstring& sOutLine);
        Response            SaveConfigForLine(const std::wstring& sLine, const std::wstring& sPath);
        static std::wstring ValueAsJson(const ParamDesc& param);   // the parameter's current value as a json literal, 8 or "text" or true

#ifdef ENABLE_COMMAND_HISTORY
        // One entered parameter's raw command line text together with the key it binds to. A
        // named parameter can take its value from the token that follows ("-filter none"), so
        // the spans come from the parsed entries rather than from splitting on whitespace.
        struct ArgUnit
        {
            std::wstring    raw;    // verbatim, so quoting and unexpanded %vars% survive
            std::wstring    key;    // resolved key for a named parameter, empty for a positional
        };

        std::vector<ArgUnit> SplitIntoArgUnits(const std::wstring& sCommandLine);

        // Fills in from sSaved whatever sEntered didn't supply: a positional slot the entered
        // line already filled keeps its value, and a named parameter entered on the line wins
        // over the saved one. Positionals come out first so the command stays in front.
        std::wstring        MergeCommandLines(const std::wstring& sEntered, const std::wstring& sSaved);

        // Handles "--history[:#]" and "--history_delete:#" with their aliases, removing each from params.
        Response            HandleHistoryArgs(tWStringList& params);
#endif


        bool                ContainsArgument(std::wstring sArgument, const tWStringList& params, bool bCaseSensitive = false);    // true if included argument is anywhere on the command line
        bool                RemoveArgument(std::wstring sArgument, tWStringList& params, std::wstring& sOutArgument, bool bCaseSensitive = false);        // returns true if argument is included
        std::wstring        GetCommandArgument(const tWStringList& params);     // the command among the arguments, which can be several words; else the first positional

        // Removes "--name", "--name:value" or "--name value" from params. Matches the whole key, not a prefix.
        bool                RemoveCLPArg(const std::wstring& sName, tWStringList& params, std::wstring& sOutValue);

        Style               EnteredParamStyle(const std::wstring& sRaw) const;


        std::wstring        msMode;
        std::wstring        msAppDescription;

        std::wstring        msConfigPath;       // "--config:FILE" as entered, or the file a "--config:#" names
        tWStringList        mConfigAppArgs;     // config values the command line didn't specify, appended before ParseAppArgs
        std::wstring        msConfigCommand;    // the config's only command section, run when the line names no command
        tWStringList        mConfigApplied;     // the parameters (and "--" flags) --config supplied, so the running config can say where each came from
        tWStringList        mConfigUnused;      // settings in the config the command doesn't take, skipped
        bool                mbConfigView = false;   // --config_view: show what the config sets, then stop without running

        std::wstring        msConfigSavePath;   // pending "--config_save:FILE", written once the line parses
        tWStringList        mCLPFlagsSet;       // "--verbose:2" and the like as handled this run, for --config_save

        CLModeParser        mGeneralCLI_Parser;      // if no registered modes, defaults to this one

        tModeToParser       mModeToCLI_Parser;
        tHelpGroups         mHelpGroups;        // empty lists the commands alphabetically


        std::wstring        msRawCommandline;
        tEnteredParams      mParsedEntries;
    };
};  // namespace CLP
