#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct stbtt_fontinfo;

//////////////////////////////////////////////////////////////////////////////////////////
// ZTrueType: finding installed TrueType/OpenType faces and rasterizing their glyphs with no
// OS font API: the font files' own tables for names and metrics, stb_truetype for outlines.
// The same code on every platform; only where fonts are installed differs.
//
//   FaceIndex   which installed file holds a family at a weight and slant. Built from each
//               file's name, OS/2 and post tables rather than whole files, so a system with
//               thousands of fonts indexes quickly.
//   Face        one face, loaded whole: metrics, kerning, and anti-aliased coverage of any
//               glyph at any size and sub-pixel position. Size-independent and read-only once
//               loaded, so every size of a face, on any thread, can share one.
//
// Everything a Face reports is in font units; multiply by a scale from ScaleForCellHeight
// (or ScaleForEmHeight) to get pixels.
//////////////////////////////////////////////////////////////////////////////////////////
namespace ZTrueType
{
    struct FaceInfo
    {
        std::filesystem::path   path;
        int                     nIndex = 0;         // face within a .ttc/.otc collection
        std::string             sFamily;            // typographic family: "Segoe UI" for every weight of it
        std::string             sLegacyFamily;      // the four-style family: "Segoe UI Semibold" for that one
        std::string             sFullName;          // "Segoe UI Semibold Italic"
        int                     nWeight = 400;      // OS/2 usWeightClass, 100-900
        bool                    bItalic = false;
        bool                    bMonospace = false;
    };

    // Where fonts are installed on this platform, user folders included.
    std::vector<std::filesystem::path> SystemFontFolders();

    class FaceIndex
    {
    public:
        FaceIndex();

        size_t  Scan(const std::vector<std::filesystem::path>& folders = SystemFontFolders());  // adds what it finds; returns the face count
        size_t  Count() const;
        std::vector<std::string> Families() const;  // sorted, unique

        // A name is matched the way Windows' font mapper does it, so code written against GDI
        // finds the same face: first as a typographic family, by nearest weight but never lighter
        // than regular; then as a four-style family; then as a full name. A family
        // that isn't installed is tried through its substitutes (metric-compatible stand-ins for
        // the common Windows faces are built in), and last through a generic sans.
        //
        // out.nWeight is the face's own weight: lighter than asked for means the caller has to
        // embolden it, as GDI would.
        bool    Find(const std::string& sFamily, int nWeight, bool bItalic, FaceInfo& out) const;

        void    AddSubstitute(const std::string& sFamily, const std::vector<std::string>& alternatives);  // tried in order, before the built-in ones

    private:
        const FaceInfo* FindExact(const std::string& sLowerName, int nWeight, bool bItalic) const;

        mutable std::mutex                              mMutex;
        std::vector<FaceInfo>                           mFaces;
        std::map<std::string, std::vector<std::string>> mSubstitutes;   // lowercased family -> alternatives
    };

    class Face
    {
    public:
        Face();
        ~Face();

        bool    Load(const std::filesystem::path& path, int nIndex = 0);
        bool    IsLoaded() const { return mpInfo != nullptr; }

        // Scale for a cell fPixels tall: ascent plus descent, what GDI means by a positive
        // CreateFont height. Uses the OS/2 Windows metrics when there are any, as GDI does, and
        // like GDI takes the ppem from the VDMX table when the face has one: the largest whose
        // hinted ink fits the cell, often a size smaller than the metrics alone would give.
        float   ScaleForCellHeight(float fPixels) const;
        float   ScaleForEmHeight(float fPixels) const;
        float   CellAscent(float fPixels) const;       // px above the baseline in that cell: GDI's tmAscent

        int     Ascent() const { return mnAscent; }     // above the baseline
        int     Descent() const { return mnDescent; }   // below it, positive
        int     AverageCharWidth() const;               // OS/2 xAvgCharWidth; 0 if the face has none
        bool    IsMonospace() const { return mbMonospace; }

        bool    HasGlyph(uint32_t nCodepoint) const;
        int     Advance(uint32_t nCodepoint) const;
        bool    InkBox(uint32_t nCodepoint, int& x0, int& y0, int& x1, int& y1) const;   // y up; false for an empty glyph
        int     Kerning(uint32_t nFirst, uint32_t nSecond) const;                        // kern table or GPOS pairs

        // Every pair of a set of characters at once, row major: [i * n + j] is codepoints[i] followed by
        // codepoints[j]. Size-independent, and GPOS lookups are not cheap, so work it out once per face
        // and keep it for every size.
        std::vector<int16_t> KerningMatrix(const std::vector<uint32_t>& codepoints) const;

        // Coverage (0 none, 255 solid) of a glyph whose pen origin sits at (fOriginX, fBaselineY)
        // in pDst, y down. Merged with what is already there by taking the larger, and clipped to
        // the buffer, so a glyph can be drawn more than once (synthetic bold) or overhang an edge.
        bool    Render(uint32_t nCodepoint, float fScale, float fOriginX, float fBaselineY, uint8_t* pDst, int nWidth, int nHeight, int nStride) const;

    private:
        struct VdmxEntry { int nPpem; int nYMax; int nCell; };     // hinted, at that ppem; nCell is yMax - yMin

        void    ReadVdmx(uint8_t* pData, int nFontStart);
        const VdmxEntry* VdmxFor(float fPixels) const;

        std::vector<uint8_t>            mData;
        std::unique_ptr<stbtt_fontinfo> mpInfo;
        int                             mnAscent;
        int                             mnDescent;
        int                             mnCellUnits;    // the ascent + descent a cell height maps to
        int                             mnUnitsPerEm;
        int                             mnAvgCharWidth;
        bool                            mbMonospace;

        std::vector<VdmxEntry>          mVdmx;
    };
}
