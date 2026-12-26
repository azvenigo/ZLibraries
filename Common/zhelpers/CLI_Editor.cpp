#ifdef ENABLE_CLE

#include "CLI_Editor.h"
#include "LoggingHelpers.h"
#include "Table.h"
#include "FileHelpers.h"
#include "ZPath.h"

#include <iostream>
#include <assert.h>
#include <format>
#include <fstream>
#include <filesystem>
#include <cwctype>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "MathHelpers.h"

#include <stdio.h>

#ifdef _WIN64
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #pragma warning(push)
        #include <Windows.h>
    #pragma warning(pop)
#else
    #include <sys/select.h>
    #include <unistd.h>
#endif

using namespace std;
namespace fs = std::filesystem;

namespace CLP
{
    CLI_Parser* pCLP = nullptr;
    CLI_Editor* pCLE = nullptr;

    // Top to bottom: the key bar, the parameter form, then the command line, with the tooltip
    // over the form just above the token being typed
    KeyBarWin       keyBarWin;
    ParamListWin    paramListBuf;   // parsed parameter list with additional info
    TooltipWin      tooltipWin;
    RawEntryWin     rawCommandBuf;  // raw editing buffer
    ChoiceListWin   popupListWin;
    FolderList      popupFolderListWin;
#ifdef ENABLE_COMMAND_HISTORY
    HistoryWin      historyWin;

    void ShowHistoryPicker();
#endif


    tEnteredParams  enteredParams;
    tWStringList    availableModes;
    tWStringList    availableNamedParams;

    FieldEditWin    fieldEditWin;   // value edit opened over a form row

    // One row of the parameter form
    struct FormRow
    {
        enum Kind { kCommand, kSection, kParam, kUnknown };

        Kind            kind = kParam;
        ParamDesc*      pDesc = nullptr;
        int64_t         entered = -1;   // index into enteredParams, -1 when the line doesn't give this parameter
        wstring         sSection;
        int64_t         top = -1;       // window rows as last painted, so a click can find its row
        int64_t         bottom = -1;
    };
    std::vector<FormRow> formRows;

    // what the popup or field edit opened from the form is setting
    struct FormTarget
    {
        bool        bActive = false;
        bool        bCommand = false;
        ParamDesc*  pDesc = nullptr;
        wstring     sCLPFlag;           // a "--" flag, by its full name
        bool        bCLPMenu = false;   // the flag menu itself, which then opens the editor for the chosen flag
        wstring     sTyped;             // ...opened by TAB on this "--" token, which choosing a flag completes
        int64_t     typedStart = -1;    // where that token starts in the line
        bool        bConfig = false;    // F3's menu of the editor's settings
        bool        bTheme = false;    // the theme list, previewing whichever theme is selected
        wstring     sThemeBefore;       // ...and the one to go back to unless one is chosen
        int64_t     x = 0;              // where the menu opened, so the editor follows on from it
        int64_t     y = 0;
    } formTarget;

    wstring sStatusMessage;     // what a config load or save did, shown on the key bar until the next key or click
    wstring sLastConfigPath;    // offered again by the next load or save

    // The parser's own "--" flags the options menu offers. Showing and deleting history are left
    // out since they act on the history instead of running the line.
    struct CLPSettingInfo
    {
        enum Kind { kToggle, kChoice, kText };

        const wchar_t*  name;
        const wchar_t*  alias;      // short form the line may use instead
        Kind            kind;
        const wchar_t*  usage;
        bool            inMenu = true;  // the config files are loaded and saved with F4/F5 instead, but a line can still carry them
    };

    const CLPSettingInfo kCLPSettings[] =
    {
        { L"verbose",       L"v",       CLPSettingInfo::kText,      L"Output verbosity. 0-silent, 1-default, etc." },
        { L"debug",         L"d",       CLPSettingInfo::kChoice,    L"Debug level. 0-disabled, 1-basic, 2-full" },
        { L"cols",          nullptr,    CLPSettingInfo::kChoice,    L"Color scheme" },
        { L"bare",          nullptr,    CLPSettingInfo::kToggle,    L"Forces unstyled output" },
        { L"expert",        nullptr,    CLPSettingInfo::kToggle,    L"Show expert parameters (sticky)" },
        { L"no_history",    nullptr,    CLPSettingInfo::kToggle,    L"Don't save this line to the history" },
        { L"config",        nullptr,    CLPSettingInfo::kText,      L"Fill in what the line doesn't specify from a json file",       false },
        { L"config_save",   nullptr,    CLPSettingInfo::kText,      L"Write this command's parameters to a json file, then run",     false },
#ifdef ENABLE_TALLY
        { L"telemetry",     nullptr,    CLPSettingInfo::kChoice,    L"Send usage counts with the version check (sticky)" },
#endif
    };

    // the menu's entry for a flag as the line names it ("v" or "verbose"), nullptr if it has none
    const CLPSettingInfo* FindCLPSetting(const wstring& sKey)
    {
        for (const auto& info : kCLPSettings)
        {
            if (SH::Compare(sKey, info.name, false) || (info.alias && SH::Compare(sKey, info.alias, false)))
                return &info;
        }
        return nullptr;
    }

    // the last entry on the line for that flag, -1 if there's none
    int64_t FindCLPSettingEntry(const CLPSettingInfo& info)
    {
        int64_t found = -1;
        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            if (enteredParams[i].IsCLPSetting() && FindCLPSetting(enteredParams[i].msKey) == &info)
                found = (int64_t)i;
        }
        return found;
    }

    tWStringList CLPSettingChoices(const CLPSettingInfo& info)
    {
        wstring sName(info.name);
        if (sName == L"debug")
            return { L"0", L"1", L"2" };
        if (sName == L"telemetry")
            return { L"on", L"off" };

        tWStringList schemes;
        if (sName == L"cols")
        {
            for (const auto& scheme : Style::GetSchemes())
                schemes.push_back(scheme.name);
        }
        return schemes;
    }

    // the menu's entry for a "--" token as typed ("--v", "--cols:x"), nullptr if it names none
    const CLPSettingInfo* FindTypedCLPSetting(const wstring& sTyped)
    {
        size_t nameStart = sTyped.find_first_not_of(L'-');
        if (nameStart == wstring::npos)
            return nullptr;
        return FindCLPSetting(sTyped.substr(nameStart, sTyped.find(L':') - nameStart));
    }

    // what the folder list lets a path parameter be: only a file or folder that exists if it has to
    void PathChoices(const ParamDesc* pDesc, bool& bFiles, bool& bFolders, bool& bNew)
    {
        bFiles = !pDesc->MustHaveAnExistingFolderPath();
        bFolders = !pDesc->MustHaveAnExistingFilePath();
        bNew = !pDesc->MustHaveAnExistingPath() && !pDesc->MustHaveAnExistingFilePath() && !pDesc->MustHaveAnExistingFolderPath();
    }

    // "bare" is left to --cols:bare, since it's unstyled output rather than a look
    tWStringList ThemeNames()
    {
        tWStringList names;
        for (const auto& scheme : Style::GetSchemes())
        {
            if (scheme.name != L"bare")
                names.push_back(scheme.name);
        }
        return names;
    }

    // popups grow up from their anchor, so one for a row near the top opens below it instead
    int64_t PopupBottom(int64_t y, size_t entries)
    {
        int64_t height = (int64_t)entries + 2;  // with its frame
        if (y >= height)
            return y;
        return std::min<int64_t>(gConsole.Height() - 1, y + 1 + height);
    }

    const wstring    kEmptyFolderCaption(L"[Empty Folder]");

    // the first positional; named parameters can come before the command
    const EnteredParam* GetCommandEntry()
    {
        for (const auto& param : enteredParams)
        {
            if (!param.IsNamed())
                return &param;
        }
        return nullptr;
    }

    wstring GetMode()
    {
        // msValue rather than the raw text, since a command of several words is normalized there
        const EnteredParam* pCommand = GetCommandEntry();
        return pCommand ? pCommand->msValue : L"";
    }

    tEnteredParams GetPositionalEntries()
    {
        tEnteredParams posparams;
        for (auto& param : enteredParams)
            if (param.mPositionalIndex >= 0)
                posparams.push_back(param);

        return posparams;
    }

    tEnteredParams GetNamedEntries()
    {
        tEnteredParams namedparams;
        for (auto& param : enteredParams)
        {
            if (param.IsNamed())
            {
                namedparams.push_back(param);
            }
        }

        return namedparams;
    }

    // what's entered, as it's checked and shown; the parser has expanded only the named ones
    wstring ExpandedValue(const EnteredParam& entered)
    {
        return entered.IsNamed() ? entered.ValueToCheck() : ExpandEnvVars(entered.ValueToCheck());
    }

    // whether any command's name starts with this, e.g. "dir " or "dir li" for "dir list"
    bool StartsACommand(const wstring& sPrefix)
    {
        for (const auto& sMode : availableModes)
        {
            if (SH::StartsWith(sMode, sPrefix, false))
                return true;
        }
        return false;
    }

    // a word on the line that's part of a command's name, or may be
    struct CommandWord
    {
        int64_t     start = 0;
        int64_t     end = 0;
        wstring     sThrough;           // the words up to and including this one, one space apart
        bool        bStarts = true;     // a command starts with those
    };

    // the words from the command on, through the first that no command starts with
    std::vector<CommandWord> GetCommandWords(const wstring& sLine, const EnteredParam& command)
    {
        std::vector<CommandWord> words;
        CommandWord word;
        word.end = command.mRawCLI_StartIndex;
        while (word.bStarts && CLI_Parser::GetNextParam(sLine, word.start, word.end, word.end) && sLine[(size_t)word.start] != L'-')
        {
            word.sThrough += (words.empty() ? L"" : L" ") + sLine.substr((size_t)word.start, (size_t)(word.end - word.start));
            word.bStarts = StartsACommand(word.sThrough);
            words.push_back(word);
        }
        return words;
    }

    // Where the words that name a command, or the start of one, end: after "dir li" in "dir li -x"
    int64_t PartialCommandEnd(const wstring& sLine, const EnteredParam& command)
    {
        int64_t end = command.mRawCLI_StartIndex + (int64_t)command.msRawText.length();
        for (const auto& word : GetCommandWords(sLine, command))
        {
            if (word.bStarts)
                end = std::max<int64_t>(end, word.end);
        }
        return end;
    }

    // The command being named at the cursor. A command can be several words, so the cursor may be
    // on a later one or in the blank after one, where the parser has no single token for it.
    struct CommandSpan
    {
        int64_t     start = 0;      // what a command filled in replaces
        int64_t     end = 0;
        wstring     sTyped;         // its words so far, one space apart, which the candidates start with
        wstring     sComplete;      // in the blank after a command that longer ones start with, that command
    };

    bool CommandAtCursor(const wstring& sLine, int64_t cursor, CommandSpan& span)
    {
        span = {};
        const EnteredParam* pCommand = GetCommandEntry();
        if (!pCLP || !pCLP->IsMultiMode() || !pCommand || cursor < pCommand->mRawCLI_StartIndex)
            return false;

        span.start = pCommand->mRawCLI_StartIndex;
        int64_t commandEnd = span.start + (int64_t)pCommand->msRawText.length();
        if (pCLP->IsRegisteredMode(pCommand->msValue) && cursor <= commandEnd)
        {
            span.end = commandEnd;
            span.sTyped = pCommand->msValue;
            return true;
        }

        wstring sBefore;    // the words ahead of the cursor
        int64_t scan = span.start;
        for (const auto& word : GetCommandWords(sLine, *pCommand))
        {
            if (cursor < word.start)
                return false;       // between words that are already there

            if (cursor <= word.end)
            {
                span.sTyped = word.sThrough;
                span.end = std::max<int64_t>(word.end, PartialCommandEnd(sLine, *pCommand));

                // a word after a whole command that no longer one starts with is its argument
                return word.bStarts || sBefore.empty() || !pCLP->IsRegisteredMode(sBefore);
            }

            if (!StartsACommand(word.sThrough + L" "))
                return false;

            sBefore = word.sThrough;
            scan = word.end;
        }

        // in the blank after them, rather than on whatever follows
        if (sBefore.empty() || cursor <= scan || cursor > (int64_t)sLine.length() || (cursor < (int64_t)sLine.length() && !iswblank(sLine[(size_t)cursor])))
            return false;

        for (int64_t i = scan; i < cursor; i++)
        {
            if (!iswblank(sLine[(size_t)i]))
                return false;
        }

        span.end = cursor;
        span.sTyped = sBefore + L" ";
        if (pCLP->IsRegisteredMode(sBefore))
            span.sComplete = sBefore;
        return true;
    }


    // the value of a named parameter or flag that's given as the next token, as in "-name value"
    struct SpacedValue
    {
        int64_t     entered = -1;
        int64_t     start = 0;
        int64_t     end = 0;
        wstring     sText;
    };

    bool GetSpacedValue(const wstring& sLine, size_t entered, SpacedValue& value)
    {
        const EnteredParam& param = enteredParams[entered];
        int64_t nameEnd = param.mRawCLI_StartIndex + (int64_t)param.msRawText.length();
        int64_t end = std::min<int64_t>(param.mRawCLI_EndIndex, (int64_t)sLine.length());
        int64_t start = nameEnd;
        while (start < end && iswblank(sLine[(size_t)start]))
            start++;
        if (!param.IsNamed() || start >= end)
            return false;

        value.entered = (int64_t)entered;
        value.start = start;
        value.end = end;
        value.sText = sLine.substr((size_t)start, (size_t)(end - start));
        return true;
    }

    // the one the cursor is on, or in the blank ahead of, where it's before value.start
    bool SpacedValueAt(const wstring& sLine, int64_t cursor, SpacedValue& value)
    {
        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            const EnteredParam& param = enteredParams[i];
            if (cursor > param.mRawCLI_StartIndex + (int64_t)param.msRawText.length() && cursor <= param.mRawCLI_EndIndex && GetSpacedValue(sLine, i, value))
                return true;
        }
        return false;
    }

    // a value as the line has it, without its quotes but with any %var% still in it
    wstring LineValue(const wstring& sLine, size_t entered)
    {
        const EnteredParam& param = enteredParams[entered];
        if (!param.IsNamed())
            return param.msValue;

        SpacedValue spaced;
        wstring sRaw = CLI_Parser::Unquote(param.msRawText);
        size_t colon = sRaw.find(L':');
        wstring sValue;
        if (GetSpacedValue(sLine, entered, spaced))
            sValue = CLI_Parser::Unquote(spaced.sText);
        else if (colon != wstring::npos)
            sValue = sRaw.substr(colon + 1);
        return sValue.empty() ? param.msValue : sValue;     // a bare bool has only what the parser gave it
    }

    // whether the cursor is on the %var% a token starts with, rather than past it
    bool OnEnvVar(const wstring& sToken, int64_t offset)
    {
        if (sToken.empty() || sToken[0] != L'%')
            return false;
        size_t close = sToken.find(L'%', 1);
        return close == wstring::npos || offset <= (int64_t)close + 1;
    }

    bool IsConfigFlag(const CLPSettingInfo* pInfo)
    {
        return pInfo && (wstring(pInfo->name) == L"config" || wstring(pInfo->name) == L"config_save");
    }


    // What's in focus, by its row in the form and its token on the line
    struct Focus
    {
        enum Kind { kNone, kApp, kCommand, kParam, kNext, kFlag, kUnknown, kEnvVar, kStatus };

        Kind                    kind = kNone;
        ParamDesc*              pDesc = nullptr;
        const CLPSettingInfo*   pFlag = nullptr;
        int64_t                 entered = -1;       // index into enteredParams, -1 when the line doesn't have it
        int64_t                 formRow = -1;       // index into formRows
        bool                    bEditing = false;   // a popup or field edit the form opened is setting it
        bool                    bHover = false;     // the form row under the mouse rather than the cursor
        bool                    bOnName = false;    // the cursor is on a named parameter's "-name" rather than its value
    } focus;

    enum LineState { kLineEmpty, kLineReady, kLineIncomplete, kLineInvalid };

    // One thing TAB could fill in
    struct Candidate
    {
        wstring     sInsert;    // as it goes on the line: "-CONTEXT:", "--verbose:", "diff", "hex"
        wstring     sDesc;
    };

    // What TAB can fill in at the cursor, and what the tooltip says about it
    struct Completion
    {
        enum Kind { kNone, kCommand, kName, kFlagName, kValue, kFlagValue, kPath, kEnvVar, kNext };

        Kind                    kind = kNone;
        int64_t                 anchor = -1;        // where the token starts, which the tooltip points at
        wstring                 sToken;             // the whole token
        int64_t                 replaceStart = -1;  // the part a candidate replaces
        int64_t                 replaceEnd = -1;
        wstring                 sTyped;             // what's typed there, which the candidates contain, those starting with it first
        std::vector<Candidate>  candidates;
        int64_t                 exact = -1;         // the candidate that's typed in full already
        int64_t                 current = -1;       // the one TAB last filled in, while TAB goes through them
        bool                    bComplete = false;  // usable as it is (an alias too), so its list waits for TAB

        int64_t Highlighted() const { return current >= 0 ? current : std::max<int64_t>(exact, 0); }   // what ENTER takes
        ParamDesc*              pDesc = nullptr;    // the field, once it's known
        const CLPSettingInfo*   pFlag = nullptr;
        int64_t                 entered = -1;       // its entry on the line
    };

    // TAB going through several candidates keeps the list it started with, for as long as the
    // line still has what it last filled in with the cursor after it
    struct TabCycle
    {
        int64_t     start = -1;     // where it fills in; -1 when not going through any
        wstring     sFilled;
        Completion  completion;
        size_t      index = 0;
    } tabCycle;

    // the token something was last picked for, which keeps the tooltip down until that token is edited or TAB
    struct ListDismissed
    {
        int64_t     anchor = -1;
        wstring     sToken;
    } listDismissed;

    // a line passed in opens without the tooltip, until it's edited, the cursor moves or TAB asks
    struct OpeningLine
    {
        wstring     sLine;
        int64_t     cursor = -1;    // -1 once that's over
    } openingLine;

    // what the tooltip is about: a token, by where it starts, or a spot between tokens
    struct TipSpot
    {
        int64_t     anchor = -1;
        bool        bBetween = false;

        bool operator==(const TipSpot& rhs) const { return anchor == rhs.anchor && bBetween == rhs.bBetween; }
    };

    // ESC hides the tooltip's list until the cursor moves to another token; with it off in F3's config,
    // it shows only on a token TAB was pressed on
    struct TipState
    {
        TipSpot     at;         // as last built
        TipSpot     hidden;
        TipSpot     shown;
    } tipState;

    // a plain string broken at spaces to fit the width, keeping its own line breaks
    tWStringArray WrapText(const wstring& sText, int64_t width)
    {
        tWStringArray lines;
        if (width < 1)
            width = 1;

        for (size_t pos = 0; pos <= sText.length(); )
        {
            size_t nl = sText.find(L'\n', pos);
            wstring sPara = sText.substr(pos, nl == wstring::npos ? wstring::npos : nl - pos);

            if (sPara.empty())
                lines.push_back(L"");

            size_t i = 0;
            while (i < sPara.length())
            {
                if ((int64_t)(sPara.length() - i) <= width)
                {
                    lines.push_back(sPara.substr(i));
                    break;
                }

                size_t breakAt = sPara.rfind(L' ', i + (size_t)width);
                if (breakAt == wstring::npos || breakAt <= i)
                {
                    lines.push_back(sPara.substr(i, (size_t)width));   // one word longer than the width
                    i += (size_t)width;
                }
                else
                {
                    lines.push_back(sPara.substr(i, breakAt - i));
                    i = breakAt + 1;
                }
            }

            if (nl == wstring::npos)
                break;
            pos = nl + 1;
        }
        return lines;
    }

    // a color part way from one to another, for tints that hold up in any theme
    uint32_t BlendColor(uint32_t from, uint32_t to, float t)
    {
        auto mix = [t](uint32_t a, uint32_t b, int shift)
        {
            float fa = (float)((a >> shift) & 0xff);
            float fb = (float)((b >> shift) & 0xff);
            return (uint32_t)(fa + (fb - fa) * t + 0.5f) << shift;
        };
        return 0xff000000 | mix(from, to, 16) | mix(from, to, 8) | mix(from, to, 0);
    }

    // the tooltip's background, which the focused form row and line token share
    ZAttrib FocusTint()
    {
        ZAttrib tint;
        tint.SetBG(BlendColor(kAttribParamListBG.BG(), ZAttrib(ANSI_BORDER).FG(), 0.22f));
        return tint;
    }

    // just the foreground, so text keeps whatever it's drawn over
    ZAttrib FGOnly(const ZAttrib& attrib)
    {
        ZAttrib fg;
        fg.SetFG(attrib.FG());
        return fg;
    }

    // the focused thing's state: green when the line has it right, red when wrong, orange when
    // it's required and the line doesn't have it yet
    ZAttrib FocusAccent()
    {
        if (focus.entered >= 0 && focus.entered < (int64_t)enteredParams.size())
        {
            eParamProcessingState state = enteredParams[(size_t)focus.entered].mProcessingState;
            bool bOK = state == kSatisfied || state == kCommand || state == kCLPSetting;
            return FGOnly(ZAttrib(bOK ? ANSI_GOOD : ANSI_ERROR));
        }
        if (focus.pDesc && focus.pDesc->IsRequired())
            return FGOnly(ZAttrib(ANSI_WARNING));
        return FGOnly(ZAttrib(ANSI_PARAM));
    }

    // what TAB would fill in for these, as far as they all agree, ignoring case
    wstring CommonPrefix(const std::vector<Candidate>& candidates)
    {
        if (candidates.empty())
            return {};

        wstring sCommon = candidates[0].sInsert;
        for (const auto& candidate : candidates)
        {
            size_t n = 0;
            while (n < sCommon.length() && n < candidate.sInsert.length() && towlower(sCommon[n]) == towlower(candidate.sInsert[n]))
                n++;
            sCommon.resize(n);
        }
        return sCommon;
    }

    const int64_t kChipGap = 2;

    int64_t ChipWidth(const KeyChip& chip)
    {
        int64_t w = (int64_t)chip.label.length();
        if (!chip.key.empty())
            w += (int64_t)chip.key.length() + 2 + (chip.label.empty() ? 0 : 1);
        return w;
    }

    int64_t ChipsWidth(const std::vector<KeyChip>& chips)
    {
        int64_t w = 0;
        for (const auto& chip : chips)
            w += ChipWidth(chip) + (w > 0 ? kChipGap : 0);
        return w;
    }

    // left to right from x, noting where each landed so a click can find it
    void DrawChips(WinBase& win, int64_t x, int64_t y, std::vector<KeyChip>& chips, const Rect& clip)
    {
        ZAttrib text(FGOnly(ZAttrib(ANSI_DEFAULT)));
        ZAttrib subtle(FGOnly(ZAttrib(ANSI_SUBTLE)));

        ZAttrib cap(text);
        cap.SetBG(BlendColor(kAttribParamListBG.BG(), ZAttrib(ANSI_BORDER).FG(), 0.5f));

        ZAttrib litCap;
        litCap.SetFG(ZAttrib(ANSI_HIGHLIGHT).FG());
        litCap.SetBG(ZAttrib(ANSI_HIGHLIGHT_BG).BG());

        for (auto& chip : chips)
        {
            ZAttrib capAttrib = cap;
            ZAttrib labelAttrib = subtle;
            switch (chip.state)
            {
            case KeyChip::kLit:     capAttrib = litCap; labelAttrib = text;     break;
            case KeyChip::kDim:     capAttrib = subtle;                         break;
            case KeyChip::kNormal:                                              break;
            }

            int64_t start = x;
            if (!chip.key.empty())
            {
                for (wchar_t c : L" " + chip.key + L" ")
                    win.DrawCharClipped(c, x++, y, capAttrib, &clip);
                if (!chip.label.empty())
                    x++;
            }
            for (wchar_t c : chip.label)
                win.DrawCharClipped(c, x++, y, labelAttrib, &clip);

            chip.hitArea = Rect(start, y, x, y + 1);
            x += kChipGap;
        }
    }

    // a chip click does what its key would, as long as it's doing anything right now
    int ChipKeyAt(const std::vector<KeyChip>& chips, Point local)
    {
        for (const auto& chip : chips)
        {
            if (chip.keycode && chip.state != KeyChip::kDim && chip.hitArea.IsInside(local.x, local.y))
                return chip.keycode;
        }
        return 0;
    }



    CLI_Editor::CLI_Editor()
    {
        pCLP = nullptr;
        pCLE = this;
    }


    void CLI_Editor::SetConfiguredCLP(CLI_Parser* _pCLP)
    { 
        pCLP = _pCLP; 
        availableModes.clear();
        if (pCLP)
        {
            for (auto& mode : pCLP->mModeToCLI_Parser)
            {
                if (!mode.second.HideMode())
                    availableModes.push_back(mode.first);
            }
        }
    }

    tWStringList CLI_Editor::GetCLPNamedParamsForMode(const std::wstring& sMode)
    {
        tWStringList params;
        if (pCLP)
        {
            for (auto& pd : pCLP->mGeneralCLI_Parser.mParameterDescriptors)
            {
                if (pd.IsNamed() && !pd.HideParam())
                    params.push_back(L"-" + pd.msName + L":");
            }

            wstring sResolvedMode = pCLP->ResolveMode(sMode);
            if (pCLP->IsRegisteredMode(sResolvedMode))
            {
                for (auto& pd : pCLP->mModeToCLI_Parser[sResolvedMode].mParameterDescriptors)
                {
                    if (pd.IsNamed() && !pd.HideParam())
                        params.push_back(L"-" + pd.msName + L":");
                }
            }

        }

        return params;
    }


    CLP::ParamDesc* CLI_Editor::GetParamDesc(const std::wstring& sMode, int64_t position)
    {
        if (pCLP)
        {
            ParamDesc* pDesc = nullptr;
            // the command's own parameters first
            if (!sMode.empty() && pCLP->IsRegisteredMode(sMode))
            {
                wstring sResolvedMode = pCLP->ResolveMode(sMode);
                CLP::CLModeParser& parser = pCLP->mModeToCLI_Parser[sResolvedMode];

                if (parser.GetDescriptor(position, &pDesc))
                    return pDesc;

                int64_t general_position = position - pCLP->mModeToCLI_Parser[sResolvedMode].GetNumPositionalParamsRegistered();   // adjust index for general position (since they're registered independently of mode params)
                if (pCLP->mGeneralCLI_Parser.GetDescriptor(general_position, &pDesc))
                    return pDesc;

                return nullptr;
            }

            // then the general ones
            if (pCLP->mGeneralCLI_Parser.GetDescriptor(position, &pDesc))
                return pDesc;
        }

        return nullptr;
    }

    CLP::ParamDesc* CLI_Editor::GetParamDesc(const std::wstring& sMode, std::wstring& paramName)
    {
        if (pCLP)
        {
            ParamDesc* pDesc = nullptr;
            // the command's own parameters first
            if (!sMode.empty() && pCLP->IsRegisteredMode(sMode))
            {
                wstring sResolvedMode = pCLP->ResolveMode(sMode);
                CLP::CLModeParser& parser = pCLP->mModeToCLI_Parser[sResolvedMode];

                if (parser.GetDescriptor(paramName, &pDesc))
                    return pDesc;
            }

            // then the general ones
            if (pCLP->mGeneralCLI_Parser.GetDescriptor(paramName, &pDesc))
                return pDesc;
        }

        return nullptr;
    }

    // The command line's prompt, colored by whether the line would run: ready, missing something, or wrong
    const wstring kEditLabel(L" ► ");

    int64_t RawEntryWin::PromptWidth()
    {
        return (int64_t)(kEditLabel.length() + CLP::appName.length()) + 1;    // the label, the app name and a space
    }

    void RawEntryWin::AdvanceLayout(wchar_t c, int64_t& col, int64_t& row)
    {
        if (c == L'\n')
        {
            col = 0;
            row++;
            return;
        }

        col++;
        if (mArea.w() > 0 && col >= mArea.w())   // wrapped past the right edge
        {
            col = 0;
            row++;
        }
    }

    Point RawEntryWin::IndexToCoord(int64_t i)
    {
        if (i > (int64_t)(mText.size()))
            i = (int64_t)(mText.size());
        if (i < 0)
            i = 0;

        if (mArea.w() > 0)
        {
            int64_t row = 0;
            int64_t col = PromptWidth();
            if (col >= mArea.w())   // prompt itself wider than the window
            {
                col = 0;
                row++;
            }

            for (int64_t idx = 0; idx < i; idx++)
                AdvanceLayout(mText[(size_t)idx], col, row);

            return Point(col, row - mTopVisibleRow);
        }

        return Point(0, 0);
    }

    int64_t RawEntryWin::CoordToIndex(Point coord)
    {
        // Inverse of IndexToCoord: walk the text the same way Paint() does, tracking
        // row/col until we reach the requested row/col (or run out of text).
        int64_t targetRow = coord.y + mTopVisibleRow;
        int64_t targetCol = coord.x;

        int64_t row = 0;
        int64_t col = PromptWidth();
        if (mArea.w() > 0 && col >= mArea.w())
        {
            col = 0;
            row++;
        }

        if (targetRow < row || (targetRow == row && targetCol <= col))
            return 0;

        for (size_t idx = 0; idx < mText.size(); idx++)
        {
            // past the target row means the target column was beyond the end of that row
            if (row > targetRow || (row == targetRow && col >= targetCol))
                return (int64_t)idx;

            if (mText[idx] == L'\n' && row == targetRow)  // clicked past the end of this row's text
                return (int64_t)idx;

            AdvanceLayout(mText[idx], col, row);
        }

        return (int64_t)mText.length();
    }


    bool RawEntryWin::GetParameterUnderIndex(int64_t index, int64_t& outStart, int64_t& outEnd, wstring& outParam, ParamDesc** ppPD)
    {
        for (auto& entry : enteredParams)
        {
            if (index >= entry.mRawCLI_StartIndex && index <= entry.mRawCLI_StartIndex + (int64_t)entry.msRawText.length())
            {
                outParam = entry.msRawText;
                outStart = entry.mRawCLI_StartIndex;
                outEnd = outStart + (int64_t)outParam.length();
                if (ppPD)
                    *ppPD = entry.mpRelatedDesc;
                return true;
            }
        }

        return false;
    }

    bool RawEntryWin::OnKey(int keycode, wchar_t c)
    {
        bool bHandled = false;

        gConsole.Invalidate();

        do
        {
            switch (keycode)
            {
            case VK_TAB:
                HandleParamContext();
                bHandled = true;
                break;
#ifdef ENABLE_COMMAND_HISTORY
            case VK_UP:
            {
                if (mLocalCursorPos.y + mTopVisibleRow == 0 && !commandHistory.empty())
                {
                    mTextSelection.Set(0, (int64_t)mText.size());

                    ShowHistoryPicker();
                    bHandled = true;
                }
            }
#endif
            break;
            }
        } while (0);

        // anything else is text entry
        if (!bHandled)
        {
            return WinTextEdit::OnKey(keycode, c);
        }

        UpdateFirstVisibleOffset();
        return bHandled;
    }

    bool RawEntryWin::OnMouse(MOUSE_EVENT_RECORD event)
    {
        Point localcoord(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t);

        if (event.dwEventFlags == 0)
        {
            if (event.dwButtonState == RIGHTMOST_BUTTON_PRESSED)
            {
                if (IsTextSelected())
                {
                    CopyTextToClipboard(GetSelectedText());
                    ClearSelection();
                }
                else
                {

                    rawCommandBuf.AddUndoEntry();
                    rawCommandBuf.HandlePaste(GetTextFromClipboard());
                }
                gConsole.Invalidate();
                return true;
            }
        }
        else if (event.dwEventFlags == DOUBLE_CLICK)
        {
            int64_t cursorIndex = CoordToIndex(localcoord);
            int64_t start = 0;
            int64_t end = 0;
            wstring sText;
            SpacedValue spaced;
            if (!GetParameterUnderIndex(cursorIndex, start, end, sText))
            {
                if (!SpacedValueAt(mText, cursorIndex, spaced) || cursorIndex < spaced.start)
                    return true;    // between tokens
                start = spaced.start;
                end = spaced.end;
            }
            mTextSelection.Set(start, end);

            UpdateCursorPos(IndexToCoord(end));

            gConsole.Invalidate();
            return true;
        }

        return WinTextEdit::OnMouse(event);
    }


    void WinListbox::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        WinBase::BasePaint();


        Rect drawArea;
        GetInnerArea(drawArea);
    
        int64_t visibleRows = drawArea.h();

        // scroll if selection is not on screen
        if (mSelection < mTopVisibleRow)
        {
            SetTopLineVisible(mSelection);
        }
        else if (mSelection >= mTopVisibleRow + visibleRows)
        {
            SetTopLineVisible(mSelection - visibleRows+1);
        }

        int64_t drawrow = 1;
        int64_t selection = mTopVisibleRow;
        mEntries.SetRenderWidth(drawArea.w());
        int64_t row_count = mEntries.GetRowCount();
        for (int64_t i = mTopVisibleRow; i < row_count && drawrow < drawArea.b; i++)
        {
            wstring s = mEntries.DrawRow(i);
            if (selection == mSelection)
            {
                DrawClippedAnsiText(Rect(drawArea.l, drawrow, drawArea.r, drawrow + 1), s, false, &drawArea);
                Fill(Rect(drawArea.l, drawrow, drawArea.r, drawrow + 1), kAttribListBoxSelectedEntry);
            }
            else
            {
                DrawClippedAnsiText(Rect(drawArea.l, drawrow, drawArea.r, drawrow + 1), s, false, &drawArea);

            }

            drawrow++;
            selection++;
        }
    

        if ((int64_t)row_count > mArea.h())
        {
            Rect sb(drawArea);
            sb.l = drawArea.r;
            sb.r = sb.l + 1;
            scrollBar->Update(sb, 0, row_count - sb.h() - 1, mTopVisibleRow);
            scrollBar->mbVisible = true;
        }

        WinBase::RenderToBackBuf(backBuf);

    }

    wstring WinListbox::GetSelection()
    {
        if (mSelection < 0 || mSelection >= (int64_t)mEntries.GetRowCount())
            return {};

        return mEntries.GetCell(0, mSelection).s;
    }

    void WinListbox::SetTopLineVisible(int64_t _topLine)
    {
        Rect inner;
        GetInnerArea(inner);

        if (_topLine < 0)
        {
            _topLine = 0;
        }
        if (_topLine >= (int64_t)mEntries.GetRowCount() - inner.h())
        {
            _topLine = mEntries.GetRowCount() - inner.h();
        }

        if (mSelection < _topLine)
        {
            mSelection = _topLine;
        }
        else if (mSelection >= _topLine + inner.h())
        {
            mSelection = _topLine + inner.h()-1;
        }






        WinBase::SetTopLineVisible(_topLine);
    }


    bool WinListbox::OnMouse(MOUSE_EVENT_RECORD event)
    {
        Point localcoord(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t);

        Rect inner;
        GetInnerArea(inner);

        // because frame at the top and bottom, only handle mouse events when within the list rows
        if (inner.IsInside(localcoord.x, localcoord.y))
        {
            int64_t row = localcoord.y - inner.t + mTopVisibleRow;
            if (event.dwEventFlags == 0)
            {
                if (event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED)
                {
                    mSelection = row;
                    gConsole.Invalidate();
                    if (mbClickChooses)
                        return OnKey(VK_RETURN, 0);
                }
            }
            else if (event.dwEventFlags == DOUBLE_CLICK)
            {
                mSelection = row;
                return OnKey(VK_RETURN, 0);
            }
            else if (event.dwEventFlags == MOUSE_WHEELED)
            {
                int16_t wheelDelta = (int16_t)HIWORD(event.dwButtonState);
                if (wheelDelta < 0)
                {
                    SetTopLineVisible(mTopVisibleRow + 1);
                }
                else
                {
                    SetTopLineVisible(mTopVisibleRow - 1);
                }
            }
        }

        return WinBase::OnMouse(event);
    }

    bool WinListbox::OnKey(int keycode, wchar_t /*c*/)
    {
        bool bHandled = false;
        gConsole.Invalidate();

        switch (keycode)
        {
        case VK_UP:
            {
                mSelection--;
                bHandled = true;
        }
            break;
        case VK_DOWN:
        {
            mSelection++;
            bHandled = true;
        }
        break;
        case VK_HOME:
            mSelection = 0;
            bHandled = true;
            break;
        case VK_END:
            mSelection = (int64_t)mEntries.GetRowCount() - 1;
            bHandled = true;
            break;
        case VK_PRIOR:
            mSelection -= mArea.h();
            bHandled = true;
            break;
        case VK_NEXT:
            mSelection += mArea.h();
            bHandled = true;
            break;
        case VK_RETURN:
            {
            mbDone = true;
            SetVisible(false);
            bHandled = true;
            }
            break;
        case VK_ESCAPE:
            mbCanceled = true;
            mEntries.Clear();
            SetVisible(false);
            bHandled = true;
            break;
        }

        if (mSelection < 0)
            mSelection = 0;
        if (mSelection >= (int64_t)mEntries.GetRowCount())
            mSelection = (int64_t)mEntries.GetRowCount() - 1;

        Clear(mClearAttrib, mbGradient);
        UpdateCaptions();

        return bHandled;
    }

