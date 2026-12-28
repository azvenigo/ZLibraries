#include "sha.h"
#include <memory.h>
#include <string>
#include <assert.h>
#include <iostream>

// Portions of the non-intrinsic implementation are adapted from Kui Wang's sha256
// (https://github.com/wangkui0508/sha256), licensed under Apache License 2.0.
// These portions were modified for ZLibraries. See THIRD_PARTY_NOTICES.txt.

#if defined(__GNUC__) && defined(ZSIMD_X86)
#include <stdint.h>
#include <x86intrin.h>
#endif

namespace SHA
{
#ifdef DEFAULT_HASH_SHA3
    SHA_ALG kDefaultHash = ALG_SHA3;
#else
    SHA_ALG kDefaultHash = ALG_SHA256;
#endif

    //////////////////////////////////////////////////////////////////////////
    // Factory
    tSHAPtr Create(SHA_ALG alg)
    {
        switch (alg)
        {
        case ALG_SHA256: return std::make_shared<SHA256Hash>();
        case ALG_SHA3:   return std::make_shared<SHA3Hash>();
        case UNKNOWN:
        default:
            assert(false);
            return nullptr;
        }
    }

    tSHAPtr ComputeHash(const uint8_t* pBuf, size_t length, SHA_ALG alg)
    {
        tSHAPtr p = Create(alg);
        if (p)
        {
            p->Init();
            p->Compute(pBuf, length);
            p->Final();
        }
        return p;
    }

    tSHAPtr FromString(const std::string& hashString, SHA_ALG alg)
    {
        tSHAPtr p = Create(alg);
        if (p)
            p->FromString(hashString);
        return p;
    }

    tSHAPtr FromBuffer(const uint8_t* pBuf, SHA_ALG alg)
    {
        tSHAPtr p = Create(alg);
        if (p)
            memcpy(p->mHash, pBuf, 32);
        return p;
    }

    //////////////////////////////////////////////////////////////////////////
    // SHAHash base class (common functionality)
    std::string SHAHash::ToString() const
    {
        char buf[64];
        static const char byteToAscii[] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F' };

        for (size_t i = 0; i < 32; i++)
        {
            buf[i * 2] = byteToAscii[mHash[i] >> 4];
            buf[i * 2 + 1] = byteToAscii[mHash[i] & 0x0F];
        }

        return std::string(buf, 64);
    }

    void SHAHash::FromString(const std::string& fromString)
    {
        assert(fromString.length() == 64);

        for (size_t i = 0; i < 32; i++)
        {
            uint8_t c1 = (uint8_t)fromString[i * 2];
            uint8_t c2 = (uint8_t)fromString[i * 2 + 1];

            if (c1 >= '0' && c1 <= '9')
                c1 -= '0';
            else
                c1 -= 'A' - 10;

            if (c2 >= '0' && c2 <= '9')
                c2 -= '0';
            else
                c2 -= 'A' - 10;

            mHash[i] = (uint8_t)((c1 << 4) | c2);
        }
    }

    std::ostream& operator<<(std::ostream& os, const SHAHash& h)
    {
        os.write((const char*)h.mHash, 32);
        return os;
    }

    std::istream& operator>>(std::istream& is, SHAHash& h)
    {
        is.read((char*)h.mHash, 32);
#ifdef _DEBUG
        h.sDebugHash = h.ToString();
#endif
        return is;
    }

    //////////////////////////////////////////////////////////////////////////
    // SHA-256 implementation
    //////////////////////////////////////////////////////////////////////////

    static const union
    {
        uint32_t dw[64];
#ifdef ZSIMD_X86
        __m128i x[16];
#endif
    } K =
    { {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    } };

