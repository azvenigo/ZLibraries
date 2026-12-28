#pragma once
#include "StringHelpers.h"
#include "FormatHelpers.h"
#include "DebugHelpers.h"
#include <map>
#include <sstream>
#include <string>
#include <optional>

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Cell: one entry in a Table row. A row whose first cell is a SEPARATOR or GAP is drawn as a rule or a
// blank line rather than as content.
//
// The text may carry embedded ANSI color. A leading escape sequence is lifted out at construction into the
// cell's style, so Cell(ANSI_RED L"failed") colors the cell rather than leaving the escape in the measured
// text. Widths are always measured in visible characters, never in std::wstring::length().
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
struct Cell
{
    // TEXT      - ordinary content
    // SEPARATOR - the row draws as a horizontal rule; any text is inlaid into the rule itself
    // GAP       - the row draws as a blank line and breaks the surrounding frame
    enum class Type { TEXT = 0, SEPARATOR = 1, GAP = 2 };

    Cell(const std::wstring& _s = L"", tOptionalStyle _style = std::nullopt, Type _type = Type::TEXT);
    Cell(const std::string& _s, tOptionalStyle _style = std::nullopt, Type _type = Type::TEXT) : Cell(SH::s2w(_s), _style, _type) {}

    Cell(const wchar_t* _s, tOptionalStyle _style = std::nullopt, Type _type = Type::TEXT) : Cell(std::wstring(_s), _style, _type) {}
    Cell(const char* _s, tOptionalStyle _style = std::nullopt, Type _type = Type::TEXT) : Cell(std::string(_s), _style, _type) {}


    // Anything streamable with operator<<. Lets Table::AddRow take a mixed argument pack.
    template <typename T, typename = std::enable_if_t<!std::is_same_v<std::decay_t<T>, Cell> && !std::is_convertible_v<T, std::wstring> && !std::is_convertible_v<T, std::string>>>
    explicit Cell(const T& v, tOptionalStyle _style = std::nullopt) : Cell(Stringify(v), _style) {}


    bool            Separator() const { return type == Type::SEPARATOR; }
    bool            Gap() const { return type == Type::GAP; }

    // Narrowest this cell can be drawn: the longest unbreakable run under the style's wrapping
    // rule (the whole string for NO_WRAP, the longest word for WORD_WRAP, kMinCellWidth for
    // CHAR_WRAP), plus padding. A Table passes the cell's effective style; the no-argument form
    // uses the cell's own, or a default Style when it has none.
    int64_t         MinWidth(const Style& st) const;
    int64_t         MinWidth() const { return MinWidth(style.value_or(Style())); }

    // Breaks the text to 'width' visible characters per line, per the style's wrapping mode,
    // reopening any active ANSI color on each continuation line so color survives the break.
    // Always returns at least one line: text that wraps away to nothing (whitespace under
    // WORD_WRAP) yields a single empty line, since a cell still occupies a row.
    tWStringArray   ComputeLines(int64_t width, const Style& st) const;
    tWStringArray   ComputeLines(int64_t width) const { return ComputeLines(width, style.value_or(Style())); }

    Type            type = Type::TEXT;
    std::wstring    s;
    tOptionalStyle  style;


    // Helper constructors: preset styles for the common column kinds. All are NO_WRAP, since a formatted
    // number or label should never be broken across lines.
    template <typename T>
    static Cell Percent(T normalized, std::wstring color = Style::Default.color_w()) { return Cell(SH::FormatPercent((double)(normalized), 2), Style(color, Style::RIGHT, Style::NO_WRAP)); }

    template <typename T>
    static Cell Percent(T numerator, T denomenator, std::wstring color = Style::Default.color_w()) { return Cell(SH::FormatPercent((double)numerator / (double)denomenator, 2), Style(color, Style::RIGHT, Style::NO_WRAP)); }

    template <typename T>
    static Cell Number(T num, std::wstring color = Style::Default.color_w()) { return Cell(SH::with_commas((int64_t)num), Style(color, Style::RIGHT, Style::NO_WRAP)); }

    template <typename T>
    static Cell Bytes(T num, bool include_bytes = true, std::wstring color = Style::Default.color_w()) { return Cell(SH::FormatFriendlyBytesW((int64_t)num, 0, include_bytes), Style(color,Style::RIGHT, Style::NO_WRAP)); }