#ifdef ENABLE_COMMAND_HISTORY
    HistoryWin::HistoryWin()
    {
        mMinWidth = 0;
        mSearchCol = 1;     // after when it was run
    }

    bool HistoryWin::OnKey(int keycode, wchar_t c)
    {
        gConsole.Invalidate();

        switch (keycode)
        {
            case VK_DELETE:
            {
                DeleteHistoryEntry(mSelection + 1);     // 1 based

                int64_t rows = (int64_t)commandHistory.size();
                if (mSelection >= rows)
                    mSelection = rows - 1;

                UpdateEntries(GetSelection());
                if (commandHistory.empty())
                {
                    SetVisible(false);
                    rawCommandBuf.ClearSelection();
                }

                return true;
            }
        }

        return WinListbox::OnKey(keycode, c);
    }

    wstring HistoryWin::GetSelection()
    {
        if (mSelection < 0 || mSelection >= (int64_t)mEntries.GetRowCount())
            return {};

        return mEntries.GetCell(1, mSelection).s;   // second column since first column has the time
    }


    bool HistoryWin::UpdateEntries(std::wstring selectionSearch, int64_t anchor_l, int64_t anchor_b)
    {
        if (commandHistory.empty())
        {
            historyWin.SetVisible(false);
            return true;
        }


        // In the theme's list colors, as every other list is; when it was run in its quieter text.
        Table historyStrings;
        historyStrings.tableStyle.color = kAttribListBoxBG.ToAnsiW();
        historyStrings.tableStyle.wrapping = Style::NO_WRAP;

        Style timeStyle(Style::Subtle);
        timeStyle.wrapping = Style::NO_WRAP;

        for (auto it : commandHistory)
            historyStrings.AddRow(Cell(SH::FormatFriendlyRelativeTime(it.first), timeStyle), it.second);

        SetEntries(historyStrings, selectionSearch, anchor_l, anchor_b);

        return true;
    }

    void ShowHistoryPicker()
    {
        if (commandHistory.empty())
            return;

        historyWin.SetVisible(true);
        historyWin.positionCaption[WinBase::Position::CT] = L"History";
        historyWin.SetCaptionButtons(WinBase::Position::RB,
            {
                { L"[ENTER-Load]",  VK_RETURN, 0 },
                { L"[DEL-Delete]",  VK_DELETE, 0 },
                { L"[ESC-Cancel]",  VK_ESCAPE, 0 }
            });
        historyWin.mMinWidth = 0;   // as wide as the longest entry, or its captions

        Rect rawArea;
        rawCommandBuf.GetArea(rawArea);
        historyWin.UpdateEntries(rawCommandBuf.GetText(), 0, rawArea.t);
    }
#endif // ENABLE_COMMAND_HISTORY


    void WinListbox::SetEntries(Table& entries, wstring selectionSearch, int64_t anchor_l, int64_t anchor_b)
    { 
        mEntries = std::move(entries); 
        if (anchor_l >= 0 && anchor_b >= 0)
        {
            mAnchorL = anchor_l;
            mAnchorB = anchor_b;
        }

        if (mAnchorL < 0)
            mAnchorL = mArea.l;
        if (mAnchorB < 0)
            mAnchorB = mArea.b;

        mArea.r = mArea.l;
        mArea.t = mArea.b;
        gConsole.Invalidate();

        selectionSearch = StripAnsiSequencesW(selectionSearch);

        SetSelection(selectionSearch);
    }

    int64_t WinListbox::FindBest(wstring sFind)
    {
        auto lower = [](wstring s)
        {
            for (auto& ch : s)
                ch = (wchar_t)std::towlower(ch);
            return s;
        };

        std::vector<wstring> names;
        for (int64_t i = 0; i < (int64_t)mEntries.GetRowCount(); i++)
            names.push_back(lower(StripAnsiSequencesW(mEntries.GetCell(mSearchCol, i).s)));

        for (sFind = lower(sFind); !sFind.empty(); sFind.pop_back())
        {
            int64_t starting = -1;
            int64_t containing = -1;
            for (size_t i = 0; i < names.size(); i++)
            {
                if (names[i] == sFind)
                    return (int64_t)i;

                size_t at = names[i].find(sFind);
                if (at == 0 && starting < 0)
                    starting = (int64_t)i;
                if (at != wstring::npos && containing < 0)
                    containing = (int64_t)i;
            }
            if (starting >= 0)
                return starting;
            if (containing >= 0)
                return containing;
        }
        return -1;
    }

    void WinListbox::SetSelection(std::wstring selectionSearch)
    {
        mSelection = std::max<int64_t>(FindBest(selectionSearch), 0);

        UpdateCaptions();
        SizeWindowToEntries();

    }


    void WinListbox::UpdateCaptions()
    {
        positionCaption[WinBase::Position::RT] = L"(" + to_wstring(mSelection +1) + L"/" + to_wstring(mEntries.GetRowCount()) + L")";
    }


    void WinListbox::SizeWindowToEntries()
    {
        int64_t width = MH::Max(mMinWidth, mArea.w()) + mEntries.BorderSize(Style::LEFT) + mEntries.BorderSize(Style::RIGHT);
        int64_t height = mEntries.GetRowCount()+2 + mEntries.BorderSize(Style::TOP) + mEntries.BorderSize(Style::BOTTOM);
        int64_t topCaptionsWidth = 0;
        int64_t bottomCaptionsWidth = 0;

        if (enableFrame)
        {
            topCaptionsWidth = (int64_t)positionCaption[WinBase::Position::LT].length() + (int64_t)positionCaption[WinBase::Position::CT].length() + (int64_t)positionCaption[WinBase::Position::RT].length();
            bottomCaptionsWidth = (int64_t)positionCaption[WinBase::Position::LB].length() + (int64_t)positionCaption[WinBase::Position::CB].length() + (int64_t)positionCaption[WinBase::Position::RB].length();
        }

        width = MH::Max(topCaptionsWidth, width);
        width = MH::Max(bottomCaptionsWidth, width);

        if (enableFrame)
            width = MH::Max((int64_t)mEntries.GetTableMinWidth()+2, width);
        else
            width = MH::Max((int64_t)mEntries.GetTableMinWidth(), width);

        Rect r(mAnchorL, mAnchorB - height, mAnchorL + width, mAnchorB);

        if (height > mAnchorB)
        {
            r.t = 1;
            r.b = mAnchorB - 1;
        }

        if (width > gConsole.Width())
        {
            r.l = 1;
            r.r = gConsole.Width() - 1;
        }


        // move window to fit on screen
        if (r.r > gConsole.Width())
        {
            int64_t shiftleft = r.r - gConsole.Width();
            r.l -= shiftleft;
            r.r -= shiftleft;
        }
        if (r.l < 0)
        {
            int64_t shiftright = -r.l;
            r.l += shiftright;
            r.r += shiftright;
        }
        if (r.b > gConsole.Height())
        {
            int64_t shiftdown = r.b - gConsole.Height();
            r.t += shiftdown;
            r.b += shiftdown;
        }
        if (r.t < 0)
        {
            int64_t shiftup = -r.t;
            r.t -= shiftup;
            r.b -= shiftup;
        }

        if ((int64_t)mEntries.GetRowCount() > r.h())
        {
            width = MH::Max(mMinWidth + 1, width);
            r.r = r.l + width;
            scrollBar->mbVisible = true;
        }
        else
            scrollBar->mbVisible = false;

        SetArea(r);
    }

    void ChoiceListWin::EnableEntry(bool bEnable)
    {
        mbEntry = bEnable;
        mEntry.SetEnableFrame(false);
        mEntry.Clear(ZAttrib(0xff000000ffffffff));     // black, like the command line
        mEntry.SetText(L"");
        mEntry.ClearSelection();
        mEntry.mUndoEntryList.clear();
        mEntry.mbVisible = bEnable;     // not SetVisible(), which would also turn the paste hotkeys off with it
    }

    void ChoiceListWin::GetInnerArea(Rect& r) const
    {
        WinListbox::GetInnerArea(r);
        if (mbEntry)
            r.b--;
    }

    void ChoiceListWin::SizeWindowToEntries()
    {
        WinListbox::SizeWindowToEntries();
        if (!mbEntry)
            return;

        // a row more for the entry, the list growing up from where it's anchored
        Rect r(mArea);
        if (r.t > 0)
            r.t--;
        else
            r.b++;
        SetArea(r);
        mEntry.SetArea(Rect(mArea.l + 1, mArea.b - 2, mArea.r - 1, mArea.b - 1));
    }

    void ChoiceListWin::Paint(tConsoleBuffer& backBuf)
    {
        WinListbox::Paint(backBuf);
        if (mbVisible && mbEntry)
            mEntry.Paint(backBuf);
    }

    bool ChoiceListWin::OnKey(int keycode, wchar_t c)
    {
        if (!mbEntry)
            return WinListbox::OnKey(keycode, c);

        switch (keycode)
        {
        case VK_TAB:
        case VK_RETURN:
            return WinListbox::OnKey(VK_RETURN, 0);
        case VK_UP:
        case VK_DOWN:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_ESCAPE:
            return WinListbox::OnKey(keycode, c);
        }

        // the rest edit what's typed, which the selection then follows
        gConsole.Invalidate();
        wstring sBefore = mEntry.GetText();
        bool bHandled = mEntry.OnKey(keycode, c);
        if (mEntry.GetText() != sBefore)
            OnEntryChanged();
        return bHandled;
    }

    bool ChoiceListWin::OnMouse(MOUSE_EVENT_RECORD event)
    {
        if (mbEntry && mEntry.IsOver(event.dwMousePosition.X, event.dwMousePosition.Y))
        {
            // a right click pastes into it, or copies what's selected there
            wstring sBefore = mEntry.GetText();
            bool bHandled = mEntry.OnMouse(event);
            if (mEntry.GetText() != sBefore)
                OnEntryChanged();
            gConsole.Invalidate();
            return bHandled;
        }
        return WinListbox::OnMouse(event);
    }

    void ChoiceListWin::Paste(const wstring& sText)
    {
        mEntry.AddUndoEntry();
        mEntry.HandlePaste(sText);
        OnEntryChanged();
        gConsole.Invalidate();
    }

    // the entry that matches what's typed best, so something stays highlighted
    void ChoiceListWin::OnEntryChanged()
    {
        int64_t found = FindBest(mEntry.GetText());
        if (found >= 0)
        {
            mSelection = found;
            UpdateCaptions();
        }
    }


#ifdef _WIN64
    const wchar_t kPathSeparator = L'\\';
#else
    const wchar_t kPathSeparator = L'/';