    // Macros for intrinsic path
#define ROTATE(x,y)  (((x)>>(y)) | ((x)<<(32-(y))))
#define Sigma0(x)    (ROTATE((x), 2) ^ ROTATE((x),13) ^ ROTATE((x),22))
#define Sigma1(x)    (ROTATE((x), 6) ^ ROTATE((x),11) ^ ROTATE((x),25))
#define sigma0(x)    (ROTATE((x), 7) ^ ROTATE((x),18) ^ ((x)>> 3))
#define sigma1(x)    (ROTATE((x),17) ^ ROTATE((x),19) ^ ((x)>>10))
#define Ch(x,y,z)    (((x) & (y)) ^ ((~(x)) & (z)))
#define Maj(x,y,z)   (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))

    // Macros for C fallback path
#define ROTRIGHT(a,b) (((a) >> (b)) | ((a) << (32-(b))))
#define CH(x,y,z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x,y,z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x)  (ROTRIGHT(x,2) ^ ROTRIGHT(x,13) ^ ROTRIGHT(x,22))
#define EP1(x)  (ROTRIGHT(x,6) ^ ROTRIGHT(x,11) ^ ROTRIGHT(x,25))
#define SIG0(x) (ROTRIGHT(x,7) ^ ROTRIGHT(x,18) ^ ((x) >> 3))
#define SIG1(x) (ROTRIGHT(x,17) ^ ROTRIGHT(x,19) ^ ((x) >> 10))

#ifndef ZSIMD_X86
    bool SHA256Hash::IntrinsicSupported() const
    {
        return false;
    }
#elif defined(__clang__) || defined(__GNUC__) || defined(__INTEL_COMPILER)
#include <cpuid.h>
    bool SHA256Hash::IntrinsicSupported() const
    {
        unsigned int CPUInfo[4];
        __cpuid(0, CPUInfo[0], CPUInfo[1], CPUInfo[2], CPUInfo[3]);
        if (CPUInfo[0] < 7)
            return false;

        __cpuid_count(7, 0, CPUInfo[0], CPUInfo[1], CPUInfo[2], CPUInfo[3]);
        return CPUInfo[1] & (1 << 29);
    }
#else
    bool SHA256Hash::IntrinsicSupported() const
    {
        int CPUInfo[4];
        __cpuid(CPUInfo, 0);
        if (CPUInfo[0] < 7)
            return false;

        __cpuidex(CPUInfo, 7, 0);
        return CPUInfo[1] & (1 << 29);
    }
#endif

    // Avoid undefined behavior - https://stackoverflow.com/q/29538935/608639
    static uint32_t B2U32(uint8_t val, uint8_t sh)
    {
        return ((uint32_t)val) << sh;
    }

    SHA256Hash::SHA256Hash()
    {
        Init();
    }