    static Cell Label(const std::wstring& label, std::wstring color = Style::Default.color_w()) { return  Cell(label, Style(color,Style::LEFT, Style::NO_WRAP)); }
    static Cell Label(const std::string& label, std::string color = Style::Default.color_a()) { return  Cell(label, Style(color, Style::LEFT, Style::NO_WRAP)); }

private:
    template <typename T>
    static std::wstring Stringify(const T& v)
    {
        std::wstringstream ss;
        ss << v;
        return ss.str();
    }
};
typedef std::vector<Cell> tCellArray;


//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Table: renders rows of Cells as an ANSI-colored text table, sizing the columns itself.
//
// Rows are ragged: each row may hold a different number of cells, and column widths
// are computed per column-count. A three-cell row and a five-cell row in the same table get
// their own independent width sets, which is what lets a wide heading sit above narrow data
// without either forcing the other's layout. The tColCountToXXX maps throughout
// are keyed by "how many cells does this row have", not by column index alone.
//
// Layout is lazy. Adding content only sets bLayoutNeedsUpdating; AutosizeColumns runs on the
// next draw. Set renderWidth to pin the total width, or leave it at 0 to size to content
// (bounded by maxRenderWidth if set). Adding a row or changing the border releases a pinned
// width, so pin it after the content is in.
//
// usage:
//   Table table;
//   table.SetBorderStyle(L"rounded", Style(ANSI_BLUE));   // see GetBorderTilesArray for names
//   table.tableStyle = Style(ANSI_GREEN, Style::RIGHT, Style::NO_WRAP, 1);
//   table.tableTitle = L" Results ";
//
//   Style sectionStyle(ANSI_BG_CYAN ANSI_YELLOW, Style::CENTER);
//   Style rightStyle(ANSI_WHITE, Style::RIGHT, Style::NO_WRAP, 4);   // 4 chars of padding
//
//   table.AddSeparator(sectionStyle, { L"This is a section" });
//   table.AddRow(L"a name", L"another cell");
//   table.AddRow(rightStyle, { Cell(1.345), Cell(0), Cell(543), Cell(L"wow") });
//
//   table.SetRenderWidth(80);
//   zout << table.ToString();
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

class Table
{
public:
    Table() = default;
    Table(const tWStringList& rows);    // one single-cell row per string

    //-------------------------------------------------------------------------
    // Borders
    //-------------------------------------------------------------------------

    // The 14 glyphs that draw a frame, indexed by Style::eSide:
    //   LEFT, TOP, RIGHT, BOTTOM, CENTER (column separator),
    //   TL, TR, BL, BR (corners),
    //   XL, XT, XR, XB, XC (the "cross" pieces used where an interior separator row meets a column
    //   separator).
    // A tile may be more than one character wide, so measure with BorderSize. An empty tile means "draw
    // nothing there".
    struct BorderTiles
    {
        std::wstring name = L"none";
        std::wstring tile[14];
    };

    // The built-in sets, by name: none, default, rounded, rounded_outer, square, square_outer,
    // heavy, heavy_outer, double, double_h, double_v, dashed, dotted, heavy_dash, solid, ascii, ascii_bold.
    // Anything but "none", "default", "ascii" and "ascii_bold" draws with box-drawing
    // characters, which SH::ToAsciiSafe degrades for non-styled output.
    static const std::vector<BorderTiles>&  GetBorderTilesArray();
    static BorderTiles                      GetBorderTiles(const std::wstring& name);   // case-sensitive; an unknown name falls back to current_border_name

    static std::wstring current_border_name;    // the set used when SetBorderStyle is given an unknown name, including L""


    typedef std::map<int64_t, tOptionalStyleArray> tColCountToStyles;
    typedef std::map<int64_t, std::vector<int64_t>> tColCountToColWidth;
    typedef std::map<int64_t, tOptionalStyle> tRowToStyleMap;

    // Selects the glyph set by name and the color to draw it in. The name is matched exactly;
    // an unrecognized one (L"" included) draws with current_border_name's set.
    void SetBorderStyle(const std::wstring& _name = L"default", tOptionalStyle pStyle = std::nullopt);
    void SetBorderStyle(const std::string& _name, tOptionalStyle pStyle) { SetBorderStyle(SH::s2w(_name), pStyle); }
    int64_t BorderSize(Style::eSide side) const;    // width in characters of one edge's tile; 0 when absent

    //-------------------------------------------------------------------------
    // Styling
    //
    // Style is prioritized as follows
    // 1) cell style
    // 2) row style
    // 3) col style
    // 4) default style (tableStyle)
    //
    // Cells keep no style of their own unless given one, so all four levels are resolved when
    // the table is drawn: changing tableStyle or a row or column style after adding rows still
    // takes effect. Separator cells are the exception: they are given an unwrappable copy of the
    // table (or AddSeparator) style when added, since a label inlaid in a rule can't wrap.
    //
    // Column styles are registered per column-count, matching the ragged-row rule above.
    //-------------------------------------------------------------------------