#endif

    // "C:\dev\" and "C:\dev" are the same folder; only a root keeps its separator
    static fs::path TrimFolderPath(fs::path path)
    {
        path = path.lexically_normal();
        if (path != path.root_path() && !path.has_filename())
            path = path.parent_path();
        return path;
    }

    static wstring FitText(const wstring& s, int64_t width)
    {
        if (width <= 0)
            return {};
        if ((int64_t)s.length() <= width)
            return s;
        return s.substr(0, (size_t)width - 1) + L"\u2026";
    }

    // keeps the end of a path, which is the part that changes while moving through folders
    static wstring FitPathText(const wstring& s, int64_t width)
    {
        if (width <= 0)
            return {};
        if ((int64_t)s.length() <= width)
            return s;
        return L"\u2026" + s.substr(s.length() - (size_t)width + 1);
    }

    static bool IsSeparator(wchar_t c)
    {
#ifdef _WIN64
        return c == L'\\' || c == L'/';
#else
        return c == L'/';
#endif
    }

    static wstring WithSeparator(wstring s)
    {
        if (!s.empty() && !IsSeparator(s.back()))
            s += kPathSeparator;
        return s;
    }

    static wstring NativePath(fs::path p)
    {
        return p.make_preferred().wstring();
    }

    bool FolderList::Scan(ZPath _path, int64_t origin_l, int64_t /*origin_b*/, bool _bFiles, bool _bFolders, bool _bNew, bool bComplete)
    {
        gConsole.Invalidate();

        mOnChoose = nullptr;
        msLabel = L"Path";
        mbFilesSelectable = _bFiles;
        mbFoldersSelectable = _bFolders;
        mbNewSelectable = _bNew;
        mAnchorL = origin_l;
        mHoverRow = -1;
        mbCycling = false;
        msMatch.clear();
        mPath.clear();      // so the folder is listed again even if it's the one shown last time

        mPlaces.clear();
#ifdef _WIN64
        wchar_t buf[1024];
        DWORD len = GetLogicalDriveStringsW(1024, buf);
        for (wchar_t* pBuf = buf; len && len < 1024 && *pBuf; pBuf += wcslen(pBuf) + 1)
            mPlaces.push_back({ pBuf, fs::path(pBuf) });
#else
        mPlaces.push_back({ L"/", fs::path("/") });
        if (const char* pHome = getenv("HOME"))
            mPlaces.push_back({ L"~", fs::path(pHome) });
#endif

        // the path row is laid out before its text goes in, so the text scrolls to fit it
        mEntry.SetEnableFrame(false);
        mEntry.Clear(ZAttrib(0xff000000ffffffff));     // black, like the command line
        mEntry.mUndoEntryList.clear();
        mEntry.SetVisible();    // only drawn as part of the list, so it stays visible
        Layout();

        // an empty parameter starts from the current folder, a file from the folder holding it
        std::error_code ec;
        wstring sPath = ExpandEnvVars(_path.ToWString());
        fs::path path = sPath.empty() ? fs::current_path(ec) : fs::path(sPath);
        if (path.is_relative())
            path = fs::absolute(path, ec);

        wstring sSelectName;
        if (!fs::is_directory(path, ec))
        {
            // a file about to be written keeps its name, as long as the folder for it is there
            fs::path parent = path.parent_path();

            if (!path.filename().empty() && !fs::exists(path, ec) && fs::is_directory(parent, ec))
            {
                SetEntryText(_path.ToWString());
                OnEntryChanged();
                if (bComplete && mSelection >= 0)
                {
                    mEntry.AddUndoEntry();
                    Complete(false);
                }
                return true;
            }

            if (fs::exists(path, ec) || (_bNew && fs::is_directory(parent, ec)))
                sSelectName = path.filename().wstring();
            path = fs::path(FindClosestParentPath(parent.wstring()));
        }

        fs::path canonical = fs::weakly_canonical(path, ec);
        if (!ec)
            path = canonical;

        ShowFolder(TrimFolderPath(path), sSelectName);
        return true;
    }

    wstring FolderList::FindClosestParentPath(wstring sPath)
    {
        fs::path path(sPath);
        std::error_code ec;
        while (!path.empty() && path != path.root_path())
        {
            if (fs::is_directory(path, ec))
                return path.wstring();

            path = path.parent_path();
        }

        return path.wstring();
    }

    // Windows' own compatibility links ("All Users", "Default User", "Documents and Settings") are
    // hidden, system and lead to folders listed elsewhere. Links someone made are left alone.
    static bool IsSystemLink(const fs::path& path)
    {
#ifdef _WIN64
        const DWORD kSystemLink = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
        DWORD attribs = GetFileAttributesW(path.c_str());
        return attribs != INVALID_FILE_ATTRIBUTES && (attribs & kSystemLink) == kSystemLink;
#else
        (void)path;
        return false;
#endif
    }

    struct FolderList::ScanJob
    {
        fs::path                    path;
        bool                        bFiles = true;
        std::atomic<bool>           bCancel{ false };   // the list moved on, or closed
        std::atomic<size_t>         nSeen{ 0 };         // for "Scanning..." to count up

        // the scan's thread fills these; they're read only once bDone is set
        std::vector<Entry>          folders;
        std::vector<Entry>          files;
        wstring                     sError;

        std::mutex                  mutex;
        std::condition_variable     doneCV;
        std::atomic<bool>           bDone{ false };
    };

    // Only what the listing itself returns is asked of each file: a call per entry (attributes,
    // status) costs ~40us, which is seconds in a folder like %TEMP%. Folders still get their checks,
    // there being far fewer of them.
    void FolderList::ListFolder(std::shared_ptr<ScanJob> pJob)
    {
        static const tWStringSet kExcludes =
        {
            L"$Recycle.Bin",
            L"$SysReset",
            L"Config.Msi",
            L"hiberfil.sys",
            L"pagefile.sys",
            L"swapfile.sys",
            L"System Volume Information"
        };

        std::error_code ec;
        fs::directory_iterator it(pJob->path, fs::directory_options::skip_permission_denied, ec), end;
        if (ec)
            pJob->sError = L"Can't list this folder";

        for (; !ec && it != end && !pJob->bCancel; it.increment(ec))
        {
            const fs::directory_entry& entry = *it;
            pJob->nSeen++;
            wstring sName = entry.path().filename().wstring();
            if (SH::InContainer(sName, kExcludes, false))
                continue;

            std::error_code e;
            if (entry.is_directory(e) && !e)
            {
                if (!IsSystemLink(entry.path()) && FH::CanEnter(entry))
                    pJob->folders.push_back({ sName, true });
            }
            else if (pJob->bFiles && entry.is_regular_file(e) && !e)
            {
                Entry file{ sName, false };
                file.size = (int64_t)entry.file_size(e);
                if (e)
                    file.size = -1;
                pJob->files.push_back(std::move(file));
            }
        }

        if (!pJob->bCancel)
        {
            auto byName = [](const Entry& a, const Entry& b)
            {
                return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(),
                    [](wchar_t x, wchar_t y) { return std::towlower(x) < std::towlower(y); });
            };
            std::sort(pJob->folders.begin(), pJob->folders.end(), byName);
            std::sort(pJob->files.begin(), pJob->files.end(), byName);
        }

        {
            std::lock_guard<std::mutex> lock(pJob->mutex);
            pJob->bDone = true;
        }
        pJob->doneCV.notify_all();
    }

    void FolderList::OpenFolder(const fs::path& path)
    {
        if (mpScan)
            mpScan->bCancel = true;     // left before it was listed

        mPath = path;
        mEntries.clear();
        msError.clear();
        mSelection = -1;
        mTopVisibleRow = 0;
        mHoverRow = -1;

        auto pJob = std::make_shared<ScanJob>();
        pJob->path = path;
        pJob->bFiles = mbFilesSelectable;
        mpScan = pJob;
        mnScanShown = 0;
        mScanShownTime = std::chrono::steady_clock::now();
        std::thread(ListFolder, pJob).detach();

        // most folders are listed by then, and show straight away as if read here
        std::unique_lock<std::mutex> lock(pJob->mutex);
        if (pJob->doneCV.wait_for(lock, std::chrono::milliseconds(150), [&] { return pJob->bDone.load(); }))
        {
            lock.unlock();
            ApplyScan();
        }
        gConsole.Invalidate();
    }

    void FolderList::ApplyScan()
    {
        std::shared_ptr<ScanJob> pJob = std::move(mpScan);
        msError = pJob->sError;

        mEntries.clear();
        mEntries.reserve(1 + pJob->folders.size() + pJob->files.size());
        if (mPath != mPath.root_path())
        {
            Entry parent;
            parent.name = L"..";
            parent.bFolder = true;
            parent.bParent = true;
            mEntries.push_back(parent);
        }
        mEntries.insert(mEntries.end(), std::make_move_iterator(pJob->folders.begin()), std::make_move_iterator(pJob->folders.end()));
        mEntries.insert(mEntries.end(), std::make_move_iterator(pJob->files.begin()), std::make_move_iterator(pJob->files.end()));

        mTopVisibleRow = 0;
        mHoverRow = -1;
        gConsole.Invalidate();
    }

    void FolderList::UpdateScan()
    {
        if (!mpScan)
            return;

        if (mpScan->bDone)
        {
            ApplyScan();
            SelectFromEntry(ParseEntry());     // whatever's been typed meanwhile
            return;
        }

        // the count goes up a few times a second, not every pass
        auto now = std::chrono::steady_clock::now();
        if (mpScan->nSeen != mnScanShown && now - mScanShownTime > std::chrono::milliseconds(100))
        {
            mScanShownTime = now;
            gConsole.Invalidate();
        }
    }

    void FolderList::ShowFolder(const fs::path& path, const wstring& sSelectName)
    {
        SetEntryText(WithSeparator(NativePath(path)) + sSelectName);
        OnEntryChanged();
    }

    void FolderList::GoUp()
    {
        if (mPath != mPath.root_path())
            ShowFolder(TrimFolderPath(mPath.parent_path()), mPath.filename().wstring());
    }

    FolderList::Target FolderList::ParseEntry()
    {
        Target target;

        // quotes around a pasted path aren't part of it
        wstring sText = mEntry.GetText();
        sText.erase(std::remove(sText.begin(), sText.end(), L'"'), sText.end());

        size_t split = 0;
        for (size_t i = 0; i < sText.length(); i++)
        {
            if (IsSeparator(sText[i]))
                split = i + 1;
        }
#ifdef _WIN64
        if (split == 0 && sText.length() >= 2 && sText[1] == L':')
            split = 2;      // "D:" is that drive
#endif
        target.sFolderText = sText.substr(0, split);
        target.sName = sText.substr(split);

        std::error_code ec;
        wstring sFolder = ExpandEnvVars(target.sFolderText);
#ifdef _WIN64
        if (sFolder.length() == 2 && sFolder[1] == L':')
            sFolder += kPathSeparator;  // its root rather than wherever that drive's current folder is
#endif
        fs::path folder = sFolder.empty() ? fs::current_path(ec) : fs::path(sFolder);
        if (folder.is_relative())
            folder = fs::absolute(folder, ec);
        folder = TrimFolderPath(folder);

        target.full = TrimFolderPath(folder / ExpandEnvVars(target.sName));
        target.bFolderExists = fs::is_directory(folder, ec);
        if (!target.bFolderExists)
            folder = TrimFolderPath(FindClosestParentPath(folder.wstring()));
        target.folder = folder;

        if (target.bFolderExists)
        {
            target.bIsFolder = fs::is_directory(target.full, ec);
            target.bIsFile = !target.bIsFolder && fs::is_regular_file(target.full, ec);
        }
        return target;
    }

    // ".." only for someone typing it, so "." finds the dot files
    bool FolderList::Matches(const Entry& entry, const wstring& sPrefix) const
    {
        if (entry.bParent)
            return sPrefix == L"..";
        return entry.name.length() >= sPrefix.length() && SH::Compare(entry.name.substr(0, sPrefix.length()), sPrefix, false);
    }

    void FolderList::SetEntryText(const wstring& sText)
    {
        mEntry.SetText(L"");    // scrolls back to the start, so a shorter path isn't left scrolled off
        mEntry.SetText(sText);
        mEntry.ClearSelection();
        gConsole.Invalidate();
    }

    void FolderList::OnEntryChanged()
    {
        mbCycling = false;

        Target target = ParseEntry();
        if (target.folder != mPath)
            OpenFolder(target.folder);

        SelectFromEntry(target);
    }

    // the name typed exactly, else the first starting with it; nothing for no name, or a folder that isn't there
    void FolderList::SelectFromEntry(const Target& target)
    {
        msMatch = target.bFolderExists ? target.sName : wstring();
        mSelection = -1;
        if (!msMatch.empty())
        {
            for (size_t i = 0; i < mEntries.size() && mSelection < 0; i++)
            {
                if (SH::Compare(mEntries[i].name, msMatch, false))
                    mSelection = (int64_t)i;
            }
            for (size_t i = 0; i < mEntries.size() && mSelection < 0; i++)
            {
                if (Matches(mEntries[i], msMatch))
                    mSelection = (int64_t)i;
            }
        }

        EnsureSelectionVisible();
        gConsole.Invalidate();
    }

    void FolderList::SelectionToEntry()
    {
        if (mSelection < 0 || mSelection >= (int64_t)mEntries.size())
            return;

        // on the folder as typed, unless that isn't there and the list is showing the nearest one that is
        Target target = ParseEntry();
        wstring sFolder = target.bFolderExists ? WithSeparator(target.sFolderText) : WithSeparator(NativePath(mPath));
        SetEntryText(sFolder + mEntries[(size_t)mSelection].name);
        msMatch.clear();
        mbCycling = false;
    }

    void FolderList::Complete(bool bBackwards)
    {
        Target target = ParseEntry();
        if (!target.bFolderExists)
            return;

        if (!mbCycling)
            msMatch = target.sName;

        std::vector<int64_t> matches;
        for (size_t i = 0; i < mEntries.size(); i++)
        {
            if (Matches(mEntries[i], msMatch))
                matches.push_back((int64_t)i);
        }
        if (matches.empty())
            return;

        // the first TAB takes the entry the typing selected, unless it's already typed in full
        int64_t count = (int64_t)matches.size();
        auto found = std::find(matches.begin(), matches.end(), mSelection);
        int64_t pick = bBackwards ? count - 1 : 0;
        if (found != matches.end())
        {
            pick = found - matches.begin();
            if (mbCycling || SH::Compare(mEntries[(size_t)mSelection].name, target.sName, false))
                pick = (pick + (bBackwards ? count - 1 : 1)) % count;
        }

        // only ever fills in the name, even when there's one match; ENTER is what opens a folder
        mSelection = matches[(size_t)pick];
        const Entry& entry = mEntries[(size_t)mSelection];
        wstring sText = WithSeparator(target.sFolderText) + entry.name;
        if (target.sFolderText.empty())
            sText = entry.name;     // still relative to the current folder

        SetEntryText(sText);
        EnsureSelectionVisible();
        mbCycling = true;
    }

    // A folder named in the path opens; the folder being shown (the path ends in a separator) is
    // chosen. So choosing a folder is ENTER twice, or CTRL+ENTER once, and a file is ENTER once.
    FolderList::EnterPlan FolderList::PlanEnter(bool bChooseNow)
    {
        EnterPlan plan;
        Target target = ParseEntry();
        if (!target.bFolderExists)
        {
            plan.sWhyNot = L"No folder " + NativePath(target.full.parent_path());
            return plan;
        }

        auto folderPlan = [&](const fs::path& path, bool bShown)
        {
            plan.path = path;
            plan.bFolder = true;
            if (mbFoldersSelectable && (bShown || bChooseNow))
                plan.action = EnterPlan::kChoose;
            else if (!bShown)
                plan.action = EnterPlan::kOpen;
            else
                plan.sWhyNot = L"Type or pick a file";
        };

        if (target.sName == L"..")
        {
            plan.action = EnterPlan::kUp;
            plan.path = TrimFolderPath(mPath.parent_path());
        }
        else if (target.bIsFolder)
        {
            folderPlan(target.full, target.sName.empty() || target.sName == L".");
        }
        else if (target.bIsFile)
        {
            plan.path = target.full;
            if (mbFilesSelectable)
                plan.action = EnterPlan::kChoose;
            else
                plan.sWhyNot = L"Only a folder can be chosen";
        }
        else if (mbNewSelectable)
        {
            plan.action = EnterPlan::kChoose;
            plan.path = target.full;
            plan.bNew = true;
        }
        else if (mSelection < 0 || mSelection >= (int64_t)mEntries.size())
        {
            plan.sWhyNot = L"Nothing here starts with \"" + target.sName + L"\"";
        }
        else
        {
            // a name partly typed acts on the entry the typing selected
            const Entry& entry = mEntries[(size_t)mSelection];
            if (entry.bParent)
            {
                plan.action = EnterPlan::kUp;
                plan.path = TrimFolderPath(mPath.parent_path());
            }
            else if (entry.bFolder)
            {
                folderPlan(mPath / entry.name, false);
            }
            else
            {
                plan.action = EnterPlan::kChoose;
                plan.path = mPath / entry.name;
            }
        }
        return plan;
    }

    void FolderList::Enter(bool bChooseNow)
    {
        EnterPlan plan = PlanEnter(bChooseNow);
        switch (plan.action)
        {
        case EnterPlan::kUp:        GoUp();                                         break;
        case EnterPlan::kOpen:      ShowFolder(plan.path);                          break;
        case EnterPlan::kChoose:    Choose(NativePath(plan.path), plan.bFolder);    break;
        case EnterPlan::kNone:                                                      break;
        }
    }

    void FolderList::Activate()
    {
        if (mSelection < 0 || mSelection >= (int64_t)mEntries.size())
            return;

        const Entry& entry = mEntries[(size_t)mSelection];
        if (entry.bParent)
            GoUp();
        else if (entry.bFolder)
            ShowFolder(mPath / entry.name);
        else
            Choose(NativePath(mPath / entry.name), false);
    }

    void FolderList::Choose(const wstring& _sPath, bool bFolder)
    {
        wstring sPath = bFolder ? WithSeparator(_sPath) : _sPath;

        if (mOnChoose)
        {
            auto onChoose = std::move(mOnChoose);
            Close();
            onChoose(sPath);
            return;
        }

        rawCommandBuf.AddUndoEntry();
        rawCommandBuf.HandlePaste(CLI_Parser::EncloseWhitespaces(sPath));
        Close();
        if (pCLE)
            pCLE->DismissList();
    }

    void FolderList::Close()
    {
        if (mpScan)
        {
            mpScan->bCancel = true;
            mpScan.reset();
        }
        mOnChoose = nullptr;
        mEntries.clear();
        msMatch.clear();
        mbCycling = false;
        scrollBar->mbVisible = false;
        SetVisible(false);
        gConsole.Invalidate();
    }

    void FolderList::Paste(const wstring& sText)
    {
        mEntry.AddUndoEntry();
        mEntry.HandlePaste(sText);
        OnEntryChanged();
    }

    void FolderList::MoveSelection(int64_t delta)
    {
        if (mEntries.empty())
            return;

        // from nothing selected, DOWN starts at the top
        int64_t from = mSelection >= 0 ? mSelection : (delta > 0 ? -1 : 0);
        mSelection = std::clamp<int64_t>(from + delta, 0, (int64_t)mEntries.size() - 1);
        EnsureSelectionVisible();
        SelectionToEntry();
        gConsole.Invalidate();
    }

    void FolderList::EnsureSelectionVisible()
    {
        int64_t rows = FolderRows();
        if (rows <= 0 || mSelection < 0)
            return;

        if (mSelection < mTopVisibleRow)
            SetTopLineVisible(mSelection);
        else if (mSelection >= mTopVisibleRow + rows)
            SetTopLineVisible(mSelection - rows + 1);
    }

    void FolderList::SetTopLineVisible(int64_t _topLine)
    {
        int64_t maxTop = std::max<int64_t>(0, (int64_t)mEntries.size() - FolderRows());
        WinBase::SetTopLineVisible(std::clamp<int64_t>(_topLine, 0, maxTop));
    }

    void FolderList::ClearHover()
    {
        if (mHoverRow >= 0)
        {
            mHoverRow = -1;
            gConsole.Invalidate();
        }
    }

    int64_t FolderList::CurrentPlace() const
    {
        // the longest place the folder is under, so home wins over / on linux
        int64_t found = -1;
        size_t foundLength = 0;
        wstring sPath = mPath.wstring();
        for (size_t i = 0; i < mPlaces.size(); i++)
        {
            wstring sPlace = TrimFolderPath(mPlaces[i].path).wstring();
            bool bUnder = sPath.length() >= sPlace.length() && SH::Compare(sPath.substr(0, sPlace.length()), sPlace, false);
            if (bUnder && sPlace.length() >= foundLength)
            {
                found = (int64_t)i;
                foundLength = sPlace.length();
            }
        }
        return found;
    }

    int64_t FolderList::DrivePaneWidth() const
    {
        int64_t width = 6;  // "Drives"
        for (const auto& place : mPlaces)
            width = std::max<int64_t>(width, (int64_t)place.label.length());
        return std::min<int64_t>(width, 16) + 3;   // a space either side and the separator
    }

    int64_t FolderList::FolderRows() const
    {
        return mArea.h() - 4;   // inside the frame, less the row saying what ENTER does and the path
    }

    // above the command line, which starts four rows from the bottom
    int64_t FolderList::BottomEdge()
    {
        return std::max<int64_t>(gConsole.Height() - 4, 1);
    }

    void FolderList::Layout()
    {
        int64_t conW = gConsole.Width();
        int64_t bottom = BottomEdge();

        int64_t width = std::min<int64_t>(std::clamp<int64_t>(conW * 3 / 4, 72, 120), conW);
        int64_t height = std::min<int64_t>(24, bottom);

        int64_t left = std::clamp<int64_t>(mAnchorL, 0, std::max<int64_t>(0, conW - width));
        SetArea(Rect(left, bottom - height, left + width, bottom));

        // the path takes the bottom row inside the frame, after its label
        int64_t entryL = mArea.l + 2 + (int64_t)msLabel.length() + 2;
        int64_t entryY = mArea.b - 2;
        mEntry.SetArea(Rect(std::min<int64_t>(entryL, mArea.r - 3), entryY, mArea.r - 2, entryY + 1));
    }

    wstring FolderList::PreviewText()
    {
        EnterPlan plan = PlanEnter(false);
        wstring sPath = plan.bFolder ? WithSeparator(NativePath(plan.path)) : NativePath(plan.path);
        switch (plan.action)
        {
        case EnterPlan::kUp:
            return L"ENTER goes up to " + NativePath(plan.path);
        case EnterPlan::kOpen:
            return L"ENTER opens " + sPath + (mbFoldersSelectable ? L"   CTRL+ENTER chooses it" : L"");
        case EnterPlan::kChoose:
            return L"ENTER chooses " + sPath + (plan.bNew ? L" (new)" : L"");
        case EnterPlan::kNone:
            break;
        }
        return plan.sWhyNot;
    }

    void FolderList::UpdateCaptions()
    {
        int64_t w = mArea.w();
        positionCaption[Position::LT] = L" " + FitPathText(NativePath(mPath), w - 16) + L" ";

        if (mEntries.empty())
            positionCaption[Position::RT] = L"";
        else if (mSelection < 0)
            positionCaption[Position::RT] = L"(" + to_wstring(mEntries.size()) + L")";
        else
            positionCaption[Position::RT] = L"(" + to_wstring(mSelection + 1) + L"/" + to_wstring(mEntries.size()) + L")";

        SetCaptionButtons(Position::LB,
            {
                { L"[TAB-Complete]",    VK_TAB,     0 },
                { L"[CTRL+BKSP-Up]",    0,          0 },     // no single key to dispatch, so label only
                { PlanEnter(false).action == EnterPlan::kOpen ? L"[ENTER-Open]" : L"[ENTER-Choose]", VK_RETURN, 0 },
                { L"[ESC-Cancel]",      VK_ESCAPE,  0 },
            });
    }

    bool FolderList::HitTest(Point local, bool& bPlace, int64_t& index) const
    {
        int64_t paneW = DrivePaneWidth();
        if (local.y < 1 || local.y >= 1 + FolderRows() || local.x < 1 || local.x >= mArea.w() - 1)
            return false;

        if (local.x < paneW)
        {
            bPlace = true;
            index = local.y - 2;    // below the "Drives" heading
            return index >= 0 && index < (int64_t)mPlaces.size();
        }

        bPlace = false;
        index = local.y - 1 + mTopVisibleRow;
        return index < (int64_t)mEntries.size();
    }

    void FolderList::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        Layout();
        UpdateCaptions();
        WinBase::BasePaint();

        int64_t w = mArea.w();
        int64_t rows = FolderRows();
        int64_t paneW = DrivePaneWidth();
        int64_t listL = paneW + 1;
        int64_t listR = w - 1;
        Rect clip(1, 1, w - 1, 1 + rows);

        ZAttrib selected(kAttribListBoxSelectedEntry);
        ZAttrib hover(mClearAttrib);
        hover.AdjustBrightness(1.0f, 2.0f);

        auto shadeRow = [&](int64_t l, int64_t r, int64_t y, const ZAttrib& attrib, bool bBGOnly)
        {
            for (int64_t x = l; x < r; x++)
            {
                size_t offset = (size_t)(y * w + x);
                if (bBGOnly)
                    mBuffer[offset].attrib.SetBG(attrib.BG());
                else
                    mBuffer[offset].attrib = attrib;
            }
        };

        // drives
#ifdef _WIN64
        DrawClippedText(Rect(2, 1, paneW - 1, 2), L"Drives", ANSI_SUBTLE, false, &clip);
#else
        DrawClippedText(Rect(2, 1, paneW - 1, 2), L"Places", ANSI_SUBTLE, false, &clip);
#endif
        int64_t current = CurrentPlace();
        for (size_t i = 0; i < mPlaces.size(); i++)
        {
            int64_t y = 2 + (int64_t)i;
            if (y >= 1 + rows)
                break;

            ZAttrib attrib = ((int64_t)i == current) ? ZAttrib(ANSI_PARAM) : ZAttrib(ANSI_DEFAULT);
            DrawClippedText(Rect(2, y, paneW - 1, y + 1), FitText(mPlaces[i].label, paneW - 3), attrib, false, &clip);

            if (mbHoverPlace && mHoverRow == (int64_t)i)
                shadeRow(1, paneW - 1, y, hover, true);
        }

        for (int64_t y = 1; y < 1 + rows; y++)
            DrawCharClipped(L'│', paneW - 1, y, ANSI_SUBTLE);

        // the folder
        const int64_t kSizeW = 10;
        if (mpScan)
        {
            mnScanShown = mpScan->nSeen;
            wstring sScanning = L"Scanning...";
            if (mnScanShown > 0)
                sScanning += L" " + to_wstring(mnScanShown);
            DrawClippedText(Rect(listL + 1, 1, listR, 2), sScanning, ANSI_SUBTLE, false, &clip);
        }
        else if (!msError.empty() || mEntries.empty() || (mEntries.size() == 1 && mEntries[0].bParent))
        {
            int64_t y = mEntries.empty() ? 1 : 2;
            DrawClippedText(Rect(listL + 1, y, listR, y + 1), msError.empty() ? wstring(L"(empty)") : msError, msError.empty() ? ANSI_SUBTLE : ANSI_ERROR, false, &clip);
        }

        for (int64_t row = 0; row < rows; row++)
        {
            int64_t index = mTopVisibleRow + row;
            if (index >= (int64_t)mEntries.size())
                break;

            const Entry& entry = mEntries[(size_t)index];
            int64_t y = 1 + row;

            wstring sName = entry.name;
            ZAttrib attrib(ANSI_DEFAULT);
            ZAttrib sizeAttrib(ANSI_SUBTLE);
            if (entry.bParent)
                attrib = ANSI_SUBTLE;
            else if (entry.bFolder)
            {
                sName += kPathSeparator;
                attrib = ANSI_SUBSECTION;
            }

            // dimmed when it doesn't start with the name being typed
            if (!msMatch.empty() && !Matches(entry, msMatch))
            {
                attrib.AdjustBrightness(0.45f, 1.0f);
                sizeAttrib.AdjustBrightness(0.45f, 1.0f);
            }

            int64_t nameW = listR - listL - 2 - (entry.size >= 0 ? kSizeW + 1 : 0);
            DrawClippedText(Rect(listL + 1, y, listR, y + 1), FitText(sName, nameW), attrib, false, &clip);

            if (entry.size >= 0)
            {
                wstring sSize = SH::FormatFriendlyBytesW(entry.size);
                DrawClippedText(Rect(listR - 1 - (int64_t)sSize.length(), y, listR, y + 1), sSize, sizeAttrib, false, &clip);
            }

            if (index == mSelection)
                shadeRow(listL, listR, y, selected, false);
            else if (!mbHoverPlace && mHoverRow == index)
                shadeRow(listL, listR, y, hover, true);
        }

        // what ENTER does, on its own shaded row
        int64_t previewY = 1 + rows;
        ZAttrib previewBG(mClearAttrib);
        previewBG.AdjustBrightness(1.0f, 0.5f);
        shadeRow(1, w - 1, previewY, previewBG, true);
        DrawClippedText(Rect(2, previewY, w - 2, previewY + 1), FitPathText(PreviewText(), w - 4), ANSI_PARAM, false);

        // the path's row, the edit itself drawn over it below
        int64_t entryY = previewY + 1;
        shadeRow(1, w - 1, entryY, mEntry.mClearAttrib, true);
        DrawClippedText(Rect(2, entryY, w - 2, entryY + 1), msLabel.ends_with(L':') ? msLabel : msLabel + L":", ANSI_SUBTLE, false);

        bool bScroll = (int64_t)mEntries.size() > rows;
        scrollBar->mbVisible = bScroll;
        if (bScroll)
            scrollBar->Update(Rect(w - 1, 1, w, 1 + rows), 0, (int64_t)mEntries.size() - rows, mTopVisibleRow);

        WinBase::RenderToBackBuf(backBuf);
        mEntry.Paint(backBuf);
    }

    bool FolderList::OnKey(int keycode, wchar_t c)
    {
        gConsole.Invalidate();
        int64_t page = std::max<int64_t>(1, FolderRows() - 1);
        bool bShift = GetKeyState(VK_SHIFT) & 0x8000;
        bool bCtrl = GetKeyState(VK_CONTROL) & 0x8000;

        switch (keycode)
        {
        case VK_UP:     MoveSelection(-1);      return true;
        case VK_DOWN:   MoveSelection(1);       return true;
        case VK_PRIOR:  MoveSelection(-page);   return true;
        case VK_NEXT:   MoveSelection(page);    return true;
        case VK_TAB:    Complete(bShift);       return true;
        case VK_RETURN: Enter(bCtrl);           return true;
        case VK_ESCAPE:
            mbCanceled = true;
            Close();
            return true;
        case VK_BACK:
            if (bCtrl)
            {
                // off with the name being typed, or with no name, the last folder; never past the root
                wstring sText = mEntry.GetText();
                size_t rootLen = fs::path(sText).root_path().wstring().length();
                size_t end = sText.length();
                if (end > 0 && IsSeparator(sText[end - 1]))
                    end--;
                while (end > 0 && !IsSeparator(sText[end - 1]))
                    end--;
                if (end >= rootLen && end < sText.length())
                {
                    mEntry.AddUndoEntry();
                    SetEntryText(sText.substr(0, end));
                    OnEntryChanged();
                }
                return true;
            }
            break;
        }

        // the rest edit the path, which the list then follows
        wstring sBefore = mEntry.GetText();
        bool bHandled = mEntry.OnKey(keycode, c);
        if (mEntry.GetText() != sBefore)
            OnEntryChanged();
        return bHandled;
    }

    bool FolderList::OnMouse(MOUSE_EVENT_RECORD event)
    {
        Point local(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t);

        if (mEntry.IsOver(event.dwMousePosition.X, event.dwMousePosition.Y))
        {
            // a right click pastes into it, or copies what's selected there
            wstring sBefore = mEntry.GetText();
            bool bHandled = mEntry.OnMouse(event);
            if (mEntry.GetText() != sBefore)
                OnEntryChanged();
            gConsole.Invalidate();
            return bHandled;
        }

        bool bPlace = false;
        int64_t index = -1;
        bool bHit = HitTest(local, bPlace, index);

        if (event.dwEventFlags == MOUSE_MOVED)
        {
            int64_t hover = bHit ? index : -1;
            if (hover != mHoverRow || bPlace != mbHoverPlace)
            {
                mHoverRow = hover;
                mbHoverPlace = bPlace;
                gConsole.Invalidate();
            }
            return true;
        }

        if (event.dwEventFlags == MOUSE_WHEELED)
        {
            int16_t wheelDelta = (int16_t)HIWORD(event.dwButtonState);
            SetTopLineVisible(mTopVisibleRow + (wheelDelta < 0 ? 3 : -3));
            return true;
        }

        if (bHit && event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED)
        {
            gConsole.Invalidate();
            if (bPlace)
            {
                // a drive opens on a single click, it being the only thing to do with one
                ShowFolder(TrimFolderPath(mPlaces[(size_t)index].path));
                return true;
            }

            mSelection = index;
            SelectionToEntry();
            if (event.dwEventFlags == DOUBLE_CLICK)
                Activate();     // a folder opens; a file is chosen
            return true;
        }

        // the scrollbar and the buttons along the bottom
        return WinBase::OnMouse(event);
    }


    void WinAnsiColor::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        WinBase::BasePaint();

        Rect r;
        GetInnerArea(r);

        DrawClippedAnsiText(r, mText, true, &r);

        WinBase::RenderToBackBuf(backBuf);
    }


    void KeyBarWin::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        WinBase::BasePaint();

        Rect clip(0, 0, mArea.w(), mArea.h());
        int64_t chipsL = std::max<int64_t>(0, mArea.w() - ChipsWidth(mChips) - 1);

        Rect leftClip(1, 0, std::max<int64_t>(1, chipsL - 1), 1);
        DrawClippedAnsiText(leftClip, msLeft, false, &leftClip);
        DrawChips(*this, chipsL, 0, mChips, clip);

        WinBase::RenderToBackBuf(backBuf);
    }

    bool KeyBarWin::OnMouse(MOUSE_EVENT_RECORD event)
    {
        if (event.dwEventFlags == 0 && event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED && pCLE)
        {
            int keycode = ChipKeyAt(mChips, Point(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t));
#ifdef ENABLE_COMMAND_HISTORY
            if (keycode == VK_UP)       // the picker, whichever row of the line the cursor is on
            {
                ShowHistoryPicker();
                return true;
            }
#endif
            if (keycode)
                return pCLE->OnKey(keycode, 0);
        }
        return true;
    }

    void TooltipWin::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        WinBase::BasePaint();

        int64_t w = mArea.w();
        int64_t h = mArea.h();
        Rect clip(0, 0, w, h);
        Rect inner(2, 1, w - 2, h - 1);

        // a note has a dotted outline, a list with the keyboard a solid one
        if (mbNote)
        {
            PaintNote(backBuf);
            return;
        }

        // a thin frame, the bottom edge carrying the arrow down at the token
        ZAttrib edge(FGOnly(ZAttrib(ANSI_BORDER)));
        for (int64_t x = 1; x < w - 1; x++)
        {
            DrawCharClipped(L'─', x, 0, edge, &clip);
            DrawCharClipped(L'─', x, h - 1, edge, &clip);
        }
        for (int64_t y = 1; y < h - 1; y++)
        {
            DrawCharClipped(L'│', 0, y, edge, &clip);
            DrawCharClipped(L'│', w - 1, y, edge, &clip);
        }
        DrawCharClipped(L'┌', 0, 0, edge, &clip);
        DrawCharClipped(L'┐', w - 1, 0, edge, &clip);
        DrawCharClipped(L'└', 0, h - 1, edge, &clip);
        DrawCharClipped(L'┘', w - 1, h - 1, edge, &clip);
        DrawCharClipped(L'▼', mArrowX, h - 1, FGOnly(ZAttrib(ANSI_PARAM)), &clip);

        // what TAB does, on the bottom edge clear of the arrow
        int64_t hintL = w - 2 - (int64_t)msHint.length();
        if (!msHint.empty() && hintL > mArrowX + 1)
            DrawClippedText(Rect(hintL - 1, h - 1, w - 1, h), L" " + msHint + L" ", FGOnly(ZAttrib(ANSI_SUBTLE)), false, &clip);

        if (!msCaption.empty() && (int64_t)msCaption.length() + 4 <= w)
            DrawClippedText(Rect((w - (int64_t)msCaption.length()) / 2, 0, w - 1, 1), msCaption, FGOnly(kAttribListBoxBorder), false, &clip);

        int64_t y = 1;
        if (!msTitle.empty())
        {
            DrawClippedAnsiText(Rect(inner.l, y, inner.r, y + 1), msTitle, false, &inner);
            y++;
        }
        for (const auto& line : mLines)
        {
            DrawClippedText(Rect(inner.l, y, inner.r, y + 1), line.first, line.second, false, &inner);
            y++;
        }

        // the candidates, names lined up, their descriptions cut to fit
        mEntriesTop = y;
        int64_t nameW = 0;
        for (const auto& entry : mEntries)
            nameW = std::max<int64_t>(nameW, (int64_t)entry.sName.length());

        ZAttrib nameAttrib(FGOnly(ZAttrib(ANSI_PARAM)));
        ZAttrib descAttrib(FGOnly(ZAttrib(ANSI_SUBTLE)));
        ZAttrib currentAttrib(ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG);
        for (const auto& entry : mEntries)
        {
            bool bCurrent = entry.candidate >= 0 && entry.candidate == mCurrent;
            if (bCurrent)
                Fill(Rect(1, y, w - 1, y + 1), currentAttrib);

            DrawClippedText(Rect(inner.l, y, inner.r, y + 1), entry.sName, bCurrent ? FGOnly(currentAttrib) : (entry.candidate >= 0 ? nameAttrib : descAttrib), false, &inner);
            if (!entry.sDesc.empty())
            {
                int64_t descL = inner.l + nameW + 2;
                wstring sDesc = entry.sDesc.substr(0, (size_t)std::max<int64_t>(0, inner.r - descL));
                if (sDesc.length() < entry.sDesc.length() && !sDesc.empty())
                    sDesc.back() = L'…';
                DrawClippedText(Rect(descL, y, inner.r, y + 1), sDesc, bCurrent ? FGOnly(currentAttrib) : descAttrib, false, &inner);
            }
            y++;
        }

        WinBase::RenderToBackBuf(backBuf);
    }

    // dotted, with a curly brace in the row below it over the whole parameter it's about
    void TooltipWin::PaintNote(tConsoleBuffer& backBuf)
    {
        int64_t w = mArea.w();
        int64_t h = mArea.h();
        Rect clip(0, 0, w, h);
        ZAttrib edge(FGOnly(mState));
        for (int64_t x = 1; x < w - 1; x++)
        {
            DrawCharClipped(L'┄', x, 0, edge, &clip);
            DrawCharClipped(L'┄', x, h - 1, edge, &clip);
        }
        for (int64_t y = 1; y < h - 1; y++)
        {
            DrawCharClipped(L'┆', 0, y, edge, &clip);
            DrawCharClipped(L'┆', w - 1, y, edge, &clip);
        }
        DrawCharClipped(L'╭', 0, 0, edge, &clip);
        DrawCharClipped(L'╮', w - 1, 0, edge, &clip);
        DrawCharClipped(L'╰', 0, h - 1, edge, &clip);
        DrawCharClipped(L'╯', w - 1, h - 1, edge, &clip);

        // joined to the brace's point, with a solid tee since there's no dotted one
        int64_t point = (mBraceL + mBraceR - 1) / 2;
        int64_t tee = point - mArea.l;
        DrawCharClipped(tee == 0 ? L'├' : (tee == w - 1 ? L'┤' : L'┬'), tee, h - 1, edge, &clip);

        Rect inner(2, 1, w - 2, h - 1);
        int64_t row = 1;
        if (!msTitle.empty())
        {
            DrawClippedAnsiText(Rect(inner.l, row, inner.r, row + 1), msTitle, false, &inner);
            row++;
        }
        for (const auto& line : mLines)
        {
            DrawClippedText(Rect(inner.l, row, inner.r, row + 1), line.first, line.second, false, &inner);
            row++;
        }
        WinBase::RenderToBackBuf(backBuf);

        // the brace goes straight onto the screen, keeping what's behind it: ╭───┴───╮
        int64_t conW = gConsole.Width();
        for (int64_t x = mBraceL; x < mBraceR; x++)
        {
            size_t cell = (size_t)(mArea.b * conW + x);
            if (x < 0 || x >= conW || cell >= backBuf.size())
                continue;

            wchar_t c = L'─';
            if (mBraceR - mBraceL == 1)
                c = L'│';
            else if (x == mBraceL)
                c = x == point ? L'├' : L'╭';      // two wide, so its point is its left end
            else if (x == mBraceR - 1)
                c = L'╮';
            else if (x == point)
                c = L'┴';

            backBuf[cell].c = c;
            backBuf[cell].attrib.SetFG(0xFF, mState.r, mState.g, mState.b);
        }
    }

    bool TooltipWin::OnMouse(MOUSE_EVENT_RECORD event)
    {
        if (event.dwEventFlags == 0 && event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED && pCLE)
        {
            int64_t row = event.dwMousePosition.Y - mArea.t - mEntriesTop;
            if (row >= 0 && row < (int64_t)mEntries.size() && mEntries[(size_t)row].candidate >= 0)
                pCLE->ClickCandidate(mEntries[(size_t)row].candidate);
        }
        return true;
    }