    void SHA256Hash::Init()
    {
        memset(mHash, 0, sizeof(mHash));
#ifdef _DEBUG
        sDebugHash = ToString();
#endif

        mbSHAIntrinsic = IntrinsicSupported();

        mContext.datalen = 0;
        mContext.bitlen = 0;
        mContext.state[0] = 0x6a09e667;
        mContext.state[1] = 0xbb67ae85;
        mContext.state[2] = 0x3c6ef372;
        mContext.state[3] = 0xa54ff53a;
        mContext.state[4] = 0x510e527f;
        mContext.state[5] = 0x9b05688c;
        mContext.state[6] = 0x1f83d9ab;
        mContext.state[7] = 0x5be0cd19;

#ifdef ZSIMD_X86
        if (mbSHAIntrinsic)
        {
            mH0145 = _mm_set_epi32(0x6a09e667, 0xbb67ae85, 0x510e527f, 0x9b05688c);
            mH2367 = _mm_set_epi32(0x3c6ef372, 0xa54ff53a, 0x1f83d9ab, 0x5be0cd19);
        }
#endif
        mBufferCount = 0;
        mBytesProcessed = 0;
    }

#ifdef ZSIMD_X86
    // Only called once IntrinsicSupported() has seen the SHA extensions. GCC and clang won't emit
    // them unless told the function may use them; MSVC always will.
#if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("sha,sse4.1")))
#endif
    void SHA256Hash::ProcessIntrinsic(const uint8_t* pBuf)
    {
        const __m128i byteswapindex = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
        const __m128i* msgx = (const __m128i*)pBuf;
        __m128i cw0 = _mm_shuffle_epi8(_mm_loadu_si128(msgx), byteswapindex);
        __m128i cw1 = _mm_shuffle_epi8(_mm_loadu_si128(msgx + 1), byteswapindex);
        __m128i cw2 = _mm_shuffle_epi8(_mm_loadu_si128(msgx + 2), byteswapindex);
        __m128i cw3 = _mm_shuffle_epi8(_mm_loadu_si128(msgx + 3), byteswapindex);

#define CYCLE_W(CW0, CW1, CW2, CW3)                                                             \
        CW0 = _mm_sha256msg1_epu32(CW0, CW1);                                                       \
        CW0 = _mm_add_epi32(CW0, _mm_alignr_epi8(CW3, CW2, 4));                                    \
        CW0 = _mm_sha256msg2_epu32(CW0, CW3);

        __m128i state1 = mH0145;
        __m128i state2 = mH2367;
        __m128i tmp;

#define SHA256_ROUNDS_4(cwN, n)                                                                      \
        tmp = _mm_add_epi32(cwN, K.x[n]);                                                               \
        state2 = _mm_sha256rnds2_epu32(state2, state1, tmp);                                            \
        tmp = _mm_unpackhi_epi64(tmp, tmp);                                                              \
        state1 = _mm_sha256rnds2_epu32(state1, state2, tmp);

        SHA256_ROUNDS_4(cw0, 0);
        SHA256_ROUNDS_4(cw1, 1);
        SHA256_ROUNDS_4(cw2, 2);
        SHA256_ROUNDS_4(cw3, 3);
        CYCLE_W(cw0, cw1, cw2, cw3);    SHA256_ROUNDS_4(cw0, 4);
        CYCLE_W(cw1, cw2, cw3, cw0);    SHA256_ROUNDS_4(cw1, 5);
        CYCLE_W(cw2, cw3, cw0, cw1);    SHA256_ROUNDS_4(cw2, 6);
        CYCLE_W(cw3, cw0, cw1, cw2);    SHA256_ROUNDS_4(cw3, 7);
        CYCLE_W(cw0, cw1, cw2, cw3);    SHA256_ROUNDS_4(cw0, 8);
        CYCLE_W(cw1, cw2, cw3, cw0);    SHA256_ROUNDS_4(cw1, 9);
        CYCLE_W(cw2, cw3, cw0, cw1);    SHA256_ROUNDS_4(cw2, 10);
        CYCLE_W(cw3, cw0, cw1, cw2);    SHA256_ROUNDS_4(cw3, 11);
        CYCLE_W(cw0, cw1, cw2, cw3);    SHA256_ROUNDS_4(cw0, 12);
        CYCLE_W(cw1, cw2, cw3, cw0);    SHA256_ROUNDS_4(cw1, 13);
        CYCLE_W(cw2, cw3, cw0, cw1);    SHA256_ROUNDS_4(cw2, 14);
        CYCLE_W(cw3, cw0, cw1, cw2);    SHA256_ROUNDS_4(cw3, 15);

#undef CYCLE_W
#undef SHA256_ROUNDS_4

        mH0145 = _mm_add_epi32(state1, mH0145);
        mH2367 = _mm_add_epi32(state2, mH2367);
    }
#endif