    void SetColStyle(int64_t col_count, int64_t col_num, const Style& style);
    void SetColStyles(tOptionalStyleArray styles);
    tOptionalStyle GetColStyle(int64_t col_count, int64_t col_num) const;

    void SetRowStyle(int64_t row, const Style& style);

    // Scales a row's colors toward black, 1.0 leaving it unchanged: its text, its column lines, and for
    // a rule its line and label. The frame's left and right edges keep their color so the box stays whole.
    // Colors embedded in a cell's text are left alone, so style the cell instead.
    void SetRowBrightness(int64_t row, float fNormalized);
    float GetRowBrightness(int64_t row) const;

    Style ResolveColor(const Style& s) const;               // fills unset FG/BG from tableStyle
    Style ResolveStyle(int64_t col, int64_t row) const;     // applies the four-level priority above

    //-------------------------------------------------------------------------
    // Content
    //-------------------------------------------------------------------------

    void Clear();

    void AddRow(std::initializer_list<Cell> cells);
    void AddRow(tCellArray row);

    void AddRow(const Style& style, std::initializer_list<Cell> cells);   // style applied to any cell lacking its own

    // Any mix of types - each argument is converted through Cell's templated constructor
    template <typename... Ts>
    void AddRow(Ts... args) { PushRow({ Cell(args)... }); }

    // A rule drawn across the table. The cell-bearing overloads inlay their text into the rule itself.
    //
    // A row added with AddRow whose leading cells are Type::SEPARATOR and trailing cells are text draws a
    // short rule: across the separator cells only, turning into the column line where they end.
    //
    // A separator that is the first row becomes the top edge of the frame, and one that is the last row the
    // bottom edge. A tableTitle or tableSignature keeps its edge to itself.
    void        AddSeparator();
    void        AddSeparator(tCellArray row);
    void        AddSeparator(std::initializer_list<Cell> cells);
    void        AddSeparator(const Style& style, tCellArray row);
    void        AddSeparator(const Style& style, std::initializer_list<Cell> cells);

    void        AddGap();   // blank line, and breaks the frame so the next separator draws as a new top edge

    void        AddMultilineRowW(const std::wstring& sMultiLine);   // splits on '\n' into one row each
    void        AddMultilineRowA(const std::string& sMultiLine) { AddMultilineRowW(SH::s2w(sMultiLine)); }
    void        AddMultilineRow(const std::wstring& sMultiLine) { AddMultilineRowW(sMultiLine); }

    //-------------------------------------------------------------------------
    // Queries
    //-------------------------------------------------------------------------

    Cell GetCell(int64_t col, int64_t row) const;   // style resolved, so the returned copy carries its effective style
    int64_t GetRowCount() const;

    bool FindCellContainingTextW(const std::wstring& search_text, int64_t starting_row, int64_t& out_col, int64_t& out_row) const;
    bool FindCellContainingTextA(const std::string& search_text, int64_t starting_row, int64_t& out_col, int64_t& out_row) const { return FindCellContainingTextW(SH::s2w(search_text), starting_row, out_col, out_row); }
    bool FindCellContainingText(const std::wstring& search_text, int64_t starting_row, int64_t& out_col, int64_t& out_row) const { return FindCellContainingTextW(search_text, starting_row, out_col, out_row); }


#ifdef UNICODE
    inline std::wstring ToString() { return ToStringW(); }
#else
    inline std::string ToString() { return ToStringA(); }
#endif

    inline std::string ToStringA() { return SH::w2s(ToStringW()); }
    std::wstring ToStringW();       // the whole table, including borders and trailing newlines

    std::wstring DrawRow(int64_t row_num);  // one row. Indices include the border rows when a border is set

    //-------------------------------------------------------------------------
    // Layout and sizing
    //
    // Widths are recomputed lazily: any content or style change flags the layout dirty and
    // AutosizeColumns runs on the next draw. Everything here is keyed by column-count.
    //-------------------------------------------------------------------------

    int64_t GetTableMinWidth() const;    // minimum width for all cells to be fully visible
    int64_t GetTableFullWidth() const;   // width for all cells to be unwrapped

    tColCountToColWidth GetMinColWidths() const;
    tColCountToColWidth GetFullColWidths() const;   // widths with no wrapping

