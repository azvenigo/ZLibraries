#include <iostream>
#include <fstream>
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/RandHelpers.h"
#include "zhelpers/StringHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/ZTally.h"
#include <filesystem>
#include <atomic>

using namespace CLP;
using namespace std;
using json = nlohmann::json;


bool bVerbose = false;


atomic<bool> bQuit = false;
atomic<int> gThreadsCompleted = 0;

LOG::TaskTracker gTracker;

BOOL WINAPI ConsoleHandler(DWORD signal) noexcept
{
    switch (signal)
    {
    case CTRL_C_EVENT:
        std::cout << "\nCtrl+C received. Shutting down...\n";
        bQuit = true;   // signal your main loop to exit
        return TRUE;         // tell Windows we handled it

    case CTRL_CLOSE_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        bQuit = true;
        return TRUE;

    default:
        return FALSE;
    }
}

uint32_t colTable[] =
{
    0x0088ff,
    0xffff00,
    0xffffff,
    0x000000
};

void SampleLoop(int id)
{
    int64_t max = RAND_I64(1000, 10 * 1000);

    wstring sProg = std::format(L"loop[{}]", id);
    wstring sUnit = L"bytes";

    for (int cur = 0; cur < max; cur++)
    {

        gTracker.Update({ L"Downloading", L"", cur, 0, L"Bytes", LOG::ProgressMode::Counter });


        std::this_thread::sleep_for(std::chrono::microseconds(1000));
        PROGRESS(sProg, cur, max, sUnit, colTable[id%sizeof(colTable)]);
        if (RAND_I64(0, 10) == 0)
            zout << "sample stuff: " << cur << "\n";
    }
};

// Self-checks for ZTally. Returns the number of failures.
int TallySelfTest()
{
    int failures = 0;
    auto check = [&](bool bOK, const char* pWhat)
    {
        zout << (bOK ? "  pass  " : "  FAIL  ") << pWhat << "\n";
        if (!bOK)
            failures++;
    };
    auto counter = [](const json& payload, const char* pName) -> uint64_t
    {
        return (payload.contains("c") && payload["c"].contains(pName)) ? payload["c"][pName].get<uint64_t>() : 0;
    };

    // caps and name validation
    {
        ZTally::Tally t;
        for (int i = 0; i < 70; i++)
            t.Inc("name_" + std::to_string(i));
        t.Inc("Bad Name");
        t.Inc(std::string(40, 'a'));
        t.Inc("_overflow");

        json p = json::parse(t.BeginSubmit());
        check(p["c"].size() == ZTally::kMaxCounters + 1, "64 counters kept, plus _overflow");
        check(counter(p, "_overflow") == 6, "6 names past the cap counted as overflow");
        check(!p["c"].contains("name_64"), "name past the cap not stored");
    }

    // seq lifecycle: unacked batches resend identically
    {
        ZTally::Tally t;
        check(t.BeginSubmit().empty(), "nothing to submit when empty");

        for (int i = 0; i < 3; i++)
            t.Inc("open");
        t.Flag("used_hdr");
        string first = t.BeginSubmit();
        json p = json::parse(first);
        check(p["s"] == 0 && counter(p, "open") == 3 && p["f"][0] == "used_hdr", "first batch s=0 open=3 with flag");

        t.Inc("open");
        t.Inc("open");
        check(t.BeginSubmit() == first, "unacked batch resends identically");
        check(!t.Ack(5), "wrong seq not acked");
        check(t.Ack(0), "seq 0 acked");

        p = json::parse(t.BeginSubmit());
        check(p["s"] == 1 && counter(p, "open") == 2 && !p.contains("f"), "second batch s=1 open=2, flag cleared");
    }

    // persistence round trip and load caps
    {
        ZTally::Tally t;
        t.Inc("a");
        t.BeginSubmit();            // pending s=0
        t.Add("b", 7);              // live

        ZTally::Tally u;
        u.FromJson(t.ToJson());
        check(u.ToJson() == t.ToJson(), "ToJson/FromJson round trip");
        json p = json::parse(u.BeginSubmit());
        check(p["s"] == 0 && counter(p, "a") == 1, "pending batch survives reload");
        u.Ack(0);
        p = json::parse(u.BeginSubmit());
        check(p["s"] == 1 && counter(p, "b") == 7, "next_seq and live survive reload");

        json big;
        for (int i = 0; i < 200; i++)
            big["live"]["c"]["n" + std::to_string(i)] = 1;
        big["live"]["c"]["Bad Name"] = 1;
        big["live"]["c"]["neg"] = -4;
        big["live"]["f"] = { "ok", 12, "Not OK" };
        ZTally::Tally v;
        v.FromJson(big);
        json live = v.ToJson()["live"];
        check(live["c"].size() == ZTally::kMaxCounters + 1 && live["f"].size() == 1, "oversized/malformed file loads capped");

        ZTally::Tally w;
        w.FromJson(json("garbage"));
        check(w.BeginSubmit().empty(), "non-object load is empty");
    }

    // saturation
    {
        ZTally::Tally t;
        t.Add("big", UINT32_MAX);
        t.Add("big", UINT32_MAX);
        check(counter(json::parse(t.BeginSubmit()), "big") == UINT32_MAX, "saturates at UINT32_MAX");
    }

    // opt-out
    {
        ZTally::Tally t;
        t.SetEnabled(false);
        t.Inc("x");
        t.SetEnabled(true);
        check(t.BeginSubmit().empty(), "disabled tally records nothing");
    }
    {
        ZTally::Tally t;
        t.Inc("x");
        t.BeginSubmit();            // leaves a pending batch
        t.Inc("y");
        t.SetEnabled(false);
        t.SetEnabled(true);
        check(t.BeginSubmit().empty(), "disabling discards live and pending counts");

        t.SetEnabled(false);
        ZTally::Tally loaded;
        loaded.FromJson(t.ToJson());
        check(!loaded.IsEnabled(), "opt-out survives a save and load");

        json j = json::parse(R"({"enabled":false,"live":{"c":{"x":5}}})");
        loaded.FromJson(j);
        loaded.SetEnabled(true);
        check(loaded.BeginSubmit().empty(), "a disabled save file loads no counts");
    }

    // install id
    {
        ZTally::Tally t;
        string sId = t.InstallId();
        check(ZTally::IsValidInstallId(sId), "install id is 32 hex characters");
        check(t.InstallId() == sId, "install id is stable");
        check(ZTally::Tally().InstallId() != sId, "install ids differ");

        ZTally::Tally loaded;
        loaded.FromJson(t.ToJson());
        check(loaded.InstallId() == sId, "install id survives a save and load");

        t.SetEnabled(false);
        check(t.InstallId().empty(), "no install id while disabled");
        t.SetEnabled(true);
        check(t.InstallId() != sId, "re-enabling starts a new install id");
    }

    // concurrency
    {
        ZTally::Tally t;
        vector<thread> threads;
        for (int i = 0; i < 8; i++)
            threads.emplace_back([&t] { for (int n = 0; n < 100000; n++) t.Inc("hits"); });
        for (auto& th : threads)
            th.join();
        check(counter(json::parse(t.BeginSubmit()), "hits") == 800000, "8 threads x 100k = 800000");
    }

    zout << (failures ? "ZTally: FAILED " : "ZTally: all passed ") << failures << "\n";
    return failures;
}