    void SHA256Hash::ProcessC(const uint8_t* pBuf, size_t length)
    {
        uint32_t a, b, c, d, e, f, g, h, s0, s1, T1, T2;
        uint32_t X[16], i;

        size_t blocks = length / 64;
        while (blocks--)
        {
            a = mContext.state[0];
            b = mContext.state[1];
            c = mContext.state[2];
            d = mContext.state[3];
            e = mContext.state[4];
            f = mContext.state[5];
            g = mContext.state[6];
            h = mContext.state[7];

            for (i = 0; i < 16; i++)
            {
                X[i] = B2U32(pBuf[0], 24) | B2U32(pBuf[1], 16) | B2U32(pBuf[2], 8) | B2U32(pBuf[3], 0);
                pBuf += 4;

                T1 = h;
                T1 += Sigma1(e);
                T1 += Ch(e, f, g);
                T1 += K.dw[i];
                T1 += X[i];

                T2 = Sigma0(a);
                T2 += Maj(a, b, c);

                h = g;
                g = f;
                f = e;
                e = d + T1;
                d = c;
                c = b;
                b = a;
                a = T1 + T2;
            }

            for (; i < 64; i++)
            {
                s0 = X[(i + 1) & 0x0f];
                s0 = sigma0(s0);
                s1 = X[(i + 14) & 0x0f];
                s1 = sigma1(s1);

                T1 = X[i & 0xf] += s0 + s1 + X[(i + 9) & 0xf];
                T1 += h + Sigma1(e) + Ch(e, f, g) + K.dw[i];
                T2 = Sigma0(a) + Maj(a, b, c);
                h = g;
                g = f;
                f = e;
                e = d + T1;
                d = c;
                c = b;
                b = a;
                a = T1 + T2;
            }

            mContext.state[0] += a;
            mContext.state[1] += b;
            mContext.state[2] += c;
            mContext.state[3] += d;
            mContext.state[4] += e;
            mContext.state[5] += f;
            mContext.state[6] += g;
            mContext.state[7] += h;
        }
    }

    void SHA256Hash::Transform(const uint8_t* data)
    {
        uint32_t a, b, c, d, e, f, g, h, i, j, t1, t2, m[64];

        for (i = 0, j = 0; i < 16; ++i, j += 4)
            m[i] = ((uint32_t)data[j] << 24) | ((uint32_t)data[j + 1] << 16) | ((uint32_t)data[j + 2] << 8) | (uint32_t)data[j + 3];
        for (; i < 64; ++i)
            m[i] = SIG1(m[i - 2]) + m[i - 7] + SIG0(m[i - 15]) + m[i - 16];

        a = mContext.state[0];
        b = mContext.state[1];
        c = mContext.state[2];
        d = mContext.state[3];
        e = mContext.state[4];
        f = mContext.state[5];
        g = mContext.state[6];
        h = mContext.state[7];

        for (i = 0; i < 64; ++i)
        {
            t1 = h + EP1(e) + CH(e, f, g) + K.dw[i] + m[i];
            t2 = EP0(a) + MAJ(a, b, c);
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }

        mContext.state[0] += a;
        mContext.state[1] += b;
        mContext.state[2] += c;
        mContext.state[3] += d;
        mContext.state[4] += e;
        mContext.state[5] += f;
        mContext.state[6] += g;
        mContext.state[7] += h;
    }

    void SHA256Hash::Compute(const uint8_t* pBuf, size_t length)
    {
        assert(pBuf);

#ifdef ZSIMD_X86
        if (mbSHAIntrinsic)
        {
            mBytesProcessed += length;

            if (mBufferCount)
            {
                size_t c = kBufferSize - mBufferCount;
                if (length < c)
                {
                    memcpy(mBlockBuffer + mBufferCount, pBuf, length);
                    mBufferCount += length;
                    return;
                }
                else
                {
                    memcpy(mBlockBuffer + mBufferCount, pBuf, c);
                    pBuf += c;
                    length -= c;
                    ProcessIntrinsic(mBlockBuffer);
                    mBufferCount = 0;
                }
            }

            while (length >= kBufferSize)
            {
                ProcessIntrinsic(pBuf);
                pBuf += kBufferSize;
                length -= kBufferSize;
            }

            if (length)
            {
                memcpy(mBlockBuffer, pBuf, length);
                mBufferCount = length;
            }
        }
        else
#endif
        {
            if (mContext.datalen > 0)
            {
                assert(mContext.datalen < 64);
                size_t nBytesToFill = 64 - mContext.datalen;
                if (length < nBytesToFill)
                {
                    memcpy(mContext.data + mContext.datalen, pBuf, length);
                    mContext.datalen += (uint32_t)length;
                    return;
                }
                memcpy(mContext.data + mContext.datalen, pBuf, nBytesToFill);

                mContext.bitlen += 512;
                ProcessC(mContext.data, 64);
                mContext.datalen = 0;
                pBuf += nBytesToFill;
                length -= nBytesToFill;
            }
            size_t nBlockBytesToConsume = 64 * (length / 64);
            mContext.bitlen += (8 * nBlockBytesToConsume);
            mContext.datalen = (uint32_t)(length % 64);

            ProcessC(pBuf, length);

            if (mContext.datalen != 0)
                memcpy(mContext.data, pBuf + nBlockBytesToConsume, mContext.datalen);
        }
    }