    void SetRenderWidth(int64_t w);     // pin the total width. Clamped up to GetTableMinWidth
    void SetMaxRenderWidth(int64_t w);  // ceiling for content-driven sizing, though never below GetTableMinWidth; 0 means no ceiling
    bool AutosizeColumns();             // distributes renderWidth across columns per tableStyle.spacing

    // Balanced sizing, for prose of uneven length such as help text. Only wrappable columns (those whose
    // full width exceeds their minimum) are affected: each asks for the width that fits 'percentile' of its
    // cells on one line, capped at 'maxMeasure' (0 for no cap), so one unusually long cell wraps rather
    // than widening the whole table. Columns that can't wrap keep their full width. Applies with
    // UNSPECIFIED spacing; a percentile of 0 turns it off.
    void SetBalancedWrapping(float percentile = 0.8f, int64_t maxMeasure = 0);

    // Widest minimum across several tables, to line up tables that will be printed together
    template <typename... Tables>
    static int64_t GetMinWidthForTables(int64_t minW, Tables&... tables)
    {
        return std::max<int64_t>({ minW, tables.GetTableMinWidth()... });
    }

    // Force this table and every one passed to the same width. Pair with GetMinWidthForTables
    // to pick a width that suits all of them.
    template <typename... Tables>
    void AlignWidth(int64_t minW, Tables&... tables)
    {
        SetRenderWidth(minW);
        ((tables.SetRenderWidth(minW)), ...);
        ASSERT(renderWidth > 0 && renderWidth < 4 * 1024);
    }

    //-------------------------------------------------------------------------
    // Public state
    //-------------------------------------------------------------------------

    Style           tableStyle = Style(ANSI_WHITE); // default style when row, col or cell style override not set
    std::wstring    tableTitle; // inlaid into the top border
    Cell            tableSignature; // bottom stamp like a version number, or time, or whatever an application wants

protected:
    // Rendering internals

    // Pads/aligns/truncates one cell's text to an exact visible width, honoring the style's
    // alignment, padding and padchar. Emits no color; the caller wraps the result in the cell's.
    std::wstring StyledOut(const std::wstring& s, int64_t width, const Style& style);

    // Draws a rule row: the top/bottom frame, or an interior AddSeparator. Picks the corner
    // and cross glyphs by looking at the column layout of the rows above and below.
    std::wstring DrawSeparatorRow(int64_t row_num);

    // True when the first/last row is a separator that is drawn as the frame's top/bottom edge,
    // in which case ToStringW skips the frame's own edge row.
    bool FoldsTopBorder() const;
    bool FoldsBottomBorder() const;
    bool IsSeparatorRow(int64_t row_index) const;   // every cell is Type::SEPARATOR

    // Inlays a separator cell's label into an already-built rule. col_start/col_width_available describe
    // the column's slot within sUnstyledRow.
    std::wstring StyleRow(const Cell& cell, const std::wstring& sUnstyledRow, int64_t col_start, int64_t col_width_available, float fBrightness = 1.0f);

    // Every Add* goes through here: styles unstyled separator cells and dirties the layout
    void PushRow(tCellArray&& row);

    // The style that wins the four-level priority, before ResolveColor fills in its unset colors
    const Style& EffectiveStyle(int64_t col, int64_t row) const;

    // Widest row of a width set, separators included but not the left and right borders
    int64_t TotalWidth(const tColCountToColWidth& widths) const;

    // The widths balanced sizing asks for (see SetBalancedWrapping), from the full and minimum widths
    tColCountToColWidth GetPreferredColWidths(const tColCountToColWidth& full, const tColCountToColWidth& mins) const;

    // Content

    std::vector<tCellArray> mRows;
    bool bLayoutNeedsUpdating = true;

    // Formatting

    BorderTiles         mBorders;
    tOptionalStyle      borderStyle;
    tColCountToStyles   colCountToColStyles; // an array of column styles for each column count
    tRowToStyleMap      rowStyles;
    std::map<int64_t, float> rowBrightness;     // rows absent are at 1.0

    // Computed layout, rebuilt by AutosizeColumns

    tColCountToColWidth colCountToColWidths;
    int64_t             renderWidth = 0; // if not set, table will output to minimum width for all cells to be visible and padded per style
    int64_t             maxRenderWidth = 0;
    float               wrapPercentile = 0.0f;  // balanced sizing, off at 0
    int64_t             wrapMeasure = 0;        // balanced sizing's cap on a wrappable column, 0 for none
};