void ParamListWin::Paint(tConsoleBuffer& backBuf)
{
    if (!pCLP || !pCLE)
        return;

    Rect drawArea;
    GetInnerArea(drawArea);

    const int kColName = 0;
    const int kColEntry = 1;

    tWStringArray strings(2);
    tAttribArray attribs(2);

    // what a row shows: the line's value checked against the parameter, or the default dimmed
    auto describe = [&](const FormRow& formRow)
    {
        attribs[kColName] = FGOnly(ZAttrib(ANSI_DEFAULT));
        attribs[kColEntry] = FGOnly(ZAttrib(ANSI_DEFAULT));

        if (formRow.kind == FormRow::kCommand)
        {
            wstring sMode = CLP::GetMode();
            strings[kColName] = L"COMMAND";
            if (sMode.empty())
            {
                strings[kColEntry] = L"<choose>";
                attribs[kColEntry] = ANSI_WARNING;
            }
            else
            {
                strings[kColEntry] = sMode;
                attribs[kColEntry] = pCLP->IsRegisteredMode(sMode) ? ANSI_GOOD : ANSI_ERROR;
            }
            return;
        }

        if (formRow.kind == FormRow::kUnknown)
        {
            const EnteredParam& entered = enteredParams[(size_t)formRow.entered];
            strings[kColName] = L"";
            strings[kColEntry] = ExpandEnvVars(entered.msRawText);
            attribs[kColEntry] = ANSI_WARNING;
            if (entered.IsCLPSetting())
            {
                const CLPSettingInfo* pInfo = FindCLPSetting(entered.msKey);
                strings[kColName] = L"--" + (pInfo ? wstring(pInfo->name) : entered.msKey);
                strings[kColEntry] = entered.msValue.empty() ? L"on" : entered.msValue;    // a bare flag is on
                attribs[kColEntry] = ANSI_GOOD;
            }
            return;
        }

        ParamDesc* pDesc = formRow.pDesc;
        wstring sType;
        pDesc->GetNameAndType(strings[kColName], sType);

        if (formRow.entered >= 0)
        {
            const EnteredParam& entered = enteredParams[(size_t)formRow.entered];
            wstring sValue = ExpandedValue(entered);

            Response response = pDesc->DoesValueSatisfy(sValue);
            if (pDesc->mValueType == ParamDesc::kBool)
                sValue = SH::ToBool(sValue) ? L"true" : L"false";

            strings[kColEntry] = sValue;
            attribs[kColEntry] = (response.state == Response::kOK) ? ANSI_GOOD : ANSI_ERROR;
        }
        else if (pDesc->IsRequired())
        {
            strings[kColEntry] = L"<required>";
            attribs[kColEntry] = ANSI_ERROR;
        }
        else
        {
            // not on the line, so it runs with the default
            strings[kColEntry] = pDesc->DefaultText();
            attribs[kColName] = ANSI_SUBTLE;
            attribs[kColEntry] = ANSI_SUBTLE;
        }
    };

    // described once, since checking a path value goes to the filesystem
    std::vector<tWStringArray> rowStrings(formRows.size());
    std::vector<tAttribArray> rowAttribs(formRows.size());

    const int64_t kGutter = 3;      // room for the focus marker
    int64_t nameW = 8;
    for (size_t i = 0; i < formRows.size(); i++)
    {
        if (formRows[i].kind == FormRow::kSection)
            continue;

        describe(formRows[i]);
        rowStrings[i] = strings;
        rowAttribs[i] = attribs;
        nameW = std::max<int64_t>(nameW, (int64_t)strings[kColName].length());
    }

    // a long value such as a full path wraps at the right edge
    int64_t rowL = drawArea.l + kGutter;
    int64_t availW = std::max<int64_t>(2, drawArea.r - rowL - 2);     // the padding between the columns and a margin
    vector<int64_t> colWidths(2);
    colWidths[kColName] = std::min<int64_t>(nameW, std::max<int64_t>(1, availW / 2));
    colWidths[kColEntry] = std::max<int64_t>(1, availW - colWidths[kColName]);

    mValueColL = rowL + colWidths[kColName] + 1;
    mValueColW = std::min<int64_t>(colWidths[kColEntry], 60);      // what the field edit opens at

    // rows each form row takes, so the scroll limit is known before anything is drawn
    std::vector<int64_t> heights(formRows.size(), 1);
    for (size_t i = 0; i < formRows.size(); i++)
    {
        if (formRows[i].kind == FormRow::kSection)
            heights[i] = 2;     // with the blank row ahead of it
        else
            for (int col = 0; col < 2; col++)
                heights[i] = std::max<int64_t>(heights[i], GetTextOutputRows(rowStrings[i][(size_t)col], colWidths[(size_t)col]));
    }

    // from first through last, a section at the top of the view going without its blank row
    auto rowsThrough = [&](size_t first, size_t last)
    {
        int64_t total = 0;
        for (size_t i = first; i <= last && i < formRows.size(); i++)
            total += (i == first && formRows[i].kind == FormRow::kSection) ? 1 : heights[i];
        return total;
    };

    // scrolls no further than puts the last row at the bottom
    int64_t maxScroll = 0;
    while (maxScroll < (int64_t)formRows.size() - 1 && rowsThrough((size_t)maxScroll, formRows.size() - 1) > drawArea.h())
        maxScroll++;

    // focus moving to a row from the line brings it into view; under the mouse it's in view already
    if (focus.formRow >= 0 && focus.formRow != mLastFocusRow && !focus.bHover)
    {
        int64_t target = focus.formRow;
        if (target > 0 && formRows[(size_t)target - 1].kind == FormRow::kSection)
            target--;       // with its section's label
        if (target < mScrollRow)
            mScrollRow = target;
        while (mScrollRow < focus.formRow && rowsThrough((size_t)mScrollRow, (size_t)focus.formRow) > drawArea.h())
            mScrollRow++;
    }
    if (!focus.bHover)
        mLastFocusRow = focus.formRow;

    if (mScrollRow > maxScroll)
        mScrollRow = maxScroll;
    if (mScrollRow < 0)
        mScrollRow = 0;

    // with nothing entered yet, the commands to choose from fill the space below, scrolling when they don't fit
    wstring sCommands;
    Rect commandsClip(drawArea);
    int64_t commandsHeight = 0;
    int64_t commandsMaxScroll = 0;
    if (enteredParams.empty() && !availableModes.empty())
    {
        Table avail;
        avail.SetBorderStyle(L"", ANSI_BORDER);
        avail.tableStyle.color = Style::Panel_bg.color_w();
        avail.tableStyle.zebraRows = Style::eZebraRows::ENABLED;
        avail.tableTitle = Style::Title.color_w() + L" Available Commands ";
        pCLP->GetCommandsTable(avail, L"", true);

        avail.SetColStyle(2, 0, Style(Style::NO_WRAP));
        avail.SetMaxRenderWidth(drawArea.w());
        avail.SetRenderWidth(drawArea.w());
        sCommands = avail.ToStringW();

        commandsHeight = (int64_t)std::count(sCommands.begin(), sCommands.end(), L'\n');
        commandsClip.t = std::min<int64_t>(drawArea.b, drawArea.t + rowsThrough(0, formRows.size() - 1) + 1);     // below the command row
        commandsMaxScroll = std::max<int64_t>(0, commandsHeight - commandsClip.h());
    }

    if (mCommandsScroll > commandsMaxScroll)
        mCommandsScroll = commandsMaxScroll;
    if (mCommandsScroll < 0)
        mCommandsScroll = 0;

    WinBase::BasePaint();

    for (auto& formRow : formRows)
    {
        formRow.top = -1;
        formRow.bottom = -1;
    }

    // the focused row sits on the tooltip's color, the one under the mouse half way to it
    ZAttrib focusBand(mClearAttrib);
    focusBand.SetBG(FocusTint().BG());
    ZAttrib hoverBand(mClearAttrib);
    hoverBand.SetBG(BlendColor(mClearAttrib.BG(), focusBand.BG(), 0.5f));
    ZAttrib subtle(FGOnly(ZAttrib(ANSI_SUBTLE)));

    int64_t row = drawArea.t;
    bool bMoreBelow = false;
    for (size_t i = (size_t)mScrollRow; i < formRows.size(); i++)
    {
        FormRow& formRow = formRows[i];

        if (formRow.kind == FormRow::kSection)
        {
            if (row > drawArea.t)
                row++;      // a blank row ahead of each section but the first shown

            if (row >= drawArea.b)
            {
                bMoreBelow = true;
                break;
            }

            DrawClippedText(Rect(rowL, row, drawArea.r, row + 1), formRow.sSection, subtle, false, &drawArea);
            row++;
            continue;
        }

        if (row >= drawArea.b)
        {
            bMoreBelow = true;
            break;
        }

        int64_t rows = heights[i];
        bool bFocus = (int64_t)i == focus.formRow;
        bool bHover = (int64_t)i == mHoverRow;
        if (bFocus || bHover)
            Fill(Rect(drawArea.l, row, drawArea.r, std::min<int64_t>(row + rows, drawArea.b)), bFocus ? focusBand : hoverBand);
        if (bFocus)
            DrawCharClipped(L'►', drawArea.l + 1, row, FocusAccent(), &drawArea);

        strings = rowStrings[i];
        attribs = rowAttribs[i];
        DrawFixedColumnStrings(rowL, row, strings, colWidths, 1, attribs, &drawArea);
        formRow.top = row;
        formRow.bottom = row + rows;
        row += rows;
    }
    if (row > drawArea.b)
        bMoreBelow = true;

    if (!sCommands.empty())
    {
        // bottom aligned while it fits; otherwise from the top of the space, scrolled
        Rect commandsRect(commandsClip);
        commandsRect.t = std::max<int64_t>(commandsClip.t, commandsClip.b - commandsHeight) - mCommandsScroll;
        DrawClippedAnsiText(commandsRect, sCommands, true, &commandsClip);

        if (mCommandsScroll > 0)
            DrawCharClipped(L'▲', drawArea.r - 2, commandsClip.t, subtle, &drawArea);
        if (mCommandsScroll < commandsMaxScroll)
            DrawCharClipped(L'▼', drawArea.r - 2, drawArea.b - 1, subtle, &drawArea);
    }

    // more above or below, for the wheel
    if (mScrollRow > 0)
        DrawCharClipped(L'▲', drawArea.r - 2, drawArea.t, subtle, &drawArea);
    if (bMoreBelow)
        DrawCharClipped(L'▼', drawArea.r - 2, drawArea.b - 1, subtle, &drawArea);

    WinBase::RenderToBackBuf(backBuf);
}

bool ParamListWin::OnMouse(MOUSE_EVENT_RECORD event)
{
    Point local(event.dwMousePosition.X - mArea.l, event.dwMousePosition.Y - mArea.t);

    Rect inner;
    GetInnerArea(inner);

    int64_t hit = -1;
    if (inner.IsInside(local.x, local.y))
    {
        for (size_t i = 0; i < formRows.size(); i++)
        {
            if (formRows[i].kind != FormRow::kSection && local.y >= formRows[i].top && local.y < formRows[i].bottom)
                hit = (int64_t)i;
        }
    }

    if (event.dwEventFlags == MOUSE_MOVED || event.dwEventFlags == 0)
    {
        if (hit != mHoverRow)
        {
            mHoverRow = hit;
            gConsole.Invalidate();
        }
    }

    if (event.dwEventFlags == MOUSE_WHEELED)
    {
        int16_t wheelDelta = (int16_t)HIWORD(event.dwButtonState);
        int64_t& scroll = enteredParams.empty() ? mCommandsScroll : mScrollRow;     // Paint clamps the far end
        scroll += (wheelDelta < 0) ? 3 : -3;
        if (scroll < 0)
            scroll = 0;
        mHoverRow = -1;
        gConsole.Invalidate();
        return true;
    }

    if (event.dwEventFlags == 0 && event.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED && hit >= 0 && pCLE)
    {
        pCLE->OnFormClick((size_t)hit);
        return true;
    }

    if (event.dwEventFlags == 0 && event.dwButtonState == RIGHTMOST_BUTTON_PRESSED && inner.IsInside(local.x, local.y) && pCLE)
    {
        pCLE->ShowCLPMenu(event.dwMousePosition.X, event.dwMousePosition.Y);
        return true;
    }

    return WinBase::OnMouse(event);
}

void ParamListWin::ClearHover()
{
    if (mHoverRow != -1)
    {
        mHoverRow = -1;
        gConsole.Invalidate();
    }
}

bool FieldEditWin::OnKey(int keycode, wchar_t c)
{
    // the whole value starts selected, so ESC leaves straight away rather than first deselecting
    if (keycode == VK_ESCAPE)
    {
        mbCanceled = true;
        return true;
    }

    if (keycode == VK_TAB)
        return true;

    return WinTextEdit::OnKey(keycode, c);
}

bool FieldEditWin::OnMouse(MOUSE_EVENT_RECORD event)
{
    // Right click pastes over whatever is selected. Unlike the command line it doesn't copy a
    // selection, since the box opens with the old value selected, ready to be pasted over.
    if (event.dwEventFlags == 0 && event.dwButtonState == RIGHTMOST_BUTTON_PRESSED)
    {
        AddUndoEntry();
        HandlePaste(GetTextFromClipboard());
        gConsole.Invalidate();
        return true;
    }

    return WinTextEdit::OnMouse(event);
}

void CLI_Editor::BuildFormRows()
{
    formRows.clear();
    if (!pCLP)
        return;

    // the last entry wins, as it does when the line is parsed
    auto findEntered = [](ParamDesc* pDesc) -> int64_t
    {
        int64_t found = -1;
        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            if (enteredParams[i].mpRelatedDesc == pDesc)
                found = (int64_t)i;
        }
        return found;
    };

    auto addSection = [](const wstring& sSection)
    {
        FormRow formRow;
        formRow.kind = FormRow::kSection;
        formRow.sSection = sSection;
        formRows.push_back(formRow);
    };

    auto addParam = [&](ParamDesc* pDesc)
    {
        FormRow formRow;
        formRow.pDesc = pDesc;
        formRow.entered = findEntered(pDesc);
        formRows.push_back(formRow);
    };

    auto addUnknown = [](size_t entered)
    {
        FormRow formRow;
        formRow.kind = FormRow::kUnknown;
        formRow.entered = (int64_t)entered;
        formRows.push_back(formRow);
    };

    if (!availableModes.empty())
    {
        FormRow formRow;
        formRow.kind = FormRow::kCommand;
        formRows.push_back(formRow);

        // until there's something on the line the commands table says more than a form would
        if (enteredParams.empty())
            return;
    }

    wstring sMode = pCLP->ResolveMode(CLP::GetMode());

    // An unknown command has no params of its own, and the general ones listed under it would read
    // as if they were its. Like hidden params, they show only once the line gives them.
    bool bUnknownCommand = pCLP->IsMultiMode() && !sMode.empty() && !pCLP->IsRegisteredMode(sMode);

    // positionals in the order the parser fills them, which resolves against the command just parsed
    std::vector<ParamDesc*> positionals;
    for (int64_t position = 0; ; position++)
    {
        ParamDesc* pDesc = nullptr;
        if (!pCLP->GetDescriptor(position, &pDesc) || !pDesc)
            break;
        if ((!pDesc->HideParam() && !bUnknownCommand) || findEntered(pDesc) >= 0)
            positionals.push_back(pDesc);
    }

    std::vector<ParamDesc*> named;
    auto addNamedFrom = [&](CLModeParser& parser)
    {
        for (auto& desc : parser.mParameterDescriptors)
        {
            if (desc.IsNamed() && !desc.HideParam())
                named.push_back(&desc);
        }
    };

    if (!bUnknownCommand)
        addNamedFrom(pCLP->mGeneralCLI_Parser);
    if (pCLP->IsRegisteredMode(sMode))
        addNamedFrom(pCLP->mModeToCLI_Parser[sMode]);

    // hidden ones only show when the line names them, as do the general ones under an unknown command
    for (CLModeParser* pParser : { &pCLP->mGeneralCLI_Parser, pCLP->IsRegisteredMode(sMode) ? &pCLP->mModeToCLI_Parser[sMode] : nullptr })
    {
        if (!pParser)
            continue;
        for (auto& desc : pParser->mParameterDescriptors)
        {
            if (desc.IsNamed() && (desc.HideParam() || bUnknownCommand) && findEntered(&desc) >= 0)
                named.push_back(&desc);
        }
    }

    bool bUnknownPositional = false;
    bool bUnknownNamed = false;
    for (const auto& entered : enteredParams)
    {
        if (entered.mpRelatedDesc)
            continue;
        if (entered.IsNamed())
            bUnknownNamed = true;
        else if (entered.IsPositional())   // not the command, which has its own row even when unrecognized
            bUnknownPositional = true;
    }

    if (!positionals.empty() || bUnknownPositional)
    {
        addSection(L"positional params");
        for (ParamDesc* pDesc : positionals)
            addParam(pDesc);

        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            if (!enteredParams[i].mpRelatedDesc && enteredParams[i].IsPositional())
                addUnknown(i);
        }
    }

    if (!named.empty() || bUnknownNamed)
    {
        addSection(L"named params");
        for (ParamDesc* pDesc : named)
            addParam(pDesc);

        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            if (!enteredParams[i].mpRelatedDesc && enteredParams[i].IsNamed())
                addUnknown(i);
        }
    }
}

void CLI_Editor::OnFormClick(size_t row)
{
    if (row >= formRows.size() || formRows[row].entered >= (int64_t)enteredParams.size())
        return;

    const FormRow& formRow = formRows[row];
    gConsole.Invalidate();

    // window position of the value cell, for the popups and the field edit
    Rect listArea;
    paramListBuf.GetArea(listArea);
    int64_t cellL = listArea.l + paramListBuf.mValueColL;
    int64_t cellT = listArea.t + formRow.top;

    if (formRow.kind == FormRow::kUnknown)
    {
        const EnteredParam& entered = enteredParams[(size_t)formRow.entered];
        if (entered.IsCLPSetting() && FindCLPSetting(entered.msKey))
        {
            EditCLPSetting(FindCLPSetting(entered.msKey)->name, cellL, cellT);
            return;
        }

        // nothing to pick from, so point at it in the command line to fix or delete
        rawCommandBuf.mTextSelection.Set(entered.mRawCLI_StartIndex, entered.mRawCLI_EndIndex);
        rawCommandBuf.UpdateCursorPos(rawCommandBuf.IndexToCoord(entered.mRawCLI_EndIndex));
        return;
    }

    formTarget = {};
    formTarget.bActive = true;

    if (formRow.kind == FormRow::kCommand)
    {
        formTarget.bCommand = true;
        OpenChoicePopup(L"Commands", availableModes, CLP::GetMode(), cellL, cellT);
        return;
    }

    ParamDesc* pDesc = formRow.pDesc;
    formTarget.pDesc = pDesc;

    wstring sCurrent;
    if (formRow.entered >= 0)
    {
        sCurrent = LineValue(rawCommandBuf.GetText(), (size_t)formRow.entered);
    }
    else
    {
        sCurrent = pDesc->DefaultText();
    }

    if (pDesc->mValueType == ParamDesc::kBool)
    {
        bool bCurrent = (formRow.entered >= 0) ? SH::ToBool(sCurrent) : (sCurrent == L"true");
        ApplyFormValue(bCurrent ? L"false" : L"true");
        return;
    }

    if (!pDesc->mAllowedStrings.empty())
    {
        tWStringList choices(pDesc->mAllowedStrings.begin(), pDesc->mAllowedStrings.end());
        OpenChoicePopup(pDesc->msName, choices, sCurrent, cellL, cellT);
        return;
    }

    wstring sName;
    wstring sType;
    pDesc->GetNameAndType(sName, sType);

    // a path is typed or pasted with the folder list following it
    if (pDesc->IsAPath())
    {
        bool bFiles, bFolders, bNew;
        PathChoices(pDesc, bFiles, bFolders, bNew);
        OpenPathPicker(sName, sCurrent, cellL - 1, bFiles, bFolders, bNew, [this](const wstring& sPath) { ApplyFormValue(sPath); });
        return;
    }

    // free text or a number, edited in place
    OpenFieldEdit(sName + L" " + sType, sCurrent, cellL, cellT, false);
}