    void SHA256Hash::Final()
    {
#ifdef ZSIMD_X86
        if (mbSHAIntrinsic)
        {
            mBlockBuffer[mBufferCount++] = 0x80;

            if (mBufferCount + 8 > kBufferSize)
            {
                memset(mBlockBuffer + mBufferCount, 0, kBufferSize - mBufferCount);
                ProcessIntrinsic(mBlockBuffer);
                mBufferCount = 0;
            }

            memset(mBlockBuffer + mBufferCount, 0, kBufferSize - 8 - mBufferCount);

            __m128i tmp = _mm_loadl_epi64((__m128i*) & mBytesProcessed);
            tmp = _mm_slli_epi64(tmp, 3);
            const __m128i swapindex = _mm_set_epi8(-1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 2, 3, 4, 5, 6, 7);
            tmp = _mm_shuffle_epi8(tmp, swapindex);
            _mm_storel_epi64((__m128i*)(mBlockBuffer + kBufferSize - 8), tmp);

            ProcessIntrinsic(mBlockBuffer);

            __m128i h0123 = _mm_unpackhi_epi64(mH2367, mH0145);
            __m128i h4567 = _mm_unpacklo_epi64(mH2367, mH0145);

            const __m128i byteswapindex = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
            h0123 = _mm_shuffle_epi8(h0123, byteswapindex);
            h4567 = _mm_shuffle_epi8(h4567, byteswapindex);

            // Two 128-bit stores rather than one AVX one: Goldmont Atoms have the SHA extensions but no AVX.
            _mm_storeu_si128((__m128i*)mHash, h0123);
            _mm_storeu_si128((__m128i*)(mHash + 16), h4567);
        }
        else
#endif
        {
            uint32_t i = mContext.datalen;

            if (mContext.datalen < 56)
            {
                mContext.data[i++] = 0x80;
                while (i < 56)
                    mContext.data[i++] = 0x00;
            }
            else
            {
                mContext.data[i++] = 0x80;
                while (i < 64)
                    mContext.data[i++] = 0x00;
                Transform(mContext.data);
                memset(mContext.data, 0, 56);
            }

            mContext.bitlen += mContext.datalen * 8;
            mContext.data[63] = (uint8_t)(mContext.bitlen);
            mContext.data[62] = (uint8_t)(mContext.bitlen >> 8);
            mContext.data[61] = (uint8_t)(mContext.bitlen >> 16);
            mContext.data[60] = (uint8_t)(mContext.bitlen >> 24);
            mContext.data[59] = (uint8_t)(mContext.bitlen >> 32);
            mContext.data[58] = (uint8_t)(mContext.bitlen >> 40);
            mContext.data[57] = (uint8_t)(mContext.bitlen >> 48);
            mContext.data[56] = (uint8_t)(mContext.bitlen >> 56);
            Transform(mContext.data);

            for (i = 0; i < 4; ++i)
            {
                mHash[i] = (mContext.state[0] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 4] = (mContext.state[1] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 8] = (mContext.state[2] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 12] = (mContext.state[3] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 16] = (mContext.state[4] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 20] = (mContext.state[5] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 24] = (mContext.state[6] >> (24 - i * 8)) & 0x000000ff;
                mHash[i + 28] = (mContext.state[7] >> (24 - i * 8)) & 0x000000ff;
            }
        }
#ifdef _DEBUG
        sDebugHash = ToString();
#endif
    }

    //////////////////////////////////////////////////////////////////////////
    // SHA-3 implementation
    //////////////////////////////////////////////////////////////////////////

