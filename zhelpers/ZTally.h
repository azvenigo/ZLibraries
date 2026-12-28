#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include <mutex>
#include <chrono>
#include <algorithm>
#include <random>

#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable: 4365) // for json.hpp : conversion from int to uint8_t
    #pragma warning(disable: 4623) // for json.hpp : default constructor was implicitly defined as deleted
    #pragma warning(disable: 5039) // for json.hpp : throwing function passed to extern "C"
#endif
#include "json.hpp"
#ifdef _MSC_VER
    #pragma warning(pop)
#endif

//////////////////////////////////////////////////////////////////////////////////////////////////
// ZTally: bounded usage counters and flags, handed to the version check for submission.
//
//   ZTally::Inc("image_open");          // +1
//   ZTally::Add("bytes_mb", n);         // +n, saturating at UINT32_MAX
//   ZTally::Flag("used_hdr");           // "this happened at least once" since the last submit
//
// Names are created on first use. They must be [a-z0-9_], at most kMaxNameLen characters, and
// start with a letter or digit; anything else is ignored. At most kMaxCounters counter names and
// kMaxFlags flag names are kept; past that, each new name bumps one "_overflow" counter instead.
// That cap keeps the save file and the submitted payload bounded no matter what the app
// (or a hand edited file) throws at it.
//
// Submission, with retry dedupe:
//   std::string t = gTally.BeginSubmit();   // "" means nothing to send
//   ... GET <url>&t=URL_Encode(t) ...
//   if the server answered {"ack":seq}: gTally.Ack(seq);
//
// BeginSubmit moves the live counts into a pending batch numbered with a sequence number. Until
// that number is acked, every BeginSubmit returns the identical payload, so a server that did
// receive it but whose reply was lost can drop the repeat on (install_id, seq). Events recorded
// meanwhile go to the live set and ride on the next batch, so nothing is lost or doubled.
//
// CLI_Parser and ZUpdate only use this when the app is built with ENABLE_TALLY, so an app
// that doesn't count anything leaves the flag off and never compiles it in.
//
// Persistence is the host's job; this class never touches a file. ToJson()/FromJson() go into
// whatever the app already saves:
//   - CLI tools built with ENABLE_TALLY and ENABLE_COMMAND_HISTORY: done for you, under "tally"
//     in the <app>_history file (CLI_Common.cpp).
//   - GUI apps: gRegistry["tally"] = gTally.ToJson() before gRegistry.Save(), and
//     gTally.FromJson(gRegistry["tally"]) after gRegistry.Load().
// Two instances of an app saving the same file means the last writer wins and the other's counts
// are lost.
//
// InstallId() is a random 128 bit id, made on first use and saved with the rest, that the version
// check sends alongside the batch. It lets the server count installs and dedupe on
// (install_id, seq). It is never derived from the machine or the user.
//
// Thread safe. SetEnabled(false) is the user opt-out: everything collected so far is discarded,
// the install id included, recording stops, and BeginSubmit and InstallId return "". The setting
// is saved with the rest of the state, so it sticks. CLI tools expose it as
// "--telemetry:on|off" (CLI_Parser.cpp).
//////////////////////////////////////////////////////////////////////////////////////////////////

namespace ZTally
{
    constexpr size_t kMaxCounters   = 64;
    constexpr size_t kMaxFlags      = 64;
    constexpr size_t kMaxNameLen    = 32;
    constexpr const char* kOverflowName = "_overflow";

    inline bool IsValidName(std::string_view sName)
    {
        if (sName.empty() || sName.size() > kMaxNameLen || sName[0] == '_')
            return false;

        for (char c : sName)
        {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
                return false;
        }

        return true;
    }

    inline uint32_t SaturatingAdd(uint32_t a, uint64_t b)
    {
        uint64_t sum = (uint64_t)a + b;
        return sum > UINT32_MAX ? UINT32_MAX : (uint32_t)sum;
    }

    // 32 hex characters. random_device rather than RAND:: helpers, whose engine isn't seeded from a
    // source good enough to keep ids from colliding across machines.
    inline std::string MakeInstallId()
    {
        std::random_device rd;
        static const char* kHex = "0123456789abcdef";
        std::string sId;
        for (int i = 0; i < 4; i++)
        {
            uint32_t n = (uint32_t)rd();
            for (int nibble = 0; nibble < 8; nibble++)
            {
                sId += kHex[n & 0xf];
                n >>= 4;
            }
        }
        return sId;
    }

