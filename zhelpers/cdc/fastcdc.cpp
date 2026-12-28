/*
 * Adapted for ZLibraries from Joseph Calderon's FastCDC implementation.
 * https://github.com/sleepybishop/fastcdc
 * The upstream project also credits iscc/fastcdc-py and ronomon/deduplication.
 * Their license notices are recorded in THIRD_PARTY_NOTICES.txt.
 *
 * MIT License
 *
 * Copyright (c) 2020 Joseph Calderon
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "fastcdc.h"
#include <math.h>
#include <thread>
#include <chrono>
#include <future>

using namespace std;

#define TRY_OPTIMIZATIONS
#ifdef TRY_OPTIMIZATIONS

#if defined(__GNUC__) || defined(__clang__)
    #define UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
    #define UNLIKELY(x) (x)
#endif

#define FASTCDC_CLAMP(x, a, b) ((x < (a)) ? (a) : ((x > b) ? b : x))
#define FASTCDC_UCLAMP(x, b) ((x > b) ? b : x)
#define FASTCDC_DIVCEIL(a, b) ((a) / (b) + ((a) % (b) ? 1 : 0))
#define FASTCDC_MASK(x) (uint32_t)((1 << FASTCDC_CLAMP(x, 1, 31)) - 1)

#define AVERAGE_MIN (1 << 8)
#define AVERAGE_MAX (1 << 28)
#define MINIMUM_MIN (AVERAGE_MIN >> 2)
#define MINIMUM_MAX (AVERAGE_MAX >> 2)
#define MAXIMUM_MIN (AVERAGE_MIN << 2)
#define MAXIMUM_MAX (AVERAGE_MAX << 2)

alignas(64) static const uint32_t GEAR[] = {
    0x5C95C078, 0x22408989, 0x2D48A214, 0x12842087, 0x530F8AFB, 0x474536B9,
    0x2963B4F1, 0x44CB738B, 0x4EA7403D, 0x4D606B6E, 0x074EC5D3, 0x3AF39D18,
    0x726003CA, 0x37A62A74, 0x51A2F58E, 0x7506358E, 0x5D4AB128, 0x4D4AE17B,
    0x41E85924, 0x470C36F7, 0x4741CBE1, 0x01BB7F30, 0x617C1DE3, 0x2B0C3A1F,
    0x50C48F73, 0x21A82D37, 0x6095ACE0, 0x419167A0, 0x3CAF49B0, 0x40CEA62D,
    0x66BC1C66, 0x545E1DAD, 0x2BFA77CD, 0x6E85DA24, 0x5FB0BDC5, 0x652CFC29,
    0x3A0AE1AB, 0x2837E0F3, 0x6387B70E, 0x13176012, 0x4362C2BB, 0x66D8F4B1,
    0x37FCE834, 0x2C9CD386, 0x21144296, 0x627268A8, 0x650DF537, 0x2805D579,
    0x3B21EBBD, 0x7357ED34, 0x3F58B583, 0x7150DDCA, 0x7362225E, 0x620A6070,
    0x2C5EF529, 0x7B522466, 0x768B78C0, 0x4B54E51E, 0x75FA07E5, 0x06A35FC6,
    0x30B71024, 0x1C8626E1, 0x296AD578, 0x28D7BE2E, 0x1490A05A, 0x7CEE43BD,
    0x698B56E3, 0x09DC0126, 0x4ED6DF6E, 0x02C1BFC7, 0x2A59AD53, 0x29C0E434,
    0x7D6C5278, 0x507940A7, 0x5EF6BA93, 0x68B6AF1E, 0x46537276, 0x611BC766,
    0x155C587D, 0x301BA847, 0x2CC9DDA7, 0x0A438E2C, 0x0A69D514, 0x744C72D3,
    0x4F326B9B, 0x7EF34286, 0x4A0EF8A7, 0x6AE06EBE, 0x669C5372, 0x12402DCB,
    0x5FEAE99D, 0x76C7F4A7, 0x6ABDB79C, 0x0DFAA038, 0x20E2282C, 0x730ED48B,
    0x069DAC2F, 0x168ECF3E, 0x2610E61F, 0x2C512C8E, 0x15FB8C06, 0x5E62BC76,
    0x69555135, 0x0ADB864C, 0x4268F914, 0x349AB3AA, 0x20EDFDB2, 0x51727981,
    0x37B4B3D8, 0x5DD17522, 0x6B2CBFE4, 0x5C47CF9F, 0x30FA1CCD, 0x23DEDB56,
    0x13D1F50A, 0x64EDDEE7, 0x0820B0F7, 0x46E07308, 0x1E2D1DFD, 0x17B06C32,
    0x250036D8, 0x284DBF34, 0x68292EE0, 0x362EC87C, 0x087CB1EB, 0x76B46720,
    0x104130DB, 0x71966387, 0x482DC43F, 0x2388EF25, 0x524144E1, 0x44BD834E,
    0x448E7DA3, 0x3FA6EAF9, 0x3CDA215C, 0x3A500CF3, 0x395CB432, 0x5195129F,
    0x43945F87, 0x51862CA4, 0x56EA8FF1, 0x201034DC, 0x4D328FF5, 0x7D73A909,
    0x6234D379, 0x64CFBF9C, 0x36F6589A, 0x0A2CE98A, 0x5FE4D971, 0x03BC15C5,
    0x44021D33, 0x16C1932B, 0x37503614, 0x1ACAF69D, 0x3F03B779, 0x49E61A03,
    0x1F52D7EA, 0x1C6DDD5C, 0x062218CE, 0x07E7A11A, 0x1905757A, 0x7CE00A53,
    0x49F44F29, 0x4BCC70B5, 0x39FEEA55, 0x5242CEE8, 0x3CE56B85, 0x00B81672,
    0x46BEECCC, 0x3CA0AD56, 0x2396CEE8, 0x78547F40, 0x6B08089B, 0x66A56751,
    0x781E7E46, 0x1E2CF856, 0x3BC13591, 0x494A4202, 0x520494D7, 0x2D87459A,
    0x757555B6, 0x42284CC1, 0x1F478507, 0x75C95DFF, 0x35FF8DD7, 0x4E4757ED,
    0x2E11F88C, 0x5E1B5048, 0x420E6699, 0x226B0695, 0x4D1679B4, 0x5A22646F,
    0x161D1131, 0x125C68D9, 0x1313E32E, 0x4AA85724, 0x21DC7EC1, 0x4FFA29FE,
    0x72968382, 0x1CA8EEF3, 0x3F3B1C28, 0x39C2FB6C, 0x6D76493F, 0x7A22A62E,
    0x789B1C2A, 0x16E0CB53, 0x7DECEEEB, 0x0DC7E1C6, 0x5C75BF3D, 0x52218333,
    0x106DE4D6, 0x7DC64422, 0x65590FF4, 0x2C02EC30, 0x64A9AC67, 0x59CAB2E9,
    0x4A21D2F3, 0x0F616E57, 0x23B54EE8, 0x02730AAA, 0x2F3C634D, 0x7117FC6C,
    0x01AC6F05, 0x5A9ED20C, 0x158C4E2A, 0x42B699F0, 0x0C7C14B3, 0x02BD9641,
    0x15AD56FC, 0x1C722F60, 0x7DA1AF91, 0x23E0DBCB, 0x0E93E12B, 0x64B2791D,
    0x440D2476, 0x588EA8DD, 0x4665A658, 0x7446C418, 0x1877A774, 0x5626407E,
    0x7F63BD46, 0x32D2DBD8, 0x3C790F4A, 0x772B7239, 0x6F8B2826, 0x677FF609,
    0x0DC82C11, 0x23FFE354, 0x2EAC53A6, 0x16139E09, 0x0AFD0DBC, 0x2A4D4237,
    0x56A368C7, 0x234325E4, 0x2DCE9187, 0x32E8EA7E };

static uint32_t normal_size(const uint32_t mi, const uint32_t av, const uint32_t len)
{
    uint32_t off = mi + FASTCDC_DIVCEIL(mi, 2);
    if (off > av)
        off = av;
    uint32_t sz = av - off;
    if (sz > len)
        return len;
    return sz;
}

size_t fcdc_cut(const uint8_t* RESTRICT src, const size_t len, const fcdc_ctx& ctx)
{
    size_t n, fp = 0, i = (len < ctx.mi) ? len : ctx.mi;
    n = (ctx.ns < len) ? ctx.ns : len;
    for (; i + 7 < n; i += 8) {
        if ((i & 0xFF) == 0)  // every 256 bytes
            _mm_prefetch((const char*)(src + i + 512), _MM_HINT_T0);

        fp = (fp >> 1) + GEAR[src[i]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 1;
        fp = (fp >> 1) + GEAR[src[i + 1]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 2;
        fp = (fp >> 1) + GEAR[src[i + 2]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 3;
        fp = (fp >> 1) + GEAR[src[i + 3]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 4;

        fp = (fp >> 1) + GEAR[src[i + 4]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 5;
        fp = (fp >> 1) + GEAR[src[i + 5]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 6;
        fp = (fp >> 1) + GEAR[src[i + 6]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 7;
        fp = (fp >> 1) + GEAR[src[i + 7]];
        if (UNLIKELY(!(fp & ctx.mask_s))) return i + 8;
    }
    for (; i < n; i++) 
    {
        fp = (fp >> 1) + GEAR[src[i]];
        if (!(fp & ctx.mask_s))
            return i + 1;
    }
    n = (ctx.ma < len) ? ctx.ma : len;
    for (; i < n; i++) 
    {
        fp = (fp >> 1) + GEAR[src[i]];
        if (!(fp & ctx.mask_l))
            return i + 1;
    }
    return i;
}


inline void HashNPush(tChunkVector& vec, const uint8_t* data, int64_t start, int64_t len, bool bHash)
{
    chunk c;
    c.start = start;
    c.length = len;
    if (bHash)
        c.hash = SHA::ComputeHash(data, (size_t)len);
    vec.emplace_back(std::move(c));
}

void StitchBoundaries(const uint8_t* data, int64_t totalLen,
    const fcdc_ctx& ctx,
    const std::vector<std::pair<int64_t, int64_t>>& segments,
    tChunkVector& cuts, bool bHash)
{
    int64_t coveredTo = 0;

    for (size_t s = 1; s < segments.size(); s++)
    {
        int64_t seam = segments[s].first;
        if (seam <= coveredTo)
            continue;

        int64_t winStart = std::max((int64_t)0, seam - (int64_t)ctx.ma);

        auto anchorIt = std::lower_bound(cuts.begin(), cuts.end(), winStart,
            [](const chunk& c, int64_t v) { return c.start < v; });
        if (anchorIt != cuts.begin()) --anchorIt;
        int64_t scanFrom = anchorIt->start + anchorIt->length;

        // Re-scan until we land on an existing chunk boundary (convergence)
        tChunkVector stitched;
        int64_t pos = scanFrom;
        int consecutiveMatches = 0;
        while (pos < totalLen)
        {
            int64_t cut = (int64_t)fcdc_cut(data + pos, (size_t)(totalLen - pos), ctx);
            HashNPush(stitched, data + pos, pos, cut, bHash);
            pos += cut;

            // Past the seam, check if we've converged with an existing boundary
            if (pos > seam)
            {
                auto it = std::lower_bound(cuts.begin(), cuts.end(), pos,
                    [](const chunk& c, int64_t v) { return c.start < v; });
                if (it != cuts.end() && it->start == pos)
                {
                    ++consecutiveMatches;
                    if (consecutiveMatches >= 2)
                        break;  // converged — all subsequent cuts are identical
                }
                else
                {
                    consecutiveMatches = 0;
                }
            }
        }

        // Erase everything from after anchor to where re-scan reached
        auto removeBegin = std::next(anchorIt);
        auto removeEnd = std::lower_bound(cuts.begin(), cuts.end(), pos,
            [](const chunk& c, int64_t v) { return c.start < v; });
        cuts.erase(removeBegin, removeEnd);

        if (!stitched.empty())
        {
            auto insertIt = std::lower_bound(cuts.begin(), cuts.end(), stitched.front().start,
                [](const chunk& c, int64_t v) { return c.start < v; });
            cuts.insert(insertIt, stitched.begin(), stitched.end());
        }

        coveredTo = pos;
    }
}

tChunkVector ParallelCDC(const uint8_t* data, int64_t totalLen, const fcdc_ctx& ctx, int64_t numThreads, bool bHash)
{
    if (numThreads <= 0)
        numThreads = (int64_t)std::thread::hardware_concurrency();
    numThreads = std::max<int64_t>(1, std::min<int64_t>(numThreads, (totalLen / ctx.ma) + 1));

    // Build segment boundaries
    int64_t segSize = (totalLen + numThreads - 1) / numThreads;
    std::vector<std::pair<int64_t, int64_t>> segments;
    for (int i = 0; i < numThreads; i++)
    {
        int64_t start = (int64_t)i * segSize;
        int64_t end = std::min(start + segSize, totalLen);
        segments.emplace_back(start, end);
        if (end >= totalLen) break;
    }

    // Launch threads
    std::vector<std::future<tChunkVector>> futures;
    futures.reserve(segments.size());

    for (auto [seg_start, seg_end] : segments)
    {
        futures.push_back(std::async(std::launch::async, [=, &ctx]()
            {
                tChunkVector cuts;
                size_t fp = 0;

                // Scan segment — call fcdc_cut but we need to feed our warmed fp.
                // Since fcdc_cut always starts fp=0 internally, we inline the scan here.
                int64_t pos = seg_start;
                while (pos < seg_end)
                {
                    int64_t remaining = seg_end - pos;
                    int64_t  n = remaining;

                    // min chunk: skip ahead without recording
                    int64_t mi_skip = std::min<int64_t>(ctx.mi, (seg_end - pos));
                    int64_t i = mi_skip;

                    // small mask scan (unrolled 8x)
                    int64_t ns = std::min<int64_t>((int64_t)ctx.ns, n);
                    bool found = false;
                    for (; i + 7 < ns; i += 8)
                    {
                        if ((i & 0xFF) == 0)
                            _mm_prefetch((const char*)(data + pos + i + 512), _MM_HINT_T0);

                        fp = (fp >> 1) + GEAR[data[pos + i]];
//                        if (UNLIKELY(!(fp & ctx.mask_s))) { cuts.push_back(pos + i + 1); pos += i + 1; fp = 0; found = true; break; }
                        if (UNLIKELY(!(fp & ctx.mask_s)))  { HashNPush(cuts, data + pos, pos, i + 1, bHash); pos += i + 1;  fp = 0;  found = true;  break; }



                        fp = (fp >> 1) + GEAR[data[pos + i + 1]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 2, bHash); pos += i + 2;  fp = 0;  found = true;  break; }

                        fp = (fp >> 1) + GEAR[data[pos + i + 2]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 3, bHash); pos += i + 3;  fp = 0;  found = true;  break; }

                        fp = (fp >> 1) + GEAR[data[pos + i + 3]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 4, bHash); pos += i + 4;  fp = 0;  found = true;  break; }

                        fp = (fp >> 1) + GEAR[data[pos + i + 4]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 5, bHash); pos += i + 5;  fp = 0;  found = true;  break; }

                        fp = (fp >> 1) + GEAR[data[pos + i + 5]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 6, bHash); pos += i + 6;  fp = 0;  found = true;  break; }

                        fp = (fp >> 1) + GEAR[data[pos + i + 6]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 7, bHash); pos += i + 7;  fp = 0;  found = true;  break; }


                        fp = (fp >> 1) + GEAR[data[pos + i + 7]];
                        if (UNLIKELY(!(fp & ctx.mask_s))) { HashNPush(cuts, data + pos, pos, i + 8, bHash); pos += i + 8;  fp = 0;  found = true;  break; }
                    }
                    if (found) continue;

                    for (; i < ns; i++)
                    {
                        fp = (fp >> 1) + GEAR[data[pos + i]];
                        if (!(fp & ctx.mask_s))  {  HashNPush(cuts, data + pos, pos, i + 1, bHash); pos += i + 1; fp = 0; found = true; break;  }
                    }
                    if (found) continue;

                    // large mask scan
                    int64_t ma = std::min<int64_t>(ctx.ma, n);
                    for (; i < ma; i++)
                    {
                        fp = (fp >> 1) + GEAR[data[pos + i]];
                        if (!(fp & ctx.mask_l))  { HashNPush(cuts, data + pos, pos, i + 1, bHash); pos += i + 1; fp = 0; found = true; break; }
                    }
                    if (found) continue;

                    // hit max — forced cut
                    HashNPush(cuts, data + pos, pos, i, bHash);
                    pos += i;
                    fp = 0;
                }

                return cuts;
            }));
    }

    // Collect results in order
    tChunkVector finalCuts;
    for (auto& f : futures)
    {
        tChunkVector segCuts = f.get();
        finalCuts.insert(finalCuts.end(), segCuts.begin(), segCuts.end());
    }

    StitchBoundaries(data, totalLen, ctx, segments, finalCuts, bHash);

    return finalCuts;
}



fcdc_ctx fastcdc_init(uint32_t mi, uint32_t av, uint32_t ma)
{
    uint32_t cmi = FASTCDC_CLAMP(mi, MINIMUM_MIN, MINIMUM_MAX);
    uint32_t cav = FASTCDC_CLAMP(av, AVERAGE_MIN, AVERAGE_MAX);
    uint32_t cma = FASTCDC_CLAMP(ma, MAXIMUM_MIN, MAXIMUM_MAX);
    uint32_t bits = (uint32_t)round(log2(cav));
    fcdc_ctx ctx =
    {
      cmi,
      cav,
      cma,
      normal_size(cmi, cav, cma),
      FASTCDC_MASK(bits + 1),
      FASTCDC_MASK(bits - 1),
      0
    };
    return ctx;
}








#else // !TRY_OPTIMIZATIONS

#define FASTCDC_CLAMP(x, a, b) ((x < (a)) ? (a) : ((x > b) ? b : x))
#define FASTCDC_UCLAMP(x, b) ((x > b) ? b : x)
#define FASTCDC_DIVCEIL(a, b) ((a) / (b) + ((a) % (b) ? 1 : 0))
#define FASTCDC_MASK(x) (uint32_t)((1 << FASTCDC_CLAMP(x, 1, 31)) - 1)

#define AVERAGE_MIN (1 << 8)
#define AVERAGE_MAX (1 << 28)
#define MINIMUM_MIN (AVERAGE_MIN >> 2)
#define MINIMUM_MAX (AVERAGE_MAX >> 2)
#define MAXIMUM_MIN (AVERAGE_MIN << 2)
#define MAXIMUM_MAX (AVERAGE_MAX << 2)

static const uint32_t GEAR[] = {
    0x5C95C078, 0x22408989, 0x2D48A214, 0x12842087, 0x530F8AFB, 0x474536B9,
    0x2963B4F1, 0x44CB738B, 0x4EA7403D, 0x4D606B6E, 0x074EC5D3, 0x3AF39D18,
    0x726003CA, 0x37A62A74, 0x51A2F58E, 0x7506358E, 0x5D4AB128, 0x4D4AE17B,
    0x41E85924, 0x470C36F7, 0x4741CBE1, 0x01BB7F30, 0x617C1DE3, 0x2B0C3A1F,
    0x50C48F73, 0x21A82D37, 0x6095ACE0, 0x419167A0, 0x3CAF49B0, 0x40CEA62D,
    0x66BC1C66, 0x545E1DAD, 0x2BFA77CD, 0x6E85DA24, 0x5FB0BDC5, 0x652CFC29,
    0x3A0AE1AB, 0x2837E0F3, 0x6387B70E, 0x13176012, 0x4362C2BB, 0x66D8F4B1,
    0x37FCE834, 0x2C9CD386, 0x21144296, 0x627268A8, 0x650DF537, 0x2805D579,
    0x3B21EBBD, 0x7357ED34, 0x3F58B583, 0x7150DDCA, 0x7362225E, 0x620A6070,
    0x2C5EF529, 0x7B522466, 0x768B78C0, 0x4B54E51E, 0x75FA07E5, 0x06A35FC6,
    0x30B71024, 0x1C8626E1, 0x296AD578, 0x28D7BE2E, 0x1490A05A, 0x7CEE43BD,
    0x698B56E3, 0x09DC0126, 0x4ED6DF6E, 0x02C1BFC7, 0x2A59AD53, 0x29C0E434,
    0x7D6C5278, 0x507940A7, 0x5EF6BA93, 0x68B6AF1E, 0x46537276, 0x611BC766,
    0x155C587D, 0x301BA847, 0x2CC9DDA7, 0x0A438E2C, 0x0A69D514, 0x744C72D3,
    0x4F326B9B, 0x7EF34286, 0x4A0EF8A7, 0x6AE06EBE, 0x669C5372, 0x12402DCB,
    0x5FEAE99D, 0x76C7F4A7, 0x6ABDB79C, 0x0DFAA038, 0x20E2282C, 0x730ED48B,
    0x069DAC2F, 0x168ECF3E, 0x2610E61F, 0x2C512C8E, 0x15FB8C06, 0x5E62BC76,
    0x69555135, 0x0ADB864C, 0x4268F914, 0x349AB3AA, 0x20EDFDB2, 0x51727981,
    0x37B4B3D8, 0x5DD17522, 0x6B2CBFE4, 0x5C47CF9F, 0x30FA1CCD, 0x23DEDB56,
    0x13D1F50A, 0x64EDDEE7, 0x0820B0F7, 0x46E07308, 0x1E2D1DFD, 0x17B06C32,
    0x250036D8, 0x284DBF34, 0x68292EE0, 0x362EC87C, 0x087CB1EB, 0x76B46720,
    0x104130DB, 0x71966387, 0x482DC43F, 0x2388EF25, 0x524144E1, 0x44BD834E,
    0x448E7DA3, 0x3FA6EAF9, 0x3CDA215C, 0x3A500CF3, 0x395CB432, 0x5195129F,
    0x43945F87, 0x51862CA4, 0x56EA8FF1, 0x201034DC, 0x4D328FF5, 0x7D73A909,
    0x6234D379, 0x64CFBF9C, 0x36F6589A, 0x0A2CE98A, 0x5FE4D971, 0x03BC15C5,
    0x44021D33, 0x16C1932B, 0x37503614, 0x1ACAF69D, 0x3F03B779, 0x49E61A03,
    0x1F52D7EA, 0x1C6DDD5C, 0x062218CE, 0x07E7A11A, 0x1905757A, 0x7CE00A53,
    0x49F44F29, 0x4BCC70B5, 0x39FEEA55, 0x5242CEE8, 0x3CE56B85, 0x00B81672,
    0x46BEECCC, 0x3CA0AD56, 0x2396CEE8, 0x78547F40, 0x6B08089B, 0x66A56751,
    0x781E7E46, 0x1E2CF856, 0x3BC13591, 0x494A4202, 0x520494D7, 0x2D87459A,
    0x757555B6, 0x42284CC1, 0x1F478507, 0x75C95DFF, 0x35FF8DD7, 0x4E4757ED,
    0x2E11F88C, 0x5E1B5048, 0x420E6699, 0x226B0695, 0x4D1679B4, 0x5A22646F,
    0x161D1131, 0x125C68D9, 0x1313E32E, 0x4AA85724, 0x21DC7EC1, 0x4FFA29FE,
    0x72968382, 0x1CA8EEF3, 0x3F3B1C28, 0x39C2FB6C, 0x6D76493F, 0x7A22A62E,
    0x789B1C2A, 0x16E0CB53, 0x7DECEEEB, 0x0DC7E1C6, 0x5C75BF3D, 0x52218333,
    0x106DE4D6, 0x7DC64422, 0x65590FF4, 0x2C02EC30, 0x64A9AC67, 0x59CAB2E9,
    0x4A21D2F3, 0x0F616E57, 0x23B54EE8, 0x02730AAA, 0x2F3C634D, 0x7117FC6C,
    0x01AC6F05, 0x5A9ED20C, 0x158C4E2A, 0x42B699F0, 0x0C7C14B3, 0x02BD9641,
    0x15AD56FC, 0x1C722F60, 0x7DA1AF91, 0x23E0DBCB, 0x0E93E12B, 0x64B2791D,
    0x440D2476, 0x588EA8DD, 0x4665A658, 0x7446C418, 0x1877A774, 0x5626407E,
    0x7F63BD46, 0x32D2DBD8, 0x3C790F4A, 0x772B7239, 0x6F8B2826, 0x677FF609,
    0x0DC82C11, 0x23FFE354, 0x2EAC53A6, 0x16139E09, 0x0AFD0DBC, 0x2A4D4237,
    0x56A368C7, 0x234325E4, 0x2DCE9187, 0x32E8EA7E };

static uint32_t normal_size(const uint32_t mi, const uint32_t av, const uint32_t len)
{
    uint32_t off = mi + FASTCDC_DIVCEIL(mi, 2);
    if (off > av)
        off = av;
    uint32_t sz = av - off;
    if (sz > len)
        return len;
    return sz;
}

size_t fcdc_cut(const uint8_t* src, const size_t len, const fcdc_ctx& ctx)
{
    size_t n, fp = 0, i = (len < ctx.mi) ? len : ctx.mi;
    n = (ctx.ns < len) ? ctx.ns : len;
    for (; i < n; i++) {
        fp = (fp >> 1) + GEAR[src[i]];
        if (!(fp & ctx.mask_s))
            return i + 1;
    }
    n = (ctx.ma < len) ? ctx.ma : len;
    for (; i < n; i++) {
        fp = (fp >> 1) + GEAR[src[i]];
        if (!(fp & ctx.mask_l))
            return i + 1;
    }
    return i;
}

fcdc_ctx fastcdc_init(uint32_t mi, uint32_t av, uint32_t ma)
{
    uint32_t cmi = FASTCDC_CLAMP(mi, MINIMUM_MIN, MINIMUM_MAX);
    uint32_t cav = FASTCDC_CLAMP(av, AVERAGE_MIN, AVERAGE_MAX);
    uint32_t cma = FASTCDC_CLAMP(ma, MAXIMUM_MIN, MAXIMUM_MAX);
    uint32_t bits = (uint32_t)round(log2(cav));
    fcdc_ctx ctx =
    {
      cmi,
      cav,
      cma,
      normal_size(cmi, cav, cma),
      FASTCDC_MASK(bits + 1),
      FASTCDC_MASK(bits - 1),
      0
    };
    return ctx;
}

#endif // !TRY_OPTIMIZATIONS