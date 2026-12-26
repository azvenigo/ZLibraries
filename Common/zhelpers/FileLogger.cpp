#include "FileLogger.h"
#include <assert.h>
#include <cstring>
#include <iostream>
#include <ctime>
#include <vector>


using namespace std;

namespace LOG
{
    const int kMaxQueueSize = 10;

    FileLogger::FileLogger(int64_t _maxLogfileBytes)
    {
        mMaxLogfileBytes = _maxLogfileBytes;
        mCurrentLogfileBytes = 0;
    }

    FileLogger::~FileLogger()
    {
        Flush();
        mFile.close();
    }

    void FileLogger::Log(const std::string& sLine)
    {
        const std::time_t now = std::time(nullptr);
        char buf[32];
        std::strftime(buf, 32, "[%F %X] ", std::localtime(&now));

        string stampedLine(buf);
        stampedLine.append(sLine);

        const std::lock_guard<std::recursive_mutex> lock(mMutex);
        mQueue.emplace_back(std::move(stampedLine));

       if (mQueue.size() > kMaxQueueSize)
           Flush();
    }



    void FileLogger::Flush()
    {
        const std::lock_guard<std::recursive_mutex> lock(mMutex);

        for (const auto& s : mQueue)
        {
            WriteToFile(s);
        }
        mQueue.clear();

        Trim();
        mFile.flush();      // or the last lines, the ones about a crash, stay in memory
    }

    void FileLogger::Close()
    {
        const std::lock_guard<std::recursive_mutex> lock(mMutex);
        mQueue.clear();
        mFile.close();
    }

    void FileLogger::Trim()
    {
        if (mCurrentLogfileBytes < mMaxLogfileBytes)
            return;

        const std::lock_guard<std::recursive_mutex> lock(mMutex);

        int64_t nSizeAfterTrim = (mMaxLogfileBytes * 8) / 10;   // 80%

        std::vector<char> pTemp(nSizeAfterTrim);

        mFile.seekg(mCurrentLogfileBytes - nSizeAfterTrim);

        char t;
        while (mFile.good() && nSizeAfterTrim > 0 && mFile.peek() != '\r' && mFile.peek() != '\n')
        {
            mFile.get(t);
            nSizeAfterTrim--;
        }

        mFile.read(pTemp.data(), nSizeAfterTrim);
        nSizeAfterTrim = mFile.gcount();
        mFile.close();
        mFile.clear();

        mFile.open(msLogFilename, ios::in | ios::out | ios::trunc);
        mFile.write(pTemp.data(), nSizeAfterTrim);

        mCurrentLogfileBytes = nSizeAfterTrim;
    }


    void FileLogger::WriteToFile(const std::string& sLine)
    {
        const std::lock_guard<std::recursive_mutex> lock(mMutex);

        assert(!msLogFilename.empty());

        if (!mFile.good())      // a full disk, say, when it was last written to; it may be better by now
        {
            mFile.close();
            mFile.clear();
        }

        if (!mFile.is_open())
        {
            mFile.open(msLogFilename, ios::in | ios::out|ios::ate);
            if (mFile.fail())
            {
                mFile.clear();                          // clear the fail state before reusing the stream
                mFile.open(msLogFilename, ios::out);    // create it (truncates only because it doesn't exist yet)
                mFile.close();
                mFile.open(msLogFilename, ios::in | ios::out | ios::ate);  // now reopen for real read/write/seek use
            }

            if (mFile.fail())
            {
                string s = strerror(errno);
                cerr << "Error opening log: " << strerror(errno) << "\n";
            }

            if (mFile.is_open())
            {
                mFile.seekp(0, ios::end);
                mCurrentLogfileBytes = mFile.tellp();
            }
        }

        mFile.write(sLine.data(), sLine.length());
        if (mFile.good())
            mCurrentLogfileBytes += sLine.length();
    }


};