    inline bool IsValidInstallId(const std::string& sId)
    {
        return sId.size() == 32 && std::all_of(sId.begin(), sId.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    }

    inline int64_t NowSeconds()
    {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    class Tally
    {
    public:
        void Add(std::string_view sName, uint64_t nCount)
        {
            if (nCount == 0 || !IsValidName(sName))
                return;

            std::lock_guard<std::mutex> lock(mMutex);
            if (!mbEnabled)
                return;

            Touch();
            mLive.AddCounter(sName, nCount);
        }

        void Inc(std::string_view sName) { Add(sName, 1); }

        void Flag(std::string_view sName)
        {
            if (!IsValidName(sName))
                return;

            std::lock_guard<std::mutex> lock(mMutex);
            if (!mbEnabled)
                return;

            Touch();
            mLive.AddFlag(sName);
        }

        // Disabling discards everything collected, including an unacked batch and the install id,
        // so a later re-enable starts as a new install. The seq counter is kept anyway.
        void SetEnabled(bool bEnabled)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mbEnabled = bEnabled;
            if (!mbEnabled)
            {
                ClearBatches();
                msInstallId.clear();
            }
        }

        bool IsEnabled() const
        {
            std::lock_guard<std::mutex> lock(mMutex);
            return mbEnabled;
        }

        // Forget the counts, including an unacked batch. The install id stays.
        void Clear()
        {
            std::lock_guard<std::mutex> lock(mMutex);
            ClearBatches();
        }

        // "" while disabled
        std::string InstallId()
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (!mbEnabled)
                return {};

            if (msInstallId.empty())
                msInstallId = MakeInstallId();
            return msInstallId;
        }

        // The compact JSON to send as telemetry, or "" when there is nothing to send.
        std::string BeginSubmit()
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (!mbEnabled)
                return {};

            if (!mbHasPending)
            {
                if (mLive.Empty())
                    return {};

                int64_t now = NowSeconds();
                mPending = std::move(mLive);
                mPending.seq = mnNextSeq++;
                mPending.periodEnd = now;
                mbHasPending = true;

                mLive = {};
                mLive.periodStart = now;    // the next window starts where this one ended
            }

            return mPending.ToJson(true).dump();
        }

        // The server confirmed it stored batch nSeq. Returns false when that isn't the batch
        // waiting for an ack (already acked, or a stale reply).
        bool Ack(uint32_t nSeq)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (!mbHasPending || mPending.seq != nSeq)
                return false;

