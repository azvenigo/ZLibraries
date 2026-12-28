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

#pragma once
#include <stdlib.h>
#include "zhelpers/sha.h"
#include <stdint.h>
#include <vector>

#if defined(_MSC_VER)
#define RESTRICT __restrict
#elif defined(__GNUC__) || defined(__clang__)
#define RESTRICT __restrict__
#else
#define RESTRICT
#endif


struct fcdc_ctx 
{
  uint32_t mi;
  uint32_t av;
  uint32_t ma;
  uint32_t ns;
  uint32_t mask_s;
  uint32_t mask_l;
  size_t pos;
};

struct chunk
{
    int64_t start = 0;
    int64_t length = 0;
    SHA::tSHAPtr hash;

    inline bool operator==(const chunk& rhs) const
    {
        return start == rhs.start && length == rhs.length && SHA::Equal(hash, rhs.hash);
    }

    inline bool operator<(const chunk& rhs) const
    {
        return start < rhs.start;
    }
};

typedef std::vector<chunk> tChunkVector;


fcdc_ctx fastcdc_init(uint32_t mi, uint32_t av, uint32_t ma);
size_t fcdc_cut(const uint8_t* RESTRICT src, const size_t len, const fcdc_ctx& ctx);
tChunkVector ParallelCDC(const uint8_t* data, int64_t totalLen, const fcdc_ctx& ctx, int64_t numThreads = 0, bool bHash = true);