wstring CLI_Editor::ParamName(const ParamDesc* pDesc)
{
    wstring sName;
    wstring sType;
    pDesc->GetNameAndType(sName, sType);
    return sName;
}

void CLI_Editor::OpenPathPicker(const wstring& sLabel, const wstring& sCurrent, int64_t x, bool bFiles, bool bFolders, bool bNew, std::function<void(const wstring&)> onChoose)
{
    popupListWin.SetVisible(false);
    if (popupFolderListWin.Scan(sCurrent, x, 0, bFiles, bFolders, bNew))
    {
        popupFolderListWin.mOnChoose = std::move(onChoose);
        popupFolderListWin.msLabel = sLabel;
        popupFolderListWin.SetVisible();
    }
}

// the popup list's keys, which differ while it belongs to the line
static void SetLineContext(bool bLine)
{
    rawCommandBuf.mbContextPopup = bLine;
    popupListWin.EnableEntry(false);
    popupListWin.positionCaption[WinBase::Position::RB] = bLine ? L"[UP/DOWN][TAB-Fill in][ESC-Cancel]" : L"[UP/DOWN][ENTER-Select][ESC-Cancel]";
}

void CLI_Editor::OpenChoicePopup(const wstring& sCaption, const tWStringList& choices, const wstring& sCurrent, int64_t x, int64_t y)
{
    SetLineContext(false);
    popupListWin.EnableEntry(true);     // typing narrows it, like the line's own lists
    popupListWin.positionCaption[WinBase::Position::RB] = L"[UP/DOWN][TAB-Fill in][ESC-Cancel]";
    popupListWin.SetVisible();
    popupListWin.mbClickChooses = true;
    popupListWin.positionCaption[WinBase::Position::CT] = sCaption;
    Table t(choices);
    t.tableStyle.color = kAttribListBoxBG.ToAnsiW();
    popupListWin.SetEntries(t, sCurrent, x, PopupBottom(y, choices.size() + 1));     // and the entry's row
}

void CLI_Editor::OpenFieldEdit(const wstring& sCaption, const wstring& sValue, int64_t x, int64_t y, bool bWide)
{
    // quotes of the value's own are shown as on the line, or they'd be taken for quotes around it
    const wstring sCurrent = CLI_Parser::StripEnclosure(sValue) != sValue ? CLI_Parser::EncloseWhitespaces(sValue) : sValue;

    int64_t editW = std::max<int64_t>(paramListBuf.mValueColW, 40) + 2;
    int64_t editL = x - 1;
    if (bWide)
        editW = std::max<int64_t>(editW, gConsole.Width() - editL - 1);
    if (editL + editW > gConsole.Width())
        editL = std::max<int64_t>(0, gConsole.Width() - editW);

    fieldEditWin.Clear(ZAttrib(0xff666699ffffffff));
    fieldEditWin.SetEnableFrame(true, kAttribDialogBorder);
    fieldEditWin.SetArea(Rect(editL, y - 1, editL + editW, y + 2));
    fieldEditWin.positionCaption[WinBase::Position::LT] = sCaption;
    fieldEditWin.positionCaption[WinBase::Position::RB] = L"[ENTER-Set][ESC-Cancel][RCLICK-Paste]";
    fieldEditWin.mUndoEntryList.clear();
    fieldEditWin.SetText(sCurrent);
    fieldEditWin.SetVisible();
    if (sCurrent.empty())
        fieldEditWin.ClearSelection();
    else
        fieldEditWin.mTextSelection.Set(0, (int64_t)sCurrent.length());
}

void CLI_Editor::ShowCLPMenu(int64_t x, int64_t y, const wstring& sTyped, int64_t typedStart)
{
    CloseFormEdit();
    popupListWin.SetVisible(false);
    SetLineContext(false);

    formTarget.bActive = true;
    formTarget.bCLPMenu = true;
    formTarget.sTyped = sTyped;
    formTarget.typedStart = typedStart;
    formTarget.x = x;
    formTarget.y = y;

    // each flag with what the line sets it to, so the menu doubles as a summary
    Table t;
    Style usageStyle(ANSI_SUBTLE);
    usageStyle.wrapping = Style::NO_WRAP;
    size_t rows = 0;
    for (const auto& info : kCLPSettings)
    {
        if (!info.inMenu)
            continue;

        int64_t entered = FindCLPSettingEntry(info);
        wstring sValue;
        if (entered >= 0)
            sValue = enteredParams[(size_t)entered].msValue.empty() ? L"on" : enteredParams[(size_t)entered].msValue;

        t.AddRow(wstring(L"--") + info.name, sValue, Cell(info.usage, usageStyle));
        rows++;
    }
    t.tableStyle.color = kAttribListBoxBG.ToAnsiW();

    popupListWin.SetVisible();
    popupListWin.mbClickChooses = true;
    popupListWin.positionCaption[WinBase::Position::CT] = L"\"--\" Options";
    popupListWin.SetEntries(t, sTyped, x, PopupBottom(y, rows));
}

static const wchar_t* kTooltipSetting = L"Auto-complete popup";

void CLI_Editor::ShowConfig(const wstring& sSelect)
{
    CloseFormEdit();
    popupListWin.SetVisible(false);
    SetLineContext(false);

    formTarget.bActive = true;
    formTarget.bConfig = true;

    Table t;
    t.AddRow(wstring(L"Theme"), Style::current_color_scheme.name);
    t.AddRow(wstring(kTooltipSetting), wstring(CLP::cle_tooltip ? L"on" : L"off"));
    t.tableStyle.color = kAttribListBoxBG.ToAnsiW();

    // lined up with the bottom of the folder list F4 opens
    Rect listArea;
    paramListBuf.GetArea(listArea);
    popupListWin.SetVisible();
    popupListWin.mbClickChooses = true;
    popupListWin.positionCaption[WinBase::Position::CT] = L"Config";
    popupListWin.SetEntries(t, sSelect, listArea.l + 2, FolderList::BottomEdge());
}

void CLI_Editor::ShowThemes()
{
    CloseFormEdit();
    popupListWin.SetVisible(false);
    SetLineContext(false);

    formTarget.bActive = true;
    formTarget.bTheme = true;
    formTarget.sThemeBefore = Style::current_color_scheme.name;

    tWStringList names = ThemeNames();
    Table t(names);
    t.tableStyle.color = kAttribListBoxBG.ToAnsiW();

    // lined up with the bottom of the folder list F4 opens
    Rect listArea;
    paramListBuf.GetArea(listArea);
    popupListWin.SetVisible();
    popupListWin.mbClickChooses = true;
    popupListWin.positionCaption[WinBase::Position::CT] = L"Config: Theme";
    popupListWin.SetEntries(t, formTarget.sThemeBefore, listArea.l + 2, FolderList::BottomEdge());
}

void CLI_Editor::ApplyTheme(const wstring& sName)
{
    Style::ApplyScheme(Style::FindScheme(sName));
    ApplyColors();

    // the list was drawn in the old theme's colors, so it's rebuilt in the new one's
    if (formTarget.bTheme && popupListWin.mbVisible)
    {
        Table t(ThemeNames());
        t.tableStyle.color = kAttribListBoxBG.ToAnsiW();
        popupListWin.SetEntries(t, sName);
    }
    gConsole.Invalidate();
}

void CLI_Editor::ApplyColors()
{
    UpdateAttributesFromConsoleScheme();

    paramListBuf.Clear(kAttribParamListBG);
    paramListBuf.SetEnableFrame(false);

    keyBarWin.Clear(kAttribTopInfoBG);
    keyBarWin.SetEnableFrame(false);

    ZAttrib tipBG(kAttribParamListBG);
    tipBG.SetBG(FocusTint().BG());
    tooltipWin.Clear(tipBG);
    tooltipWin.SetEnableFrame(false);   // draws its own, with the arrow

    helpTableWin.Clear(kAttribHelpBG, false);
    helpTableWin.SetEnableFrame(true, kAttribDialogBorder);

    popupFolderListWin.Clear(kAttribFolderListBG);
    popupFolderListWin.SetEnableFrame(true, kAttribListBoxBorder);

#ifdef ENABLE_COMMAND_HISTORY
    historyWin.Clear(0xFF888800FF000000);
    historyWin.SetEnableFrame(true, kAttribListBoxBorder);
#endif

    popupListWin.Clear(kAttribListBoxBG);
    popupListWin.SetEnableFrame(true, kAttribListBoxBorder);
}

// the file last loaded or saved, else the one the line names with --config, else the last one
// loaded, saved or run in an earlier session
wstring CLI_Editor::ConfigStartPath()
{
    if (!sLastConfigPath.empty())
        return sLastConfigPath;

    int64_t entered = FindCLPSettingEntry(*FindCLPSetting(L"config"));
    if (entered >= 0)
        return enteredParams[(size_t)entered].msValue;

#ifdef ENABLE_COMMAND_HISTORY
    if (!configHistory.empty())
        return configHistory.back().second;
#endif
    return {};
}

void CLI_Editor::OpenConfigLoad()
{
    CloseFormEdit();
    popupListWin.SetVisible(false);

    Rect listArea;
    paramListBuf.GetArea(listArea);
    OpenPathPicker(L"Load config", ConfigStartPath(), listArea.l + 2, true, false, false, [this](const wstring& sPath) { RunConfigFile(sPath, false); });
}

void CLI_Editor::OpenConfigSave()
{
    CloseFormEdit();

    Rect listArea;
    paramListBuf.GetArea(listArea);
    OpenPathPicker(L"Save config to", ConfigStartPath(), listArea.l + 2, true, false, true, [this](const wstring& sPath) { RunConfigFile(sPath, true); });
}

void CLI_Editor::RunConfigFile(const wstring& sPath, bool bSave)
{
    CloseFormEdit();

    if (sPath.empty())
        return;
    sLastConfigPath = sPath;

    wstring sText = rawCommandBuf.GetText();
    Response response;
    if (bSave)
    {
        response = pCLP->SaveConfigForLine(sText, sPath);
        if (response.state == Response::kOK)
            sStatusMessage = L"Wrote config \"" + Style::Param.color_w() + ExpandEnvVars(sPath) + Style::Border.color_w() + L"\" (load with F4 or --config:" + sPath + L")";
    }
    else
    {
        wstring sLoaded;
        response = pCLP->ApplyConfigToLine(sText, sPath, sLoaded);
        if (response.state == Response::kOK)
        {
            if (sLoaded != sText)
            {
                rawCommandBuf.AddUndoEntry();
                rawCommandBuf.SetText(sLoaded);
                rawCommandBuf.ClearSelection();
            }
            sStatusMessage = L"Loaded config \"" + Style::Param.color_w() + ExpandEnvVars(sPath) + Style::Border.color_w() + L"\" - anything the line already set was kept";
        }
    }

    if (response.state != Response::kOK)
        sStatusMessage = response.details;

    mLastParsedText.clear();    // the parser was left on the file's command, so reparse the line
    gConsole.Invalidate();
}

void CLI_Editor::EditCLPSetting(const wstring& sFlag, int64_t x, int64_t y)
{
    const CLPSettingInfo* pInfo = FindCLPSetting(sFlag);
    if (!pInfo)
        return;

    formTarget = {};
    formTarget.bActive = true;
    formTarget.sCLPFlag = pInfo->name;

    int64_t entered = FindCLPSettingEntry(*pInfo);
    wstring sCurrent = entered >= 0 ? LineValue(rawCommandBuf.GetText(), (size_t)entered) : wstring();

    if (pInfo->kind == CLPSettingInfo::kToggle)
    {
        // a bare flag is on; off the line, expert keeps whatever it was last set to
        bool bCurrent = false;
        if (entered >= 0)
            bCurrent = sCurrent.empty() || SH::ToBool(sCurrent);
        else if (sFlag == L"expert")
            bCurrent = CLP::show_expert_parameters;

        ApplyFormValue(bCurrent ? L"false" : L"true");
    }
    else if (pInfo->kind == CLPSettingInfo::kChoice)
    {
        OpenChoicePopup(wstring(L"--") + pInfo->name, CLPSettingChoices(*pInfo), sCurrent, x, y);
    }
    else if (sFlag == L"config" || sFlag == L"config_save")
    {
        OpenPathPicker(wstring(L"--") + pInfo->name, sCurrent, x - 1, true, false, sFlag == L"config_save", [this](const wstring& sPath) { ApplyFormValue(sPath); });
    }
    else
    {
        OpenFieldEdit(wstring(L"--") + pInfo->name + L":", sCurrent, x, y, false);
    }
}

void CLI_Editor::CloseFormEdit()
{
    // a theme previewed but not chosen gives way to the one from before
    bool bRevertTheme = formTarget.bTheme && formTarget.sThemeBefore != Style::current_color_scheme.name;
    wstring sThemeBefore = formTarget.sThemeBefore;

    formTarget = {};
    if (bRevertTheme)
        ApplyTheme(sThemeBefore);
    popupListWin.mbClickChooses = false;

    if (fieldEditWin.mbVisible)
    {
        fieldEditWin.SetVisible(false);
#ifdef _WIN64
        gConsole.SetEnableHotkeyHooks(true);  // hiding the field edit turned off the paste hotkeys the command line uses
#endif
    }
    fieldEditWin.mbDone = false;
    fieldEditWin.mbCanceled = false;
    gConsole.Invalidate();
}

