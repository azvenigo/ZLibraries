#include "ZTrueType.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>

#define STB_TRUETYPE_IMPLEMENTATION
#include "../external/stb/stb_truetype.h"

using namespace std;
namespace fs = std::filesystem;

namespace ZTrueType
{
    //////////////////////////////////////////////////////////////////////////////////////
    // Reading a font's tables straight from the file, big-endian
    //////////////////////////////////////////////////////////////////////////////////////

    static uint16_t BE16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
    static uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

    static string Lower(string s)
    {
        for (char& c : s)
            c = (char)tolower((unsigned char)c);
        return s;
    }

    static bool ReadAt(ifstream& file, uint64_t nOffset, size_t nBytes, vector<uint8_t>& out)
    {
        out.resize(nBytes);
        file.clear();
        file.seekg((streamoff)nOffset);
        file.read((char*)out.data(), (streamsize)nBytes);
        return (size_t)file.gcount() == nBytes;
    }

    // UTF-16BE (Windows and Unicode platform names) to UTF-8.
    static string FromUTF16BE(const uint8_t* p, size_t nBytes)
    {
        string s;
        for (size_t i = 0; i + 1 < nBytes; i += 2)
        {
            uint32_t c = BE16(p + i);
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < nBytes)
            {
                const uint32_t c2 = BE16(p + i + 2);
                if (c2 >= 0xDC00 && c2 < 0xE000)
                {
                    c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                    i += 2;
                }
            }

            if (c < 0x80)
                s += (char)c;
            else if (c < 0x800)
            {
                s += (char)(0xC0 | (c >> 6));
                s += (char)(0x80 | (c & 0x3F));
            }
            else if (c < 0x10000)
            {
                s += (char)(0xE0 | (c >> 12));
                s += (char)(0x80 | ((c >> 6) & 0x3F));
                s += (char)(0x80 | (c & 0x3F));
            }
            else
            {
                s += (char)(0xF0 | (c >> 18));
                s += (char)(0x80 | ((c >> 12) & 0x3F));
                s += (char)(0x80 | ((c >> 6) & 0x3F));
                s += (char)(0x80 | (c & 0x3F));
            }
        }
        return s;
    }

    // One name record, preferring Windows/Unicode English, then any Windows/Unicode, then Mac Roman.
    static string NameRecord(const vector<uint8_t>& name, uint16_t nNameID)
    {
        if (name.size() < 6)
            return "";

        const uint16_t nCount = BE16(&name[2]);
        const uint16_t nStorage = BE16(&name[4]);
        int nBestScore = -1;
        string sBest;
        for (uint16_t i = 0; i < nCount; i++)
        {
            const size_t nRecord = 6 + (size_t)i * 12;
            if (nRecord + 12 > name.size())
                break;

            const uint8_t* r = &name[nRecord];
            if (BE16(r + 6) != nNameID)
                continue;

            const uint16_t nPlatform = BE16(r);
            const uint16_t nEncoding = BE16(r + 2);
            const uint16_t nLanguage = BE16(r + 4);
            const size_t nLength = BE16(r + 8);
            const size_t nOffset = (size_t)nStorage + BE16(r + 10);
            if (nOffset + nLength > name.size())
                continue;

            int nScore = -1;
            if (nPlatform == 3 && (nEncoding == 1 || nEncoding == 10 || nEncoding == 0))
                nScore = (nLanguage == 0x409) ? 3 : 2;
            else if (nPlatform == 0)
                nScore = 2;
            else if (nPlatform == 1 && nEncoding == 0)
                nScore = 1;

            if (nScore <= nBestScore)
                continue;

            nBestScore = nScore;
            if (nPlatform == 1)
                sBest.assign((const char*)&name[nOffset], nLength);    // Mac Roman; family names are ASCII in practice
            else
                sBest = FromUTF16BE(&name[nOffset], nLength);
        }
        return sBest;
    }

    // The faces in one file: one, or several for a collection.
    static void IndexFile(const fs::path& path, vector<FaceInfo>& faces)
    {
        ifstream file(path, ios::binary);
        if (!file)
            return;

        vector<uint8_t> header;
        if (!ReadAt(file, 0, 12, header))
            return;

        vector<uint32_t> fontOffsets;
        if (memcmp(header.data(), "ttcf", 4) == 0)
        {
            const uint32_t nFonts = BE32(&header[8]);
            vector<uint8_t> offsets;
            if (nFonts == 0 || nFonts > 1024 || !ReadAt(file, 12, (size_t)nFonts * 4, offsets))
                return;
            for (uint32_t i = 0; i < nFonts; i++)
                fontOffsets.push_back(BE32(&offsets[i * 4]));
        }
        else
        {
            fontOffsets.push_back(0);
        }

        for (size_t nIndex = 0; nIndex < fontOffsets.size(); nIndex++)
        {
            vector<uint8_t> dir;
            if (!ReadAt(file, fontOffsets[nIndex], 12, dir))
                continue;

            const uint32_t nVersion = BE32(&dir[0]);
            if (nVersion != 0x00010000 && nVersion != 0x74727565 /*true*/ && nVersion != 0x4F54544F /*OTTO*/)
                continue;

            const uint16_t nTables = BE16(&dir[4]);
            vector<uint8_t> tables;
            if (!ReadAt(file, (uint64_t)fontOffsets[nIndex] + 12, (size_t)nTables * 16, tables))
                continue;

            vector<uint8_t> name, os2, post;
            for (uint16_t t = 0; t < nTables; t++)
            {
                const uint8_t* e = &tables[(size_t)t * 16];
                const uint32_t nOffset = BE32(e + 8);
                const uint32_t nLength = BE32(e + 12);
                if (nLength > 4 * 1024 * 1024)
                    continue;

                if (memcmp(e, "name", 4) == 0)
                    ReadAt(file, nOffset, nLength, name);
                else if (memcmp(e, "OS/2", 4) == 0)
                    ReadAt(file, nOffset, nLength, os2);
                else if (memcmp(e, "post", 4) == 0)
                    ReadAt(file, nOffset, std::min<uint32_t>(nLength, 32), post);
            }

            FaceInfo info;
            info.path = path;
            info.nIndex = (int)nIndex;
            info.sLegacyFamily = NameRecord(name, 1);
            info.sFamily = NameRecord(name, 16);
            if (info.sFamily.empty())
                info.sFamily = info.sLegacyFamily;
            info.sFullName = NameRecord(name, 4);
            if (info.sLegacyFamily.empty())
                continue;

            if (os2.size() >= 64)
            {
                info.nWeight = BE16(&os2[4]);
                const uint16_t fsSelection = BE16(&os2[62]);
                info.bItalic = (fsSelection & 0x0001) || (fsSelection & 0x0200);   // italic, or oblique
            }
            if (info.nWeight < 1 || info.nWeight > 1000)
                info.nWeight = 400;

            if (post.size() >= 16)
                info.bMonospace = BE32(&post[12]) != 0;

            faces.push_back(std::move(info));
        }
    }

    //////////////////////////////////////////////////////////////////////////////////////
    // Where fonts live
    //////////////////////////////////////////////////////////////////////////////////////

    vector<fs::path> SystemFontFolders()
    {
        vector<fs::path> folders;
        auto Env = [](const char* pName) -> string { const char* p = getenv(pName); return p ? string(p) : string(); };

#if defined(_WIN32)
        const string sWindows = Env("WINDIR");
        folders.push_back(fs::path(sWindows.empty() ? "C:\\Windows" : sWindows) / "Fonts");
        if (const string sLocal = Env("LOCALAPPDATA"); !sLocal.empty())
            folders.push_back(fs::path(sLocal) / "Microsoft" / "Windows" / "Fonts");
#elif defined(__APPLE__)
        folders.push_back("/System/Library/Fonts");
        folders.push_back("/Library/Fonts");
        if (const string sHome = Env("HOME"); !sHome.empty())
            folders.push_back(fs::path(sHome) / "Library" / "Fonts");
#else
        const string sHome = Env("HOME");
        const string sDataHome = Env("XDG_DATA_HOME");
        if (!sDataHome.empty())
            folders.push_back(fs::path(sDataHome) / "fonts");
        else if (!sHome.empty())
            folders.push_back(fs::path(sHome) / ".local" / "share" / "fonts");
        if (!sHome.empty())
            folders.push_back(fs::path(sHome) / ".fonts");

        // The standard places are searched whatever the variable says: some sessions set it without them.
        const string sDataDirs = Env("XDG_DATA_DIRS") + ":/usr/local/share:/usr/share";
        size_t nStart = 0;
        while (nStart <= sDataDirs.size())
        {
            const size_t nEnd = std::min(sDataDirs.find(':', nStart), sDataDirs.size());
            if (nEnd > nStart)
            {
                const fs::path folder = (fs::path(sDataDirs.substr(nStart, nEnd - nStart)) / "fonts").lexically_normal();
                if (std::find(folders.begin(), folders.end(), folder) == folders.end())
                    folders.push_back(folder);
            }
            nStart = nEnd + 1;
        }
#endif
        return folders;
    }

    //////////////////////////////////////////////////////////////////////////////////////
    // FaceIndex
    //////////////////////////////////////////////////////////////////////////////////////

    FaceIndex::FaceIndex()
    {
        // Stand-ins for the common Windows faces, metric-compatible where one exists, so a layout
        // made against the Windows face still fits. Then whatever is usually around.
        mSubstitutes =
        {
            { "arial",              { "Liberation Sans", "Arimo", "Helvetica", "Nimbus Sans" } },
            { "helvetica",          { "Liberation Sans", "Arimo", "Nimbus Sans", "Arial" } },
            { "times new roman",    { "Liberation Serif", "Tinos", "Times", "Nimbus Roman" } },
            { "courier new",        { "Liberation Mono", "Cousine", "Courier", "Nimbus Mono PS" } },
            { "verdana",            { "Fauxdana", "DejaVu Sans", "Bitstream Vera Sans", "Verdana" } },
            { "tahoma",             { "Taquoma", "DejaVu Sans", "Bitstream Vera Sans" } },
            { "segoe ui",           { "Selawik", "Hindoe UI", "Noto Sans", "Open Sans", "Helvetica Neue" } },
            { "gadugi",             { "Noto Sans", "Selawik", "Open Sans" } },
            { "segoe print",        { "Noteworthy", "Bradley Hand", "Patrick Hand", "Kalam", "Comic Neue", "Comic Relief" } },
            { "segoe script",       { "Bradley Hand", "Caveat", "Kalam", "Z003" } },
            { "calibri",            { "Carlito" } },
            { "cambria",            { "Caladea" } },
            { "georgia",            { "Gelasio" } },
            { "consolas",           { "Inconsolata", "DejaVu Sans Mono", "Liberation Mono", "Cousine", "Menlo" } },
        };
    }

    size_t FaceIndex::Scan(const vector<fs::path>& folders)
    {
        // Read-only, and bounded: font trees are a few levels deep, and directory symlinks are
        // not followed, so a link back up the tree can't loop.
        const int kMaxDepth = 8;
        vector<FaceInfo> found;
        for (const fs::path& folder : folders)
        {
            error_code ec;
            if (!fs::is_directory(folder, ec))
                continue;

            for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
            {
                if (it.depth() >= kMaxDepth)
                {
                    it.disable_recursion_pending();
                    continue;
                }

                const string sExt = Lower(it->path().extension().string());
                if (sExt != ".ttf" && sExt != ".otf" && sExt != ".ttc" && sExt != ".otc")
                    continue;

                error_code ecFile;
                if (it->is_regular_file(ecFile))
                    IndexFile(it->path(), found);
            }
        }

        const lock_guard<mutex> lock(mMutex);
        mFaces.insert(mFaces.end(), found.begin(), found.end());
        return mFaces.size();
    }

    size_t FaceIndex::Count() const
    {
        const lock_guard<mutex> lock(mMutex);
        return mFaces.size();
    }

    vector<string> FaceIndex::Families() const
    {
        vector<string> families;
        {
            const lock_guard<mutex> lock(mMutex);
            for (const FaceInfo& face : mFaces)
                families.push_back(face.sFamily);
        }
        sort(families.begin(), families.end());
        families.erase(unique(families.begin(), families.end()), families.end());
        return families;
    }

    void FaceIndex::AddSubstitute(const string& sFamily, const vector<string>& alternatives)
    {
        const lock_guard<mutex> lock(mMutex);
        vector<string>& list = mSubstitutes[Lower(sFamily)];
        list.insert(list.begin(), alternatives.begin(), alternatives.end());
    }

    const FaceInfo* FaceIndex::FindExact(const string& sLowerName, int nWeight, bool bItalic) const
    {
        // A slant mismatch outweighs any weight difference.
        const int kSlantPenalty = 10000;
        auto Pick = [&](auto bMatches, int nTargetWeight) -> const FaceInfo*
        {
            const FaceInfo* pBest = nullptr;
            int nBestScore = INT32_MAX;
            for (const FaceInfo& face : mFaces)
            {
                if (!bMatches(face))
                    continue;
                const int nScore = abs(face.nWeight - nTargetWeight) + (face.bItalic != bItalic ? kSlantPenalty : 0);
                if (nScore < nBestScore)
                {
                    nBestScore = nScore;
                    pBest = &face;
                }
            }
            return pBest;
        };

        // Nearest weight across the typographic family, as GDI does: "Segoe UI" at 600 is Segoe UI
        // Semibold. Never lighter than regular, though: GDI gives regular for 200, not Segoe UI Light.
        if (const FaceInfo* p = Pick([&](const FaceInfo& f) { return Lower(f.sFamily) == sLowerName; }, std::max(400, nWeight)))
            return p;
        if (const FaceInfo* p = Pick([&](const FaceInfo& f) { return Lower(f.sLegacyFamily) == sLowerName; }, nWeight >= 600 ? 700 : 400))
            return p;
        return Pick([&](const FaceInfo& f) { return Lower(f.sFullName) == sLowerName; }, nWeight);
    }

    bool FaceIndex::Find(const string& sFamily, int nWeight, bool bItalic, FaceInfo& out) const
    {
        const lock_guard<mutex> lock(mMutex);

        const string sLower = Lower(sFamily);
        vector<string> tries = { sLower };
        if (auto it = mSubstitutes.find(sLower); it != mSubstitutes.end())
        {
            for (const string& s : it->second)
                tries.push_back(Lower(s));
        }
        for (const char* p : { "dejavu sans", "noto sans", "liberation sans", "arimo", "freesans", "helvetica", "arial", "segoe ui" })
            tries.push_back(p);

        for (const string& sTry : tries)
        {
            if (const FaceInfo* p = FindExact(sTry, nWeight, bItalic))
            {
                out = *p;
                return true;
            }
        }

        if (mFaces.empty())
            return false;

        out = mFaces.front();
        return true;
    }

    //////////////////////////////////////////////////////////////////////////////////////
    // Face
    //////////////////////////////////////////////////////////////////////////////////////

    Face::Face() : mnAscent(0), mnDescent(0), mnCellUnits(1), mnUnitsPerEm(1), mnAvgCharWidth(0), mbMonospace(false)
    {
    }

    Face::~Face() = default;

    bool Face::Load(const fs::path& path, int nIndex)
    {
        mpInfo.reset();

        ifstream file(path, ios::binary | ios::ate);
        if (!file)
            return false;

        const streamoff nSize = file.tellg();
        if (nSize <= 0 || nSize > 256LL * 1024 * 1024)
            return false;

        mData.resize((size_t)nSize);
        file.seekg(0);
        file.read((char*)mData.data(), nSize);
        if (file.gcount() != nSize)
            return false;

        const int nOffset = stbtt_GetFontOffsetForIndex(mData.data(), nIndex);
        if (nOffset < 0)
            return false;

        auto pInfo = make_unique<stbtt_fontinfo>();
        if (!stbtt_InitFont(pInfo.get(), mData.data(), nOffset))
            return false;

        int nAscent = 0, nDescent = 0, nLineGap = 0;
        stbtt_GetFontVMetrics(pInfo.get(), &nAscent, &nDescent, &nLineGap);
        mnAscent = nAscent;
        mnDescent = -nDescent;

        // GDI sizes a cell by the OS/2 Windows ascent and descent, which often differ from hhea's;
        // using the same pair keeps a font the same size as on Windows.
        mnAvgCharWidth = 0;
        if (const stbtt_uint32 os2 = stbtt__find_table(pInfo->data, pInfo->fontstart, "OS/2"))
        {
            const uint8_t* p = pInfo->data + os2;
            mnAvgCharWidth = (int16_t)BE16(p + 2);
            const int nWinAscent = BE16(p + 74);
            const int nWinDescent = BE16(p + 76);
            if (nWinAscent + nWinDescent > 0)
            {
                mnAscent = nWinAscent;
                mnDescent = nWinDescent;
            }
        }
        mnCellUnits = std::max(1, mnAscent + mnDescent);

        mnUnitsPerEm = std::max(1, (int)BE16(pInfo->data + stbtt__find_table(pInfo->data, pInfo->fontstart, "head") + 18));
        ReadVdmx(pInfo->data, pInfo->fontstart);

        mbMonospace = false;
        if (const stbtt_uint32 post = stbtt__find_table(pInfo->data, pInfo->fontstart, "post"))
            mbMonospace = BE32(pInfo->data + post + 12) != 0;

        mpInfo = std::move(pInfo);
        return true;
    }

    // The group for a 1:1 aspect ratio, or the one for any ratio (0:0-0).
    void Face::ReadVdmx(uint8_t* pData, int nFontStart)
    {
        mVdmx.clear();
        const stbtt_uint32 vdmx = stbtt__find_table(pData, nFontStart, "VDMX");
        if (!vdmx)
            return;

        const uint8_t* p = pData + vdmx;
        const int nRatios = BE16(p + 4);
        for (int r = 0; r < nRatios; r++)
        {
            const uint8_t* pRatio = p + 6 + 4 * r;
            const int x = pRatio[1], y0 = pRatio[2], y1 = pRatio[3];
            if (!((x == 0 && y0 == 0 && y1 == 0) || (y0 <= x && x <= y1)))
                continue;

            const uint8_t* pGroup = p + BE16(p + 6 + 4 * nRatios + 2 * r);
            const int nRecs = BE16(pGroup);
            for (int i = 0; i < nRecs; i++)
            {
                const uint8_t* e = pGroup + 4 + 6 * i;
                const int nYMax = (int16_t)BE16(e + 2);
                mVdmx.push_back({ BE16(e), nYMax, nYMax - (int16_t)BE16(e + 4) });
            }
            return;
        }
    }

    // The entry GDI sizes a cell by: the tallest cell that fits, and of the ppems that give it, the
    // smallest (Segoe UI's 21 and 22 both make 30 px; GDI takes 21). Past either end of the table
    // GDI scales linearly, so there is none.
    const Face::VdmxEntry* Face::VdmxFor(float fPixels) const
    {
        const int nCell = (int)std::lround(fPixels);
        if (mVdmx.empty() || nCell < mVdmx.front().nCell || nCell > mVdmx.back().nCell)
            return nullptr;

        const VdmxEntry* pBest = nullptr;
        for (const VdmxEntry& e : mVdmx)
            if (e.nCell <= nCell && (!pBest || e.nCell > pBest->nCell))
                pBest = &e;
        return pBest;
    }

    float Face::ScaleForCellHeight(float fPixels) const
    {
        if (const VdmxEntry* p = VdmxFor(fPixels))
            return (float)p->nPpem / (float)mnUnitsPerEm;
        return fPixels / (float)mnCellUnits;
    }

    float Face::CellAscent(float fPixels) const
    {
        if (const VdmxEntry* p = VdmxFor(fPixels))
            return (float)p->nYMax;
        return mnAscent * ScaleForCellHeight(fPixels);
    }

    float Face::ScaleForEmHeight(float fPixels) const
    {
        return mpInfo ? stbtt_ScaleForMappingEmToPixels(mpInfo.get(), fPixels) : 0.0f;
    }

    int Face::AverageCharWidth() const
    {
        return mnAvgCharWidth;
    }

    bool Face::HasGlyph(uint32_t nCodepoint) const
    {
        return mpInfo && stbtt_FindGlyphIndex(mpInfo.get(), (int)nCodepoint) != 0;
    }

    int Face::Advance(uint32_t nCodepoint) const
    {
        if (!mpInfo)
            return 0;
        int nAdvance = 0, nLeftBearing = 0;
        stbtt_GetCodepointHMetrics(mpInfo.get(), (int)nCodepoint, &nAdvance, &nLeftBearing);
        return nAdvance;
    }

    bool Face::InkBox(uint32_t nCodepoint, int& x0, int& y0, int& x1, int& y1) const
    {
        x0 = y0 = x1 = y1 = 0;
        return mpInfo && stbtt_GetCodepointBox(mpInfo.get(), (int)nCodepoint, &x0, &y0, &x1, &y1) != 0;
    }

    int Face::Kerning(uint32_t nFirst, uint32_t nSecond) const
    {
        if (!mpInfo)
            return 0;
        return stbtt_GetCodepointKernAdvance(mpInfo.get(), (int)nFirst, (int)nSecond);
    }

    vector<int16_t> Face::KerningMatrix(const vector<uint32_t>& codepoints) const
    {
        const size_t n = codepoints.size();
        vector<int16_t> matrix(n * n, 0);
        if (!mpInfo)
            return matrix;

        vector<int> glyphs(n);
        for (size_t i = 0; i < n; i++)
            glyphs[i] = stbtt_FindGlyphIndex(mpInfo.get(), (int)codepoints[i]);

        for (size_t i = 0; i < n; i++)
        {
            if (glyphs[i] == 0)
                continue;
            for (size_t j = 0; j < n; j++)
            {
                if (glyphs[j] != 0)
                    matrix[i * n + j] = (int16_t)stbtt_GetGlyphKernAdvance(mpInfo.get(), glyphs[i], glyphs[j]);
            }
        }
        return matrix;
    }

    bool Face::Render(uint32_t nCodepoint, float fScale, float fOriginX, float fBaselineY, uint8_t* pDst, int nWidth, int nHeight, int nStride) const
    {
        if (!mpInfo || !pDst)
            return false;

        const int nGlyph = stbtt_FindGlyphIndex(mpInfo.get(), (int)nCodepoint);

        // stb positions to a fraction of a pixel through its shift, so split each coordinate into
        // whole pixels and the remainder.
        const float fFloorX = floorf(fOriginX);
        const float fFloorY = floorf(fBaselineY);
        const float fShiftX = fOriginX - fFloorX;
        const float fShiftY = fBaselineY - fFloorY;

        int x0, y0, x1, y1;
        stbtt_GetGlyphBitmapBoxSubpixel(mpInfo.get(), nGlyph, fScale, fScale, fShiftX, fShiftY, &x0, &y0, &x1, &y1);
        const int nW = x1 - x0;
        const int nH = y1 - y0;
        if (nW <= 0 || nH <= 0)
            return true;    // nothing to draw, a space for instance

        vector<uint8_t> glyph((size_t)nW * nH);
        stbtt_MakeGlyphBitmapSubpixel(mpInfo.get(), glyph.data(), nW, nH, nW, fScale, fScale, fShiftX, fShiftY, nGlyph);

        const int nLeft = (int)fFloorX + x0;
        const int nTop = (int)fFloorY + y0;
        for (int y = std::max(0, -nTop); y < nH && nTop + y < nHeight; y++)
        {
            const uint8_t* pSrc = &glyph[(size_t)y * nW];
            uint8_t* pRow = pDst + (size_t)(nTop + y) * nStride;
            for (int x = std::max(0, -nLeft); x < nW && nLeft + x < nWidth; x++)
                pRow[nLeft + x] = std::max(pRow[nLeft + x], pSrc[x]);
        }
        return true;
    }
}
