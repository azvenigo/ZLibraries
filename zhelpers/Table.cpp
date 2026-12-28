#include "Table.h"
#include <algorithm>
#include <cmath>

using namespace std;

namespace
{
    const int64_t kMinCellWidth = 3;

    struct Segment
    {
        std::wstring text;   // the raw characters (1 char if visible, full sequence if ANSI)
        bool isAnsi;         // true = ANSI escape, contributes 0 to visible width
    };

    std::vector<Segment> Segmentize(const std::wstring& s)
    {
        std::vector<Segment> segs;
        size_t i = 0;
        while (i < s.size())
        {
            if (s[i] == L'\x1B' && i + 1 < s.size() && s[i + 1] == L'[')
            {
                size_t start = i;
                i += 2; // skip ESC [
                while (i < s.size() && !(s[i] >= L'A' && s[i] <= L'Z') && !(s[i] >= L'a' && s[i] <= L'z'))
                    i++;
                if (i < s.size()) // consume the final letter
                    i++;
                segs.push_back({ s.substr(start, (size_t)(i - start)), true });
            }
            else
            {
                segs.push_back({ std::wstring(1, s[i]), false });
                i++;
            }
        }

        return segs;
    }

    // A wrapped line from text carrying ANSI codes ends with a reset, so its color doesn't bleed
    // into the padding and adjacent cells.
    std::wstring CloseLine(const std::wstring& line, bool anyAnsi)
    {
        if (anyAnsi && !line.empty())
            return line + SH::to_wide(ANSI_RESET);
        return line;
    }

    // ANSI_CUSTOM_STYLE marks a color the caller supplies itself, so nothing is emitted for it
    std::wstring EmittedColor(const Style& st)
    {
        if (st.color == SH::to_wide(ANSI_CUSTOM_STYLE))
            return {};
        return st.color;
    }
}

