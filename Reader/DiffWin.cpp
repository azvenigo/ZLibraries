#include "DiffWin.h"
#include "zhelpers/file/ZFileMMIO.h"
#include "zhelpers/cdc/fastcdc.h"
#include "zhelpers/sha.h"
#include <cstring>
#include <cstdint>
#include <unordered_map>

#ifndef _WIN64
    #include <sys/select.h>
    #include <unistd.h>
#endif

using namespace std;

namespace CLP
{

// ─────────────────────────────────────────────────────────────────────────────
// Myers diff helpers (text mode)
// ─────────────────────────────────────────────────────────────────────────────

enum class EditOp { kKeep, kDelete, kInsert };

struct Edit
{
    EditOp  op;
    int64_t ai;   // index into A; -1 for Insert
    int64_t bi;   // index into B; -1 for Delete
};

// O(ND) Myers diff over two sequences of length N and M; eq(i, j) compares A[i] to B[j].
// Fills the edit script in forward order. Returns false if more than maxD edits are needed.
// Memory is ~D^2 entries (each step snapshots only its live diagonals).
template <typename Eq>
static bool ComputeEditScript(int64_t N, int64_t M, Eq eq, vector<Edit>& edits, int64_t maxD = INT64_MAX)
{
    edits.clear();
    if (N == 0 && M == 0) return true;

    if (N == 0 || M == 0) {
        if (N + M > maxD) return false;
        for (int64_t i = 0; i < N; i++) edits.push_back({ EditOp::kDelete, i, -1 });
        for (int64_t i = 0; i < M; i++) edits.push_back({ EditOp::kInsert, -1, i });
        return true;
    }

    int64_t Dlim = min(N + M, maxD);
    int64_t off  = Dlim + 1;   // so k-1+off >= 0 for every k in [-Dlim, Dlim]

    vector<int64_t> V((size_t)(2 * Dlim + 3), 0);
    vector<vector<int64_t>> traces;   // traces[d] = V before step d, diagonals [-d, d]

    int64_t finalD = 0;
    bool found = false;

    for (int64_t d = 0; d <= Dlim && !found; d++) {
        traces.emplace_back(V.begin() + (off - d), V.begin() + (off + d + 1));
        for (int64_t k = -d; k <= d; k += 2) {
            int64_t x;
            if (k == -d || (k != d && V[(size_t)(k - 1 + off)] < V[(size_t)(k + 1 + off)]))
                x = V[(size_t)(k + 1 + off)];
            else
                x = V[(size_t)(k - 1 + off)] + 1;

            int64_t y = x - k;
            while (x < N && y < M && eq(x, y)) { x++; y++; }

            V[(size_t)(k + off)] = x;
            if (x >= N && y >= M) { finalD = d; found = true; break; }
        }
    }
    if (!found) return false;

    // Backtrack from (N,M) to (0,0)
    edits.reserve((size_t)(finalD * 2 + N));

    int64_t x = N, y = M;
    for (int64_t d = finalD; d > 0; d--) {
        const vector<int64_t>& pV = traces[(size_t)d];   // V as it was after step d-1
        auto at = [&](int64_t k) { return pV[(size_t)(k + d)]; };
        int64_t k = x - y;

        int64_t prev_k;
        if (k == -d || (k != d && at(k - 1) < at(k + 1)))
            prev_k = k + 1;   // insertion
        else
            prev_k = k - 1;   // deletion

        int64_t prev_x = at(prev_k);
        int64_t prev_y = prev_x - prev_k;

        // Unwind the snake (keeps)
        int64_t sx = (prev_k == k + 1) ? prev_x : prev_x + 1;
        while (x > sx) { x--; y--; edits.push_back({ EditOp::kKeep, x, y }); }

        // The edit step
        if (prev_k == k + 1)
            edits.push_back({ EditOp::kInsert, -1, prev_y });
        else
            edits.push_back({ EditOp::kDelete, prev_x, -1 });

        x = prev_x;
        y = prev_y;
    }
    // Any remaining initial snake
    while (x > 0) { x--; y--; edits.push_back({ EditOp::kKeep, x, y }); }

    reverse(edits.begin(), edits.end());
    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
// Binary row formatting helper
// ─────────────────────────────────────────────────────────────────────────────

// Binary row layout: " HH HH HH HH  HH ..." then ascii. Byte i's hex starts at BinHexPos(i).
static int64_t BinHexPos(int64_t i)          { return 1 + i * 3 + i / 4; }
static int64_t BinHexWidth(int64_t drawCols) { return 1 + drawCols * 3 + (drawCols - 1) / 4; }

// Column within a binary row text -> byte index, or -1 if not over a byte
static int64_t BinByteAt(int64_t x, int64_t drawCols)
{
    if (x < 0) return -1;
    int64_t hexW = BinHexWidth(drawCols);
    if (x >= hexW) {
        int64_t i = x - hexW;
        return i < drawCols ? i : -1;
    }
    for (int64_t i = 0; i < drawCols; i++)
        if (x >= BinHexPos(i) && x < BinHexPos(i) + 3)
            return i;
    return -1;
}

// Colors individual bytes (hex pair and ascii char) of a binary row. byteBg[i] null = baseBg.
static wstring ColorBinBytes(const wstring& text, int64_t drawCols, const vector<const wstring*>& byteBg, const wstring& baseBg)
{
    int64_t hexW = BinHexWidth(drawCols);
    int64_t n    = (int64_t)byteBg.size();
    wstring restore = ANSI_RESET + baseBg;
    auto wrap = [&](wstring& out, int64_t pos, int64_t len, const wstring* bg) {
        if (bg) out += *bg + text.substr((size_t)pos, (size_t)len) + restore;
        else    out += text.substr((size_t)pos, (size_t)len);
    };

    wstring out = text.substr(0, (size_t)BinHexPos(0));
    for (int64_t i = 0; i < n; i++) {
        int64_t h    = BinHexPos(i);
        int64_t next = (i + 1 < n) ? BinHexPos(i + 1) : hexW;
        wrap(out, h, 2, byteBg[(size_t)i]);
        out += text.substr((size_t)(h + 2), (size_t)(next - h - 2));
    }
    for (int64_t i = 0; i < n; i++)
        wrap(out, hexW + i, 1, byteBg[(size_t)i]);
    return out;
}

static wstring FormatBinRow(const uint8_t* pBuf, int64_t nBytes, int64_t drawCols)
{
    wstring sHex, sAscii;
    for (int64_t i = 0; i < nBytes; i++) {
        if (i % 4 == 0) sHex += L' ';
        static const wchar_t kHex[] = L"0123456789ABCDEF";
        uint8_t c = pBuf[i];
        sHex += kHex[c >> 4];
        sHex += kHex[c & 0xF];
        sHex += L' ';
        if (c >= 0x20 && c <= 0x7E)
            sAscii += (wchar_t)c;
        else {
            switch (c) {
            case 0:    sAscii += L'␀'; break;
            case '\r': sAscii += L'␍'; break;
            case '\n': sAscii += L'␊'; break;
            case '\t': sAscii += L'␉'; break;
            default:   sAscii += L'░'; break;
            }
        }
    }
    // Pad hex to fixed width
    int64_t fullHexW = BinHexWidth(drawCols);
    while ((int64_t)sHex.length() < fullHexW) sHex += L' ';
    return sHex + sAscii;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::SetFiles
// ─────────────────────────────────────────────────────────────────────────────

bool DiffWin::SetFiles(ZFile::tZFilePtr pLeft, ZFile::tZFilePtr pRight)
{
    if (!pLeft || !pRight) return false;
    mpFileLeft  = pLeft;
    mpFileRight = pRight;

    // Determine text vs binary: sample up to 8KB from each file
    auto isBinary = [](ZFile::tZFilePtr p) -> bool {
        auto* m = dynamic_cast<ZFile::ZFileMMIO*>(p.get());
        if (!m) return false;
        int64_t sz = min(m->GetFileSize(), (int64_t)8192);
        const uint8_t* buf = m->GetBuffer();
        for (int64_t i = 0; i < sz; i++)
            if (buf[i] == 0) return true;
        return false;
    };

    mbTextMode = !isBinary(pLeft) && !isBinary(pRight);

    mAlignedRows.clear();
    mDiffStarts.clear();
    mCurDiff = -1;
    mEqualCount = mChangedCount = mLeftOnlyCount = mRightOnlyCount = 0;

    if (mbTextMode)
        ComputeTextDiff();
    else
        ComputeBinaryDiff();

    mbWindowInvalid = true;
    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::ComputeTextDiff  (Myers on lines)
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::ComputeTextDiff()
{
    auto parseLines = [](ZFile::tZFilePtr p) -> vector<wstring> {
        auto* m = dynamic_cast<ZFile::ZFileMMIO*>(p.get());
        if (!m) return {};
        vector<wstring> lines;
        const uint8_t* buf = m->GetBuffer();
        int64_t sz = m->GetFileSize();
        wstring cur;
        for (int64_t i = 0; i < sz; i++) {
            uint8_t c = buf[i];
            if (c == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else if (c == '\r') {
                if (i + 1 < sz && buf[i + 1] == '\n') i++;
                lines.push_back(cur);
                cur.clear();
            } else if (c >= 0x20 || c == '\t') {
                cur += (wchar_t)c;
            }
        }
        if (!cur.empty()) lines.push_back(cur);
        return lines;
    };

    vector<wstring> A = parseLines(mpFileLeft);
    vector<wstring> B = parseLines(mpFileRight);

    // Guard: very large files — cap to avoid O(ND) blowup
    const int64_t kMaxLines = 50000;
    if ((int64_t)A.size() > kMaxLines || (int64_t)B.size() > kMaxLines) {
        AlignedRow row;
        row.type = DiffType::kChanged;
        row.leftText  = L"(file too large for line diff — switch to binary mode)";
        row.rightText = L"(file too large for line diff — switch to binary mode)";
        mAlignedRows.push_back(row);
        return;
    }

    vector<Edit> edits;
    ComputeEditScript((int64_t)A.size(), (int64_t)B.size(),
                      [&](int64_t i, int64_t j) { return A[(size_t)i] == B[(size_t)j]; }, edits);

    size_t i = 0;
    while (i < edits.size()) {
        if (edits[i].op == EditOp::kKeep) {
            AlignedRow row;
            row.type         = DiffType::kEqual;
            row.leftLineNum  = edits[i].ai + 1;
            row.rightLineNum = edits[i].bi + 1;
            row.leftText     = A[(size_t)edits[i].ai];
            row.rightText    = B[(size_t)edits[i].bi];
            mAlignedRows.push_back(row);
            mEqualCount++;
            i++;
        } else {
            // Collect all consecutive non-Keep ops into dels/ins lists
            vector<int64_t> dels, ins;
            size_t j = i;
            while (j < edits.size() && edits[j].op != EditOp::kKeep) {
                if (edits[j].op == EditOp::kDelete) dels.push_back(edits[j].ai);
                else                                ins.push_back(edits[j].bi);
                j++;
            }

            mDiffStarts.push_back((int64_t)mAlignedRows.size());

            int64_t nPairs = (int64_t)min(dels.size(), ins.size());

            // Paired → kChanged
            for (int64_t p = 0; p < nPairs; p++) {
                AlignedRow row;
                row.type         = DiffType::kChanged;
                row.leftLineNum  = dels[(size_t)p] + 1;
                row.rightLineNum = ins[(size_t)p]  + 1;
                row.leftText     = A[(size_t)dels[(size_t)p]];
                row.rightText    = B[(size_t)ins[(size_t)p]];
                mAlignedRows.push_back(row);
                mChangedCount++;
            }
            // Extra deletes → kLeftOnly
            for (size_t p = (size_t)nPairs; p < dels.size(); p++) {
                AlignedRow row;
                row.type        = DiffType::kLeftOnly;
                row.leftLineNum = dels[p] + 1;
                row.leftText    = A[(size_t)dels[p]];
                mAlignedRows.push_back(row);
                mLeftOnlyCount++;
            }
            // Extra inserts → kRightOnly
            for (size_t p = (size_t)nPairs; p < ins.size(); p++) {
                AlignedRow row;
                row.type         = DiffType::kRightOnly;
                row.rightLineNum = ins[p] + 1;
                row.rightText    = B[(size_t)ins[p]];
                mAlignedRows.push_back(row);
                mRightOnlyCount++;
            }
            i = j;
        }
    }
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::ComputeBinaryDiff
//
// Coarse to fine: trim the common prefix/suffix, then
//   - one side empty            -> insert or delete
//   - same length, few diffs    -> positional (byte replacements)
//   - small                     -> Myers on bytes
//   - large                     -> FastCDC, match chunks (Myers, or unique-chunk anchors
//                                  when there are too many edits), then refine each
//                                  unmatched gap the same way with smaller chunks
// Anything still too big or too different is shown as one changed block.
// ─────────────────────────────────────────────────────────────────────────────

static const int64_t kByteDiffMax = 64 * 1024;  // both sides combined, for byte-level Myers
static const int64_t kMaxEditD    = 2048;       // Myers edit cap; memory ~ D^2 * 8 bytes
static const int64_t kMinEqualRun = 8;          // shorter equal runs between diffs are folded in
static const int64_t kCDCParams[][3] = { { 512, 4096, 32768 }, { 64, 256, 2048 } };
static const int     kCDCLevels   = (int)(sizeof(kCDCParams) / sizeof(kCDCParams[0]));

void DiffWin::ComputeBinaryDiff()
{
    auto* mL = dynamic_cast<ZFile::ZFileMMIO*>(mpFileLeft.get());
    auto* mR = dynamic_cast<ZFile::ZFileMMIO*>(mpFileRight.get());
    if (!mL || !mR) return;

    mBufL = mL->GetBuffer();
    mBufR = mR->GetBuffer();

    mBinSegments.clear();
    DiffRange(0, mL->GetFileSize(), 0, mR->GetFileSize(), 0);

    // Fold short equal runs that sit between two diffs, so random byte matches inside a
    // replaced region don't chop it into fragments
    vector<BinSegment> merged;
    for (size_t i = 0; i < mBinSegments.size(); i++) {
        BinSegment s = mBinSegments[i];
        if (s.bEqual && s.lEnd - s.lStart < kMinEqualRun && !merged.empty() && !merged.back().bEqual &&
            i + 1 < mBinSegments.size() && !mBinSegments[i + 1].bEqual)
            s.bEqual = false;

        if (!merged.empty() && merged.back().bEqual == s.bEqual) {
            merged.back().lEnd = s.lEnd;
            merged.back().rEnd = s.rEnd;
        } else {
            merged.push_back(s);
        }
    }
    mBinSegments.swap(merged);

    LayoutBinaryRows();
}


// Appends a segment, extending the previous one when it's the same kind (ranges are contiguous)
void DiffWin::AddBinSegment(bool bEqual, int64_t lS, int64_t lE, int64_t rS, int64_t rE)
{
    if (lS >= lE && rS >= rE) return;
    if (!mBinSegments.empty() && mBinSegments.back().bEqual == bEqual) {
        mBinSegments.back().lEnd = lE;
        mBinSegments.back().rEnd = rE;
        return;
    }
    mBinSegments.push_back({ bEqual, lS, lE, rS, rE });
}


void DiffWin::DiffRange(int64_t lS, int64_t lE, int64_t rS, int64_t rE, int level)
{
    const uint8_t* L = mBufL;
    const uint8_t* R = mBufR;

    // Common prefix (memcmp in blocks, then bytes)
    int64_t maxP = min(lE - lS, rE - rS);
    int64_t p = 0;
    while (p + 4096 <= maxP && memcmp(L + lS + p, R + rS + p, 4096) == 0) p += 4096;
    while (p < maxP && L[lS + p] == R[rS + p]) p++;

    // Common suffix, not overlapping the prefix
    int64_t maxS = maxP - p;
    int64_t s = 0;
    while (s + 4096 <= maxS && memcmp(L + lE - s - 4096, R + rE - s - 4096, 4096) == 0) s += 4096;
    while (s < maxS && L[lE - s - 1] == R[rE - s - 1]) s++;

    AddBinSegment(true, lS, lS + p, rS, rS + p);
    DiffCore(lS + p, lE - s, rS + p, rE - s, level);
    AddBinSegment(true, lE - s, lE, rE - s, rE);
}


// Range whose ends already differ
void DiffWin::DiffCore(int64_t lS, int64_t lE, int64_t rS, int64_t rE, int level)
{
    const uint8_t* L = mBufL;
    const uint8_t* R = mBufR;
    int64_t Ln = lE - lS;
    int64_t Rn = rE - rS;

    if (Ln == 0 || Rn == 0) {
        AddBinSegment(false, lS, lE, rS, rE);
        return;
    }

    // Same length and mostly the same: byte replacements, compare positionally
    if (Ln == Rn) {
        int64_t limit = Ln / 4, diffs = 0;
        for (int64_t i = 0; i < Ln && diffs <= limit; i++)
            if (L[lS + i] != R[rS + i]) diffs++;
        if (diffs <= limit) {
            AddBinSegment(false, lS, lE, rS, rE);
            return;
        }
    }

    if (Ln + Rn <= kByteDiffMax) {
        vector<Edit> edits;
        if (ComputeEditScript(Ln, Rn, [&](int64_t i, int64_t j) { return L[lS + i] == R[rS + j]; }, edits, kMaxEditD)) {
            int64_t x = lS, y = rS;
            for (const Edit& e : edits) {
                switch (e.op) {
                case EditOp::kKeep:   AddBinSegment(true,  x, x + 1, y, y + 1); x++; y++; break;
                case EditOp::kDelete: AddBinSegment(false, x, x + 1, y, y);     x++;      break;
                case EditOp::kInsert: AddBinSegment(false, x, x,     y, y + 1);      y++; break;
                }
            }
            return;
        }
    }

    if (level < kCDCLevels && DiffChunks(lS, lE, rS, rE, level))
        return;

    AddBinSegment(false, lS, lE, rS, rE);
}


// Ordered chunk matches (left index, right index). Myers when the edit count can fit under the cap,
// otherwise anchors: chunks that occur exactly once on each side, keeping the longest run that is
// in order on both (patience diff). Returns false if nothing matches.
static bool MatchChunks(const tChunkVector& cL, const tChunkVector& cR, vector<pair<int64_t, int64_t>>& matches)
{
    matches.clear();

    struct Count { int64_t nL = 0, nR = 0, iR = -1; };
    unordered_map<SHA::tSHAPtr, Count, SHA::SHAPtrHash, SHA::SHAPtrEqual> counts;
    counts.reserve(cL.size() + cR.size());
    for (const chunk& c : cL) counts[c.hash].nL++;
    for (size_t j = 0; j < cR.size(); j++) {
        Count& c = counts[cR[j].hash];
        c.nR++;
        c.iR = (int64_t)j;
    }

    // Chunks with no counterpart at all must each be an edit: a lower bound on Myers' D
    int64_t unmatched = 0;
    for (auto& [h, c] : counts)
        if (c.nL == 0 || c.nR == 0) unmatched += c.nL + c.nR;

    if (unmatched <= kMaxEditD) {
        vector<Edit> edits;
        if (ComputeEditScript((int64_t)cL.size(), (int64_t)cR.size(),
                              [&](int64_t i, int64_t j) { return SHA::Equal(cL[(size_t)i].hash, cR[(size_t)j].hash); },
                              edits, kMaxEditD)) {
            for (const Edit& e : edits)
                if (e.op == EditOp::kKeep) matches.push_back({ e.ai, e.bi });
            return true;
        }
    }

    // Anchors, in left order
    vector<pair<int64_t, int64_t>> cand;
    for (size_t i = 0; i < cL.size(); i++) {
        const Count& c = counts.find(cL[i].hash)->second;
        if (c.nL == 1 && c.nR == 1) cand.push_back({ (int64_t)i, c.iR });
    }
    if (cand.empty()) return false;

    // Longest increasing run of right indices (O(n log n)), rebuilt through prev links
    vector<size_t>  tails;
    vector<int64_t> prev(cand.size(), -1);
    for (size_t k = 0; k < cand.size(); k++) {
        auto it = lower_bound(tails.begin(), tails.end(), k,
                              [&](size_t t, size_t kk) { return cand[t].second < cand[kk].second; });
        size_t pos = (size_t)(it - tails.begin());
        if (pos > 0) prev[k] = (int64_t)tails[pos - 1];
        if (pos == tails.size()) tails.push_back(k);
        else                     tails[pos] = k;
    }
    for (int64_t k = (int64_t)tails.back(); k >= 0; k = prev[(size_t)k])
        matches.push_back(cand[(size_t)k]);
    reverse(matches.begin(), matches.end());
    return true;
}


// Matches content-defined chunks between the two ranges, then refines the gaps one level finer.
// Returns false (adding nothing) if the chunk sequences differ too much.
bool DiffWin::DiffChunks(int64_t lS, int64_t lE, int64_t rS, int64_t rE, int level)
{
    fcdc_ctx ctx = fastcdc_init((uint32_t)kCDCParams[level][0], (uint32_t)kCDCParams[level][1], (uint32_t)kCDCParams[level][2]);
    int64_t threads = max((int64_t)1, (int64_t)std::thread::hardware_concurrency() / 2);

    tChunkVector cL = ParallelCDC(mBufL + lS, lE - lS, ctx, threads);
    tChunkVector cR = ParallelCDC(mBufR + rS, rE - rS, ctx, threads);

    vector<pair<int64_t, int64_t>> matches;
    if (!MatchChunks(cL, cR, matches))
        return false;

    int64_t x = lS, y = rS;
    for (auto& [ai, bi] : matches) {
        const chunk& a = cL[(size_t)ai];
        const chunk& b = cR[(size_t)bi];
        int64_t aS = lS + a.start;
        int64_t bS = rS + b.start;
        if (x < aS || y < bS)
            DiffRange(x, aS, y, bS, level + 1);
        AddBinSegment(true, aS, aS + a.length, bS, bS + b.length);
        x = aS + a.length;
        y = bS + b.length;
    }
    if (x < lE || y < rE)
        DiffRange(x, lE, y, rE, level + 1);
    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::LayoutBinaryRows
// ─────────────────────────────────────────────────────────────────────────────

// Each segment takes ceil(bytes / mDrawCols) rows (the longer side for a diff). A diff's rows pair
// left and right positionally; past the shorter side they're left-only or right-only.
void DiffWin::LayoutBinaryRows()
{
    mDiffStarts.clear();
    mSegFirstRow.clear();
    mSegFirstRow.reserve(mBinSegments.size() + 1);
    mEqualCount = mChangedCount = mLeftOnlyCount = mRightOnlyCount = 0;
    mSelRow = mSelCol = -1;

    int64_t row = 0;
    for (const BinSegment& s : mBinSegments) {
        mSegFirstRow.push_back(row);
        int64_t lRows = (s.lEnd - s.lStart + mDrawCols - 1) / mDrawCols;
        int64_t rRows = (s.rEnd - s.rStart + mDrawCols - 1) / mDrawCols;
        if (s.bEqual) {
            mEqualCount += lRows;
            row += lRows;
        } else {
            mDiffStarts.push_back(row);
            int64_t both = min(lRows, rRows);
            mChangedCount   += both;
            mLeftOnlyCount  += lRows - both;
            mRightOnlyCount += rRows - both;
            row += max(lRows, rRows);
        }
    }
    mSegFirstRow.push_back(row);
}


// ─────────────────────────────────────────────────────────────────────────────
// Row access
// ─────────────────────────────────────────────────────────────────────────────

int64_t DiffWin::RowCount() const
{
    if (mbTextMode) return (int64_t)mAlignedRows.size();
    return mSegFirstRow.empty() ? 0 : mSegFirstRow.back();
}


DiffWin::AlignedRow DiffWin::GetRow(int64_t row) const
{
    if (mbTextMode) return mAlignedRows[(size_t)row];

    size_t seg = (size_t)(upper_bound(mSegFirstRow.begin(), mSegFirstRow.end(), row) - mSegFirstRow.begin()) - 1;
    const BinSegment& s = mBinSegments[seg];
    int64_t k    = row - mSegFirstRow[seg];
    int64_t lOff = s.lStart + k * mDrawCols;
    int64_t rOff = s.rStart + k * mDrawCols;
    bool bL = lOff < s.lEnd;
    bool bR = rOff < s.rEnd;

    AlignedRow ar;
    ar.type = s.bEqual ? DiffType::kEqual : (bL && bR) ? DiffType::kChanged : bL ? DiffType::kLeftOnly : DiffType::kRightOnly;
    if (bL) {
        ar.leftLineNum = lOff;
        ar.leftText    = FormatBinRow(mBufL + lOff, min(mDrawCols, s.lEnd - lOff), mDrawCols);
    }
    if (bR) {
        ar.rightLineNum = rOff;
        ar.rightText    = FormatBinRow(mBufR + rOff, min(mDrawCols, s.rEnd - rOff), mDrawCols);
    }
    return ar;
}


DiffWin::DiffType DiffWin::RangeType(int64_t r0, int64_t r1) const
{
    DiffType t = DiffType::kEqual;
    auto fold = [&](DiffType st) {
        if (st == DiffType::kChanged) t = st;
        else if (st != DiffType::kEqual && t == DiffType::kEqual) t = st;
        return t == DiffType::kChanged;
    };

    if (mbTextMode) {
        for (int64_t r = r0; r < r1; r++)
            if (fold(mAlignedRows[(size_t)r].type)) break;
        return t;
    }

    // Walk the segments overlapping [r0, r1)
    size_t seg = (size_t)(upper_bound(mSegFirstRow.begin(), mSegFirstRow.end(), r0) - mSegFirstRow.begin()) - 1;
    for (; seg < mBinSegments.size() && mSegFirstRow[seg] < r1; seg++) {
        const BinSegment& s = mBinSegments[seg];
        if (s.bEqual) continue;
        bool bL = s.lEnd > s.lStart;
        bool bR = s.rEnd > s.rStart;
        if (fold((bL && bR) ? DiffType::kChanged : bL ? DiffType::kLeftOnly : DiffType::kRightOnly)) break;
    }
    return t;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::FitBinaryColsToWidth
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::FitBinaryColsToWidth()
{
    if (mbTextMode || mBinSegments.empty()) return;

    // Row width for n bytes = hex (see FormatBinRow) + ascii. Step in groups of 4.
    auto rowW = [](int64_t n) { return BinHexWidth(n) + n; };
    int64_t contentW = PaneWidth() - GutterWidth() - 1;
    int64_t cols = 4;
    while (rowW(cols + 4) <= contentW)
        cols += 4;

    if (cols == mDrawCols) return;

    // Keep the same byte offset at the top of the view: remember the segment and the byte within it
    size_t  topSeg  = 0;
    int64_t topByte = 0;
    if (mTopVisibleRow > 0 && mTopVisibleRow < RowCount()) {
        topSeg  = (size_t)(upper_bound(mSegFirstRow.begin(), mSegFirstRow.end(), mTopVisibleRow) - mSegFirstRow.begin()) - 1;
        topByte = (mTopVisibleRow - mSegFirstRow[topSeg]) * mDrawCols;
    }

    mDrawCols = cols;
    LayoutBinaryRows();

    SetTopLineVisible(mSegFirstRow[topSeg] + topByte / mDrawCols);
    mbWindowInvalid = true;
}


// ─────────────────────────────────────────────────────────────────────────────
// Layout helpers
// ─────────────────────────────────────────────────────────────────────────────

static const int64_t kMapWidth = 4;
static const int64_t kSepWidth = 1;

int64_t DiffWin::PaneWidth() const
{
    Rect drawArea;
    const_cast<DiffWin*>(this)->GetInnerArea(drawArea);
    return max((int64_t)10, (drawArea.w() - kMapWidth - kSepWidth) / 2);
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::PaintFileMap
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::PaintFileMap(int64_t mapL, int64_t mapR, int64_t mapT, int64_t mapB)
{
    (void)mapR;
    int64_t mapH = mapB - mapT;
    int64_t totalRows = RowCount();
    if (totalRows == 0 || mapH <= 0) return;

    // Colors for map cells
    static const wstring kColEqual   = AnsiBG(40,  40,  40 );
    static const wstring kColLeft    = AnsiBG(90,  10,  10 );
    static const wstring kColRight   = AnsiBG(10,  70,  10 );
    static const wstring kColChanged = AnsiBG(90,  70,  0  );
    static const wstring kColView    = AnsiBG(100, 100, 100);

    int64_t viewStart = mTopVisibleRow;
    int64_t viewEnd   = viewStart + (mapB - mapT);

    for (int64_t row = mapT; row < mapB; row++) {
        int64_t fileRow = (row - mapT) * totalRows / mapH;

        // Pick worst diff type among the rows this cell covers
        DiffType t = RangeType(fileRow, min(fileRow + totalRows / mapH + 1, totalRows));

        bool inViewport = (fileRow >= viewStart && fileRow < viewEnd);

        wstring bg;
        if (inViewport) {
            bg = kColView;
        } else {
            switch (t) {
            case DiffType::kEqual:    bg = kColEqual;   break;
            case DiffType::kLeftOnly: bg = kColLeft;    break;
            case DiffType::kRightOnly:bg = kColRight;   break;
            case DiffType::kChanged:  bg = kColChanged; break;
            }
        }

        DrawClippedAnsiText(Rect(mapL, row, mapL + kMapWidth, row + 1),
                            bg + wstring(kMapWidth, L' ') + ANSI_RESET, false, nullptr);
    }
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::ColorBinText  (per-byte colors for one side of a binary row)
// ─────────────────────────────────────────────────────────────────────────────

wstring DiffWin::ColorBinText(const AlignedRow& ar, int64_t row, bool bLeft, const wstring& baseBg) const
{
    static const wstring kSel   = AnsiBG(40,  110, 200);
    static const wstring kLeft  = AnsiBG(150, 30,  30 );
    static const wstring kRight = AnsiBG(30,  130, 30 );

    const wstring& text = bLeft ? ar.leftText : ar.rightText;
    int64_t hexW = BinHexWidth(mDrawCols);
    int64_t n    = (int64_t)text.length() - hexW;
    if (n <= 0) return text;

    vector<const wstring*> bg((size_t)n, nullptr);

    if (ar.type == DiffType::kChanged && mBufL && mBufR) {
        int64_t nL = (int64_t)ar.leftText.length()  - hexW;
        int64_t nR = (int64_t)ar.rightText.length() - hexW;
        for (int64_t i = 0; i < n; i++) {
            bool bDiff = i >= nL || i >= nR || mBufL[ar.leftLineNum + i] != mBufR[ar.rightLineNum + i];
            if (bDiff) bg[(size_t)i] = bLeft ? &kLeft : &kRight;
        }
    }
    if (row == mSelRow && mSelCol >= 0 && mSelCol < n)
        bg[(size_t)mSelCol] = &kSel;

    return ColorBinBytes(text, mDrawCols, bg, baseBg);
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::Paint
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::Paint(tConsoleBuffer& backBuf)
{
    if (!mbVisible || !mbWindowInvalid) return;

    WinBase::BasePaint();

    Rect drawArea;
    GetInnerArea(drawArea);

    int64_t paneW  = PaneWidth();
    int64_t leftL  = drawArea.l;
    int64_t leftR  = leftL + paneW;
    int64_t sepL   = leftR;
    int64_t rightL = sepL + kSepWidth;
    int64_t rightR = rightL + paneW;
    int64_t mapL   = drawArea.r - kMapWidth;

    // Background colors for diff types
    static const wstring kBgLeft    = AnsiBG(80,  10,  10 );  // dark red
    static const wstring kBgRight   = AnsiBG(10,  70,  10 );  // dark green
    static const wstring kBgChanged = AnsiBG(80,  60,  0  );  // dark amber
    static const wstring kBgPad     = AnsiBG(20,  20,  20 );  // very dark (padding row)

    int64_t numRows  = RowCount();
    int64_t drawH    = drawArea.h();

    int64_t lineNumW = GutterWidth();

    int64_t contentW = paneW - lineNumW - 1;
    if (contentW < 1) contentW = 1;

    int64_t drawRow = drawArea.t;
    int64_t endRow  = drawArea.b;
    int64_t srcRow  = mTopVisibleRow;

    while (drawRow < endRow) {
        if (srcRow >= 0 && srcRow < numRows) {
            AlignedRow ar = GetRow(srcRow);

            // Choose background prefix
            wstring bgL, bgR;
            switch (ar.type) {
            case DiffType::kEqual:
                bgL = bgR = L"";
                break;
            case DiffType::kLeftOnly:
                bgL = kBgLeft;
                bgR = kBgPad;
                break;
            case DiffType::kRightOnly:
                bgL = kBgPad;
                bgR = kBgRight;
                break;
            case DiffType::kChanged:
                // Binary: dim row, differing bytes colored individually (ColorBinText)
                bgL = mbTextMode ? kBgLeft  : kBgChanged;
                bgR = mbTextMode ? kBgRight : kBgChanged;
                break;
            }

            // ── Left pane ──────────────────────────────────────
            {
                wstring line;
                if (!bgL.empty()) line = bgL;

                if (ar.leftLineNum >= 0) {
                    // Line/offset number
                    wstring sNum;
                    if (mbTextMode)
                        sNum = to_wstring(ar.leftLineNum);
                    else
                        sNum = SH::ToHexString((uint32_t)ar.leftLineNum);

                    // Right-justify in lineNumW chars
                    while ((int64_t)sNum.length() < lineNumW) sNum = L' ' + sNum;
                    line += ANSI_GRAY + sNum + L' ' + ANSI_RESET;
                    if (!bgL.empty()) line += bgL;
                    line += mbTextMode ? ar.leftText : ColorBinText(ar, srcRow, true, bgL);
                } else {
                    // Padding row: a tilde, like vimdiff
                    line += ANSI_GRAY + wstring((size_t)lineNumW, L' ') + L' ' + ANSI_RESET;
                    if (!bgL.empty()) line += bgL;
                    line += L'~';
                }
                line += ANSI_RESET;
                DrawClippedAnsiText(Rect(leftL, drawRow, leftR, drawRow + 1), line, false, &drawArea);
            }

            // ── Separator ──────────────────────────────────────
            DrawClippedAnsiText(Rect(sepL, drawRow, sepL + 1, drawRow + 1),
                                AnsiBG(50, 50, 50) + L"│" + ANSI_RESET, false, &drawArea);

            // ── Right pane ─────────────────────────────────────
            {
                wstring line;
                if (!bgR.empty()) line = bgR;

                if (ar.rightLineNum >= 0) {
                    wstring sNum;
                    if (mbTextMode)
                        sNum = to_wstring(ar.rightLineNum);
                    else
                        sNum = SH::ToHexString((uint32_t)ar.rightLineNum);

                    while ((int64_t)sNum.length() < lineNumW) sNum = L' ' + sNum;
                    line += ANSI_GRAY + sNum + L' ' + ANSI_RESET;
                    if (!bgR.empty()) line += bgR;
                    line += mbTextMode ? ar.rightText : ColorBinText(ar, srcRow, false, bgR);
                } else {
                    line += ANSI_GRAY + wstring((size_t)lineNumW, L' ') + L' ' + ANSI_RESET;
                    if (!bgR.empty()) line += bgR;
                    line += L'~';
                }
                line += ANSI_RESET;
                DrawClippedAnsiText(Rect(rightL, drawRow, rightR, drawRow + 1), line, false, &drawArea);
            }

        } else {
            // Past end of file: blank row
            DrawClippedAnsiText(Rect(leftL, drawRow, leftR, drawRow + 1),
                                AnsiBG(15,15,15) + wstring((size_t)paneW, L' ') + ANSI_RESET, false, &drawArea);
            DrawClippedAnsiText(Rect(sepL, drawRow, sepL + 1, drawRow + 1),
                                AnsiBG(50,50,50) + L"│" + ANSI_RESET, false, &drawArea);
            DrawClippedAnsiText(Rect(rightL, drawRow, rightR, drawRow + 1),
                                AnsiBG(15,15,15) + wstring((size_t)paneW, L' ') + ANSI_RESET, false, &drawArea);
        }

        drawRow++;
        srcRow++;
    }

    // Scrollbar
    if (numRows > drawH) {
        Rect sb(drawArea.r - kMapWidth - 1, drawArea.t, drawArea.r - kMapWidth, drawArea.b);
        scrollBar->Update(sb, 0, numRows - drawH, mTopVisibleRow);
        scrollBar->mbVisible = true;
    } else {
        scrollBar->mbVisible = false;
    }

    // File map
    PaintFileMap(mapL, drawArea.r, drawArea.t, drawArea.b);

    WinBase::RenderToBackBuf(backBuf);
    gConsole.Invalidate();
    mbWindowInvalid = false;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::NavigateDiff
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::NavigateDiff(int64_t direction)
{
    if (mDiffStarts.empty()) return;

    Rect drawArea;
    GetInnerArea(drawArea);

    if (direction > 0) {
        // Next diff after current top
        for (int64_t idx : mDiffStarts) {
            if (idx > mTopVisibleRow) {
                SetTopLineVisible(idx);
                mbWindowInvalid = true;
                gConsole.Invalidate();
                return;
            }
        }
        // Wrap to first
        SetTopLineVisible(mDiffStarts.front());
    } else {
        // Prev diff before current top
        for (int64_t i = (int64_t)mDiffStarts.size() - 1; i >= 0; i--) {
            if (mDiffStarts[(size_t)i] < mTopVisibleRow) {
                SetTopLineVisible(mDiffStarts[(size_t)i]);
                mbWindowInvalid = true;
                gConsole.Invalidate();
                return;
            }
        }
        // Wrap to last
        SetTopLineVisible(mDiffStarts.back());
    }
    mbWindowInvalid = true;
    gConsole.Invalidate();
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::UpdateCaptions
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::UpdateCaptions()
{
    Rect drawArea;
    GetInnerArea(drawArea);
    int64_t numRows = RowCount();
    int64_t bottom  = min(mTopVisibleRow + drawArea.h(), numRows);

    positionCaption[WinBase::Position::RB] =
        L"Lines " + to_wstring(mTopVisibleRow + 1) + L"-" + to_wstring(bottom) +
        L"/" + to_wstring(numRows);

    wstring sMode = mbTextMode ? L"[TEXT]" : L"[BIN]";
    wstring sDiffs = L" Diffs:" + to_wstring(mDiffStarts.size());

    positionCaption[WinBase::Position::LB] =
        sMode + sDiffs +
        L" [F7:NextDiff][Shift-F7:PrevDiff][ESC:Exit]";

    positionCaption[WinBase::Position::RT] =
        L"=" + to_wstring(mEqualCount) +
        L" ~" + to_wstring(mChangedCount) +
        L" <" + to_wstring(mLeftOnlyCount) +
        L" >" + to_wstring(mRightOnlyCount);

    // Selected byte: offset and value on each side
    if (!mbTextMode && mSelRow >= 0 && mSelRow < numRows) {
        AlignedRow ar = GetRow(mSelRow);
        auto side = [&](const wchar_t* label, int64_t rowOff, const wstring& text, ZFile::tZFilePtr p) -> wstring {
            auto* m = dynamic_cast<ZFile::ZFileMMIO*>(p.get());
            int64_t off = rowOff + mSelCol;
            if (rowOff < 0 || !m || mSelCol >= (int64_t)text.length() - BinHexWidth(mDrawCols))
                return wstring(label) + L"--";
            static const wchar_t kHex[] = L"0123456789ABCDEF";
            uint8_t c = m->GetBuffer()[off];
            return wstring(label) + SH::ToHexString((uint32_t)off) + L"=" + kHex[c >> 4] + kHex[c & 0xF];
        };
        positionCaption[WinBase::Position::RT] +=
            L"  [" + side(L"L:", ar.leftLineNum, ar.leftText, mpFileLeft) + L" " + side(L"R:", ar.rightLineNum, ar.rightText, mpFileRight) + L"]";
    }
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::Update
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::Update()
{
    FitBinaryColsToWidth();

    Rect drawArea;
    GetInnerArea(drawArea);
    int64_t numRows = RowCount();

    if (mTopVisibleRow > numRows - drawArea.h())
        SetTopLineVisible(numRows - drawArea.h());
    if (mTopVisibleRow < 0)
        SetTopLineVisible(0);

    if (mTopVisibleRow != mRenderedTopVisibleRow) {
        mRenderedTopVisibleRow = mTopVisibleRow;
        mbWindowInvalid = true;
        gConsole.Invalidate();
    }

    if (!mbVisible || !mbWindowInvalid) return;
    UpdateCaptions();
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::UpdateFromConsoleSize
// ─────────────────────────────────────────────────────────────────────────────

bool DiffWin::UpdateFromConsoleSize(bool bForce)
{
    if (!gConsole.Update(bForce)) return false;

    mbWindowInvalid = true;
    int64_t w = max((int64_t)40, gConsole.Width());
    int64_t h = max((int64_t)8,  gConsole.Height());

    SetArea(Rect(0, 0, w, h));

    helpTableWin.Clear(kAttribHelpBG, true);
    helpTableWin.SetArea(Rect(0, 0, w, h));
    helpTableWin.SetEnableFrame(true, kAttribDialogBorder);
    helpTableWin.bAutoScrollbar = true;

    Update();
    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::DrawToScreen
// ─────────────────────────────────────────────────────────────────────────────

void DiffWin::DrawToScreen()
{
    Paint(gConsole.BackBuffer());
    if (helpTableWin.mbVisible)
        helpTableWin.Paint(gConsole.BackBuffer());
    gConsole.Render();
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::OnMouse
// ─────────────────────────────────────────────────────────────────────────────

bool DiffWin::OnMouse(MOUSE_EVENT_RECORD event)
{
    if (helpTableWin.mbVisible) {
        COORD lc = event.dwMousePosition;
        lc.X -= (SHORT)mArea.l; lc.Y -= (SHORT)mArea.t;
        if (helpTableWin.IsOver(lc.X, lc.Y))
            return helpTableWin.OnMouse(event);
    }

    if (event.dwEventFlags == MOUSE_WHEELED) {
        int64_t delta = (short)HIWORD(event.dwButtonState);
        SetTopLineVisible(mTopVisibleRow + (delta < 0 ? mArea.h() / 4 : -(mArea.h() / 4)));
        mbWindowInvalid = true;
        gConsole.Invalidate();
        Update();
        return true;
    }

    // Binary mode: clicking a byte on either side selects the same byte position on both
    if (!mbTextMode && event.dwEventFlags == 0 && (event.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED)) {
        Rect drawArea;
        GetInnerArea(drawArea);
        int64_t x = event.dwMousePosition.X - mArea.l;
        int64_t y = event.dwMousePosition.Y - mArea.t;
        int64_t row = mTopVisibleRow + (y - drawArea.t);

        if (y >= drawArea.t && y < drawArea.b && row >= 0 && row < RowCount()) {
            int64_t paneW    = PaneWidth();
            int64_t gutter   = GutterWidth() + 1;
            int64_t leftTxt  = drawArea.l + gutter;
            int64_t rightTxt = drawArea.l + paneW + kSepWidth + gutter;
            AlignedRow ar = GetRow(row);

            int64_t col = -1;
            const wstring* pText = nullptr;
            if (x >= leftTxt && x < drawArea.l + paneW && ar.leftLineNum >= 0) {
                col = BinByteAt(x - leftTxt, mDrawCols);
                pText = &ar.leftText;
            } else if (x >= rightTxt && x < drawArea.l + paneW * 2 + kSepWidth && ar.rightLineNum >= 0) {
                col = BinByteAt(x - rightTxt, mDrawCols);
                pText = &ar.rightText;
            }

            // Only bytes that exist on the clicked side
            if (pText && col >= 0 && col < (int64_t)pText->length() - BinHexWidth(mDrawCols)) {
                mSelRow = row;
                mSelCol = col;
                mbWindowInvalid = true;
                gConsole.Invalidate();
                Update();
                return true;
            }
        }
    }

    return WinBase::OnMouse(event);
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::OnKey
// ─────────────────────────────────────────────────────────────────────────────

bool DiffWin::OnKey(int keycode, wchar_t c)
{
    bool bHandled = false;
    Rect drawArea;
    GetInnerArea(drawArea);

    bool bShiftHeld = GetKeyState(VK_SHIFT) & 0x8000;

    gConsole.Invalidate();

    if (helpTableWin.mbVisible) {
        bHandled = helpTableWin.OnKey(keycode, c);
        if (helpTableWin.mbCanceled || helpTableWin.mbDone) {
            helpTableWin.SetVisible(false);
            helpTableWin.mbCanceled = helpTableWin.mbDone = false;
            mbWindowInvalid = true;
        }
    }

    if (!bHandled) {
        if (keycode == VK_UP) {
            SetTopLineVisible(mTopVisibleRow - 1);
            mbWindowInvalid = true; bHandled = true;
        } else if (keycode == VK_DOWN) {
            SetTopLineVisible(mTopVisibleRow + 1);
            mbWindowInvalid = true; bHandled = true;
        } else if (keycode == VK_PRIOR) {
            SetTopLineVisible(mTopVisibleRow - drawArea.h());
            mbWindowInvalid = true; bHandled = true;
        } else if (keycode == VK_NEXT) {
            SetTopLineVisible(mTopVisibleRow + drawArea.h());
            mbWindowInvalid = true; bHandled = true;
        } else if (keycode == VK_HOME) {
            SetTopLineVisible(0);
            mbWindowInvalid = true; bHandled = true;
        } else if (keycode == VK_END) {
            SetTopLineVisible(RowCount() - drawArea.h());
            mbWindowInvalid = true; bHandled = true;
        } else if (keycode == VK_F7) {
            NavigateDiff(bShiftHeld ? -1 : 1);
            bHandled = true;
        } else if (keycode == VK_F2) {
            ShowEnvVars();
            bHandled = true;
        } else if (keycode == VK_ESCAPE) {
            mbDone = true;
            mbVisible = false;
            bHandled = true;
        }
    }

    Update();
    return bHandled;
}


// ─────────────────────────────────────────────────────────────────────────────
// DiffWin::Execute  (main event loop)
// ─────────────────────────────────────────────────────────────────────────────

DiffWin::ExitCode DiffWin::Execute()
{
    if (!gConsole.Init()) {
        cout << "Failed to initialize.....aborting\n";
        return DiffWin::kError;
    }

#ifdef _WIN64
    INPUT_RECORD inputRecord[128];
#endif

    Init(Rect(0, 0, gConsole.Width(), gConsole.Height()));
    UpdateFromConsoleSize(true);

    Clear(ZAttrib(0xFF000000FFff00ff), false);
    SetEnableFrame(true, kAttribDialogBorder);
    bAutoScrollbar = false;   // this window places its own scrollbar

    Update();

    const uint64_t kIdleInc = 5000;
    const uint64_t kIdleMin = 100;
    const uint64_t kIdleMax = 250000;
    uint64_t idleSleep = kIdleMin;

    while (!mbDone) {
        gConsole.SetCursorVisible(false);

        if (UpdateFromConsoleSize()) {
            UpdateCaptions();
        }

        bool bScrolling = ScrollBar::TickActive();
        if (gConsole.Invalid()) {
            DrawToScreen();
            Update();
            idleSleep = kIdleMin;
        } else {
            idleSleep += kIdleInc;
        }
        if (bScrolling && idleSleep > ScrollBar::kTickSleepUs)
            idleSleep = ScrollBar::kTickSleepUs;

#ifdef _WIN64
        MSG msg;
        if (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
            idleSleep = kIdleMin;
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        DWORD peeked = 0;
        if (PeekConsoleInput(gConsole.InputHandle(), inputRecord, 128, &peeked) && peeked > 0) {
            idleSleep = kIdleMin;
            DWORD readCount = 0;
            if (!ReadConsoleInput(gConsole.InputHandle(), inputRecord, peeked, &readCount)) {
                cerr << "Failed to read console input." << endl;
                return DiffWin::kError;
            }
            for (DWORD i = 0; i < readCount; i++) {
                const INPUT_RECORD& ir = inputRecord[i];
                if (ir.EventType == MOUSE_EVENT) {
                    const MOUSE_EVENT_RECORD& ev = ir.Event.MouseEvent;
                    OnMouse(ev);
                    gConsole.OnMouse(Point((int64_t)ev.dwMousePosition.X, (int64_t)ev.dwMousePosition.Y));
                } else if (ir.EventType == KEY_EVENT && ir.Event.KeyEvent.bKeyDown) {
                    OnKey(ir.Event.KeyEvent.wVirtualKeyCode, ir.Event.KeyEvent.uChar.UnicodeChar);
                } else if (ir.EventType == FOCUS_EVENT) {
                    gConsole.SetConsoleHasFocus(ir.Event.FocusEvent.bSetFocus != 0);
                }
            }
        }
#else
        {
            struct timeval tv { 0, (long)idleSleep };
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(STDIN_FILENO, &fds);
            int ready = select(STDIN_FILENO + 1, &fds, nullptr, nullptr, &tv);
            if (ready > 0) {
                idleSleep = kIdleMin;
                uint8_t rawBuf[256];
                ssize_t n = read(STDIN_FILENO, rawBuf, sizeof(rawBuf));
                if (n > 0) {
                    if (n == 1 && rawBuf[0] == 0x1b) {
                        struct timeval tv2 { 0, 50000 };
                        fd_set fds2; FD_ZERO(&fds2); FD_SET(STDIN_FILENO, &fds2);
                        if (select(STDIN_FILENO + 1, &fds2, nullptr, nullptr, &tv2) > 0)
                            n += read(STDIN_FILENO, rawBuf + 1, sizeof(rawBuf) - 1);
                        else { OnKey(VK_ESCAPE, 0x1b); n = 0; }
                    }
                    size_t offset = 0;
                    while (offset < (size_t)n) {
                        LinuxEvent ev;
                        size_t consumed = ParseLinuxBytes(rawBuf + offset, (size_t)n - offset, ev);
                        if (consumed == 0) break;
                        offset += consumed;
                        if (ev.type == LinuxEvent::Mouse) {
                            OnMouse(ev.mouse);
                            gConsole.OnMouse(Point((int64_t)ev.mouse.dwMousePosition.X,
                                                   (int64_t)ev.mouse.dwMousePosition.Y));
                        } else if (ev.type == LinuxEvent::Key) {
                            if (ev.keycode != 0) OnKey(ev.keycode, ev.ch);
                            else if (ev.ch >= 32) OnKey(0, ev.ch);
                        }
                    }
                }
            } else {
                idleSleep += kIdleInc;
            }
        }
#endif
        if (idleSleep < kIdleMin) idleSleep = kIdleMin;
        if (idleSleep > kIdleMax) idleSleep = kIdleMax;
        std::this_thread::sleep_for(std::chrono::microseconds(idleSleep));
    }

    gConsole.Shutdown();
    return DiffWin::kOK;
}

} // namespace CLP
