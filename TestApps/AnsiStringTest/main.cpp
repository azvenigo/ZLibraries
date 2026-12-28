#include <iostream>
#include <fstream>
#include "zhelpers/CLI_Parser.h"
#include "zhelpers/RandHelpers.h"
#include "zhelpers/StringHelpers.h"
#include <filesystem>
#include <thread>
#include <chrono>
#include <cstdlib>

using namespace CLP;
using namespace std;


bool bVerbose = false;
bool bQuit = false;

void SampleLoop(int id)
{
    if (id == 1)
    {
        zout << "Regular line" << std::endl;
        zout << "WARNING: This is a warning" << std::endl;
        zout << "Regular line" << std::endl;
    }


    int iterations = 0;
    while (!bQuit)
    {
        zout << "SampleLoop with id:" << id << " threadincrementer:" << iterations << "Test longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest longTest long" << std::endl;
        iterations += id;
        if (iterations % 10 == 0)
        {
            zout << "WARNING: This is a warning\n";
            std::this_thread::sleep_for(std::chrono::microseconds(120000 * (rand() % 10)));
        }
        if (iterations % 21 == 0)
        {
            zout << "ERROR: This is an error\n";
            std::this_thread::sleep_for(std::chrono::microseconds(120000 * (rand() % 10)));
        }

        std::this_thread::sleep_for(std::chrono::microseconds(50000*(rand()%10)));
    }
};

int main()
{
    wstring sWfilename;
    string sFilename;
    float fPercent = 1.0f;
    string sMood;

    CLI_Parser parser;
    parser.RegisterAppDescription("Test App for CLI_Monitor");

    parser.RegisterParam(ParamDesc(L"widefile", &sWfilename, CLP::kRequired, L"wide filename"));

    parser.RegisterParam(ParamDesc("PATH", &sFilename,  CLP::kRequired|CLP::kNoExistingPath, "This must be a path that does not exist."));

    parser.RegisterParam(ParamDesc("PERCENT", &fPercent, CLP::kOptional, "Some floating point number", -1.2f, 7.8f));

    parser.RegisterParam(ParamDesc("MOOD", &sMood, CLP::kOptional | CLP::kNamed, "Pick one", {"sad", "happy", "mad", "bored" }));


    Response response = parser.ParseCommandline();
    if (response.state != 0)
    {
        return -1;
    }                
    
    std::vector<std::thread> workers;

    const int kThreads = 1;

    for (int i = 0; i < kThreads; i++)
    {
        std::thread worker(SampleLoop, i+1);
        workers.emplace_back(std::move(worker));
    }

    zout << "running\n";

    zout << "Warning 1\n";

    zout << "      ***Warning*** 2\n";

    zout << "      nada 3           \n";

    zout << "      nada 4           \n";

    bQuit = true;

    for (auto& worker : workers)
        worker.join();

    zout << "Done.";

    return 0;
}
