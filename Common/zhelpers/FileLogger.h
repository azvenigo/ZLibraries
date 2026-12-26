#pragma once
#include <string>
#include <list>
#include <fstream>
#include <mutex>

namespace LOG
{
    //////////////////////////////////////////////////////////////////////////////////////////
    // FileLogger - appends lines to a log file that is capped in size, discarding the oldest
    // content once it grows past mMaxLogfileBytes. Meant to be left running indefinitely
    // without anyone having to clean up after it.
    //
    // Distinct from LoggingHelpers, which is about what the user sees on the terminal; this is
    // the durable record. Thread safe - all entry points take mMutex.
    //
    // Use the gLogger instance below rather than constructing one; set msLogFilename on it
    // before the first Log() call.
    class FileLogger
    {
    public:
        FileLogger(int64_t _maxLogfileBytes = 4 * 1024 * 1024);  // whenever the file goes over this size, it will be trimmed

        ~FileLogger();

        void                    Log(const std::string& sLine);   // queues a line; may not hit disk until Flush
        void                    Flush();                         // drains mQueue to the file

        void                    Close();                         // lets go of the file, so it can be deleted; drops what is queued. The next Flush opens it again

        std::string             msLogFilename;
        int64_t                 mMaxLogfileBytes;

    protected:
        void                    WriteToFile(const std::string& sLine);
        void                    Trim();     // drops leading lines until the file is back under the cap

        std::list<std::string>  mQueue;     // written but not yet flushed
        int64_t                 mCurrentLogfileBytes;
        std::fstream            mFile;

        std::recursive_mutex    mMutex;     // recursive because Trim and Flush call back into locked paths

    };
};

// The process-wide logger. Defined by the application, not by the library.
extern LOG::FileLogger gLogger;