void CLI_Editor::ApplyFormValue(const wstring& sValue, bool bTyped)
{
    if (!formTarget.bActive || !pCLP)
        return;

    // typed with quotes around it, as a pasted path can be, it's already what goes on the line
    const wstring sInner = CLI_Parser::StripEnclosure(sValue);
    const bool bQuoted = bTyped && sInner != sValue && CLI_Parser::Unquote(sValue) == SH::replaceTokens(sInner, L"\"\"", L"\"");
    const wstring sQuoted = bQuoted ? sValue : CLI_Parser::EncloseWhitespaces(sValue);

    wstring sText = rawCommandBuf.GetText();

    // inserts a token at index, keeping one space between it and its neighbors
    auto insertToken = [&sText](int64_t index, const wstring& sToken)
    {
        wstring sInsert = sToken;
        if (index > 0 && !iswblank(sText[(size_t)index - 1]))
            sInsert = L" " + sInsert;
        if (index < (int64_t)sText.length() && !iswblank(sText[(size_t)index]))
            sInsert += L" ";
        sText.insert((size_t)index, sInsert);
    };

    // removes a token along with the space after it; the last on the line keeps the space before
    // it, so the cursor lands past the token ahead rather than on it, which would pop its tooltip
    auto removeSpan = [&sText](int64_t start, int64_t end)
    {
        while (end < (int64_t)sText.length() && iswblank(sText[(size_t)end]))
            end++;
        sText.erase((size_t)start, (size_t)(end - start));
    };

    if (formTarget.bCommand)
    {
        const EnteredParam* pCommand = GetCommandEntry();
        if (pCommand)
        {
            // an unfinished command ("dir li") goes as a whole
            int64_t end = pCLP->IsRegisteredMode(pCommand->msValue) ? pCommand->mRawCLI_StartIndex + (int64_t)pCommand->msRawText.length() : PartialCommandEnd(sText, *pCommand);
            sText.replace((size_t)pCommand->mRawCLI_StartIndex, (size_t)(end - pCommand->mRawCLI_StartIndex), sValue);
        }
        else
            insertToken(0, sValue);
    }
    else if (const CLPSettingInfo* pInfo = FindCLPSetting(formTarget.sCLPFlag))
    {
        wstring sToken = wstring(L"--") + pInfo->name;
        bool bRemove = false;
        if (pInfo->kind == CLPSettingInfo::kToggle)
        {
            bool bOn = SH::ToBool(sValue);
            if (formTarget.sCLPFlag == L"expert")
            {
                // sticky, so off the line it stays as last set; only a change needs saying
                bRemove = bOn == CLP::show_expert_parameters;
                if (!bOn)
                    sToken += L":false";
            }
            else
            {
                bRemove = !bOn;     // off unless given
            }
        }
        else
        {
            bRemove = sValue.empty();
            sToken += L":" + sQuoted;
        }

        int64_t entered = FindCLPSettingEntry(*pInfo);
        if (entered >= 0)
        {
            const EnteredParam& param = enteredParams[(size_t)entered];
            if (bRemove)
                removeSpan(param.mRawCLI_StartIndex, param.mRawCLI_EndIndex);
            else
                sText.replace((size_t)param.mRawCLI_StartIndex, (size_t)(param.mRawCLI_EndIndex - param.mRawCLI_StartIndex), sToken);
        }
        else if (!bRemove)
        {
            insertToken((int64_t)sText.find_last_not_of(L" \t") + 1, sToken);
        }
    }
    else if (ParamDesc* pDesc = formTarget.pDesc)
    {
        int64_t entered = -1;
        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            if (enteredParams[i].mpRelatedDesc == pDesc)
                entered = (int64_t)i;
        }

        bool bBool = pDesc->mValueType == ParamDesc::kBool;

        if (pDesc->IsNamed())
        {
            // at its default it doesn't need to be on the line at all
            bool bDefault = !pDesc->IsRequired() && (bBool ? (SH::ToBool(sValue) == (pDesc->DefaultText() == L"true")) : sValue == pDesc->DefaultText());

            wstring sToken = L"-" + pDesc->msName;
            if (bBool)
            {
                if (!SH::ToBool(sValue))
                    sToken += L":false";
            }
            else
            {
                sToken += L":" + sQuoted;
            }

            if (entered >= 0)
            {
                const EnteredParam& param = enteredParams[(size_t)entered];
                if (bDefault || (sValue.empty() && !bBool))
                    removeSpan(param.mRawCLI_StartIndex, param.mRawCLI_EndIndex);
                else
                    sText.replace((size_t)param.mRawCLI_StartIndex, (size_t)(param.mRawCLI_EndIndex - param.mRawCLI_StartIndex), sToken);
            }
            else if (!bDefault && !(sValue.empty() && !bBool))
            {
                insertToken((int64_t)sText.find_last_not_of(L" \t") + 1, sToken);
            }
        }
        else
        {
            wstring sToken = sQuoted;

            if (entered >= 0)
            {
                const EnteredParam& param = enteredParams[(size_t)entered];
                if (!sValue.empty())
                {
                    sText.replace((size_t)param.mRawCLI_StartIndex, param.msRawText.length(), sToken);
                }
                else
                {
                    // only the last positional can go, since removing any other would shift the ones after it
                    bool bLast = true;
                    for (size_t i = (size_t)entered + 1; i < enteredParams.size(); i++)
                    {
                        if (enteredParams[i].IsPositional())
                            bLast = false;
                    }
                    if (bLast)
                        removeSpan(param.mRawCLI_StartIndex, param.mRawCLI_StartIndex + (int64_t)param.msRawText.length());
                }
            }
            else if (!sValue.empty())
            {
                // goes after the last positional on the line, with any skipped slots between filled
                // by their defaults so this lands in its own slot
                int64_t slot = -1;
                for (int64_t position = 0; ; position++)
                {
                    ParamDesc* pPositional = nullptr;
                    if (!pCLP->GetDescriptor(position, &pPositional) || !pPositional)
                        break;
                    if (pPositional == pDesc)
                    {
                        slot = position;
                        break;
                    }
                }

                int64_t filled = 0;
                int64_t insertAt = 0;
                for (const auto& param : enteredParams)
                {
                    if (param.IsPositional())
                        filled++;
                    if (!param.IsNamed())   // a positional or the command
                        insertAt = param.mRawCLI_StartIndex + (int64_t)param.msRawText.length();
                }

                wstring sTokens;
                for (int64_t position = filled; position < slot; position++)
                {
                    ParamDesc* pSkipped = nullptr;
                    pCLP->GetDescriptor(position, &pSkipped);
                    wstring sDefault = pSkipped ? pSkipped->DefaultText() : wstring();
                    sTokens += (sDefault.empty() ? wstring(L"\"\"") : CLI_Parser::EncloseWhitespaces(sDefault)) + L" ";
                }
                sTokens += sToken;

                insertToken(insertAt, sTokens);
            }
        }
    }

    CloseFormEdit();

    if (sText != rawCommandBuf.GetText())
    {
        rawCommandBuf.AddUndoEntry();
        rawCommandBuf.ReplaceText(sText);
    }
    DismissList();
}



    bool RawEntryWin::HandleParamContext(bool bRefresh)
    {
        int64_t start = (int64_t)wstring::npos;
        int64_t end = (int64_t)wstring::npos;
        wstring sText;
        gConsole.Invalidate();

        if (!bRefresh)
            mSelectionBeforeContext = mTextSelection;

        int64_t cursorIndex = CoordToIndex(mLocalCursorPos);
        bool bOnParam = GetParameterUnderIndex(cursorIndex, start, end, sText);
        SpacedValue spaced;
        bool bSpaced = !bOnParam && SpacedValueAt(mText, cursorIndex, spaced) && cursorIndex >= spaced.start;
        if (bSpaced)
        {
            bOnParam = true;
            start = spaced.start;
            end = spaced.end;
            sText = spaced.sText;
        }
        CommandSpan command;
        bool bOnCommand = bRefresh && !availableModes.empty() && CommandAtCursor(mText, cursorIndex, command);
        if (bRefresh && !bOnParam && !bOnCommand && !enteredParams.empty())
            return false;

        Point anchor = IndexToCoord(start);
        anchor.y += mArea.t;

        // shows what filling in replaces; typing clears it first
        mTextSelection.Set(start, end);


        // the first word: the list of commands
        if (enteredParams.empty())
        {
            if (availableModes.empty())
                return false;

            SetLineContext(true);
            popupListWin.SetVisible();
            popupListWin.positionCaption[Position::CT] = L"Commands";
            Table t(availableModes);
            t.tableStyle.color = kAttribListBoxBG.ToAnsiW();
            popupListWin.SetEntries(t, sText, anchor.x, anchor.y);
            return true;
        }
        else if (!bRefresh && pCLE)
        {
            // a name, flag, command or value from a fixed set completes in place, the tooltip listing the candidates
            wstring sBefore = mText;
            if (pCLE->CompleteAtCursor((GetKeyState(VK_SHIFT) & 0x8000) != 0))
            {
                if (mText == sBefore)
                    mTextSelection = mSelectionBeforeContext;     // nothing it could be
                return true;
            }
        }
        else if (bOnCommand)
        {
            // typing into the commands list TAB opened on an empty line
            anchor = IndexToCoord(command.start);
            anchor.y += mArea.t;
            mTextSelection.Set(command.start, command.end);

            SetLineContext(true);
            popupListWin.SetVisible();
            popupListWin.positionCaption[Position::CT] = L"Commands";
            Table t(availableModes);
            t.tableStyle.color = kAttribListBoxBG.ToAnsiW();
            popupListWin.SetEntries(t, command.sTyped, anchor.x, anchor.y);
            return true;
        }

        // in the value of "-name:path" or "--config:path", the folder list for it; the path chosen
        // replaces the value
        if (bSpaced && !OnEnvVar(sText, cursorIndex - start))
        {
            const EnteredParam& entered = enteredParams[(size_t)spaced.entered];
            ParamDesc* pDesc = entered.mpRelatedDesc;
            const CLPSettingInfo* pInfo = entered.IsCLPSetting() ? FindCLPSetting(entered.msKey) : nullptr;
            bool bPath = (pDesc && pDesc->IsAPath()) || IsConfigFlag(pInfo);
            if (bRefresh)
                return false;

            if (!bPath)
            {
                mTextSelection = mSelectionBeforeContext;
                return true;
            }

            bool bFiles = true;
            bool bFolders = false;
            bool bNew = IsConfigFlag(pInfo) && wstring(pInfo->name) == L"config_save";
            if (!IsConfigFlag(pInfo))
                PathChoices(pDesc, bFiles, bFolders, bNew);

            if (popupFolderListWin.Scan(CLI_Parser::Unquote(sText), anchor.x, anchor.y + 1, bFiles, bFolders, bNew, true))
            {
                popupFolderListWin.msLabel = entered.msRawText;
                popupFolderListWin.SetVisible();
            }
            return true;
        }

        size_t colon = sText.find(L':');
        if (!bSpaced && sText[0] == L'-' && colon != wstring::npos && cursorIndex > start + (int64_t)colon)
        {
            ParamDesc* pDesc = nullptr;
            for (const auto& entered : enteredParams)
            {
                if (entered.mRawCLI_StartIndex == start && entered.msRawText == sText)
                    pDesc = entered.mpRelatedDesc;
            }
            const CLPSettingInfo* pInfo = sText.starts_with(L"--") ? FindTypedCLPSetting(sText) : nullptr;
            bool bConfig = IsConfigFlag(pInfo);

            if ((pDesc && pDesc->IsAPath()) || bConfig)
            {
                if (bRefresh)
                    return false;

                bool bFiles = true;
                bool bFolders = false;
                bool bNew = bConfig && wstring(pInfo->name) == L"config_save";
                if (!bConfig)
                    PathChoices(pDesc, bFiles, bFolders, bNew);

                mTextSelection.Set(start + (int64_t)colon + 1, end);
                const wstring sUnquoted = CLI_Parser::Unquote(sText);   // whole, since quotes can open before the ':'
                if (popupFolderListWin.Scan(sUnquoted.substr(sUnquoted.find(L':') + 1), anchor.x, anchor.y + 1, bFiles, bFolders, bNew, true))
                {
                    popupFolderListWin.msLabel = sText.substr(0, colon);
                    popupFolderListWin.SetVisible();
                }
                return true;
            }
        }

        if (OnEnvVar(sText, cursorIndex - start))
        {
            SetLineContext(true);
            popupListWin.positionCaption[Position::CT] = L"Vars";
            popupListWin.SetVisible();

            tKeyValList keyVals = GetEnvVars();
            Table keys;
            for (const auto& kv : keyVals)
                keys.AddRow(L'%' + kv.first + L'%');

            popupListWin.SetEntries(keys, sText, anchor.x, anchor.y);
        }
        else if (bRefresh)
        {
            return false;
        }
        else
        {
            for (size_t i = 0; i < enteredParams.size(); i++)
            {
                if (sText == enteredParams[i].msRawText && start == enteredParams[i].mRawCLI_StartIndex)
                {
                    ParamDesc* pDesc = enteredParams[i].mpRelatedDesc;
                    if (pDesc && pDesc->IsAPath())
                    {
                        bool bFiles, bFolders, bNew;
                        PathChoices(pDesc, bFiles, bFolders, bNew);

                        if (popupFolderListWin.Scan(CLI_Parser::Unquote(sText), anchor.x, anchor.y+1, bFiles, bFolders, bNew, true))
                        {
                            popupFolderListWin.msLabel = CLI_Editor::ParamName(pDesc);
                            popupFolderListWin.SetVisible();
                        }
                    }
                }
            }

            // nothing to offer, so nothing to have selected
            if (!popupFolderListWin.mbVisible)
                mTextSelection = mSelectionBeforeContext;
        }

        return true;
    }

    void RawEntryWin::ReplaceText(const wstring& sText)
    {
        // what the old and new lines share at each end brackets the change
        size_t oldLen = mText.length();
        size_t newLen = sText.length();
        size_t prefix = 0;
        while (prefix < oldLen && prefix < newLen && mText[prefix] == sText[prefix])
            prefix++;
        size_t suffix = 0;
        while (suffix < oldLen - prefix && suffix < newLen - prefix && mText[oldLen - 1 - suffix] == sText[newLen - 1 - suffix])
            suffix++;

        SetText(sText);
        ClearSelection();
        UpdateCursorPos(IndexToCoord((int64_t)(newLen - suffix)));
    }

    void RawEntryWin::ReplaceRange(int64_t start, int64_t end, const wstring& sText)
    {
        start = std::clamp<int64_t>(start, 0, (int64_t)mText.length());
        end = std::clamp<int64_t>(end, start, (int64_t)mText.length());

        AddUndoEntry();
        SetText(mText.substr(0, (size_t)start) + sText + mText.substr((size_t)end));
        ClearSelection();
        UpdateCursorPos(IndexToCoord(start + (int64_t)sText.length()));
    }

    bool RawEntryWin::OnContextKey(int keycode, wchar_t c)
    {
        switch (keycode)
        {
        case VK_TAB:
            return popupListWin.OnKey(VK_RETURN, 0);

        case VK_ESCAPE:
            popupListWin.OnKey(VK_ESCAPE, 0);
            mTextSelection = mSelectionBeforeContext;
            return true;

        case VK_UP:
        case VK_DOWN:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_HOME:
        case VK_END:
        case VK_RETURN:
            return popupListWin.OnKey(keycode, c);
        }

        // the selection only marks what filling in replaces, so typing edits at the cursor
        ClearSelection();
        bool bHandled = WinTextEdit::OnKey(keycode, c);
        RefreshContext();
        return bHandled;
    }

    void RawEntryWin::RefreshContext()
    {
        if (pCLE)
            pCLE->ParseLine();

        if (!HandleParamContext(true))
        {
            popupListWin.SetVisible(false);
            if (pCLE)
                pCLE->CloseFormEdit();      // the "--" menu keeps its state in the form target
            SetLineContext(false);
            ClearSelection();
        }
    }

    void RawEntryWin::Paint(tConsoleBuffer& backBuf)
    {
        if (!mbVisible)
            return;

        WinBase::BasePaint();

        Point cursor(0, -mTopVisibleRow);

        std::vector<ZAttrib> attribs;
        attribs.resize(mText.size());


        for (size_t i = 0; i < mText.length(); i++)
        {
            attribs[i] = ANSI_DEFAULT;
        }

        for (size_t i = 0; i < mText.length(); i++)
        {
            int64_t startIndex = (int64_t)wstring::npos;
            int64_t endIndex = (int64_t)wstring::npos;
            wstring sParamUnderCursor;
            if (GetParameterUnderIndex((int64_t)i, startIndex, endIndex, sParamUnderCursor))
            {
                for (auto& param : enteredParams)
                {
                    if (param.msRawText == sParamUnderCursor)
                    {
                        // "--v 3" takes its value from the next token, which colors along with it
                        if (param.mRawCLI_StartIndex == startIndex && param.mRawCLI_EndIndex > endIndex)
                            endIndex = std::min<int64_t>(param.mRawCLI_EndIndex, (int64_t)mText.length());

                        for (int64_t colorindex = startIndex; colorindex < endIndex; colorindex++)
                        {
                            if (param.mProcessingState == eParamProcessingState::kSatisfied || param.mProcessingState == eParamProcessingState::kCommand ||
                                param.mProcessingState == eParamProcessingState::kCLPSetting)
                                attribs[(size_t)colorindex] = ANSI_GOOD;
                            else
                                attribs[(size_t)colorindex] = ANSI_ERROR;
                        }

                        i = (size_t)endIndex;   // skip to end of param
                        break;
                    }
                }
            }
        }

        // the token in focus sits on the tooltip's color
        if (focus.entered >= 0 && focus.entered < (int64_t)enteredParams.size())
        {
            const EnteredParam& param = enteredParams[(size_t)focus.entered];
            uint32_t tint = FocusTint().BG();
            int64_t tokenEnd = std::max<int64_t>(param.mRawCLI_EndIndex, param.mRawCLI_StartIndex + (int64_t)param.msRawText.length());
            for (int64_t i = std::max<int64_t>(0, param.mRawCLI_StartIndex); i < tokenEnd && i < (int64_t)mText.length(); i++)
                attribs[(size_t)i].SetBG(tint);
        }

        for (size_t i = 0; i < mText.length(); i++)
        {
            if (mTextSelection.IsInside((int64_t)i))
                attribs[i] = ANSI_HIGHLIGHT + ANSI_HIGHLIGHT_BG;
        }

        wstring sWhy;
        int state = pCLE ? pCLE->GetLineState(sWhy) : kLineEmpty;
        ZAttrib promptCol = (state == kLineReady) ? ZAttrib(ANSI_GOOD) : (state == kLineIncomplete) ? ZAttrib(ANSI_WARNING) : (state == kLineInvalid) ? ZAttrib(ANSI_ERROR) : ZAttrib(ANSI_SUBTLE);

        Rect r(cursor.x, cursor.y, mArea.r, mArea.b);
        DrawClippedText(r, kEditLabel, promptCol, false);
        r.l += (int64_t)kEditLabel.length();
        DrawClippedText(r, CLP::appName, ANSI_SUBSECTION, false);
        cursor.x += PromptWidth();
        if (mArea.w() > 0 && cursor.x >= mArea.w())   // prompt itself wider than the window
        {
            cursor.x = 0;
            cursor.y++;
        }

        for (size_t i = 0; i < mText.size(); i++)
        {
            wchar_t c = mText[i];
            if (c != L'\n')
                DrawCharClipped(c, cursor.x, cursor.y, attribs[i]);

            AdvanceLayout(c, cursor.x, cursor.y);
        }



        WinBase::RenderToBackBuf(backBuf);
    }


    // Priority: a status message, then what a popup the form opened is setting, then the form row
    // under the mouse, then the token at the cursor. Off any token it's the next positional to fill.
    void CLI_Editor::ComputeFocus()
    {
        focus = {};

        auto onEntered = [](size_t i)
        {
            const EnteredParam& param = enteredParams[i];
            focus.entered = (int64_t)i;
            if (pCLP->IsMultiMode() && &param == GetCommandEntry())
                focus.kind = Focus::kCommand;
            else if (param.IsCLPSetting() && FindCLPSetting(param.msKey))
            {
                focus.kind = Focus::kFlag;
                focus.pFlag = FindCLPSetting(param.msKey);
            }
            else if (param.mpRelatedDesc)
            {
                focus.kind = Focus::kParam;
                focus.pDesc = param.mpRelatedDesc;
            }
            else
                focus.kind = (!param.msRawText.empty() && param.msRawText[0] == L'%') ? Focus::kEnvVar : Focus::kUnknown;
        };

        if (!sStatusMessage.empty())
        {
            focus.kind = Focus::kStatus;
            return;
        }

        if (formTarget.bActive && !formTarget.bTheme && !formTarget.bConfig && !formTarget.bCLPMenu)
        {
            focus.bEditing = true;
            if (formTarget.bCommand)
                focus.kind = Focus::kCommand;
            else if (formTarget.pDesc)
            {
                focus.kind = Focus::kParam;
                focus.pDesc = formTarget.pDesc;
            }
            else if (FindCLPSetting(formTarget.sCLPFlag))
            {
                focus.kind = Focus::kFlag;
                focus.pFlag = FindCLPSetting(formTarget.sCLPFlag);
            }
        }

        int64_t hover = paramListBuf.HoverRow();
        if (focus.kind == Focus::kNone && hover >= 0 && hover < (int64_t)formRows.size())
        {
            const FormRow& row = formRows[(size_t)hover];
            focus.bHover = true;
            if (row.kind == FormRow::kCommand)
                focus.kind = Focus::kCommand;
            else if (row.kind == FormRow::kParam)
            {
                focus.kind = Focus::kParam;
                focus.pDesc = row.pDesc;
            }
            else if (row.kind == FormRow::kUnknown)
                onEntered((size_t)row.entered);
        }

        SpacedValue spaced;
        if (focus.kind == Focus::kNone && SpacedValueAt(rawCommandBuf.GetText(), rawCommandBuf.CoordToIndex(rawCommandBuf.mLocalCursorPos), spaced))
            onEntered((size_t)spaced.entered);

        CommandSpan command;
        if (focus.kind == Focus::kNone && CommandAtCursor(rawCommandBuf.GetText(), rawCommandBuf.CoordToIndex(rawCommandBuf.mLocalCursorPos), command))
            focus.kind = Focus::kCommand;

        if (focus.kind == Focus::kNone)
        {
            int64_t index = rawCommandBuf.CoordToIndex(rawCommandBuf.mLocalCursorPos);
            for (size_t i = 0; i < enteredParams.size(); i++)
            {
                const EnteredParam& param = enteredParams[i];
                if (index >= param.mRawCLI_StartIndex && index <= param.mRawCLI_StartIndex + (int64_t)param.msRawText.length())
                {
                    onEntered(i);
                    size_t colon = param.msRawText.find(L':');
                    focus.bOnName = param.IsNamed() && (colon == wstring::npos || index <= param.mRawCLI_StartIndex + (int64_t)colon);
                    break;
                }
            }
        }

        if (focus.kind == Focus::kNone)
        {
            if (enteredParams.empty())
                focus.kind = Focus::kApp;
            else if (pCLP->IsMultiMode() && CLP::GetMode().empty())
                focus.kind = Focus::kCommand;   // only named ones so far, and the command still to come
            else
                focus.kind = Focus::kNext;

            if (focus.kind == Focus::kNext)
            {
                // the first positional the line doesn't give yet
                for (const auto& row : formRows)
                {
                    if (row.kind == FormRow::kParam && !row.pDesc->IsNamed() && row.entered < 0)
                    {
                        focus.pDesc = row.pDesc;
                        break;
                    }
                }
            }
        }

        // tie it back to the line and the form
        if (focus.entered < 0)
        {
            for (size_t i = 0; i < enteredParams.size(); i++)
            {
                const EnteredParam& param = enteredParams[i];
                if ((focus.kind == Focus::kParam && param.mpRelatedDesc == focus.pDesc) ||
                    (focus.kind == Focus::kCommand && &param == GetCommandEntry()) ||
                    (focus.kind == Focus::kFlag && param.IsCLPSetting() && FindCLPSetting(param.msKey) == focus.pFlag))
                    focus.entered = (int64_t)i;
            }
        }

        for (size_t i = 0; i < formRows.size(); i++)
        {
            const FormRow& row = formRows[i];
            if ((row.kind == FormRow::kCommand && focus.kind == Focus::kCommand) ||
                (row.kind == FormRow::kParam && focus.pDesc && row.pDesc == focus.pDesc) ||
                (row.kind == FormRow::kUnknown && focus.entered >= 0 && row.entered == focus.entered))
            {
                focus.formRow = (int64_t)i;
                break;
            }
        }
    }

    wstring CLI_Editor::TypeSummary(const ParamDesc* pDesc)
    {
        wstring s;
        if (pDesc->IsAPath())
        {
            s = pDesc->MustHaveAnExistingFilePath() ? L"file" : (pDesc->MustHaveAnExistingFolderPath() ? L"folder" : L"path");
            if (pDesc->MustHaveAnExistingPath() || pDesc->MustHaveAnExistingFilePath() || pDesc->MustHaveAnExistingFolderPath())
                s += L" · must exist";
            else if (pDesc->MustNotHaveAnExistingPath())
                s += L" · must not exist";
        }
        else if (!pDesc->mAllowedStrings.empty())
        {
            wstring sChoices;
            for (const auto& sChoice : pDesc->mAllowedStrings)
                sChoices += (sChoices.empty() ? L"" : L" | ") + sChoice;
            s = sChoices.length() <= 48 ? sChoices : L"one of " + SH::FromIntW((int64_t)pDesc->mAllowedStrings.size());
        }
        else if (pDesc->mValueType == ParamDesc::kBool)
            s = L"on/off";
        else if (pDesc->mValueType == ParamDesc::kInt64 || pDesc->mValueType == ParamDesc::kFloat)
        {
            s = pDesc->mValueType == ParamDesc::kInt64 ? L"number" : L"decimal";
            bool bMin = pDesc->mValueType == ParamDesc::kInt64 ? pDesc->mnMinInt.has_value() : pDesc->mfMinFloat.has_value();
            bool bMax = pDesc->mValueType == ParamDesc::kInt64 ? pDesc->mnMaxInt.has_value() : pDesc->mfMaxFloat.has_value();
            if (bMin && bMax)
                s += L" " + pDesc->GetMinString() + L"–" + pDesc->GetMaxString();
            else if (bMin)
                s += L", " + pDesc->GetMinString() + L" or more";
            else if (bMax)
                s += L", up to " + pDesc->GetMaxString();
        }
        else
            s = L"text";

        if (pDesc->IsRequired())
            s += L" · required";
        return s;
    }

    int CLI_Editor::GetLineState(wstring& sWhy)
    {
        sWhy.clear();
        if (enteredParams.empty())
            return kLineEmpty;

        wstring sMode = CLP::GetMode();
        if (pCLP->IsMultiMode())
        {
            if (sMode.empty())
            {
                sWhy = L"needs a command";
                return kLineIncomplete;
            }
            if (!pCLP->IsRegisteredMode(sMode))
            {
                sWhy = L"unknown command";
                return kLineInvalid;
            }
        }

        // colored red on the line
        for (const auto& entered : enteredParams)
        {
            if (entered.mProcessingState != kSatisfied && entered.mProcessingState != kCommand && entered.mProcessingState != kCLPSetting)
            {
                sWhy = L"check " + entered.msRawText;
                return kLineInvalid;
            }
        }

        for (const auto& row : formRows)
        {
            if (row.kind == FormRow::kParam && row.pDesc->IsRequired() && row.entered < 0)
            {
                wstring sName = ParamName(row.pDesc);
                if (!sName.empty() && sName.back() == L':')
                    sName.pop_back();
                sWhy = L"needs " + sName;
                return kLineIncomplete;
            }
        }

        return kLineReady;
    }

    // fills in one of several candidates, remembering them so TAB can go on through the rest
    static void FillFromList(const Completion& c, size_t index)
    {
        tabCycle.completion = c;
        tabCycle.completion.current = -1;
        tabCycle.index = index;
        tabCycle.start = c.replaceStart;
        tabCycle.sFilled = c.candidates[index].sInsert;
        rawCommandBuf.ReplaceRange(c.replaceStart, c.replaceEnd, tabCycle.sFilled);
    }

    // The cursor's token and what TAB could fill in there. Between tokens it's the next positional
    // the line doesn't give yet, which the tooltip says but TAB has nothing for.
    bool CLI_Editor::ReadCompletion(Completion& c)
    {
        c = {};
        const wstring sLine = rawCommandBuf.GetText();
        int64_t cursor = rawCommandBuf.CoordToIndex(rawCommandBuf.mLocalCursorPos);

        // still going through what TAB found: the line has what it last filled in, the cursor after it
        if (tabCycle.start >= 0)
        {
            size_t n = tabCycle.sFilled.length();
            if (cursor == tabCycle.start + (int64_t)n && (size_t)tabCycle.start + n <= sLine.length() && sLine.compare((size_t)tabCycle.start, n, tabCycle.sFilled) == 0)
            {
                c = tabCycle.completion;
                c.replaceEnd = tabCycle.start + (int64_t)n;
                c.current = (int64_t)tabCycle.index;
                return true;
            }
            tabCycle.start = -1;
        }

        CommandSpan command;
        if (CommandAtCursor(sLine, cursor, command))
        {
            c.kind = Completion::kCommand;
            c.anchor = command.start;
            c.sToken = sLine.substr((size_t)command.start, (size_t)(command.end - command.start));
            c.replaceStart = command.start;
            c.replaceEnd = command.end;
            c.sTyped = command.sTyped;
            std::vector<Candidate> containing;
            for (const auto& sMode : availableModes)
            {
                Candidate candidate;
                candidate.sInsert = sMode;
                candidate.sDesc = pCLP->GetModeDescription(sMode);

                // "dir" stays in the list after "dir ", so ENTER there keeps it rather than taking "dir list"
                bool bComplete = !command.sComplete.empty() && SH::Compare(sMode, command.sComplete, false);
                if (!bComplete && !SH::StartsWith(sMode, c.sTyped, false))
                {
                    if (SH::Contains(sMode, c.sTyped, false))
                        containing.push_back(candidate);
                    continue;
                }
                if (bComplete || SH::Compare(sMode, c.sTyped, false))
                    c.exact = (int64_t)c.candidates.size();

                c.candidates.push_back(candidate);
            }
            c.candidates.insert(c.candidates.end(), containing.begin(), containing.end());
            c.bComplete = !command.sComplete.empty() || pCLP->IsRegisteredMode(pCLP->ResolveMode(c.sTyped));
            return true;
        }

        int64_t start = 0;
        int64_t end = 0;
        wstring sText;
        SpacedValue spaced;
        bool bSpaced = false;
        if (!rawCommandBuf.GetParameterUnderIndex(cursor, start, end, sText) || sText.empty())
        {
            if (enteredParams.empty())
                return false;

            // "-name value", or a "-name" at the end of the line whose value comes next
            const EnteredParam& last = enteredParams.back();
            ParamDesc* pValueDesc = nullptr;
            if (SpacedValueAt(sLine, cursor, spaced))
            {
                bSpaced = cursor >= spaced.start;
                pValueDesc = enteredParams[(size_t)spaced.entered].mpRelatedDesc;
            }
            else if (last.IsNamed() && last.msValue.empty() && !last.mbEmptyGiven && cursor > last.mRawCLI_StartIndex)
                pValueDesc = last.mpRelatedDesc;

            if (bSpaced)
            {
                start = spaced.start;
                end = spaced.end;
                sText = spaced.sText;
            }
            else if (pValueDesc)
            {
                c.kind = Completion::kNext;
                c.pDesc = pValueDesc;
                c.anchor = cursor;
                return true;
            }
        }

        if (sText.empty())
        {

            for (const auto& row : formRows)
            {
                if (row.kind == FormRow::kParam && !row.pDesc->IsNamed() && row.entered < 0)
                {
                    c.kind = Completion::kNext;
                    c.pDesc = row.pDesc;
                    c.anchor = cursor;
                    return true;
                }
            }
            return false;
        }

        c.anchor = start;
        c.sToken = sText;
        for (size_t i = 0; i < enteredParams.size(); i++)
        {
            if (enteredParams[i].mRawCLI_StartIndex == start && enteredParams[i].msRawText == sText)
                c.entered = (int64_t)i;
        }

        if (bSpaced)
            c.entered = spaced.entered;

        size_t colon = sText.find(L':');
        bool bOnName = colon == wstring::npos || cursor <= start + (int64_t)colon;
        wstring sName = sText.substr(0, colon);
        int64_t nameEnd = colon == wstring::npos ? end : start + (int64_t)colon + 1;     // with its ':', which a name filled in brings

        // a '-' starts a name, unless it's a negative number in a positional's slot
        bool bDash = !bSpaced && sText[0] == L'-' && !(c.entered >= 0 && enteredParams[(size_t)c.entered].IsPositional());

        // ones that only contain what's typed, listed after the ones that start with it
        std::vector<Candidate> containing;

        // true for one that starts with what's typed
        auto offer = [&](const wstring& sInsert, const wstring& sCandidate, const wstring& sDesc)
        {
            Candidate candidate;
            candidate.sInsert = sInsert;
            candidate.sDesc = sDesc;

            if (!SH::StartsWith(sCandidate, c.sTyped, false))
            {
                if (SH::Contains(sCandidate, c.sTyped, false))
                    containing.push_back(candidate);
                return false;
            }
            if (SH::Compare(sCandidate, c.sTyped, false))
                c.exact = (int64_t)c.candidates.size();

            c.candidates.push_back(candidate);
            return true;
        };

        // a value typed in full offers all of them, so TAB steps on to the next
        auto offerChoices = [&](const auto& choices)
        {
            bool bExact = false;
            for (const auto& sChoice : choices)
            {
                if (SH::Compare(sChoice, c.sTyped, false))
                    bExact = true;
            }

            wstring sTyped = c.sTyped;
            if (bExact)
                c.sTyped.clear();
            for (const auto& sChoice : choices)
            {
                if (offer(CLI_Parser::EncloseWhitespaces(sChoice), sChoice, L"") && bExact && SH::Compare(sChoice, sTyped, false))
                    c.exact = (int64_t)c.candidates.size() - 1;
            }
            c.sTyped = sTyped;
        };

        if (bSpaced && enteredParams[(size_t)spaced.entered].IsCLPSetting())
        {
            c.kind = Completion::kFlagValue;
            c.pFlag = FindCLPSetting(enteredParams[(size_t)spaced.entered].msKey);
            c.replaceStart = start;
            c.replaceEnd = end;
            c.sTyped = CLI_Parser::Unquote(sText);
            if (IsConfigFlag(c.pFlag))
                c.kind = Completion::kPath;
            else if (c.pFlag)
                offerChoices(CLPSettingChoices(*c.pFlag));
        }
        else if (!bSpaced && sText.starts_with(L"--") && bOnName)
        {
            c.kind = Completion::kFlagName;
            c.replaceStart = start;
            c.replaceEnd = nameEnd;
            c.sTyped = sName.substr(2);
            for (const auto& info : kCLPSettings)
            {
                bool bColon = info.kind != CLPSettingInfo::kToggle || colon != wstring::npos;   // keeping a value that's there
                offer(L"--" + wstring(info.name) + (bColon ? L":" : L""), info.name, info.usage);
            }
            c.pFlag = FindCLPSetting(c.sTyped);
        }
        else if (!bSpaced && sText.starts_with(L"--"))
        {
            c.kind = Completion::kFlagValue;
            c.pFlag = FindTypedCLPSetting(sText);
            c.replaceStart = start + (int64_t)colon + 1;
            c.replaceEnd = end;
            c.sTyped = CLI_Parser::Unquote(sText.substr(colon + 1));
            if (IsConfigFlag(c.pFlag))
                c.kind = Completion::kPath;
            else if (c.pFlag)
                offerChoices(CLPSettingChoices(*c.pFlag));
        }
        else if (bDash && bOnName)
        {
            c.kind = Completion::kName;
            c.replaceStart = start;
            c.replaceEnd = nameEnd;
            c.sTyped = sName.substr(1);
            for (const auto& row : formRows)
            {
                if (row.kind != FormRow::kParam || !row.pDesc->IsNamed())
                    continue;

                wstring sInsert = ParamName(row.pDesc);
                if (colon != wstring::npos && sInsert.back() != L':')
                    sInsert += L':';
                int64_t exactBefore = c.exact;
                if (offer(sInsert, row.pDesc->msName, row.pDesc->GetShortDescription()) && c.exact != exactBefore)
                    c.pDesc = row.pDesc;
            }
        }
        else if (OnEnvVar(sText, cursor - start))
        {
            // the %var% the token starts with (a path may follow it), each offered with its value
            c.kind = Completion::kEnvVar;
            size_t close = sText.find(L'%', 1);
            c.replaceStart = start;
            c.replaceEnd = close == wstring::npos ? end : start + (int64_t)close + 1;
            c.sTyped = sText.substr(1, close == wstring::npos ? wstring::npos : close - 1);
            for (const auto& kv : GetEnvVars())
                offer(L"%" + kv.first + L"%", kv.first, kv.second);
        }
        else
        {
            // a value, after a name's ':' or positional
            c.kind = Completion::kValue;
            c.pDesc = c.entered >= 0 ? enteredParams[(size_t)c.entered].mpRelatedDesc : nullptr;
            c.replaceStart = bDash ? start + (int64_t)colon + 1 : start;
            c.replaceEnd = end;
            c.sTyped = CLI_Parser::Unquote(sText.substr((size_t)(c.replaceStart - start)));
            if (c.pDesc && c.pDesc->IsAPath())
                c.kind = Completion::kPath;
            else if (c.pDesc)
                offerChoices(c.pDesc->mAllowedStrings);
        }

        c.candidates.insert(c.candidates.end(), containing.begin(), containing.end());

        switch (c.kind)
        {
        case Completion::kName:
            if (!c.pDesc && c.entered >= 0)
                c.pDesc = enteredParams[(size_t)c.entered].mpRelatedDesc;   // by its alias
            c.bComplete = c.pDesc != nullptr;
            break;
        case Completion::kFlagName:
            c.bComplete = c.pFlag != nullptr || (c.entered >= 0 && enteredParams[(size_t)c.entered].IsCLPSetting());
            break;
        case Completion::kValue:
            c.bComplete = c.exact >= 0 && (!c.pDesc || c.pDesc->DoesValueSatisfy(c.sTyped).state == Response::kOK);
            break;
        case Completion::kFlagValue:
        case Completion::kEnvVar:
            c.bComplete = c.exact >= 0;
            break;
        case Completion::kNone:
        case Completion::kCommand:
        case Completion::kPath:
        case Completion::kNext:
            break;
        }
        return true;
    }

    bool CLI_Editor::CompleteAtCursor(bool bBackwards, bool bStep)
    {
        if (rawCommandBuf.GetText() != mLastParsedText)
            ParseLine();

        Completion c;
        if (!ReadCompletion(c))
            return false;

        // complete and the only one it could be, so there's nothing to bring up
        if (!bStep && c.current < 0 && c.bComplete && c.exact >= 0 && c.candidates.size() == 1 &&
            rawCommandBuf.GetText().substr((size_t)c.replaceStart, (size_t)(c.replaceEnd - c.replaceStart)) == c.candidates[0].sInsert)
            return true;

        // TAB brings the tooltip back after ESC, or up when it's off in F3's config
        tipState.hidden = {};
        listDismissed = {};     // and the list a pick took down
        tipState.shown.anchor = c.anchor;
        tipState.shown.bBetween = c.kind == Completion::kNext;

        switch (c.kind)
        {
        case Completion::kCommand:
        case Completion::kName:
        case Completion::kFlagName:
        case Completion::kValue:
        case Completion::kFlagValue:
        case Completion::kEnvVar:
            break;
        case Completion::kNone:
        case Completion::kPath:
        case Completion::kNext:
            return false;
        }

        size_t n = c.candidates.size();
        if (n == 0)
            return true;    // nothing it could be, which the tooltip says

        if (c.current >= 0)
        {
            FillFromList(c, bBackwards ? (tabCycle.index + n - 1) % n : (tabCycle.index + 1) % n);
            ParseLine();
            return true;
        }

        wstring sReplaced = rawCommandBuf.GetText().substr((size_t)c.replaceStart, (size_t)(c.replaceEnd - c.replaceStart));
        if (n == 1 && !bStep)
        {
            if (sReplaced != c.candidates[0].sInsert)
            {
                rawCommandBuf.ReplaceRange(c.replaceStart, c.replaceEnd, c.candidates[0].sInsert);
                ParseLine();
            }
            return true;
        }

        // a complete one brings up its list, highlighted, for the next TAB to go on from
        if (!bStep && c.bComplete && c.exact >= 0)
        {
            FillFromList(c, (size_t)c.exact);
            ParseLine();
            return true;
        }

        // UP/DOWN move on from the one highlighted
        if (bStep)
        {
            size_t from = (size_t)c.Highlighted();
            FillFromList(c, bBackwards ? (from + n - 1) % n : (from + 1) % n);
            ParseLine();
            return true;
        }

        // as far as they all agree, then one at a time, starting after one that's typed in full
        wstring sCommon = CommonPrefix(c.candidates);
        if (sCommon.length() > sReplaced.length() && SH::StartsWith(sCommon, sReplaced, false) && sReplaced.find(L':') == wstring::npos && sCommon.find(L'"') == wstring::npos)
            rawCommandBuf.ReplaceRange(c.replaceStart, c.replaceEnd, sCommon);
        else if (c.exact >= 0)
            FillFromList(c, bBackwards ? ((size_t)c.exact + n - 1) % n : ((size_t)c.exact + 1) % n);
        else
            FillFromList(c, bBackwards ? n - 1 : 0);

        ParseLine();
        return true;
    }

    void CLI_Editor::AcceptCandidate()
    {
        if (rawCommandBuf.GetText() != mLastParsedText)
            ParseLine();

        // the highlighted one is already on the line; with none gone to yet, the one typed in
        // full or else the first, as a popup has the first match highlighted
        Completion c;
        if (ReadCompletion(c) && c.current < 0 && !c.candidates.empty())
        {
            size_t index = (size_t)c.Highlighted();
            wstring sReplaced = rawCommandBuf.GetText().substr((size_t)c.replaceStart, (size_t)(c.replaceEnd - c.replaceStart));
            if (sReplaced != c.candidates[index].sInsert)
            {
                rawCommandBuf.ReplaceRange(c.replaceStart, c.replaceEnd, c.candidates[index].sInsert);
                ParseLine();
            }
        }

        DismissList();
    }

    void CLI_Editor::DismissList()
    {
        if (rawCommandBuf.GetText() != mLastParsedText)
            ParseLine();

        tabCycle.start = -1;
        listDismissed = {};

        Completion c;
        if (ReadCompletion(c))
        {
            listDismissed.anchor = c.anchor;
            listDismissed.sToken = c.sToken;
        }
    }

    void CLI_Editor::ClickCandidate(int64_t candidate)
    {
        Completion c;
        if (!ReadCompletion(c) || candidate < 0 || candidate >= (int64_t)c.candidates.size())
            return;

        rawCommandBuf.ReplaceRange(c.replaceStart, c.replaceEnd, c.candidates[(size_t)candidate].sInsert);
        DismissList();
        gConsole.Invalidate();
    }

    // Over the token at the cursor, its arrow pointing down at it: what the field is, and what TAB
    // can fill in from what's typed. With a list it's a framed popup that has the keyboard; with
    // nothing to choose from it's only a note. Hidden while another popup has the keyboard.
    void CLI_Editor::BuildTooltip()
    {
        TooltipWin& tip = tooltipWin;
        tip.mbVisible = false;
        tip.msCaption.clear();
        tip.msTitle.clear();
        tip.mLines.clear();
        tip.mEntries.clear();
        tip.msHint.clear();
        tip.mCurrent = -1;
        tip.mLitStart = -1;
        tip.mLitEnd = -1;
        tip.mbNote = false;

        bool bPopup = popupListWin.mbVisible || popupFolderListWin.mbVisible || fieldEditWin.mbVisible;
#ifdef ENABLE_COMMAND_HISTORY
        bPopup |= historyWin.mbVisible;
#endif
        if (bPopup)
            return;

        if (openingLine.cursor >= 0)
        {
            if (tipState.shown.anchor < 0 && rawCommandBuf.GetText() == openingLine.sLine && rawCommandBuf.CoordToIndex(rawCommandBuf.mLocalCursorPos) == openingLine.cursor)
                return;
            openingLine.cursor = -1;
        }

        Completion c;
        if (!ReadCompletion(c))
        {
            tipState = {};
            return;
        }

        // nothing over what was just picked, until it's edited
        if (c.current < 0 && c.anchor == listDismissed.anchor)
        {
            if (c.sToken == listDismissed.sToken)
                return;
            listDismissed = {};
        }

        // hidden by ESC, or off until TAB, until the cursor moves on to another token
        TipSpot spot;
        spot.anchor = c.anchor;
        spot.bBetween = c.kind == Completion::kNext;
        if (tipState.hidden != spot)
            tipState.hidden = {};
        if (tipState.shown != spot)
            tipState.shown = {};
        if (tipState.hidden.anchor >= 0 || (!CLP::cle_tooltip && tipState.shown.anchor < 0))
            return;
        tipState.at = spot;

        int64_t conW = gConsole.Width();
        int64_t textW = std::clamp<int64_t>(conW - 4, 10, 72);     // inside the frame and a space each side
        ZAttrib text(FGOnly(ZAttrib(ANSI_DEFAULT)));
        ZAttrib subtle(FGOnly(ZAttrib(ANSI_SUBTLE)));
        ZAttrib warn(FGOnly(ZAttrib(ANSI_WARNING)));
        ZAttrib err(FGOnly(ZAttrib(ANSI_ERROR)));

        auto add = [&](const wstring& s, const ZAttrib& attrib)
        {
            if (s.empty())
                return;
            for (const auto& line : WrapText(s, textW))
                tip.mLines.emplace_back(line, attrib);
        };

        auto field = [&](const ParamDesc* pDesc)
        {
            wstring sName = ParamName(pDesc);
            if (!sName.empty() && sName.back() == L':')
                sName.pop_back();
            tip.msTitle = Style::Param.color_w() + sName + L"  " + Style::Subtle.color_w() + TypeSummary(pDesc);
            add(pDesc->GetShortDescription(), text);
        };

        auto flag = [&](const CLPSettingInfo* pFlag)
        {
            tip.msTitle = Style::Param.color_w() + L"--" + pFlag->name + L"  " + Style::Subtle.color_w() + L"parser option";
            add(pFlag->usage, text);
        };

        wstring sMode = pCLP->ResolveMode(CLP::GetMode());
        wstring sOwner = pCLP->IsRegisteredMode(sMode) ? sMode : fs::path(appName).stem().wstring();

        // what it could be, until it's complete; then only while TAB goes through them
        bool bList = !c.candidates.empty() && (c.current >= 0 || !c.bComplete);

        // a list of names is captioned like the popups, with the one typed in full explained over it
        bool bNameList = bList;
        bool bExplain = c.current < 0 && (c.exact >= 0 || c.bComplete);

        switch (c.kind)
        {
        case Completion::kCommand:
            if (bNameList)
                tip.msCaption = L"Commands";
            if (bExplain)
            {
                const wstring sCommand = c.exact >= 0 ? c.candidates[(size_t)c.exact].sInsert : pCLP->ResolveMode(c.sTyped);    // or its alias
                tip.msTitle = Style::Good.color_w() + sCommand + Style::Subtle.color_w() + L"  command";
                add(pCLP->GetModeDescription(sCommand), text);
            }
            if (c.candidates.empty() && !c.bComplete)
                add(L"No command contains \"" + c.sTyped + L"\".", err);
            break;

        case Completion::kName:
            if (bNameList)
                tip.msCaption = L"Parameters";
            if (bExplain && c.pDesc)
                field(c.pDesc);
            if (c.candidates.empty() && !c.bComplete)
                add(L"Not a parameter of " + sOwner + L".", warn);
            break;

        case Completion::kFlagName:
            if (bNameList)
                tip.msCaption = L"Options";
            if (bExplain && c.pFlag)
                flag(c.pFlag);
            if (c.candidates.empty() && !c.bComplete)
                add(L"Not a parser option.", warn);
            break;

        case Completion::kFlagValue:
            if (c.pFlag)
                flag(c.pFlag);
            else
            {
                tip.msTitle = Style::Warn.color_w() + c.sToken.substr(0, c.sToken.find(L':'));
                add(L"Not a parser option.", warn);
            }
            break;

        case Completion::kValue:
        case Completion::kPath:
            if (c.pFlag)
            {
                flag(c.pFlag);      // --config's file
                tip.msHint = L"TAB browse";
                break;
            }
            if (!c.pDesc)
            {
                tip.msTitle = Style::Warn.color_w() + c.sToken;
                add(c.sToken[0] == L'-' ? L"Not a parameter of " + sOwner + L"." : L"More positional parameters than " + sOwner + L" takes.", warn);
                break;
            }

            field(c.pDesc);
            if (c.entered >= 0)
            {
                // what's wrong with what's typed so far
                const EnteredParam& entered = enteredParams[(size_t)c.entered];
                wstring sValue = ExpandedValue(entered);
                Response response = c.pDesc->DoesValueSatisfy(sValue);
                if (!sValue.empty() && response.state != Response::kOK)
                    add(response.details, err);
            }
            if (c.candidates.empty() && c.pDesc->IsNamed() && !c.pDesc->IsRequired() && !c.pDesc->DefaultText().empty())
                add(L"Default: " + c.pDesc->DefaultText(), subtle);
            if (c.kind == Completion::kPath)
                tip.msHint = L"TAB browse";
            break;

        case Completion::kEnvVar:
        {
            // the variables and their values until one is typed in full; then what it expands to
            if (bNameList)
                tip.msCaption = L"Vars";
            if (bExplain || c.candidates.empty())
            {
                wstring sExpanded = ExpandEnvVars(c.sToken);
                tip.msTitle = Style::Param.color_w() + c.sToken + L"  " + Style::Subtle.color_w() + L"environment variable";
                if (sExpanded != c.sToken)
                    add(sExpanded, text);
                else
                    add(L"Not set.", warn);
            }
            break;
        }

        case Completion::kNext:
            field(c.pDesc);
            tip.msTitle = Style::Subtle.color_w() + L"next  " + tip.msTitle;
            break;

        case Completion::kNone:
            return;
        }

        if (bList && c.candidates.size() > 1)
            tip.msHint = L"↑↓ TAB";
        else if (bList)
            tip.msHint = L"TAB fill in";

        // just above the token's row, which a long line may have wrapped onto
        Rect lineArea;
        rawCommandBuf.GetArea(lineArea);
        Point at = rawCommandBuf.IndexToCoord(c.anchor);
        int64_t anchorX = at.x + lineArea.l;
        int64_t anchorY = std::max<int64_t>(at.y + lineArea.t, lineArea.t);

        int64_t maxRows = anchorY - 1;     // below the key bar

        ZAttrib tipBG(kAttribParamListBG);
        tipBG.SetBG(FocusTint().BG());

        if (!bList)
        {
            // a line or two of text, what's wrong ahead of what it is; nothing on it takes a key
            tip.mbNote = true;
            tip.msCaption.clear();
            if (!tip.msHint.empty())
                tip.msTitle += Style::Subtle.color_w() + L"   " + tip.msHint;

            const size_t kNoteLines = 2;
            if (tip.mLines.size() > kNoteLines && tip.mLines.back().second.FG() == err.FG())
                tip.mLines.erase(tip.mLines.begin() + 1, tip.mLines.end() - 1);
            if (tip.mLines.size() > kNoteLines)
            {
                tip.mLines.resize(kNoteLines);
                tip.mLines.back().first += L"…";
            }

            int64_t noteW = (int64_t)StripAnsiSequencesW(tip.msTitle).length();
            for (const auto& line : tip.mLines)
                noteW = std::max<int64_t>(noteW, (int64_t)line.first.length());
            noteW = std::min<int64_t>(noteW + 4, conW);

            // up a row, leaving room for the brace
            int64_t contentRows = (tip.msTitle.empty() ? 0 : 1) + (int64_t)tip.mLines.size();
            int64_t noteH = contentRows + 2;
            if (contentRows == 0 || noteH + 1 > maxRows || noteW < 8)
                return;

            // over the whole parameter, value included, or its first row when it wraps
            int64_t first = c.anchor;
            int64_t last = c.anchor;
            if (c.kind != Completion::kNext)
            {
                int64_t paramEnd = c.replaceEnd;
                if (c.entered >= 0 && c.entered < (int64_t)enteredParams.size())
                {
                    first = enteredParams[(size_t)c.entered].mRawCLI_StartIndex;
                    paramEnd = enteredParams[(size_t)c.entered].mRawCLI_EndIndex;
                }
                paramEnd = std::min<int64_t>(paramEnd, (int64_t)rawCommandBuf.GetText().length());

                while (first < c.anchor && rawCommandBuf.IndexToCoord(first).y != at.y)
                    first++;
                while (last + 1 < paramEnd && rawCommandBuf.IndexToCoord(last + 1).y == at.y)
                    last++;
            }
            tip.mBraceL = rawCommandBuf.IndexToCoord(first).x + lineArea.l;
            tip.mBraceR = rawCommandBuf.IndexToCoord(last).x + lineArea.l + 1;

            // centered over the brace's point
            int64_t pointX = (tip.mBraceL + tip.mBraceR - 1) / 2;
            int64_t noteL = std::clamp<int64_t>(pointX - noteW / 2, 0, std::max<int64_t>(0, conW - noteW));

            // colored as the line colors it; one still to come, by whether it's needed
            if (c.kind == Completion::kNext)
                tip.mState = c.pDesc && c.pDesc->IsRequired() ? warn : subtle;
            else if (c.kind == Completion::kCommand)
                tip.mState = c.bComplete ? ZAttrib(ANSI_GOOD) : err;
            else
            {
                bool bGood = false;
                if (c.entered >= 0 && c.entered < (int64_t)enteredParams.size())
                {
                    eParamProcessingState state = enteredParams[(size_t)c.entered].mProcessingState;
                    bGood = state == kSatisfied || state == kCommand || state == kCLPSetting;
                }
                tip.mState = bGood ? ZAttrib(ANSI_GOOD) : err;
            }

            tip.Clear(tipBG);
            tip.SetArea(Rect(noteL, anchorY - 1 - noteH, noteL + noteW, anchorY - 1));
            tip.mbVisible = true;
            return;
        }

        tip.Clear(tipBG);

        int64_t fixedRows = 2 + (tip.msTitle.empty() ? 0 : 1) + (int64_t)tip.mLines.size();     // the frame, the title and its lines
        while (fixedRows + 1 > maxRows && !tip.mLines.empty())     // and room for a candidate
        {
            tip.mLines.pop_back();
            fixedRows--;
        }
        if (fixedRows + 1 > maxRows)
            return;

        if (bList)
        {
            // as many as fit, keeping the current one in view, then how many more there are
            size_t n = c.candidates.size();
            size_t room = (size_t)(maxRows - fixedRows);
            size_t shown = n <= room ? n : std::max<size_t>(room - 1, 1);
            size_t highlighted = (size_t)c.Highlighted();
            size_t first = highlighted >= shown ? highlighted - shown + 1 : 0;

            for (size_t i = first; i < first + shown; i++)
            {
                TooltipWin::Entry entry;
                entry.sName = c.candidates[i].sInsert;
                if (!entry.sName.empty() && entry.sName.back() == L':')
                    entry.sName.pop_back();
                entry.sDesc = c.candidates[i].sDesc;
                entry.candidate = (int64_t)i;
                tip.mEntries.push_back(entry);
            }
            if (shown < n && shown < room)
            {
                TooltipWin::Entry more;
                more.sName = L"+" + to_wstring(n - shown) + L" more";
                tip.mEntries.push_back(more);
            }
            tip.mCurrent = c.Highlighted();
        }

        // as wide as what it says, up to where descriptions wrap
        int64_t contentW = std::max<int64_t>((int64_t)StripAnsiSequencesW(tip.msTitle).length(), (int64_t)tip.msCaption.length() + 2);
        for (const auto& line : tip.mLines)
            contentW = std::max<int64_t>(contentW, (int64_t)line.first.length());
        int64_t nameW = 0;
        int64_t descW = 0;
        for (const auto& entry : tip.mEntries)
        {
            nameW = std::max<int64_t>(nameW, (int64_t)entry.sName.length());
            descW = std::max<int64_t>(descW, (int64_t)entry.sDesc.length());
        }
        int64_t entriesW = nameW + (descW > 0 ? 2 + descW : 0);
        contentW = std::max<int64_t>(contentW, entriesW);
        contentW = std::max<int64_t>(contentW, (int64_t)tip.msHint.length() + 6);

        // wrapped text stops at textW to stay readable; a candidate row is one line, so its
        // description has the console's width before it's cut
        int64_t width = std::min<int64_t>(std::max<int64_t>(std::min<int64_t>(contentW, textW), entriesW) + 4, conW);
        if (width < 8)
            return;
        int64_t height = fixedRows + (int64_t)tip.mEntries.size();
        int64_t left = std::clamp<int64_t>(anchorX - 2, 0, std::max<int64_t>(0, conW - width));

        tip.mArrowX = std::clamp<int64_t>(anchorX - left, 1, width - 2);
        tip.SetArea(Rect(left, anchorY - height, left + width, anchorY));
        tip.mbVisible = true;

        // the token as it is now, which TAB may have just changed
        int64_t tokenStart = 0;
        int64_t tokenEnd = 0;
        wstring sToken;
        if (c.kind == Completion::kCommand)
        {
            tip.mLitStart = c.replaceStart;     // all of its words
            tip.mLitEnd = c.replaceEnd;
        }
        else if (c.kind != Completion::kNext && c.entered >= 0 && c.entered < (int64_t)enteredParams.size())
        {
            tip.mLitStart = enteredParams[(size_t)c.entered].mRawCLI_StartIndex;
            tip.mLitEnd = enteredParams[(size_t)c.entered].mRawCLI_EndIndex;
        }
        else if (c.kind != Completion::kNext && rawCommandBuf.GetParameterUnderIndex(c.anchor, tokenStart, tokenEnd, sToken))
        {
            tip.mLitStart = tokenStart;
            tip.mLitEnd = tokenEnd;
        }
    }

    void CLI_Editor::UpdateKeyBar()
    {
        // a popup has the keyboard, so none of these do anything until it closes
        bool bModal = popupListWin.mbVisible || popupFolderListWin.mbVisible || fieldEditWin.mbVisible;
#ifdef ENABLE_COMMAND_HISTORY
        bModal |= historyWin.mbVisible;
#endif
        KeyChip::State normal = bModal ? KeyChip::kDim : KeyChip::kNormal;

        // the app and command, then whether the line would run, or what a config load or save did
        wstring sMode = CLP::GetMode();
        keyBarWin.msLeft = Style::Title.color_w() + fs::path(appName).stem().wstring();
        if (pCLP->IsMultiMode() && !sMode.empty())
            keyBarWin.msLeft += Style::Subtle.color_w() + L" › " + (pCLP->IsRegisteredMode(sMode) ? Style::Good.color_w() + pCLP->ResolveMode(sMode) : Style::Err.color_w() + sMode);

        wstring sWhy;
        int state = GetLineState(sWhy);
        if (!sStatusMessage.empty())
            keyBarWin.msLeft += L"   " + sStatusMessage;
        else if (state == kLineReady)
            keyBarWin.msLeft += Style::Subtle.color_w() + L"   ENTER runs";
        else if (state != kLineEmpty)
            keyBarWin.msLeft += L"   " + (state == kLineInvalid ? Style::Err.color_w() : Style::Warn.color_w()) + sWhy;

        keyBarWin.mChips.clear();
        auto chip = [](const wchar_t* key, const wstring& label, int keycode, KeyChip::State chipState)
        {
            KeyChip c;
            c.key = key;
            c.label = label;
            c.keycode = keycode;
            c.state = chipState;
            keyBarWin.mChips.push_back(c);
        };

        chip(L"F1", L"Help", VK_F1, normal);
        chip(L"F2", L"Env", VK_F2, normal);
        chip(L"F3", L"Config", VK_F3, normal);
        chip(L"F4", L"Load", VK_F4, normal);
        chip(L"F5", L"Save", VK_F5, normal);
#ifdef ENABLE_COMMAND_HISTORY
        if (!commandHistory.empty())
        {
            // lit on an empty line, where UP is the likely next key
            bool bReady = !bModal && enteredParams.empty();
            chip(L"↑", L"History " + to_wstring(commandHistory.size()), VK_UP, bModal ? KeyChip::kDim : (bReady ? KeyChip::kLit : KeyChip::kNormal));
        }
#endif
        chip(L"ESC", L"Quit", VK_ESCAPE, normal);
    }

    void CLI_Editor::Layout()
    {
        int64_t w = gConsole.Width();

        Rect lineArea;
        rawCommandBuf.GetArea(lineArea);

        keyBarWin.SetArea(Rect(0, 0, w, 1));
        paramListBuf.SetArea(Rect(0, 1, w, std::max<int64_t>(1, lineArea.t)));
    }

    void CLI_Editor::DrawToScreen()
    {
        // a list taking typing, into its own entry or the line, keeps the cursor
        bool bListTyping = popupListWin.HasEntry() || rawCommandBuf.mbContextPopup;
#ifdef ENABLE_COMMAND_HISTORY
        gConsole.SetCursorVisible(!helpTableWin.mbVisible && (!popupListWin.mbVisible || bListTyping) && !historyWin.mbVisible);
#else
        gConsole.SetCursorVisible(!helpTableWin.mbVisible && (!popupListWin.mbVisible || bListTyping));
#endif

        if (helpTableWin.mbVisible)
        {
            helpTableWin.Paint(gConsole.BackBuffer());
        }
        else
        {
            // what's in focus decides the form's highlighted row and the token tinted on the line
            BuildFormRows();
            ComputeFocus();
            UpdateKeyBar();
            Layout();

            keyBarWin.Paint(gConsole.BackBuffer());
            paramListBuf.Paint(gConsole.BackBuffer());
            rawCommandBuf.Paint(gConsole.BackBuffer());

            BuildTooltip();

            // Dim everything under a popup or the tooltip so it stands out. Not the theme list,
            // which is there to show the theme.
            bool bPopup = (popupListWin.mbVisible && !formTarget.bTheme) || popupFolderListWin.mbVisible || fieldEditWin.mbVisible;
#ifdef ENABLE_COMMAND_HISTORY
            bPopup |= historyWin.mbVisible;
#endif
            bool bTipDims = tooltipWin.mbVisible && tooltipWin.mLitStart >= 0;
            if (bPopup || bTipDims)
            {
                // what's being edited on the line stays lit: the part a list completing it
                // replaces, or the token the tooltip is about
                tConsoleBuffer& backBuf = gConsole.BackBuffer();
                int64_t conW = gConsole.Width();
                std::vector<bool> lit(backBuf.size(), false);
                bool bLineTarget = (popupListWin.mbVisible && rawCommandBuf.mbContextPopup) || (popupFolderListWin.mbVisible && !popupFolderListWin.mOnChoose);

                IndexSelection sel(rawCommandBuf.mTextSelection);
                if (bTipDims)
                    sel.Set(tooltipWin.mLitStart, tooltipWin.mLitEnd);
                if ((bLineTarget || bTipDims) && sel.Valid())
                {
                    sel.Normalize();
                    Rect lineArea;
                    rawCommandBuf.GetArea(lineArea);
                    for (int64_t i = sel.start; i < sel.end; i++)
                    {
                        Point p = rawCommandBuf.IndexToCoord(i);
                        int64_t x = p.x + lineArea.l;
                        int64_t y = p.y + lineArea.t;
                        if (p.y >= 0 && y < lineArea.b && x >= 0 && x < conW && y * conW + x < (int64_t)lit.size())
                            lit[(size_t)(y * conW + x)] = true;
                    }
                }

                const uint32_t kDim = 96;   // out of 256
                for (size_t cell = 0; cell < backBuf.size(); cell++)
                {
                    if (lit[cell])
                        continue;
                    ZAttrib& at = backBuf[cell].attrib;
                    at.r  = (uint8_t)((at.r  * kDim) >> 8);
                    at.g  = (uint8_t)((at.g  * kDim) >> 8);
                    at.b  = (uint8_t)((at.b  * kDim) >> 8);
                    at.br = (uint8_t)((at.br * kDim) >> 8);
                    at.bg = (uint8_t)((at.bg * kDim) >> 8);
                    at.bb = (uint8_t)((at.bb * kDim) >> 8);
                }
            }

            tooltipWin.Paint(gConsole.BackBuffer());
            popupListWin.Paint(gConsole.BackBuffer());
            popupFolderListWin.Paint(gConsole.BackBuffer());
            fieldEditWin.Paint(gConsole.BackBuffer());

#ifdef ENABLE_COMMAND_HISTORY
            historyWin.Paint(gConsole.BackBuffer());
#endif

        }

        bool bChanges = gConsole.Render();

        if (bChanges)
        {
            if (fieldEditWin.mbVisible)
                fieldEditWin.RefreshCursorPos();
            else if (popupFolderListWin.mbVisible)
                popupFolderListWin.RefreshCursorPos();
            else if (popupListWin.mbVisible && popupListWin.HasEntry())
                popupListWin.RefreshCursorPos();
            else
                rawCommandBuf.UpdateCursorPos(rawCommandBuf.mLocalCursorPos);
        }
    }

    void CLI_Editor::UpdateParams()
    {
        // the theme list shows each theme as the selection reaches it, by key or wheel
        if (formTarget.bTheme && popupListWin.mbVisible)
        {
            wstring sTheme = popupListWin.GetSelection();
            if (!sTheme.empty() && sTheme != Style::current_color_scheme.name)
                ApplyTheme(sTheme);
        }

        // closed before acting on it, since choosing from the options menu opens the popup again for that flag
        bool bPopupDone = popupListWin.mbDone;
        bool bPopupCanceled = popupListWin.mbCanceled;
        wstring sChosen = bPopupDone ? popupListWin.GetSelection() : wstring();
        if (bPopupDone || bPopupCanceled)
        {
            popupListWin.SetVisible(false);
            popupListWin.mbDone = false;
            popupListWin.mbCanceled = false;
        }
        if (!popupListWin.mbVisible && rawCommandBuf.mbContextPopup)
            SetLineContext(false);

        if (bPopupDone)
        {
            if (formTarget.bTheme)
            {
                if (!sChosen.empty())
                {
                    ApplyTheme(sChosen);
                    formTarget.sThemeBefore = sChosen;     // kept, so closing doesn't put the old one back
#ifdef ENABLE_COMMAND_HISTORY
                    SaveHistory();
#endif
                }
                CloseFormEdit();
            }
            else if (formTarget.bConfig)
            {
                CloseFormEdit();
                if (sChosen == L"Theme")
                {
                    ShowThemes();
                }
                else if (sChosen == kTooltipSetting)
                {
                    // stays up, showing it switched
                    CLP::cle_tooltip = !CLP::cle_tooltip;
#ifdef ENABLE_COMMAND_HISTORY
                    SaveHistory();
#endif
                    ShowConfig(sChosen);
                }
            }
            else if (formTarget.bCLPMenu)
            {
                FormTarget menu = formTarget;
                CloseFormEdit();
                const CLPSettingInfo* pChosen = FindTypedCLPSetting(sChosen);

                // a "--" being typed becomes the chosen flag, which then takes its value in place;
                // a flag already there is edited as it is
                wstring sText = rawCommandBuf.GetText();
                if (pChosen && menu.typedStart >= 0 && FindTypedCLPSetting(menu.sTyped) != pChosen &&
                    sText.compare((size_t)menu.typedStart, menu.sTyped.length(), menu.sTyped) == 0)
                {
                    rawCommandBuf.AddUndoEntry();
                    sText.replace((size_t)menu.typedStart, menu.sTyped.length(), wstring(L"--") + pChosen->name);
                    rawCommandBuf.ReplaceText(sText);
                    DismissList();

                    if (pChosen->kind == CLPSettingInfo::kToggle)
                        pChosen = nullptr;      // on by being there
                }

                if (pChosen)
                    EditCLPSetting(pChosen->name, menu.x, menu.y);
            }
            else if (formTarget.bActive)
            {
                ApplyFormValue(sChosen);
            }
            else
            {
                rawCommandBuf.AddUndoEntry();
                rawCommandBuf.HandlePaste(sChosen);
                DismissList();
            }
        }
        else if (bPopupCanceled && formTarget.bActive)
        {
            CloseFormEdit();
        }


        if (mLastParsedText != rawCommandBuf.GetText())
            ParseLine();
    }

    void CLI_Editor::ParseLine()
    {
        gConsole.Invalidate();
        mLastParsedText = rawCommandBuf.GetText();
        enteredParams = pCLP->ParamsFromText(mLastParsedText);
        availableNamedParams = GetCLPNamedParamsForMode(CLP::GetMode());
    }

    Response CLI_Editor::Edit(int argc, wchar_t* argv[], std::wstring& outEditedCommandLine)
    {
        tWStringList params(CLI_Parser::ToList(argc-1, argv));    // first convert to param array then to a wstring which will enclose parameters with whitespaces
        return Edit(CLI_Parser::ToEnclosedString(params), outEditedCommandLine);
    }

    bool CLI_Editor::UpdateFromConsoleSize(bool bForce)
    {
        if (gConsole.Update(bForce))
        {
            int64_t w = gConsole.Width();
            int64_t h = gConsole.Height();

            if (w < 1)
                w = 1;
            if (h < 8)
                h = 8;

            // the key bar, form and card are laid out around the line each frame (see Layout)
            rawCommandBuf.Clear(0xff000000ffffffff);
            rawCommandBuf.SetArea(Rect(0, h - 4, w, h));
            rawCommandBuf.SetEnableFrame(false);

            helpTableWin.SetArea(Rect(0, 0, w, h));
            helpTableWin.UpdateCaptions();

            ApplyColors();

            popupListWin.mMinWidth = 32;
            popupListWin.positionCaption[WinBase::Position::RB] = L"[UP/DOWN][ENTER-Select][ESC-Cancel]";

            // left to the main loop, which parses the line before drawing; drawing here would mark
            // the screen valid with the form and card built from a stale parse
            gConsole.Invalidate();
            return true;
        }

        return false; // no changes
    }

    void CLI_Editor::ShowHelp()
    {
        helpTableWin.Init(Rect(0, 0, gConsole.Width(), gConsole.Height()));
        helpTableWin.Clear(ANSI_PANEL_BG);
        gConsole.Invalidate();

        Rect drawArea;
        helpTableWin.GetInnerArea(drawArea);
        ASSERT(drawArea.r - drawArea.l - 2 > 0);

        Table& t = helpTableWin.mTable;
        t.SetBorderStyle(L"", ANSI_BORDER);
        t.tableStyle.color = SH::to_wide(ANSI_DEFAULT + ANSI_PANEL_BG);
        t.Clear();

        if (pCLP)
        {
            wstring sMode = CLP::GetMode();

            pCLP->GetHelpTable(sMode, t);

            if (pCLP->IsRegisteredMode(sMode))
            {
                helpTableWin.positionCaption[WinBase::Position::LT] = L"Help for \"" + sMode + L"\"";
            }
            else
            {
                helpTableWin.positionCaption[WinBase::Position::LT] = appName.empty() ? L"General Help" : fs::path(appName).stem().wstring() + L" Help";
            }
        }


        // Short key/description rows in titled groups: only the description wraps.
        auto Item = [&t](const wstring& sKey, const wstring& sWhat)
        {
            t.AddRow({ Cell::Label(sKey, Style::Param.color_w()), Cell(sWhat, Style(Style::Default.color_w(), Style::LEFT, Style::WORD_WRAP)) });
        };
        auto Group = [&t](const wstring& sTitle)
        {
            t.AddSeparator(Style::Subsection, { L" " + sTitle + L" ", L"" });
        };

        t.AddSeparator();       // closes Additional Help's box; the gap starts this one
        t.AddGap();
        t.AddSeparator(Style::Section, { L" Interactive Editor Help " });
        t.AddRow(L"Edit the command line with contextual auto-complete popups.");

        Group(L"Reading the line");
        Item(L"Parameters",     L"Listed above; defaults dimmed.");
        Item(L"Tooltip",        L"Over the token being typed: what it is, and what TAB can fill in.");
        Item(L"Prompt color",   L"Green ready, orange missing something, red wrong.");

        Group(L"Typing");
        Item(L"[TAB]",          L"Completes \"-\" names, \"--\" options, the command, %var% and fixed choices. With several, fills in as far as they agree, then steps through them.");
        Item(L"[SHIFT+TAB]",    L"Steps back.");
        Item(L"[UP/DOWN]",      L"Move through the list while the tooltip shows it.");
        Item(L"[ENTER]",        L"Takes the highlighted entry (or the first). On a path, opens the folder list.");
        Item(L"[ESC]",          L"Leaves the line as it was and hides the popup until the cursor moves to another parameter.");
        Item(L"\"--\" [TAB]",   L"The \"--\" options such as --verbose and --cols (or right click the parameters).");

        Group(L"Clicking a parameter");
        Item(L"Command, choice",L"A list: type to jump to a match, UP/DOWN to move, TAB or ENTER to take it.");
        Item(L"Flag",           L"Toggles.");
        Item(L"Anything else",  L"An edit box (right click pastes).");
        Item(L"Default",        L"Setting a named parameter back to its default takes it off the line.");

        Group(L"Folder list (path parameters)");
        Item(L"Path",           L"Type or paste along the bottom; the list follows it.");
        Item(L"[TAB]",          L"Completes the name being typed, again for the next match (SHIFT+TAB back).");
        Item(L"[ENTER]",        L"Opens a folder named in the path; on the folder shown (path ends in a separator), a file or a new name, chooses it.");
        Item(L"[CTRL+ENTER]",   L"Chooses a named folder without opening it.");
        Item(L"[CTRL+BACKSPACE]", L"Up a folder.");

        Group(L"Keys");
        Item(L"[F1]",           L"This help, or the command's own if the first parameter is one.");
        Item(L"[F2]",           L"Environment variables.");
        Item(L"[F3]",           L"Theme (previewed as you move) and whether the auto-complete popup shows on its own. Remembered.");
        Item(L"[F4]",           L"Load a json config onto the line; what the line already sets is kept.");
        Item(L"[F5]",           L"Save the line's settings to a json config. Neither F4 nor F5 runs the line.");
        Item(L"[SHIFT+LEFT/RIGHT]", L"Select characters.");
        Item(L"[SHIFT+CTRL+LEFT/RIGHT]", L"Select words.");
        Item(L"[CTRL+A]",       L"Select all.");
        Item(L"[CTRL+C/V]",     L"Copy / paste.");
        Item(L"[CTRL+Z]",       L"Undo.");
#ifdef ENABLE_COMMAND_HISTORY
        Item(L"[UP]",           L"Command history (cursor on the top line). In it, ENTER loads, DEL deletes.");
#endif
        t.SetBorderStyle(L"", ANSI_BORDER);


        helpTableWin.UpdateCaptions();
    }