const std::vector<Table::BorderTiles>& Table::GetBorderTilesArray()
{
    static const std::vector<Table::BorderTiles> styles =
    { {
            // name             // left // top  // right    // bottom   // col  // tl   // tr   // bl   // br   // xl   // xt   // xr   // xb   // xc
        {   L"none",            { L"",    L"",    L"",        L"",        L"",    L"",    L"",    L"",    L"",    L"",    L"",    L"",    L"",    L""  } },
        {   L"default",         { L"*",   L"*",   L"*",       L"*",       L"*",   L"*",   L"*",   L"*",   L"*",   L"*",   L"*",   L"*",   L"*",   L"*" } },
        {   L"rounded",         { L"│",   L"─",   L"│",       L"─",       L"│",   L"╭",   L"╮",   L"╰",   L"╯",   L"├",   L"┬",   L"┤",   L"┴",   L"┼" } },
        {   L"rounded_outer",   { L"│",   L"─",   L"│",       L"─",       L"",    L"╭",   L"╮",   L"╰",   L"╯",   L"│",   L"─",   L"│",   L"─",   L""  } },
        {   L"square",          { L"│",   L"─",   L"│",       L"─",       L"│",   L"┌",   L"┐",   L"└",   L"┘",   L"├",   L"┬",   L"┤",   L"┴",   L"┼" } },
        {   L"square_outer",    { L"│",   L"─",   L"│",       L"─",       L"",    L"┌",   L"┐",   L"└",   L"┘",   L"│",   L"─",   L"│",   L"─",   L""  } },
        {   L"heavy",           { L"┃",   L"━",   L"┃",       L"━",       L"┃",   L"┏",   L"┓",   L"┗",   L"┛",   L"┣",   L"┳",   L"┫",   L"┻",   L"╋" } },
        {   L"heavy_outer",     { L"┃",   L"━",   L"┃",       L"━",       L"",    L"┏",   L"┓",   L"┗",   L"┛",   L"┃",   L"━",   L"┃",   L"━",   L""  } },
        {   L"double",          { L"║",   L"═",   L"║",       L"═",       L"║",   L"╔",   L"╗",   L"╚",   L"╝",   L"╠",   L"╦",   L"╣",   L"╩",   L"╬" } },
        {   L"double_h",        { L"│",   L"═",   L"│",       L"═",       L"│",   L"╒",   L"╕",   L"╘",   L"╛",   L"╞",   L"╤",   L"╡",   L"╧",   L"╪" } },
        {   L"double_v",        { L"║",   L"─",   L"║",       L"─",       L"║",   L"╓",   L"╖",   L"╙",   L"╜",   L"╟",   L"╥",   L"╢",   L"╨",   L"╫" } },
        {   L"dashed",          { L"╎",   L"╌",   L"╎",       L"╌",       L"╎",   L"┌",   L"┐",   L"└",   L"┘",   L"├",   L"┬",   L"┤",   L"┴",   L"┼" } },
        {   L"dotted",          { L"┊",   L"┈",   L"┊",       L"┈",       L"┊",   L"┌",   L"┐",   L"└",   L"┘",   L"├",   L"┬",   L"┤",   L"┴",   L"┼" } },
        {   L"heavy_dash",      { L"╏",   L"╍",   L"╏",       L"╍",       L"╏",   L"┏",   L"┓",   L"┗",   L"┛",   L"┣",   L"┳",   L"┫",   L"┻",   L"╋" } },
        {   L"solid",           { L"█",   L"█",   L"█",       L"█",       L"█",   L"█",   L"█",   L"█",   L"█",   L"█",   L"█",   L"█",   L"█",   L"█" } },
        {   L"ascii",           { L"|",   L"-",   L"|",       L"-",       L"|",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+" } },
        {   L"ascii_bold",      { L"|",   L"=",   L"|",       L"=",       L"|",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+",   L"+"}  }
    } };
    return styles;
}

Table::BorderTiles Table::GetBorderTiles(const std::wstring& name)
{
    // by the given name, then by the fallback name
    for (const wstring& want : { name, current_border_name })
    {
        for (const auto& s : GetBorderTilesArray())
            if (s.name == want)
                return s;
    }

    return GetBorderTilesArray()[1];    // index 1 is "default" which is all asterisks
}

int64_t Table::BorderSize(Style::eSide side) const
{
    return (int64_t)mBorders.tile[(int)side].size();
}

std::wstring Table::current_border_name(L"rounded");



Table::Table(const tWStringList& rows)
{
    for (const auto& s : rows)
        AddRow(s);
}

std::wstring Table::ToStringW()
{
    wstring sOut;
    if (!mRows.empty())
    {
        sOut += tableStyle.color;
        AutosizeColumns();

        int64_t top_index = FoldsTopBorder() ? 1 : 0;
        int64_t bottom_index = (int64_t)mRows.size() + (borderStyle ? 2 : 0) - (FoldsBottomBorder() ? 1 : 0);

        for (int64_t row_num = top_index; row_num < bottom_index; row_num++)
            sOut += DrawRow(row_num);
    }

    return sOut + SH::to_wide(ANSI_RESET);
}

wstring Table::StyleRow(const Cell& cell, const std::wstring& sUnstyledRow, int64_t col_start, int64_t col_width_available, float fBrightness)
{
    wstring sLabel = cell.s;

    wstring sBorderCol;
    if (borderStyle)
        sBorderCol = borderStyle->color;
    if (fBrightness != 1.0f)
        Style::AdjustAnsiBrightness(sBorderCol, fBrightness, 1.0f);

    int64_t col_end = col_start + col_width_available;

    if (!sLabel.empty())
    {
        int64_t label_width_available = col_width_available;
        if (cell.style)
            label_width_available -= cell.style->padding * 2;

        sLabel = AnsiSubstring(sLabel, label_width_available);
        wstring sLabelColor = Style::Border.color_w();
        if (borderStyle)
            sLabelColor = borderStyle->color;

        int64_t label_len = VisLength(sLabel);
        int64_t label_start = col_start + (col_width_available - label_len) / 2;

        if (cell.style)
        {
            if (cell.style->alignment == Style::LEFT)
                label_start = col_start + cell.style->padding;
            if (cell.style->alignment == Style::RIGHT)
                label_start = col_end - cell.style->padding - label_len;
            sLabelColor = cell.style->color;
        }
        if (fBrightness != 1.0f)
            Style::AdjustAnsiBrightness(sLabelColor, fBrightness, 1.0f);

        int64_t label_end = label_start + label_len;

        wstring sBeforeLabel = sUnstyledRow.substr((size_t)col_start, (size_t)(label_start - col_start));
        wstring sAfterLabel = sUnstyledRow.substr((size_t)label_end, (size_t)(col_end - label_end));

        // The border color is a foreground, so on its own it would let a background set by sLabelColor
        // bleed through sAfterLabel and the right border. Re-establishing the table style first puts the
        // background back.
        return sBorderCol + sBeforeLabel + sLabelColor + sLabel + tableStyle.color + sBorderCol + sAfterLabel;
    }

    return sBorderCol + sUnstyledRow.substr((size_t)col_start, (size_t)(col_end - col_start));
}

bool Table::IsSeparatorRow(int64_t row_index) const
{
    if (row_index < 0 || row_index >= (int64_t)mRows.size() || mRows[(size_t)row_index].empty())
        return false;

    for (const auto& cell : mRows[(size_t)row_index])
    {
        if (!cell.Separator())
            return false;
    }

    return true;
}

bool Table::FoldsTopBorder() const
{
    return borderStyle && tableTitle.empty() && IsSeparatorRow(0);
}

bool Table::FoldsBottomBorder() const
{
    // a lone separator row is already the top edge
    return borderStyle && tableSignature.s.empty() && mRows.size() > 1 && IsSeparatorRow((int64_t)mRows.size() - 1);
}

wstring Table::DrawSeparatorRow(int64_t row_num)
{
    wstring sUnstyledRow;

    wstring sBorderCol;
    if (borderStyle)
        sBorderCol = borderStyle->color;

    const wstring& l = mBorders.tile[Style::LEFT];
    const wstring& t = mBorders.tile[Style::TOP];
    const wstring& r = mBorders.tile[Style::RIGHT];
    const wstring& b = mBorders.tile[Style::BOTTOM];
    const wstring& c = mBorders.tile[Style::CENTER];

    // corners
    const wstring& tl = mBorders.tile[Style::TL];
    const wstring& tr = mBorders.tile[Style::TR];
    const wstring& bl = mBorders.tile[Style::BL];
    const wstring& br = mBorders.tile[Style::BR];

    // cross
    const wstring& xl = mBorders.tile[Style::XL];
    const wstring& xt = mBorders.tile[Style::XT];
    const wstring& xr = mBorders.tile[Style::XR];
    const wstring& xb = mBorders.tile[Style::XB];
    const wstring& xc = mBorders.tile[Style::XC];

    int64_t startIndex = 0;
    int64_t endIndex = renderWidth;
    int64_t sepLength = (int64_t)c.length();

    int64_t row_index = row_num - (borderStyle ? 1 : 0);
    int64_t bottom_index = (int64_t)mRows.size();

    if (borderStyle)
    {
        auto isGap = [&](int64_t index)
        {
            return index >= 0 && index < bottom_index && !mRows[(size_t)index].empty() && mRows[(size_t)index][0].Gap();
        };

        // Where the column lines of the row at 'index' meet this rule, so a cross glyph can be
        // drawn there. A separator row, or no row at all, has none.
        auto columnLines = [&](int64_t index)
        {
            std::vector<bool> lines((size_t)renderWidth);
            if (index < 0 || index >= bottom_index)
                return lines;

            const tCellArray& row = mRows[(size_t)index];
            if (row.empty() || row[0].Separator())
                return lines;

            const std::vector<int64_t>& widths = colCountToColWidths[(int64_t)row.size()];
            int64_t tally = 0;
            for (size_t i = 0; i + 1 < widths.size(); i++)
            {
                tally += widths[i] + sepLength;
                if (tally < renderWidth)
                    lines[(size_t)tally] = true;
            }
            return lines;
        };

        // top of the frame, or the first rule below a gap
        bool bTop = row_num == 0 || (row_index == 0 && FoldsTopBorder()) || (row_index > 0 && row_index < bottom_index && isGap(row_index - 1));

        // bottom of the frame, or the last rule above a gap
        bool bBottom = row_index == bottom_index || (row_index == bottom_index - 1 && FoldsBottomBorder()) || (row_index < bottom_index - 1 && isGap(row_index + 1));

        std::vector<bool> aboveSeparators = columnLines(row_index - 1);
        std::vector<bool> belowSeparators = columnLines(row_index + 1);

        startIndex = (int64_t)xl.length();
        endIndex = renderWidth - (int64_t)xr.length();

        if (bTop)
        {
            sUnstyledRow += tl;
            for (int64_t x = startIndex; x < endIndex; x++)
                sUnstyledRow += (!bBottom && belowSeparators[(size_t)x]) ? xt : t;
            sUnstyledRow += tr;
        }
        else if (bBottom)
        {
            sUnstyledRow += bl;
            for (int64_t x = startIndex; x < endIndex; x++)
                sUnstyledRow += aboveSeparators[(size_t)x] ? xb : b;
            sUnstyledRow += br;
        }
        else
        {
            // A row that starts with separator cells and ends with text cells draws its rule only
            // across the separator cells. Where they end, the rule turns into the column line.
            int64_t ruleEnd = endIndex;
            const tCellArray& row = mRows[(size_t)row_index];
            size_t nRuleCells = 0;
            while (nRuleCells < row.size() && row[nRuleCells].Separator())
                nRuleCells++;

            if (nRuleCells < row.size())
            {
                const std::vector<int64_t>& widths = colCountToColWidths[(int64_t)row.size()];
                ruleEnd = 0;
                for (size_t i = 0; i < nRuleCells; i++)
                    ruleEnd += widths[i] + sepLength;
            }

            sUnstyledRow += xl;
            for (int64_t x = startIndex; x < endIndex; x++)
            {
                bool bAboveSep = aboveSeparators[(size_t)x];
                bool bBelowSep = belowSeparators[(size_t)x];

                if (x > ruleEnd)
                    sUnstyledRow += L" ";
                else if (x == ruleEnd)  // the rule stops short here
                {
                    if (bAboveSep && bBelowSep)
                        sUnstyledRow += xr;
                    else if (bBelowSep)
                        sUnstyledRow += tr;
                    else if (bAboveSep)
                        sUnstyledRow += br;
                    else
                        sUnstyledRow += t;
                }
                else if (bAboveSep && bBelowSep)
                    sUnstyledRow += xc;
                else if (bBelowSep)
                    sUnstyledRow += xt;
                else if (bAboveSep)
                    sUnstyledRow += xb;
                else
                    sUnstyledRow += t;
            }
            sUnstyledRow += (ruleEnd < endIndex) ? r : xr;
        }
    }

    if (sUnstyledRow.empty() || !borderStyle)
    {
        sUnstyledRow = wstring((size_t)(endIndex - startIndex), L' ');
    }

    wstring sStyledRow(sBorderCol);
    if (borderStyle)
        sStyledRow += sUnstyledRow.substr(0, l.length());   // left border

    int64_t col_start = borderStyle ? (int64_t)l.length() : 0;

    if (row_num == 0 && borderStyle)
    {
        if (!tableTitle.empty())
        {
            wstring sTitle(tableTitle);
            int64_t widestVisible = (int64_t)sUnstyledRow.length() - 2;
            int64_t label_len = VisLength(sTitle);
            if (label_len >= widestVisible)
            {
                sTitle = AnsiSubstring(tableTitle, widestVisible);
                label_len = VisLength(sTitle);
            }

            int64_t label_start = ((int64_t)sUnstyledRow.length() - label_len) / 2;
            int64_t label_end = label_start + label_len;
            sStyledRow += sUnstyledRow.substr((size_t)col_start, (size_t)(label_start - col_start)) + sTitle + sBorderCol + sUnstyledRow.substr((size_t)label_end, (size_t)(sUnstyledRow.length() - label_end - r.length()));
        }
        else
        {
            sStyledRow += sUnstyledRow.substr((size_t)col_start, (size_t)(sUnstyledRow.length() - r.length() - col_start));
        }
    }
    else if (row_index >= 0 && row_index < (int64_t)mRows.size())
    {
        const tCellArray& row = mRows[(size_t)row_index];
        const std::vector<int64_t>& widths = colCountToColWidths[(int64_t)row.size()];

        float fBrightness = GetRowBrightness(row_index);
        wstring sRuleCol(sBorderCol);
        if (fBrightness != 1.0f)
            Style::AdjustAnsiBrightness(sRuleCol, fBrightness, 1.0f);

        for (size_t col = 0; col < row.size(); col++)
        {
            const auto& cell = row[col];

#ifdef _DEBUG
            if (cell.style && !cell.s.empty())
            {
                ASSERT(cell.style->wrapping == Style::NO_WRAP);
            }
#endif

            int64_t col_end = col_start + widths[col];
            sStyledRow += StyleRow(cell, sUnstyledRow, col_start, widths[col], fBrightness);

            if (col + 1 < row.size())
                sStyledRow += sRuleCol + sUnstyledRow.substr((size_t)col_end, c.length());

            col_start += widths[col] + sepLength;
        }

        // the rule's color was left on the line, so the frame's edge takes its own back
        if (fBrightness != 1.0f)
            sStyledRow += sBorderCol;
    }
    else
    {
        // bottom of table
        int64_t col_width_available = (int64_t)sUnstyledRow.length();
        if (borderStyle)
            col_width_available -= (int64_t)(l.length() + r.length());

        sStyledRow += StyleRow(tableSignature, sUnstyledRow, col_start, col_width_available);
    }

    if (borderStyle)
        sStyledRow += sUnstyledRow.substr(sUnstyledRow.length() - r.length());   // right border

#ifdef _DEBUG
    wstring sTest = StripAnsiSequencesW(sStyledRow);
    ASSERT(sTest.length() == sUnstyledRow.length());
#endif

    return sStyledRow + tableStyle.color + L"\n";
}

wstring Table::DrawRow(int64_t row_num)
{
    AutosizeColumns();

    // with a border, row 0 and the row after the last are the frame's top and bottom edges
    int64_t bottom_num = (int64_t)mRows.size() + (borderStyle ? 1 : 0);
    if (borderStyle && (row_num == 0 || row_num == bottom_num))
        return DrawSeparatorRow(row_num);

    int64_t row_index = row_num - (borderStyle ? 1 : 0);
    if (row_index < 0 || row_index >= (int64_t)mRows.size())
    {
        ASSERT(false);
        return L"";
    }

    const tCellArray& row = mRows[(size_t)row_index];
    if (!row.empty() && row[0].Gap())
        return L"\n";

    if (!row.empty() && row[0].Separator())
        return DrawSeparatorRow(row_num);

    wstring sBorderStyle;
    if (borderStyle)
        sBorderStyle = borderStyle->color;

    bool bDimmed = tableStyle.zebraRows && (row_index % 2) == 1;
    float fBrightness = GetRowBrightness(row_index);
    float fBGBrightness = bDimmed ? 0.6f : 1.0f;
    bool bAdjust = bDimmed || fBrightness != 1.0f;

    wstring separator = sBorderStyle + mBorders.tile[Style::CENTER];
    int64_t separatorWidth = VisLength(separator);
    if (bAdjust)
        Style::AdjustAnsiBrightness(separator, fBrightness, fBGBrightness);

    int64_t cols = (int64_t)row.size();
    const std::vector<int64_t>& widths = colCountToColWidths[cols];

    std::vector< tWStringArray > cellLines;
    std::vector< Style > cellStyles;
    int64_t linecount = 1;    // even a row with no cells, or no text in any of them, draws one line
    for (int64_t col = 0; col < cols; col++)
    {
        Style cellStyle = ResolveStyle(col, row_index);
        tWStringArray lines = row[(size_t)col].ComputeLines(widths[(size_t)col] - cellStyle.padding * 2, cellStyle);
        linecount = std::max<int64_t>((int64_t)lines.size(), linecount);
        cellLines.push_back(std::move(lines));

        if (bAdjust && cellStyle.color != SH::to_wide(ANSI_CUSTOM_STYLE))
            cellStyle.AdjustAnsiBrightness(fBrightness, fBGBrightness);

        cellStyles.push_back(cellStyle);
    }

    int64_t nEndDraw = renderWidth - BorderSize(Style::RIGHT);

    wstring sOut;
    for (int64_t line_num = 0; line_num < linecount; line_num++)
    {
        int64_t cursor = 0;

        if (borderStyle)
        {
            sOut += sBorderStyle + mBorders.tile[Style::LEFT];
            cursor += BorderSize(Style::LEFT);
        }

        for (int64_t col = 0; col < cols; col++)
        {
            const Style& cellStyle = cellStyles[(size_t)col];
            wstring sColor = EmittedColor(cellStyle);
            int64_t width = widths[(size_t)col];

            if (line_num < (int64_t)cellLines[(size_t)col].size()) // if this cell has text on this line
            {
                wstring styled = StyledOut(cellLines[(size_t)col][(size_t)line_num], width, cellStyle);
                sOut += sColor + styled + tableStyle.color;
                cursor += VisLength(styled);
            }
            else
            {
                sOut += PAD(width, cellStyle.padchar);
                cursor += width;
            }

            if (col < cols - 1)
            {
                sOut += separator;
                cursor += separatorWidth;
            }
            else if (cursor < nEndDraw)
            {
                sOut += sColor + PAD(nEndDraw - cursor, cellStyle.padchar) + tableStyle.color;
            }
        }

        if (borderStyle)
            sOut += sBorderStyle + mBorders.tile[Style::RIGHT];
        sOut += tableStyle.color + L"\n";
    }

    return sOut;
}

void Table::SetBorderStyle(const std::wstring& _name, tOptionalStyle pStyle)
{
    borderStyle = pStyle.value_or(Style());
    mBorders = GetBorderTiles(_name);

    bLayoutNeedsUpdating = true;
    renderWidth = 0;
}

void Table::SetColStyles(tOptionalStyleArray styles)
{
    int64_t col_count = (int64_t)styles.size();
    colCountToColStyles[col_count] = std::move(styles);
    bLayoutNeedsUpdating = true;
}

tOptionalStyle Table::GetColStyle(int64_t col_count, int64_t col_num) const
{
    auto it = colCountToColStyles.find(col_count);
    if (it == colCountToColStyles.end() || col_num < 0 || col_num >= (int64_t)it->second.size())
        return nullopt;

    return it->second[(size_t)col_num];
}


void Table::SetColStyle(int64_t col_count, int64_t col_num, const Style& style)
{
    if (col_num < 0 || col_num >= col_count)
    {
        ASSERT(false);
        return;
    }

    // lazy alloc
    auto& styles = colCountToColStyles[col_count];
    if (styles.empty())
        styles.resize((size_t)col_count);

    styles[(size_t)col_num] = style;
    bLayoutNeedsUpdating = true;
}

void Table::SetRowStyle(int64_t row, const Style& style)
{
    rowStyles[row] = style;
    bLayoutNeedsUpdating = true;
}

void Table::SetRowBrightness(int64_t row, float fNormalized)
{
    rowBrightness[row] = fNormalized;
}

float Table::GetRowBrightness(int64_t row) const
{
    auto it = rowBrightness.find(row);
    return it != rowBrightness.end() ? it->second : 1.0f;
}

Style Table::ResolveColor(const Style& s) const
{
    // if the provided style has alpha 0 for FG or BG, use the default tableStyle
    Style resolved(s);
    ZAttrib tableCol(tableStyle.color);

    ZAttrib color(resolved.color);
    if (color.a == 0)
        color.SetFG(tableCol.FG());

    if (color.ba == 0)
        color.SetBG(tableCol.BG());

    resolved.color = color.ToAnsiW();
    return resolved;
}

const Style& Table::EffectiveStyle(int64_t col, int64_t row) const
{
    if (row < 0 || row >= (int64_t)mRows.size() || col < 0 || col >= (int64_t)mRows[(size_t)row].size())
        return tableStyle;

    const Cell& cell = mRows[(size_t)row][(size_t)col];
    if (cell.style)
        return *cell.style;

    auto rowIt = rowStyles.find(row);
    if (rowIt != rowStyles.end() && rowIt->second)
        return *rowIt->second;

    auto colIt = colCountToColStyles.find((int64_t)mRows[(size_t)row].size());
    if (colIt != colCountToColStyles.end() && col < (int64_t)colIt->second.size() && colIt->second[(size_t)col])
        return *colIt->second[(size_t)col];

    return tableStyle;
}

Style Table::ResolveStyle(int64_t col, int64_t row) const
{
    const Style& st = EffectiveStyle(col, row);

    // tableStyle is what ResolveColor fills from, so it is already resolved
    if (&st == &tableStyle)
        return tableStyle;

    return ResolveColor(st);
}

void Table::Clear()
{
    mRows.clear();

    bLayoutNeedsUpdating = true;
    renderWidth = 0;
}

void Table::PushRow(tCellArray&& row)
{
    // A separator cell added through AddRow (the leading cells of a short rule) gets the same
    // unwrappable table style AddSeparator gives its own. Text cells are left unstyled, so row
    // and column styles still reach them when the table is drawn.
    for (auto& c : row)
    {
        if (c.Separator() && !c.style)
        {
            c.style = tableStyle;
            c.style->wrapping = Style::NO_WRAP;
        }
    }

    mRows.push_back(std::move(row));
    bLayoutNeedsUpdating = true;
    renderWidth = 0;
}

void Table::AddRow(std::initializer_list<Cell> cells)
{
    PushRow(tCellArray(cells));
}

void Table::AddRow(tCellArray row)
{
    PushRow(std::move(row));
}


void Table::AddRow(const Style& style, std::initializer_list<Cell> cells)
{
    tCellArray a(cells);
    for (auto& c : a)
        if (!c.style)
            c.style = style;

    PushRow(std::move(a));
}

void Table::AddSeparator()
{
    AddSeparator(tableStyle, tCellArray{ Cell() });
}

void Table::AddSeparator(std::initializer_list<Cell> cells)
{
    AddSeparator(tableStyle, tCellArray(cells));
}

void Table::AddSeparator(tCellArray row)
{
    AddSeparator(tableStyle, std::move(row));
}

void Table::AddSeparator(const Style& style, std::initializer_list<Cell> cells)
{
    AddSeparator(style, tCellArray(cells));
}

void Table::AddSeparator(const Style& style, tCellArray row)
{
    for (auto& c : row)
    {
        c.type = Cell::Type::SEPARATOR;
        if (!c.style)
        {
            // A label inlaid in a rule can't wrap, so the row style supplies its color and alignment only
            c.style = style;
            c.style->wrapping = Style::NO_WRAP;
        }
        ASSERT(c.style->wrapping == Style::NO_WRAP);
    }

    PushRow(std::move(row));
}

void Table::AddGap()
{
    PushRow({ Cell(L"", std::nullopt, Cell::Type::GAP) });
}

void Table::AddMultilineRowW(const wstring& sMultiLine)
{
    wstringstream ss;
    ss << sMultiLine;
    wstring s;
    while (getline(ss, s, L'\n'))
        AddRow(s);
}


Cell Table::GetCell(int64_t col, int64_t row) const
{
    if (row < 0 || row >= (int64_t)mRows.size() || col < 0 || col >= (int64_t)mRows[(size_t)row].size())
        return {};

    Cell cell = mRows[(size_t)row][(size_t)col];
    if (!cell.style)
        cell.style = ResolveStyle(col, row);

    return cell;
}

bool Table::FindCellContainingTextW(const std::wstring& sSearchText, int64_t starting_row, int64_t& out_col, int64_t& out_row) const
{
    for (int64_t row = std::max<int64_t>(starting_row, 0); row < (int64_t)mRows.size(); row++)
    {
        const tCellArray& cells = mRows[(size_t)row];
        for (int64_t col = 0; col < (int64_t)cells.size(); col++)
        {
            if (SH::Contains(cells[(size_t)col].s, sSearchText, false))
            {
                out_col = col;
                out_row = row;
                return true;
            }
        }
    }

    return false;
}


int64_t Table::GetRowCount() const
{
    return (int64_t)mRows.size();
}

int64_t Cell::MinWidth(const Style& st) const
{
    if (st.wrapping == Style::NO_WRAP)
        return VisLength(s) + st.padding * 2;

    int64_t minw = kMinCellWidth;   // CHAR_WRAP can break anywhere

    if (st.wrapping == Style::WORD_WRAP)
    {
        wstring unstyled = StripAnsiSequencesW(s);
        int64_t start = 0;
        int64_t end = 0;
        do
        {
            start = nextNonWhitespace(unstyled, start);

            // nextNonWhitespace is npos once only whitespace is left. Passing that to substr() below throws
            // std::out_of_range.
            if ((size_t)start == wstring::npos)
                break;

            end = nextWhitespace(unstyled, start);
            if ((size_t)end == wstring::npos)
                end = (int64_t)unstyled.length();
            minw = std::max<int64_t>(minw, VisLength(unstyled.substr((size_t)start, (size_t)(end - start))));
            start = end + 1;
        } while (end < (int64_t)unstyled.length());
    }

    return minw + st.padding * 2;
}

Cell::Cell(const std::wstring& _s, tOptionalStyle _style, Type _type) : type(_type), style(_style)
{
    if (type == Type::GAP)
        return;     // a gap draws nothing, so keeps no text

    std::wstring ansi;
    std::wstring rest;
    if (type == Type::TEXT && Style::ExtractStyle(_s, ansi, rest))
    {
        s = rest;
        if (!style)
            style = Style();

        style->color = ansi;
    }
    else
    {
        s = _s;
    }
}

tWStringArray Cell::ComputeLines(int64_t width, const Style& st) const
{
    if (s.empty() || st.wrapping == Style::NO_WRAP)
        return tWStringArray{ s };

    auto segs = Segmentize(s);
    tWStringArray rows;
    bool anyAnsi = std::any_of(segs.begin(), segs.end(), [](const Segment& sg) { return sg.isAnsi; });

    // a "\r\n" pair is a single line break, taken at its '\n'
    auto isCRLF = [&](size_t idx)
    {
        return segs[idx].text[0] == L'\r' && idx + 1 < segs.size() && !segs[idx + 1].isAnsi && segs[idx + 1].text[0] == L'\n';
    };

    if (st.wrapping == Style::CHAR_WRAP)
    {
        std::wstring sLine;
        int64_t visLen = 0;
        // Track any ANSI sequences that appear before the next printable char
        // so we can re-emit them at the start of a continuation line.
        std::wstring pendingAnsi;

        for (size_t idx = 0; idx < segs.size(); idx++)
        {
            const auto& seg = segs[idx];
            if (seg.isAnsi)
            {
                sLine += seg.text;
                pendingAnsi += seg.text; // carry forward across line breaks
                continue;
            }

            if (isCRLF(idx))
                continue;

            // Newline handling
            wchar_t ch = seg.text[0];
            if (ch == L'\n' || ch == L'\r')
            {
                rows.push_back(CloseLine(sLine, anyAnsi));
                sLine = pendingAnsi; // restart with active color
                visLen = 0;
                continue;
            }

            sLine += seg.text;
            visLen++;

            if (visLen == width)
            {
                rows.push_back(CloseLine(sLine, anyAnsi));
                sLine = pendingAnsi;
                visLen = 0;
            }
        }
        if (visLen > 0) // don't emit if only ANSI pending
            rows.push_back(CloseLine(sLine, anyAnsi));
    }
    else
    {
        ASSERT(st.wrapping == Style::WORD_WRAP);

        // Words as (raw_string, visible_length) pairs, split on whitespace segments

        struct Word
        {
            std::wstring raw;   // includes embedded ANSI
            int64_t visLen = 0;
            bool lineBreak = false; // an explicit newline rather than a word
            std::wstring lead;  // the whitespace before it, kept when the word stays on the same line
        };

        std::vector<Word> words;
        Word cur;
        std::wstring pendingLead;

        auto flushWord = [&]()
        {
            if (!cur.raw.empty())
            {
                cur.lead = std::move(pendingLead);
                pendingLead.clear();
                words.push_back(std::move(cur));
                cur = Word();
            }
        };

        for (size_t idx = 0; idx < segs.size(); idx++)
        {
            const auto& seg = segs[idx];
            if (seg.isAnsi)
            {
                cur.raw += seg.text;
                continue;
            }

            if (isCRLF(idx))
                continue;

            wchar_t ch = seg.text[0];
            if (ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r')
            {
                flushWord();
                if (ch == L'\n' || ch == L'\r')
                {
                    words.push_back({ L"", 0, true, L"" });
                    pendingLead.clear();    // trailing whitespace on a line goes nowhere
                }
                else
                {
                    pendingLead += L' ';    // a tab is drawn as one space
                }
            }
            else
            {
                cur.raw += seg.text;
                cur.visLen++;
            }
        }
        flushWord();

        std::wstring line;
        std::wstring activeAnsi; // last color seen, for continuation lines
        int64_t lineVis = 0;
        bool bLineStart = true;     // at the start of the text or just after an explicit newline, where indentation is kept

        auto pushLine = [&]()
        {
            rows.push_back(CloseLine(line, anyAnsi));
            line = activeAnsi; // re-open color on next line
            lineVis = 0;
        };

        for (auto& w : words)
        {
            if (w.lineBreak)
            {
                pushLine();
                bLineStart = true;
                continue;
            }

            // Whitespace runs between words are kept as written, and indentation at the start of a
            // line too, unless keeping it would leave no room for the word. Where a line wraps, the
            // whitespace at the break is dropped.
            int64_t leadVis = (int64_t)w.lead.length();
            if (bLineStart && lineVis == 0 && leadVis + w.visLen > width)
                leadVis = 0;
            bool bKeepIndent = bLineStart && lineVis == 0 && leadVis > 0;
            bLineStart = false;

            // Track the active color: the last escape seen in the word
            std::vector<Segment> wordSegs = Segmentize(w.raw);
            for (const auto& sg : wordSegs)
            {
                if (sg.isAnsi)
                    activeAnsi = sg.text;
            }

            // Hard-wrap a word that exceeds width on its own
            if (w.visLen > width)
            {
                if (lineVis > 0)
                    pushLine();

                std::wstring chunk = line; // may have activeAnsi prefix
                int64_t chunkVis = 0;
                for (const auto& sg : wordSegs)
                {
                    chunk += sg.text;
                    if (sg.isAnsi)
                    {
                        activeAnsi = sg.text;
                        continue;
                    }

                    chunkVis++;
                    if (chunkVis == width)
                    {
                        rows.push_back(CloseLine(chunk, anyAnsi));
                        chunk = activeAnsi;
                        chunkVis = 0;
                    }
                }
                line = chunk;
                lineVis = chunkVis;
                continue;
            }

            if (lineVis > 0 && lineVis + leadVis + w.visLen > width)
                pushLine();

            if (lineVis > 0 || bKeepIndent)
            {
                line += w.lead.substr(0, (size_t)leadVis);
                lineVis += leadVis;
            }

            line += w.raw;
            lineVis += w.visLen;
        }
        if (lineVis > 0)
            rows.push_back(CloseLine(line, anyAnsi));
    }

    // A cell always occupies at least one line. Text that yields none, such as WORD_WRAP over nothing but
    // whitespace, would otherwise return an empty array, and a row of such cells would draw nothing at all:
    // no padding, no borders, no newline.
    if (rows.empty())
        rows.push_back(std::wstring());

    return rows;
}


wstring Table::StyledOut(const wstring& s, int64_t width, const Style& style)
{
    if (s.empty())
        return PAD(width, L' ');

    int64_t padding = style.padding;
    wchar_t padchar = style.padchar;

    // if no room to pad, disable
    if (VisLength(s) >= width)
        padding = 0;

    if (width < padding * 2)    // if not enough space to draw anything
        return PAD(width, padchar);

    wstring sStyled = PAD(padding, padchar) + AnsiSubstring(s, width - padding * 2) + PAD(padding, padchar);
    int64_t slack = std::max<int64_t>(0, width - VisLength(sStyled));

    if (style.alignment == Style::CENTER)
    {
        int64_t left_pad = slack / 2;
        return PAD(left_pad, padchar) + sStyled + PAD(slack - left_pad, padchar);
    }
    else if (style.alignment == Style::RIGHT)
    {
        return PAD(slack, padchar) + sStyled;
    }

    return sStyled + PAD(slack, padchar);
}



int64_t Table::TotalWidth(const tColCountToColWidth& widths) const
{
    int64_t sepLen = BorderSize(Style::CENTER);

    int64_t widest = 0;
    for (const auto& [cols, colWidths] : widths)
    {
        int64_t rowWidth = sepLen * (cols - 1); // separators for all but the last column
        for (int64_t w : colWidths)
            rowWidth += w;
        widest = std::max<int64_t>(widest, rowWidth);
    }

    return widest;
}

int64_t Table::GetTableMinWidth() const
{
    int64_t minWidth = std::max<int64_t>(TotalWidth(GetMinColWidths()), VisLength(tableTitle));
    return minWidth + BorderSize(Style::LEFT) + BorderSize(Style::RIGHT);
}

int64_t Table::GetTableFullWidth() const
{
    return TotalWidth(GetFullColWidths()) + BorderSize(Style::LEFT) + BorderSize(Style::RIGHT);
}

Table::tColCountToColWidth Table::GetFullColWidths() const
{
    tColCountToColWidth widths;

    for (int64_t row = 0; row < (int64_t)mRows.size(); row++)
    {
        const tCellArray& cells = mRows[(size_t)row];
        int64_t cols = (int64_t)cells.size();
        if (cols == 0)
            continue;

        auto& colWidths = widths[cols];
        colWidths.resize((size_t)cols);

        for (int64_t col = 0; col < cols; col++)
        {
            int64_t widest;
            int64_t line_count;
            VisMetrics(cells[(size_t)col].s, widest, line_count);
            widest += EffectiveStyle(col, row).padding * 2;
            colWidths[(size_t)col] = std::max<int64_t>(colWidths[(size_t)col], widest);
        }
    }

    return widths;
}


Table::tColCountToColWidth Table::GetMinColWidths() const
{
    tColCountToColWidth widths;
    bool bEvenSpaced = tableStyle.spacing == Style::EVEN_SPACED;

    for (int64_t row = 0; row < (int64_t)mRows.size(); row++)
    {
        const tCellArray& cells = mRows[(size_t)row];
        int64_t cols = (int64_t)cells.size();
        if (cols == 0)
            continue;

        auto& colWidths = widths[cols];
        colWidths.resize((size_t)cols);

        // evenly spaced columns are all as wide as the widest
        int64_t widest_col = 0;
        if (bEvenSpaced)
        {
            for (int64_t col = 0; col < cols; col++)
                widest_col = std::max<int64_t>(widest_col, cells[(size_t)col].MinWidth(EffectiveStyle(col, row)));
        }

        for (int64_t col = 0; col < cols; col++)
        {
            int64_t w = bEvenSpaced ? widest_col : cells[(size_t)col].MinWidth(EffectiveStyle(col, row));
            colWidths[(size_t)col] = std::max<int64_t>(colWidths[(size_t)col], w);
        }
    }

    return widths;
}

void Table::SetRenderWidth(int64_t w)
{
    if (w != renderWidth)
        bLayoutNeedsUpdating = true;

    renderWidth = std::max<int64_t>(w, GetTableMinWidth());
}

void Table::SetMaxRenderWidth(int64_t w)
{
    if (w != maxRenderWidth)
        bLayoutNeedsUpdating = true;

    maxRenderWidth = std::max<int64_t>(w, 0);
}

void Table::SetBalancedWrapping(float percentile, int64_t maxMeasure)
{
    wrapPercentile = std::clamp(percentile, 0.0f, 1.0f);
    wrapMeasure = std::max<int64_t>(maxMeasure, 0);
    bLayoutNeedsUpdating = true;
}

Table::tColCountToColWidth Table::GetPreferredColWidths(const tColCountToColWidth& full, const tColCountToColWidth& mins) const
{
    tColCountToColWidth preferred = full;

    for (auto& [cols, widths] : preferred)
    {
        const std::vector<int64_t>& colMins = mins.at(cols);
        for (int64_t col = 0; col < cols; col++)
        {
            if (widths[(size_t)col] <= colMins[(size_t)col])
                continue;   // can't wrap, so keeps its full width

            // one sample per cell with something to show; blank spacer cells would drag the width down
            std::vector<int64_t> samples;
            for (int64_t row = 0; row < (int64_t)mRows.size(); row++)
            {
                const tCellArray& cells = mRows[(size_t)row];
                if ((int64_t)cells.size() != cols || cells[(size_t)col].type != Cell::Type::TEXT)
                    continue;

                const wstring& s = cells[(size_t)col].s;
                if ((size_t)nextNonWhitespace(StripAnsiSequencesW(s), 0) == wstring::npos)
                    continue;

                int64_t widest;
                int64_t line_count;
                VisMetrics(s, widest, line_count);
                samples.push_back(widest + EffectiveStyle(col, row).padding * 2);
            }

            if (samples.empty())
                continue;

            std::sort(samples.begin(), samples.end());
            size_t idx = (size_t)std::ceil(wrapPercentile * (float)samples.size());
            int64_t w = samples[std::clamp<size_t>(idx, 1, samples.size()) - 1];
            if (wrapMeasure > 0)
                w = std::min<int64_t>(w, wrapMeasure);

            widths[(size_t)col] = std::max<int64_t>(w, colMins[(size_t)col]);
        }
    }

    return preferred;
}

bool Table::AutosizeColumns()
{
    if (!bLayoutNeedsUpdating)  // if table was already layed out as needed
        return false;

    colCountToColWidths = GetFullColWidths();

    bool bBalanced = wrapPercentile > 0.0f && tableStyle.spacing == Style::UNSPECIFIED;
    tColCountToColWidth minWidths;
    tColCountToColWidth preferredWidths;
    if (bBalanced)
    {
        minWidths = GetMinColWidths();
        preferredWidths = GetPreferredColWidths(colCountToColWidths, minWidths);
    }

    if (renderWidth == 0)
    {
        int64_t minWidth = GetTableMinWidth();
        int64_t wantedWidth = bBalanced ? TotalWidth(preferredWidths) + BorderSize(Style::LEFT) + BorderSize(Style::RIGHT) : GetTableFullWidth();
        renderWidth = std::max<int64_t>(wantedWidth, minWidth);
        if (maxRenderWidth > 0)
            renderWidth = std::max<int64_t>(std::min<int64_t>(renderWidth, maxRenderWidth), minWidth);   // a ceiling, but never so low the cells can't fit
    }

    int64_t totalWidthAvailable = renderWidth - (BorderSize(Style::LEFT) + BorderSize(Style::RIGHT));

    if (totalWidthAvailable > 0)
    {
        for (auto& [cols, widths] : colCountToColWidths)
        {
            int64_t available = totalWidthAvailable - (cols - 1) * BorderSize(Style::CENTER);    // subtract space needed for separators

            if (tableStyle.spacing == Style::PROPORTIONAL)
            {
                // a column already narrower than an even share keeps its width
                int64_t avgWidth = available / cols;
                int64_t wideTotal = 0;
                for (int64_t w : widths)
                {
                    if (w < avgWidth)
                        available -= w;
                    else
                        wideTotal += w;
                }

                if (wideTotal > 0)
                {
                    // the wide columns split what is left in proportion to their full widths
                    int64_t wideAvailable = available;
                    for (auto& w : widths)
                    {
                        if (w >= avgWidth)
                        {
                            w = w * wideAvailable / wideTotal;
                            available -= w;
                        }
                    }
                }
                else
                {
                    int64_t add = available / cols;
                    for (auto& w : widths)
                        w += add;
                    available -= add * cols;
                }
            }
            else if (tableStyle.spacing == Style::EVEN_SPACED)
            {
                int64_t even = available / cols;
                for (auto& w : widths)
                    w = even;
                available -= even * cols;
            }
            else if (bBalanced && TotalWidth({ { cols, minWidths[cols] } }) < TotalWidth({ { cols, widths } }))
            {
                // Columns that can't wrap take their full width. The wrappable ones get their preferred
                // widths and share any slack in proportion to them, or when space is short give it up
                // in proportion to how far each is above its minimum.
                const std::vector<int64_t>& mins = minWidths[cols];
                const std::vector<int64_t>& prefs = preferredWidths[cols];

                int64_t sumMin = 0;
                int64_t sumPref = 0;
                int64_t lastWrap = 0;
                for (int64_t col = 0; col < cols; col++)
                {
                    if (widths[(size_t)col] > mins[(size_t)col])
                    {
                        sumMin += mins[(size_t)col];
                        sumPref += prefs[(size_t)col];
                        lastWrap = col;
                    }
                    else
                    {
                        available -= widths[(size_t)col];
                    }
                }

                int64_t wrapAvailable = available;
                for (int64_t col = 0; col < cols; col++)
                {
                    int64_t& w = widths[(size_t)col];
                    if (w <= mins[(size_t)col])
                        continue;

                    int64_t pref = prefs[(size_t)col];
                    int64_t min = mins[(size_t)col];
                    if (sumPref == 0)
                        w = 0;      // nothing but empty columns; the leftovers below go to the last
                    else if (wrapAvailable >= sumPref)
                        w = pref + (wrapAvailable - sumPref) * pref / sumPref;
                    else
                        w = min + (pref - min) * (wrapAvailable - sumMin) / (sumPref - sumMin);
                    available -= w;
                }

                widths[(size_t)lastWrap] += available;  // rounding leftovers
                available = 0;
            }
            else
            {
                for (int64_t col_num = 0; col_num < cols; col_num++)
                {
                    // a column wider than what's left squeezes in with the columns after it
                    if (widths[(size_t)col_num] > available)
                        widths[(size_t)col_num] = available / (cols - col_num);

                    available -= widths[(size_t)col_num];
                }
            }

            ASSERT(available >= 0);
            if (available > 0)
                widths.back() += available;    // rounding leftovers go to the last column
        }
    }

    bLayoutNeedsUpdating = false;

    return true;
}