    static inline uint64_t sha3rotl(uint64_t x, uint64_t y)
    {
        return (((x) << (y)) | ((x) >> (64 - (y))));
    }

    static const uint64_t sha3KeccakfRoundConstant[24] =
    {
        0x0000000000000001, 0x0000000000008082, 0x800000000000808a, 0x8000000080008000, 0x000000000000808b,
        0x0000000080000001, 0x8000000080008081, 0x8000000000008009, 0x000000000000008a, 0x0000000000000088,
        0x0000000080008009, 0x000000008000000a, 0x000000008000808b, 0x800000000000008b, 0x8000000000008089,
        0x8000000000008003, 0x8000000000008002, 0x8000000000000080, 0x000000000000800a, 0x800000008000000a,
        0x8000000080008081, 0x8000000000008080, 0x0000000080000001, 0x8000000080008008
    };

    static void sha3Keccakf(uint64_t* st)
    {
        uint64_t st0 = st[0], st1 = st[1], st2 = st[2], st3 = st[3], st4 = st[4];
        uint64_t st5 = st[5], st6 = st[6], st7 = st[7], st8 = st[8], st9 = st[9];
        uint64_t st10 = st[10], st11 = st[11], st12 = st[12], st13 = st[13], st14 = st[14];
        uint64_t st15 = st[15], st16 = st[16], st17 = st[17], st18 = st[18], st19 = st[19];
        uint64_t st20 = st[20], st21 = st[21], st22 = st[22], st23 = st[23], st24 = st[24];

        for (int r = 0; r < 24; r++)
        {
            uint64_t a = st0 ^ st5 ^ st10 ^ st15 ^ st20;
            uint64_t b = st1 ^ st6 ^ st11 ^ st16 ^ st21;
            uint64_t c = st2 ^ st7 ^ st12 ^ st17 ^ st22;
            uint64_t d = st3 ^ st8 ^ st13 ^ st18 ^ st23;
            uint64_t e = st4 ^ st9 ^ st14 ^ st19 ^ st24;

            uint64_t ta = e ^ sha3rotl(b, 1);
            uint64_t tb = a ^ sha3rotl(c, 1);
            uint64_t tc = b ^ sha3rotl(d, 1);
            uint64_t td = c ^ sha3rotl(e, 1);
            uint64_t te = d ^ sha3rotl(a, 1);

            st0 ^= ta;  st5 ^= ta;  st10 ^= ta;  st15 ^= ta;  st20 ^= ta;
            st1 ^= tb;  st6 ^= tb;  st11 ^= tb;  st16 ^= tb;  st21 ^= tb;
            st2 ^= tc;  st7 ^= tc;  st12 ^= tc;  st17 ^= tc;  st22 ^= tc;
            st3 ^= td;  st8 ^= td;  st13 ^= td;  st18 ^= td;  st23 ^= td;
            st4 ^= te;  st9 ^= te;  st14 ^= te;  st19 ^= te;  st24 ^= te;

            uint64_t nst0 = st0;
            uint64_t nst1 = sha3rotl(st6, 44);   uint64_t nst2 = sha3rotl(st12, 43);
            uint64_t nst3 = sha3rotl(st18, 21);   uint64_t nst4 = sha3rotl(st24, 14);
            uint64_t nst5 = sha3rotl(st3, 28);    uint64_t nst6 = sha3rotl(st9, 20);
            uint64_t nst7 = sha3rotl(st10, 3);    uint64_t nst8 = sha3rotl(st16, 45);
            uint64_t nst9 = sha3rotl(st22, 61);   uint64_t nst10 = sha3rotl(st1, 1);
            uint64_t nst11 = sha3rotl(st7, 6);     uint64_t nst12 = sha3rotl(st13, 25);
            uint64_t nst13 = sha3rotl(st19, 8);    uint64_t nst14 = sha3rotl(st20, 18);
            uint64_t nst15 = sha3rotl(st4, 27);    uint64_t nst16 = sha3rotl(st5, 36);
            uint64_t nst17 = sha3rotl(st11, 10);   uint64_t nst18 = sha3rotl(st17, 15);
            uint64_t nst19 = sha3rotl(st23, 56);   uint64_t nst20 = sha3rotl(st2, 62);
            uint64_t nst21 = sha3rotl(st8, 55);    uint64_t nst22 = sha3rotl(st14, 39);
            uint64_t nst23 = sha3rotl(st15, 41);   uint64_t nst24 = sha3rotl(st21, 2);

            st0 = nst0 ^ (~nst1 & nst2);   st1 = nst1 ^ (~nst2 & nst3);
            st2 = nst2 ^ (~nst3 & nst4);   st3 = nst3 ^ (~nst4 & nst0);
            st4 = nst4 ^ (~nst0 & nst1);

            st5 = nst5 ^ (~nst6 & nst7);   st6 = nst6 ^ (~nst7 & nst8);
            st7 = nst7 ^ (~nst8 & nst9);   st8 = nst8 ^ (~nst9 & nst5);
            st9 = nst9 ^ (~nst5 & nst6);

            st10 = nst10 ^ (~nst11 & nst12);  st11 = nst11 ^ (~nst12 & nst13);
            st12 = nst12 ^ (~nst13 & nst14);  st13 = nst13 ^ (~nst14 & nst10);
            st14 = nst14 ^ (~nst10 & nst11);

            st15 = nst15 ^ (~nst16 & nst17);  st16 = nst16 ^ (~nst17 & nst18);
            st17 = nst17 ^ (~nst18 & nst19);  st18 = nst18 ^ (~nst19 & nst15);
            st19 = nst19 ^ (~nst15 & nst16);

            st20 = nst20 ^ (~nst21 & nst22);  st21 = nst21 ^ (~nst22 & nst23);
            st22 = nst22 ^ (~nst23 & nst24);  st23 = nst23 ^ (~nst24 & nst20);
            st24 = nst24 ^ (~nst20 & nst21);

            st0 ^= sha3KeccakfRoundConstant[r];
        }

        st[0] = st0;  st[1] = st1;  st[2] = st2;  st[3] = st3;  st[4] = st4;
        st[5] = st5;  st[6] = st6;  st[7] = st7;  st[8] = st8;  st[9] = st9;
        st[10] = st10; st[11] = st11; st[12] = st12; st[13] = st13; st[14] = st14;
        st[15] = st15; st[16] = st16; st[17] = st17; st[18] = st18; st[19] = st19;
        st[20] = st20; st[21] = st21; st[22] = st22; st[23] = st23; st[24] = st24;
    }