#ifdef _WIN64
    void PrintConsoleInputMode(DWORD mode)
    {
        zout << L"Console Input Mode: 0x" << std::hex << mode << std::dec << std::endl;

        if (mode & ENABLE_PROCESSED_INPUT)          zout << L"  ENABLE_PROCESSED_INPUT" << std::endl;
        if (mode & ENABLE_LINE_INPUT)               zout << L"  ENABLE_LINE_INPUT" << std::endl;
        if (mode & ENABLE_ECHO_INPUT)               zout << L"  ENABLE_ECHO_INPUT" << std::endl;
        if (mode & ENABLE_WINDOW_INPUT)             zout << L"  ENABLE_WINDOW_INPUT" << std::endl;
        if (mode & ENABLE_MOUSE_INPUT)              zout << L"  ENABLE_MOUSE_INPUT" << std::endl;
        if (mode & ENABLE_INSERT_MODE)              zout << L"  ENABLE_INSERT_MODE" << std::endl;
        if (mode & ENABLE_QUICK_EDIT_MODE)          zout << L"  ENABLE_QUICK_EDIT_MODE" << std::endl;
        if (mode & ENABLE_EXTENDED_FLAGS)           zout << L"  ENABLE_EXTENDED_FLAGS" << std::endl;
        if (mode & ENABLE_AUTO_POSITION)            zout << L"  ENABLE_AUTO_POSITION" << std::endl;
        if (mode & ENABLE_VIRTUAL_TERMINAL_INPUT)   zout << L"  ENABLE_VIRTUAL_TERMINAL_INPUT" << std::endl;
        zout << std::endl;
    }
