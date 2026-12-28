// Table checks for the zhelpers functions that need no console, network or disk.
// Prints what fails and returns the number of failures.
// Not in the combined build. To run it:
//   cmake -S TestApps/ZHelpersTest -B build/test
//   cmake --build build/test --config Release
#include <cstdint>
#include <iostream>
#include <sstream>
#include <cstdlib>
#ifdef _WIN64
#include <io.h>
#else
#include <unistd.h>
#endif
#include <map>
#include <string>
#include <vector>
#include "CLI_Common.h"
#include "CLI_Parser.h"
#include "StringHelpers.h"
#include "ZPath.h"

using std::string;
using std::wstring;

static int nFailures = 0;

static void Check(bool bOK, const string& sWhat)
{
    if (!bOK)
    {
        std::cout << "FAIL  " << sWhat << "\n";
        nFailures++;
    }
}

// argv written out as a command line has to read back as the same argv
static void TestArguments()
{
    const std::vector<tWStringList> cases =
    {
        { L"file(1).msi" },
        { L"a", L"b c", L"d" },
        { L"it's", L"that's" },
        { L"Dave's.txt", L"Bob's.txt" },
        { L"C:\\Dave's Files", L"D:\\Bob's Files" },
        { L"C:\\Dave's Files" },
        { L"a(1", L"b)2" },
        { L"foo(1.txt", L"x", L"bar).txt" },
        { L":(", L"other", L":)" },
        { L"say \"hi there\"" },
        { L"say \"hi\"" },
        { L"\"" },
        { L"Dave's Bob's.txt" },
        { L"a", L"", L"b" },
        { L"-name:", L"next" },
        { L"-name:x y" },
        { L"-a b:" },
        { L"-a b:c", L"d" },
        { L"-a\"b:c" },
        { L"-name:'x'" },
        { L"-name:it's", L"that's" },
        { L"'quoted'" },
        { L"C:\\My Dir\\" },
        { L"<", L"a", L">" },
        { L"-5", L"x" },
        { L"a  b" },
        { L"a\tb" },
        { L"line1\nline2" },
        { L"5' 10\"" },
        { L"`x", L"y`" },
        { L"[a", L"b]" },
    };

    for (const auto& args : cases)
    {
        wstring sLine = CLP::CLI_Parser::ToEnclosedString(args);
        Check(CLP::CLI_Parser::ToList(sLine) == args, "arguments round trip: " + SH::w2s(sLine));
    }

    Check(CLP::CLI_Parser::ToList(wstring(L"a  ")) == tWStringList{ L"a" }, "trailing blanks add no argument");
    Check(CLP::CLI_Parser::ToList(wstring(L"   ")).empty(), "all blanks is no arguments");
    Check(CLP::CLI_Parser::ToList(wstring(L"-name:'my file' x")) == tWStringList{ L"-name:my file", L"x" }, "single quotes around a value");

    Check(SH::FindMatching(std::wstring_view(wstring(64, L'(')), 0) == -1, "a run of unmatched openers");    // must not take exponential time

    Check(CLP::ExpandEnvVars(L"$ZHELPERS_UNSET/x") == L"$ZHELPERS_UNSET/x", "an unset variable is left as typed");
}

static void TestNumbers()
{
    Check(SH::ToInt(string("1,000")) == 1000, "ToInt commas");
    Check(SH::ToInt(string("4KiB")) == 4096, "ToInt unit");
    Check(SH::ToInt(string("1.5GB")) == 1500000000, "ToInt fractional unit");
    Check(SH::ToInt(string("-0x10")) == -16, "ToInt negative hex");
    Check(SH::ToInt(string("+5")) == 5, "ToInt plus sign");
    Check(SH::ToDouble(string("1,000")) == 1000.0, "ToDouble commas");
    Check(SH::ToDouble(string("64KiB")) == 65536.0, "ToDouble unit");
    Check(SH::ToDouble(string("-2.5")) == -2.5, "ToDouble negative");

    for (const char* pGood : { "0", "-5", "3.25", "1,000", "0x1F", "4GiB", "1.5GB" })
        Check(SH::IsANumber(string(pGood)), string("is a number: ") + pGood);

    for (const char* pBad : { "", "-", ".", "1.2.3", "12abc", "0x", "99999999999999999999" })
        Check(!SH::IsANumber(string(pBad)), string("is not a number: ") + pBad);
}