            mPending = {};
            mbHasPending = false;
            return true;
        }

        nlohmann::json ToJson() const
        {
            std::lock_guard<std::mutex> lock(mMutex);

            nlohmann::json j;
            j["enabled"] = mbEnabled;
            if (!msInstallId.empty())
                j["id"] = msInstallId;
            j["next_seq"] = mnNextSeq;
            j["live"] = mLive.ToJson(false);
            if (mbHasPending)
                j["pending"] = mPending.ToJson(true);
            return j;
        }

        // Replaces the current state with what was saved. Anything malformed, invalid or past the
        // caps is dropped rather than failing the whole load.
        void FromJson(const nlohmann::json& j)
        {
            std::lock_guard<std::mutex> lock(mMutex);

            ClearBatches();
            msInstallId.clear();
            mnNextSeq = 0;
            mbEnabled = true;

            if (!j.is_object())
                return;

            auto enabled = j.find("enabled");
            if (enabled != j.end() && enabled->is_boolean())
                mbEnabled = enabled->get<bool>();

            auto id = j.find("id");
            if (id != j.end() && id->is_string() && IsValidInstallId(id->get_ref<const std::string&>()))
                msInstallId = id->get<std::string>();

            uint64_t n = 0;
            if (GetUnsigned(j, "next_seq", n))
                mnNextSeq = n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;

            auto live = j.find("live");
            if (live != j.end())
                mLive.FromJson(*live);

            auto pending = j.find("pending");
            if (pending != j.end() && pending->is_object() && GetUnsigned(*pending, "s", n) && n <= UINT32_MAX)
            {
                mPending.FromJson(*pending);
                mPending.seq = (uint32_t)n;
                mbHasPending = !mPending.Empty();

                if (mbHasPending && mnNextSeq <= mPending.seq)
                    mnNextSeq = mPending.seq + 1;   // never reuse a seq the server may already hold
            }

            if (!mbEnabled)
            {
                ClearBatches();     // a hand edited file can't sneak data past the opt-out
                msInstallId.clear();
            }
        }

    protected:
        static bool GetUnsigned(const nlohmann::json& j, const char* pKey, uint64_t& nOut)
        {
            auto it = j.find(pKey);
            if (it == j.end())
                return false;

            if (it->is_number_unsigned())
            {
                nOut = it->get<uint64_t>();
                return true;
            }
            if (it->is_number_integer() && it->get<int64_t>() >= 0)
            {
                nOut = (uint64_t)it->get<int64_t>();
                return true;
            }
            return false;
        }

        static int64_t GetTime(const nlohmann::json& j, const char* pKey)
        {
            uint64_t n = 0;
            return (GetUnsigned(j, pKey, n) && n <= (uint64_t)INT64_MAX) ? (int64_t)n : 0;
        }

        struct Batch
        {
            std::vector<std::pair<std::string, uint32_t>> counters;
            std::vector<std::string> flags;
            uint32_t    overflow    = 0;
            uint32_t    seq         = 0;    // pending batch only
            int64_t     periodStart = 0;    // seconds since epoch, 0 = unknown
            int64_t     periodEnd   = 0;    // pending batch only

            bool Empty() const { return counters.empty() && flags.empty() && overflow == 0; }

            void AddCounter(std::string_view sName, uint64_t nCount)
            {
                for (auto& [name, value] : counters)
                {
                    if (name == sName)
                    {
                        value = SaturatingAdd(value, nCount);
                        return;
                    }
                }

                if (counters.size() < kMaxCounters)
                    counters.emplace_back(std::string(sName), SaturatingAdd(0, nCount));
                else
                    overflow = SaturatingAdd(overflow, 1);
            }

            void AddFlag(std::string_view sName)
            {
                if (std::find(flags.begin(), flags.end(), sName) != flags.end())
                    return;

                if (flags.size() < kMaxFlags)
                    flags.emplace_back(sName);
                else
                    overflow = SaturatingAdd(overflow, 1);
            }

            // Short keys, since this ends up URL encoded in a query string
            nlohmann::json ToJson(bool bPending) const
            {
                nlohmann::json j = nlohmann::json::object();
                if (bPending)
                    j["s"] = seq;
                if (periodStart)
                    j["p0"] = periodStart;
                if (bPending && periodEnd)
                    j["p1"] = periodEnd;

                nlohmann::json c = nlohmann::json::object();
                for (const auto& [name, value] : counters)
                    c[name] = value;
                if (overflow)
                    c[kOverflowName] = overflow;
                if (!c.empty())
                    j["c"] = std::move(c);

                if (!flags.empty())
                    j["f"] = flags;

                return j;
            }

            void FromJson(const nlohmann::json& j)
            {
                if (!j.is_object())
                    return;

                periodStart = GetTime(j, "p0");
                periodEnd = GetTime(j, "p1");

                auto c = j.find("c");
                if (c != j.end() && c->is_object())
                {
                    for (auto it = c->begin(); it != c->end(); it++)
                    {
                        uint64_t n = 0;
                        if (it->is_number_unsigned())
                            n = it->get<uint64_t>();
                        else if (it->is_number_integer() && it->get<int64_t>() > 0)
                            n = (uint64_t)it->get<int64_t>();
                        else
                            continue;

                        if (it.key() == kOverflowName)
                            overflow = SaturatingAdd(overflow, n);
                        else if (IsValidName(it.key()) && n > 0)
                            AddCounter(it.key(), n);
                    }
                }

                auto f = j.find("f");
                if (f != j.end() && f->is_array())
                {
                    for (const auto& item : *f)
                    {
                        if (item.is_string() && IsValidName(item.get_ref<const std::string&>()))
                            AddFlag(item.get_ref<const std::string&>());
                    }
                }
            }
        };

        void ClearBatches()
        {
            mLive = {};
            mPending = {};
            mbHasPending = false;
        }

        void Touch()
        {
            if (mLive.periodStart == 0)
                mLive.periodStart = NowSeconds();
        }

        mutable std::mutex  mMutex;
        Batch               mLive;
        Batch               mPending;
        std::string         msInstallId;
        bool                mbHasPending    = false;
        uint32_t            mnNextSeq       = 0;
        bool                mbEnabled       = true;
    };

    // The process-wide tally. Inline, so no application has to define it.
    inline Tally gTally;

    inline void Inc(std::string_view sName)                     { gTally.Inc(sName); }
    inline void Add(std::string_view sName, uint64_t nCount)    { gTally.Add(sName, nCount); }
    inline void Flag(std::string_view sName)                    { gTally.Flag(sName); }
    inline void SetEnabled(bool bEnabled)                       { gTally.SetEnabled(bEnabled); }
    inline std::string InstallId()                              { return gTally.InstallId(); }

};  // namespace ZTally