#endif // _WIN64




    bool CLI_Editor::OnKey(int keycode, wchar_t c)
    {
        gConsole.Invalidate();
        sStatusMessage.clear();
        paramListBuf.ClearHover();      // focus goes back to what's being typed

        if (popupListWin.mbVisible)
        {
            if (rawCommandBuf.mbContextPopup)
                return rawCommandBuf.OnContextKey(keycode, c);
            return popupListWin.OnKey(keycode, c);
        }
        else if (fieldEditWin.mbVisible)
        {
            return fieldEditWin.OnKey(keycode, c);
        }
#ifdef ENABLE_COMMAND_HISTORY
        else if (historyWin.mbVisible)
        {
            historyWin.OnKey(keycode, c);
        }
#endif
        else if (popupFolderListWin.mbVisible)
        {
            return popupFolderListWin.OnKey(keycode, c);
        }
        else if (helpTableWin.mbVisible)
        {
            return helpTableWin.OnKey(keycode, c);
        }
        else
        {
            if (keycode == VK_F1)
            {
                ShowHelp();
                return true;
            }
            else if (keycode == VK_F2)
            {
                ShowEnvVars();
                return true;
            }
            else if (keycode == VK_F3)
            {
                ShowConfig();
                return true;
            }
            else if (keycode == VK_F4)
            {
                OpenConfigLoad();
                return true;
            }
            else if (keycode == VK_F5)
            {
                OpenConfigSave();
                return true;
            }
            else if ((keycode == VK_UP || keycode == VK_DOWN) && tooltipWin.mbVisible && !tooltipWin.mEntries.empty())
            {
                // the tooltip's list takes UP/DOWN as the popups do, filling in as it goes
                CompleteAtCursor(keycode == VK_UP, true);
                return true;
            }
            else if (keycode == VK_RETURN && tooltipWin.mbVisible && !tooltipWin.mEntries.empty())
            {
                // takes the choice rather than running the line, which the next ENTER does
                AcceptCandidate();
                return true;
            }
            else if (keycode == VK_ESCAPE && tooltipWin.mbVisible && !tooltipWin.mEntries.empty())
            {
                // hides the list rather than leaving the editor
                tipState.hidden = tipState.at;
                tipState.shown = {};
                return true;
            }
            else if (keycode == VK_RETURN && LineIsMissingSomething())
            {
                return true;    // which the key bar now points out
            }
            else
            {
                return rawCommandBuf.OnKey(keycode, c);
            }
        }

        return true;
    }

#ifdef ENABLE_COMMAND_HISTORY
    bool ParamListWin::OnKey(int keycode, wchar_t c)
    {
        if (!pCLE)
            return false;

        // the top bar advertises UP for the picker, but clicking that button shouldn't depend on
        // where the cursor happens to be in the command line
        if (keycode == VK_UP)
        {
            ShowHistoryPicker();
            return true;
        }

        return pCLE->OnKey(keycode, c);
    }
#else
    bool ParamListWin::OnKey(int keycode, wchar_t c)
    {
        return pCLE ? pCLE->OnKey(keycode, c) : false;
    }
#endif

    // true, with the reason highlighted on the key bar, when the line isn't all there to run yet
    bool CLI_Editor::LineIsMissingSomething()
    {
        if (rawCommandBuf.GetText() != mLastParsedText)
            ParseLine();
        BuildFormRows();

        wstring sWhy;
        if (GetLineState(sWhy) != kLineIncomplete)
            return false;

        // "?" and the flags that act on their own run without the rest, and --config may supply it
        for (const auto& entered : enteredParams)
        {
            if (entered.msRawText == L"?")
                return false;
            if (entered.IsCLPSetting())
            {
                const CLPSettingInfo* pInfo = FindCLPSetting(entered.msKey);
                if (!pInfo || wstring(pInfo->name) == L"config")
                    return false;
            }
        }

        sStatusMessage = Style::Highlight.color_w() + Style::Highlight_bg.color_w() + L" " + sWhy + L" ";
        return true;
    }

    void CLI_Editor::UpdateModalWindows()
    {
        popupFolderListWin.UpdateScan();

        // the form's field edit hands back its value rather than editing the line itself
        if (fieldEditWin.mbDone)
            ApplyFormValue(fieldEditWin.GetText(), true);
        else if (fieldEditWin.mbCanceled)
            CloseFormEdit();

        if (popupFolderListWin.mbCanceled)
        {
            popupFolderListWin.mbCanceled = false;
            if (formTarget.bActive)
                CloseFormEdit();
            else
                rawCommandBuf.ClearSelection();     // what choosing would have replaced
        }

#ifdef ENABLE_COMMAND_HISTORY
        // not gated on mbVisible: selecting an entry hides the window as it sets mbDone
        if (historyWin.mbDone)
        {
            rawCommandBuf.AddUndoEntry();
            // with a space after, so the cursor isn't left on the last parameter as if editing it
            wstring sCommand = historyWin.GetSelection();
            if (!sCommand.empty() && !iswblank(sCommand.back()))
                sCommand += L' ';
            if (!sCommand.empty())
            {
                rawCommandBuf.mTextSelection.Set(0, (int64_t)rawCommandBuf.mText.length());
                rawCommandBuf.HandlePaste(sCommand);
            }
            rawCommandBuf.ClearSelection();
            DismissList();
            historyWin.SetVisible(false);
            historyWin.mbDone = false;
            historyWin.mbCanceled = false;
        }
        else if (historyWin.mbCanceled)
        {
            rawCommandBuf.ClearSelection();
            historyWin.SetVisible(false);
            historyWin.mbDone = false;
            historyWin.mbCanceled = false;
        }
#endif
    }

    bool CLI_Editor::OnMouse(MOUSE_EVENT_RECORD event)
    {
        Point coord(event.dwMousePosition.X, event.dwMousePosition.Y);

        gConsole.OnMouse(coord);    // recording for global access

        if (!paramListBuf.IsOver(coord.x, coord.y))
            paramListBuf.ClearHover();
        if (!popupFolderListWin.IsOver(coord.x, coord.y))
            popupFolderListWin.ClearHover();

        if (helpTableWin.IsOver(coord.x, coord.y))
        {
            return helpTableWin.OnMouse(event);
        }

        if (fieldEditWin.IsOver(coord.x, coord.y))
        {
            return fieldEditWin.OnMouse(event);
        }

        // a click away from whatever the form opened closes it, as it would a menu
        bool bPress = (event.dwEventFlags == 0 || event.dwEventFlags == DOUBLE_CLICK) && event.dwButtonState != 0;
        if (bPress && !sStatusMessage.empty())
        {
            sStatusMessage.clear();
            gConsole.Invalidate();
        }
        if (bPress && formTarget.bActive && !popupListWin.IsOver(coord.x, coord.y) && !popupFolderListWin.IsOver(coord.x, coord.y))
        {
            popupListWin.SetVisible(false);
            popupFolderListWin.SetVisible(false);
            CloseFormEdit();
            return true;
        }

        // and so does one away from any other popup, rather than reaching what's under it
        bool bOverPopup = popupListWin.IsOver(coord.x, coord.y) || popupFolderListWin.IsOver(coord.x, coord.y);
        bool bPopupUp = popupListWin.mbVisible || popupFolderListWin.mbVisible;
#ifdef ENABLE_COMMAND_HISTORY
        bOverPopup |= historyWin.IsOver(coord.x, coord.y);
        bPopupUp |= historyWin.mbVisible;
#endif
        if (bPress && bPopupUp && !bOverPopup)
        {
            return OnKey(VK_ESCAPE, 0);
        }

        if (popupListWin.IsOver(coord.x, coord.y))
        {
            return popupListWin.OnMouse(event);
        }

#ifdef ENABLE_COMMAND_HISTORY
        if (historyWin.IsOver(coord.x, coord.y))
        {
            return historyWin.OnMouse(event);
        }
#endif

        if (popupFolderListWin.IsOver(coord.x, coord.y))
        {
            return popupFolderListWin.OnMouse(event);
        }

        if (keyBarWin.IsOver(coord.x, coord.y))
        {
            return keyBarWin.OnMouse(event);
        }

        if (tooltipWin.IsOver(coord.x, coord.y) && !tooltipWin.mbNote)
        {
            paramListBuf.ClearHover();
            return tooltipWin.OnMouse(event);
        }

        if (paramListBuf.IsOver(coord.x, coord.y))
        {
            return paramListBuf.OnMouse(event);
        }

        if (rawCommandBuf.IsOver(coord.x, coord.y))
        {
            return rawCommandBuf.OnMouse(event);
        }

        return false;
    }


    // Linux terminal input parsing: ParseSGRMouse / ParseLinuxBytes / LinuxEvent
    // are defined in CLI_Common.cpp and declared in CLI_Common.h.

    Response CLI_Editor::Edit(const wstring& sCommandLine, std::wstring& outEditedCommandLine)
    {
        if (!gConsole.Init())
        {
            return Response::kError;
        }

        int64_t w = gConsole.Width();
        int64_t h = gConsole.Height();


#ifdef _WIN64
        INPUT_RECORD inputRecord[128];
        DWORD numEventsRead;
#endif




        popupListWin.Init(Rect(w / 4, h / 4, w * 3 / 4, h * 3 / 4));
        popupListWin.SetVisible(false);

#ifdef ENABLE_COMMAND_HISTORY
        historyWin.Init(Rect(w / 4, h / 4, w * 3 / 4, h * 3 / 4));
        historyWin.SetVisible(false);
        LoadHistory();
#endif

        popupFolderListWin.Init(Rect(w / 4, h / 4, w * 3 / 4, h * 3 / 4));
        popupFolderListWin.SetVisible(false);

         

        rawCommandBuf.SetEnableFrame(false);
        rawCommandBuf.Init(Rect(0, h - 4, w, h));
        rawCommandBuf.SetVisible();


        if (!sCommandLine.empty())
        {
            rawCommandBuf.SetText(sCommandLine);
        }

        keyBarWin.Init(Rect(0, 0, w, 1));
        keyBarWin.SetEnableFrame(false);
        paramListBuf.Init(Rect(0, 1, w, h - 6));
        paramListBuf.SetEnableFrame(false);
        tooltipWin.Init(Rect(0, 0, 1, 1));    // placed over the token each frame
        tooltipWin.SetEnableFrame(false);
        tooltipWin.SetVisible(false);

        UpdateFromConsoleSize(true);

        openingLine = {};
        tipState = {};
        listDismissed = {};
        tabCycle.start = -1;
        if (!sCommandLine.empty())
        {
            openingLine.sLine = rawCommandBuf.GetText();
            openingLine.cursor = rawCommandBuf.CoordToIndex(rawCommandBuf.mLocalCursorPos);
        }


        // for longer and longer idles when the application has no activity
        const uint64_t kIdleInc = 1000;
        const uint64_t kIdleMin = 100;
        const uint64_t kIdleMax = 250000; // 250ms

        uint64_t idleSleep = kIdleMin;

        // what a key or click did takes effect before the next one's handled, since several can come at once
        auto afterInput = [this]()
        {
            UpdateModalWindows();
            UpdateParams();
            BuildFormRows();
            BuildTooltip();
        };

        while (!rawCommandBuf.mbDone && !rawCommandBuf.mbCanceled)
        {

            UpdateFromConsoleSize();
            UpdateModalWindows();
            UpdateParams();
            bool bScrolling = ScrollBar::TickActive();
            if (gConsole.Invalid())
            {
                DrawToScreen();
                gConsole.Render();
                idleSleep = kIdleMin;
            }
            else
            {
                idleSleep += kIdleInc;
            }

            if ((bScrolling || popupFolderListWin.Scanning()) && idleSleep > ScrollBar::kTickSleepUs)
                idleSleep = ScrollBar::kTickSleepUs;    // a listing coming in shows without waiting out a long idle

#ifdef _WIN64
            // Check for hotkey events (Ctrl+V / Shift+Insert paste)
            MSG msg;
            if (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_HOTKEY && (msg.wParam == CTRL_V_HOTKEY || msg.wParam == SHIFT_INSERT_HOTKEY))
                {
                    bool bHistoryUp = false;
#ifdef ENABLE_COMMAND_HISTORY
                    bHistoryUp = historyWin.mbVisible;
#endif
                    if (popupFolderListWin.mbVisible)
                    {
                        popupFolderListWin.Paste(GetTextFromClipboard());
                    }
                    else if (popupListWin.mbVisible && popupListWin.HasEntry())
                    {
                        popupListWin.Paste(GetTextFromClipboard());
                    }
                    else if (popupListWin.mbVisible && rawCommandBuf.mbContextPopup)
                    {
                        // typed into the line, which its list follows
                        rawCommandBuf.ClearSelection();
                        rawCommandBuf.AddUndoEntry();
                        rawCommandBuf.HandlePaste(GetTextFromClipboard());
                        rawCommandBuf.RefreshContext();
                    }
                    else if (!popupListWin.mbVisible && !helpTableWin.mbVisible && !bHistoryUp)
                    {
                        WinTextEdit& target = fieldEditWin.mbVisible ? (WinTextEdit&)fieldEditWin : (WinTextEdit&)rawCommandBuf;
                        target.AddUndoEntry();
                        target.HandlePaste(GetTextFromClipboard());
                    }
                    gConsole.Invalidate();
                    afterInput();
                }
                else
                {
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
                idleSleep = kIdleMin;
            }

            DWORD numEventsAvailable;
            if (GetNumberOfConsoleInputEvents(gConsole.InputHandle(), &numEventsAvailable) && numEventsAvailable > 0)
            {
                if (ReadConsoleInput(gConsole.InputHandle(), inputRecord, 128, &numEventsRead) && numEventsRead > 0)
                {
                    for (DWORD i = 0; i < numEventsRead && !rawCommandBuf.mbDone && !rawCommandBuf.mbCanceled; i++)
                    {
                        if (inputRecord[i].EventType == MOUSE_EVENT)
                        {
                            OnMouse(inputRecord[i].Event.MouseEvent);
                            if (inputRecord[i].Event.MouseEvent.dwEventFlags != MOUSE_MOVED && i + 1 < numEventsRead)
                            {
                                UpdateModalWindows();
                                UpdateParams();
                            }
                        }
                        else if (inputRecord[i].EventType == KEY_EVENT && inputRecord[i].Event.KeyEvent.bKeyDown)
                        {
                            OnKey(inputRecord[i].Event.KeyEvent.wVirtualKeyCode, inputRecord[i].Event.KeyEvent.uChar.UnicodeChar);
                            if (i + 1 < numEventsRead)
                                afterInput();
                        }
                        else if (inputRecord[i].EventType == FOCUS_EVENT)
                        {
                            gConsole.SetConsoleHasFocus(inputRecord[i].Event.FocusEvent.bSetFocus != 0);
                        }
                    }
                }
                idleSleep = kIdleMin;
            }

            if (idleSleep < kIdleMin) idleSleep = kIdleMin;
            if (idleSleep > kIdleMax) idleSleep = kIdleMax;
            std::this_thread::sleep_for(std::chrono::microseconds(idleSleep));

#else // !_WIN64
            // Linux: use select() to wait for stdin with a timeout, then parse
            {
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(STDIN_FILENO, &fds);
                struct timeval tv;
                uint64_t waitUs = (idleSleep < kIdleMax) ? idleSleep : kIdleMax;
                tv.tv_sec  = 0;
                tv.tv_usec = (suseconds_t)waitUs;

                int ready = select(STDIN_FILENO + 1, &fds, nullptr, nullptr, &tv);
                if (ready > 0)
                {
                    uint8_t rawBuf[256];
                    ssize_t n = read(STDIN_FILENO, rawBuf, sizeof(rawBuf));
                    if (n > 0)
                    {
                        size_t offset = 0;
                        // Handle lone ESC: if ESC is the only byte, wait briefly for more
                        if (n == 1 && rawBuf[0] == 0x1b)
                        {
                            fd_set fds2;
                            FD_ZERO(&fds2);
                            FD_SET(STDIN_FILENO, &fds2);
                            struct timeval tv2 = { 0, 50000 }; // 50ms
                            if (select(STDIN_FILENO + 1, &fds2, nullptr, nullptr, &tv2) > 0)
                            {
                                ssize_t n2 = read(STDIN_FILENO, rawBuf + 1, sizeof(rawBuf) - 1);
                                if (n2 > 0)
                                    n += n2;
                            }
                            else
                            {
                                // Truly a lone ESC
                                OnKey(VK_ESCAPE, 0x1b);
                                offset = 1;
                                n = 0;
                            }
                        }

                        while (offset < (size_t)n && !rawCommandBuf.mbDone && !rawCommandBuf.mbCanceled)
                        {
                            LinuxEvent ev;
                            size_t consumed = ParseLinuxBytes(rawBuf + offset, (size_t)n - offset, ev);
                            if (consumed == 0)
                                break;  // incomplete sequence — discard remainder
                            offset += consumed;

                            if (ev.type == LinuxEvent::Key && ev.keycode != 0)
                                OnKey(ev.keycode, ev.ch);
                            else if (ev.type == LinuxEvent::Key && ev.ch >= 32)
                                OnKey(0, ev.ch);
                            else if (ev.type == LinuxEvent::Mouse)
                                OnMouse(ev.mouse);

                            if (offset < (size_t)n && !(ev.type == LinuxEvent::Mouse && ev.mouse.dwEventFlags == MOUSE_MOVED))
                                afterInput();
                        }

                        idleSleep = kIdleMin;
                    }
                }
                else
                {
                    idleSleep += kIdleInc;
                    if (idleSleep > kIdleMax) idleSleep = kIdleMax;
                }
            }
#endif // !_WIN64
        }

#ifdef _WIN64
        UnregisterHotKey(nullptr, CTRL_V_HOTKEY);
        UnregisterHotKey(nullptr, SHIFT_INSERT_HOTKEY);
#endif

        gConsole.Shutdown();

        OutputCommandToShell(ComposeCommandLine(rawCommandBuf.GetText(), true));

        outEditedCommandLine = rawCommandBuf.GetText();

        return Response::kCanceled;
    }


};

#endif // ENABLE_CLE