static void TestURLs()
{
    ZPath query("https://host?u=a@evil.com/");
    Check(query.Host() == "host", "a query ends the host");
    Check(query.Username().empty(), "an '@' in a query is no login");
    Check(query.Query() == "u=a@evil.com/", "query kept whole");

    Check(ZPath("https://Host?Token=ABC").ToString() == "https://host?Token=ABC", "query case kept");
    Check(ZPath("https://host#x@Y").ToString() == "https://host#x@Y", "a fragment ends the host");
    Check(ZPath("https://host#a?b").Query().empty(), "a '?' in a fragment is no query");
    Check(ZPath("https://host/a?p=c:\\x").Query() == "p=c:\\x", "query backslashes kept");

    ZPath login("https://User:Pw@Host/a");
    Check(login.Host() == "host" && login.Username() == "User" && login.Password() == "Pw", "credentials");
}

static void TestText()
{
    wstring sBad = SH::s2w(string("a\xFF" "b"));
    Check(sBad.size() == 3 && sBad.front() == L'a' && sBad.back() == L'b', "an invalid byte costs only itself");

    auto decodes = [](const std::vector<uint8_t>& bytes, const char* pWhat)
    {
        string sOut;
        Check(SH::BinaryDataToUTF8(bytes.data(), (int64_t)bytes.size(), sOut) && sOut == "hi", pWhat);
    };
    decodes({ 'h', 'i' }, "UTF-8");
    decodes({ 0xEF, 0xBB, 0xBF, 'h', 'i' }, "UTF-8 with BOM");
    decodes({ 'h', 0, 'i', 0 }, "UTF-16 LE without BOM");
    decodes({ 0xFF, 0xFE, 'h', 0, 'i', 0 }, "UTF-16 LE");
    decodes({ 0xFE, 0xFF, 0, 'h', 0, 'i' }, "UTF-16 BE");
    decodes({ 0xFF, 0xFE, 0, 0, 'h', 0, 0, 0, 'i', 0, 0, 0 }, "UTF-32 LE");
    decodes({ 0, 0, 0xFE, 0xFF, 0, 0, 0, 'h', 0, 0, 0, 'i' }, "UTF-32 BE");

    Check(SH::replaceTokens(string("abc"), string(), "x") == "abc", "replacing an empty token");

    string sMap = string("a") + SH::kCharEqualityTokenA + "1,junk,b" + SH::kCharEqualityTokenA + "2";
    std::map<string, string> entries;
    SH::ToMap(sMap, entries, ',');
    Check(entries == std::map<string, string>{ { "a", "1" }, { "b", "2" } }, "ToMap skips an entry with no value");
}

int main()
{
    TestArguments();
    TestNumbers();
#ifdef ZCLI_STREAM_ONLY
    Check(!CLP::IsInteractive(), "stream console is noninteractive");
    Check(CLP::ScreenW() == 120 && CLP::ScreenH() == 30, "stream console uses fallback dimensions");
    Check(CLP::gConsole.Init() && CLP::gConsole.Shutdown(), "stream console can initialize and shut down");
    Check(!CLP::GetWideArgs().empty(), "stream backend shares native argument collection");
    std::ostringstream out, err;
    auto* savedOut = std::cout.rdbuf(out.rdbuf());
    auto* savedErr = std::cerr.rdbuf(err.rdbuf());
    CLP::gConsole.WriteOut(std::wstring(L"wide"));
    CLP::gConsole.WriteOut(std::string(" narrow"));
    CLP::gConsole.WriteErr(std::wstring(L"error"));
    std::cout.rdbuf(savedOut);
    std::cerr.rdbuf(savedErr);
    Check(out.str() == "wide narrow" && err.str() == "error", "stream console writes both streams");
#else
#ifdef _WIN64
    Check(CLP::IsInteractive() == (_isatty(_fileno(stdin)) && _isatty(_fileno(stdout))), "Windows TTY detection");
    if (std::getenv("ZCLI_TEST_VALUE"))
        Check(CLP::ExpandEnvVars(L"%ZCLI_TEST_VALUE%") == L"present", "Windows environment expansion");
#else
    Check(CLP::IsInteractive() == (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)), "POSIX TTY detection");
    if (std::getenv("ZCLI_TEST_VALUE"))
        Check(CLP::ExpandEnvVars(L"$ZCLI_TEST_VALUE") == L"present", "POSIX environment expansion");
#endif
#endif
    TestURLs();
    TestText();

    std::cout << (nFailures ? std::to_string(nFailures) + " failed" : string("all passed")) << "\n";
    return nFailures;
}