int main(int /*argc*/, char* /*argv[]*/)
{
    wstring sFilename;
    float fPercent = 1.0f;
    wstring sMood;
    bool bTallyTest = false;

    CLI_Parser parser;
    parser.RegisterAppDescription(L"Test App for CLI_Monitor");

    parser.RegisterParam(ParamDesc(L"PERCENT", &fPercent, CLP::kOptional, L"Some floating point number", -1.2f, 7.8f));

    parser.RegisterParam(ParamDesc(L"MOOD", &sMood, CLP::kOptional | CLP::kNamed, L"Pick one", {L"sad", L"happy", L"mad", L"bored" }));

    parser.RegisterParam(ParamDesc(L"tallytest", &bTallyTest, CLP::kNamed | CLP::kOptional, L"Run the ZTally self-checks and exit"));


    Response response = parser.ParseCommandline();
    if (response.state < 0)
    {
        return -1;
    }

    ZTally::Inc("launch");      // lands in the "tally" key of CLTest's history file

    if (bTallyTest)
        return TallySelfTest() == 0 ? 0 : 1;
    
    std::vector<std::thread> workers;

    const int kThreads = 12;

    for (int i = 0; i < kThreads; i++)
    {
        std::thread worker(SampleLoop, i);
        workers.emplace_back(std::move(worker));
    }

    zout << L"running\n";
    zout << L"Warning 1\n";

    zout << L"      ***Warning*** 2\n";

    zout << L"      nada 3           \n";

    zout << L"      nada 4           \n";

    gConsole.SetCursorVisible(false);
    while (!bQuit && gThreadsCompleted < kThreads)
    {
        std::this_thread::sleep_for(std::chrono::microseconds(1000));
    }
    gConsole.SetCursorVisible(true);

    bQuit = true;

    for (size_t i = 0; i < (size_t)kThreads; i++)
    {
        workers[i].join();
    }

    zout << L"Done.";

    return 0;
}