    SHA3Hash::SHA3Hash()
    {
        Init();
    }

    void SHA3Hash::Init()
    {
        memset(mHash, 0, sizeof(mHash));
#ifdef _DEBUG
        sDebugHash = ToString();
#endif

        mContext.digestLen = 32;
        memset(mContext.state.b, 0, sizeof(mContext.state.b));
        mContext.blockSize = (uint8_t)(200 - 2 * mContext.digestLen);  // sponge: 200 - 2*32 = 136
        mContext.blockIndex = 0;
    }

    void SHA3Hash::Compute(const uint8_t* pBuf, size_t length)
    {
        assert(pBuf);

        const uint8_t k = mContext.blockSize;
        uint8_t j = mContext.blockIndex;

        for (size_t i = 0; i < length; ++i)
        {
            mContext.state.b[j++] ^= pBuf[i];
            if (j < k)
                continue;

            sha3Keccakf(mContext.state.q);
            j = 0;
        }

        mContext.blockIndex = j;
    }

    void SHA3Hash::Final()
    {
        mContext.state.b[mContext.blockIndex] ^= 0x06;
        mContext.state.b[mContext.blockSize - 1] ^= 0x80;
        sha3Keccakf(mContext.state.q);

        for (uint32_t i = 0; i < mContext.digestLen; i++)
            mHash[i] = mContext.state.b[i];

#ifdef _DEBUG
        sDebugHash = ToString();
#endif
    }

} // namespace SHA