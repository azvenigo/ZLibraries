#pragma once

#include <stdint.h>
#include <cstring>
#include <string>
#include <iostream>
#include <memory>

#include "SIMD.h"

namespace SHA
{
    enum SHA_ALG : int32_t
    {
        UNKNOWN = -1,
        ALG_SHA256 = 1,
        ALG_SHA3 = 2
    };

    extern SHA_ALG kDefaultHash;

    class SHAHash;
    using tSHAPtr = std::shared_ptr<SHAHash>;

    //////////////////////////////////////////////////////////////////////////
    // Base interface for all SHA hash implementations
    class SHAHash
    {
    public:
        virtual ~SHAHash() = default;

        virtual SHA_ALG GetType() const = 0;

        // Hashing operations
        virtual void    Init() = 0;
        virtual void    Compute(const uint8_t* pBuf, size_t length) = 0;
        virtual void    Final() = 0;

        // Result access
        std::string     ToString() const;
        void            FromString(const std::string& fromString);

        // IO streaming
        friend std::ostream& operator<<(std::ostream& os, const SHAHash& hash);
        friend std::istream& operator>>(std::istream& is, SHAHash& hash);

        SHAHash& operator=(const SHAHash& rhs)
        {
            memcpy(mHash, rhs.mHash, 32);
            return *this;
        }

        bool operator==(const SHAHash& rhs) const
        {
            return memcmp(mHash, rhs.mHash, 32) == 0;
        }

        bool operator<(const SHAHash& rhs) const
        {
            return memcmp(mHash, rhs.mHash, 32) < 0;
        }

        uint8_t mHash[32]{};

#ifdef _DEBUG
        std::string sDebugHash;
#endif
    };

    inline bool Equal(const tSHAPtr& a, const tSHAPtr& b)
    {
        if (!a || !b)
            return false;
        return *a == *b;
    }

    struct SHAPtrEqual
    {
        bool operator()(const tSHAPtr& a, const tSHAPtr& b) const noexcept
        {
            return *a == *b;
        }
    };


    // for sorted containers
    struct SHAPtrLess
    {
        bool operator()(const tSHAPtr& a, const tSHAPtr& b) const
        {
            return a->operator<(*b);
        }
    };

    // for unordered_map just need a hash of hash, can simply use portion of mHash
    struct SHAPtrHash
    {
        size_t operator()(const tSHAPtr& p) const noexcept
        {
            size_t result;
            static_assert(sizeof(p->mHash) >= sizeof(size_t), "Hash too small");
            std::memcpy(&result, p->mHash, sizeof(size_t));
            return result;
        }
    };



    //////////////////////////////////////////////////////////////////////////
    // SHA-256 implementation
    class SHA256Hash : public SHAHash
    {
    public:
        SHA256Hash();

        SHA_ALG GetType() const override { return ALG_SHA256; }
        void    Init() override;
        void    Compute(const uint8_t* pBuf, size_t length) override;
        void    Final() override;

    private:
        struct Context
        {
            uint8_t  data[64];
            uint32_t datalen;
            uint64_t bitlen;
            uint32_t state[8];
        };

        bool IntrinsicSupported() const;
        void ProcessIntrinsic(const uint8_t* pBuf);
        void ProcessC(const uint8_t* pBuf, size_t length);
        void Transform(const uint8_t* data);

        static const size_t kBufferSize = 64;
        uint8_t             mBlockBuffer[kBufferSize]{};
        size_t              mBufferCount = 0;
        uint64_t            mBytesProcessed = 0;
#ifdef ZSIMD_X86
        __m128i             mH0145{};
        __m128i             mH2367{};
#endif
        Context             mContext{};
        bool                mbSHAIntrinsic = false;
    };

    //////////////////////////////////////////////////////////////////////////
    // SHA-3 implementation
    class SHA3Hash : public SHAHash
    {
    public:
        SHA3Hash();

        SHA_ALG GetType() const override { return ALG_SHA3; }
        void    Init() override;
        void    Compute(const uint8_t* pBuf, size_t length) override;
        void    Final() override;

    private:
        struct Context
        {
            union
            {
                uint8_t  b[200];
                uint64_t q[25];
            } state;
            uint8_t blockIndex;
            uint8_t blockSize;
            uint8_t digestLen;
        };

        Context mContext{};
    };

    //////////////////////////////////////////////////////////////////////////
    // Factory
    using tSHAPtr = std::shared_ptr<SHAHash>;

    tSHAPtr Create(SHA_ALG alg = kDefaultHash);

    // Convenience: hash a buffer in one shot
    tSHAPtr ComputeHash(const uint8_t* pBuf, size_t length, SHA_ALG alg = kDefaultHash);
    tSHAPtr FromString(const std::string& hashString, SHA_ALG alg = kDefaultHash);
    tSHAPtr FromBuffer(const uint8_t* pHash, SHA_ALG alg = kDefaultHash);

} // namespace SHA