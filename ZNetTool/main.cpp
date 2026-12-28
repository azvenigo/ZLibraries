#include <csignal>
#include <exception>
#include <string>
#include "HTTPBench.h"
#include "SpeedTest.h"
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/FormatHelpers.h"
#include "zhelpers/LoggingHelpers.h"
#include "zhelpers/StringHelpers.h"

using namespace CLP;

namespace
{
    void OnInterrupt(int)
    {
        ZNT::gbCancel = true;
    }
}

int main(int, char**)
{
    Style::DisableCols();

    ZNT::SpeedTestConfig config;
    std::wstring sServer;
    std::wstring sURL;
    tWStringSet serverNames;
    for (const ZNT::TestServer& server : ZNT::kServers)
        serverNames.insert(SH::s2w(server.name));

    CLI_Parser parser;
    parser.RegisterMode(L"speed", L"Measures HTTP latency, download and upload bandwidth against public test servers.");
    parser.RegisterParam(L"speed", ParamDesc(L"server",          &sServer,               CLP::kNamed, L"Download server to use. Default probes them all and picks a nearby one at random. Upload always goes to Cloudflare.", serverNames));
    parser.RegisterParam(L"speed", ParamDesc(L"url",             &sURL,                  CLP::kNamed, L"Custom test object to download repeatedly; overrides -server."));
    parser.RegisterParam(L"speed", ParamDesc(L"duration",        &config.durationS,      CLP::kNamed | CLP::kNumber, L"Seconds measured in each direction, after a 1.5 s warm-up.", 1, 300));
    parser.RegisterParam(L"speed", ParamDesc(L"connections",     &config.connections,    CLP::kNamed | CLP::kNumber, L"Simultaneous HTTP connections.", 1, 32));
    parser.RegisterParam(L"speed", ParamDesc(L"latency_samples", &config.latencySamples, CLP::kNamed | CLP::kNumber, L"HTTP round trips to time.", 1, 100));
    parser.RegisterParam(L"speed", ParamDesc(L"max_mb",          &config.maxMB,          CLP::kNamed | CLP::kNumber, L"Stop each direction once this many MB have moved, warm-up included, to go easy on free test servers. 0 = no cap.", 0, 100000));
    parser.RegisterParam(L"speed", ParamDesc(L"no_latency",      &config.bNoLatency,     CLP::kNamed, L"Skip the latency test."));
    parser.RegisterParam(L"speed", ParamDesc(L"download_only",   &config.bDownloadOnly,  CLP::kNamed, L"Skip the upload test."));
    parser.RegisterParam(L"speed", ParamDesc(L"json",            &config.bJson,          CLP::kNamed, L"Print the result as JSON for scripts."));
    parser.AddLongDescription(L"speed", L"Latency first, then download, then upload, each for -duration after a warm-up. Ctrl+C cancels.");

    parser.RegisterMode(L"servers", L"Lists the test servers with their round-trip times.");

    HTTPBench::RegisterCommands(parser);

    parser.RegisterAppDescription(L"Network diagnostics: HTTP latency and bandwidth tests, and a small HTTP server with commands to test against it.");

    try
    {
        Response response = parser.ParseCommandline();
        if (response.state != 0)
            return response.state;

        if (parser.IsCurrentMode(L"speed"))
        {
            config.server = SH::w2s(sServer);
            config.url = SH::w2s(sURL);
            std::signal(SIGINT, OnInterrupt);
            return ZNT::RunSpeedTest(config);
        }

        if (parser.IsCurrentMode(L"servers"))
            return ZNT::ListServers();

        if (std::optional<int> result = HTTPBench::RunCommand(parser))
            return *result;

        OUT_ERR("Unknown command\n");
    }
    catch (const std::exception& e)
    {
        OUT_ERR(e.what() << "\n");
        return -2;
    }

    return -1;
}
