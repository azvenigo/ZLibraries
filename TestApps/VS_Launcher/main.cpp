#include <iostream>
#include <fstream>
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/StringHelpers.h"
#include <Windows.h>
#include <filesystem>

using namespace CLP;
using namespace std;

wstring sSlnName;
bool bFound = false;

BOOL CALLBACK EnumProc(HWND hwnd, LPARAM /*lParam*/)
{
    wchar_t title[512];
    GetWindowTextW(hwnd, title, 512);

    std::wstring t = title;

    if (t.find(sSlnName) != std::wstring::npos && t.find(L"Visual Studio") != wstring::npos)
    {
        wcout << L"Found VS Window....Calling ShowWindow\n";

        bFound = true;
        if (IsIconic(hwnd))
            ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        return FALSE; // stop enumeration
    }
    return TRUE;
}

int main(int /*argc*/, char* /*argv[]*/)
{
    CLI_Parser parser;
    parser.RegisterAppDescription("Launches Visual Studio for a given SLNX or (if already running) brings it to foreground.");

    wstring sSlnXPath;
    parser.RegisterParam(ParamDesc(L"slnx", &sSlnXPath, CLP::kRequired|CLP::kPath, L"Solution (.slnx) to open, or bring to the front if it's already open."));

    if (parser.ParseCommandline().state < 0)
        return -1;

    if (!SH::EndsWith(sSlnXPath, L".slnx", false))
    {
        wcout << L"Not a sln file:" + sSlnXPath + L"\n";
        return -2;
    }

    filesystem::path path(sSlnXPath);
    sSlnName = path.filename().replace_extension({}).wstring();

    EnumWindows(EnumProc, 0);

    if (!bFound)
    {
        
        wcout << L"VS Window not found....launching:" + sSlnXPath + L"\n";

        INT_PTR ret = (INT_PTR)ShellExecuteW(NULL, L"open", sSlnXPath.c_str(), NULL, NULL, SW_SHOW);
        if (ret <= 32)  // according to MS docs
        {
            wcout << L"Failed to launch VS.\n";
            return -2;
        }
    }



    return 0;
}
