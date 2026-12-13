#include "Screen.h"

#include <algorithm>
#include <cstdlib>

#include "TerminalText.h"

namespace {

// Spaces without reverse video or underline look the same whatever their
// foreground color or weight, so those differences are dropped to avoid redraws.
Style normalizedFor(const std::string& glyph, Style s) {
    if (glyph == " " && !(s.attrs & (Style::kReverse | Style::kUnderline))) {
        s.fg = -1;
        s.attrs &= ~(Style::kBold | Style::kDim | Style::kItalic);
    }
    return s;
}

// Above this many unchanged cells between two changes, a cursor move is cheaper
// than rewriting the unchanged cells.
constexpr int kMaxGapRewrite = 4;

} // namespace

// ------------------------------------------------------------------ Style

void Style::apply(const std::string& params) {
    if (params.empty()) { *this = Style{}; return; }
    std::vector<int> codes;
    size_t i = 0;
    while (i <= params.size()) {
        size_t j = params.find(';', i);
        if (j == std::string::npos) j = params.size();
        codes.push_back(j > i ? std::atoi(params.c_str() + i) : 0);
        i = j + 1;
    }
    for (size_t k = 0; k < codes.size(); ++k) {
        int c = codes[k];
        if (c == 0) *this = Style{};
        else if (c == 1) attrs |= kBold;
        else if (c == 2) attrs |= kDim;
        else if (c == 3) attrs |= kItalic;
        else if (c == 4) attrs |= kUnderline;
        else if (c == 7) attrs |= kReverse;
        else if (c == 22) attrs &= ~(kBold | kDim);
        else if (c == 23) attrs &= ~kItalic;
        else if (c == 24) attrs &= ~kUnderline;
        else if (c == 27) attrs &= ~kReverse;
        else if (c >= 30 && c <= 37) fg = static_cast<int8_t>(c - 30);
        else if (c >= 90 && c <= 97) fg = static_cast<int8_t>(c - 90 + 8);
        else if (c == 39) fg = -1;
        else if (c >= 40 && c <= 47) bg = static_cast<int8_t>(c - 40);
        else if (c >= 100 && c <= 107) bg = static_cast<int8_t>(c - 100 + 8);
        else if (c == 49) bg = -1;
        else if ((c == 38 || c == 48) && k + 1 < codes.size()) {
            k += codes[k + 1] == 5 ? 2 : codes[k + 1] == 2 ? 4 : 1;  // extended colors: not used, skipped
        }
    }
}

std::string Style::sgr() const {
    std::string s = "\x1b[0";
    if (attrs & kBold) s += ";1";
    if (attrs & kDim) s += ";2";
    if (attrs & kItalic) s += ";3";
    if (attrs & kUnderline) s += ";4";
    if (attrs & kReverse) s += ";7";
    if (fg >= 0) s += ";" + std::to_string(fg < 8 ? 30 + fg : 90 + fg - 8);
    if (bg >= 0) s += ";" + std::to_string(bg < 8 ? 40 + bg : 100 + bg - 8);
    return s + "m";
}

// ------------------------------------------------------------------ Frame

Frame::Frame(int width, int height)
    : width_(std::max(0, width)), height_(std::max(0, height)),
      cells_(static_cast<size_t>(width_) * height_) {}

void Frame::put(int row, int col, const std::string& glyph, int glyphWidth, const Style& style) {
    Cell& c = cells_[static_cast<size_t>(row) * width_ + col];
    // Overwriting half of a wide glyph destroys it: blank its other half.
    if (c.width == 2 && col + 1 < width_) cells_[static_cast<size_t>(row) * width_ + col + 1] = Cell{};
    if (c.width == 0 && col > 0) cells_[static_cast<size_t>(row) * width_ + col - 1] = Cell{};
    c.glyph = glyph;
    c.width = static_cast<uint8_t>(glyphWidth);
    c.style = normalizedFor(glyph, style);
    if (glyphWidth == 2) {
        Cell& right = cells_[static_cast<size_t>(row) * width_ + col + 1];
        if (right.width == 2 && col + 2 < width_) cells_[static_cast<size_t>(row) * width_ + col + 2] = Cell{};
        right.glyph.clear();
        right.width = 0;
        right.style = c.style;
    }
}

int Frame::text(int row, int col, const std::string& utf8, const Style& style) {
    if (row < 0 || row >= height_) return col;
    size_t i = 0;
    while (i < utf8.size() && col < width_) {
        size_t start = i;
        uint32_t cp = termtext::nextCodePoint(utf8, i);
        std::string glyph = utf8.substr(start, i - start);
        if (termtext::isControl(cp)) glyph = "?";  // never let control bytes reach the terminal
        int w = termtext::codePointWidth(cp);
        if (col < 0) { col += w; continue; }
        if (w == 2 && col + 1 >= width_) { put(row, col, " ", 1, style); ++col; break; }
        put(row, col, glyph, w, style);
        col += w;
    }
    return col;
}

void Frame::fill(int row, int col, int count, const Style& style) {
    for (int k = 0; k < count && col + k < width_; ++k)
        if (row >= 0 && row < height_ && col + k >= 0) put(row, col + k, " ", 1, style);
}

Frame Frame::fromAnsiLines(const std::vector<std::string>& lines, int width, int height) {
    Frame f(width, height);
    for (int r = 0; r < height && r < static_cast<int>(lines.size()); ++r) {
        const std::string& line = lines[r];
        Style style;
        int col = 0;
        size_t i = 0;
        while (i < line.size() && col < width) {
            if (line[i] == '\x1b' && i + 1 < line.size() && line[i + 1] == '[') {
                size_t end = i + 2;
                while (end < line.size() && (line[end] < 0x40 || line[end] > 0x7E)) ++end;
                if (end < line.size() && line[end] == 'm') style.apply(line.substr(i + 2, end - i - 2));
                i = end + 1;  // other CSI sequences are ignored
                continue;
            }
            size_t start = i;
            uint32_t cp = termtext::nextCodePoint(line, i);
            if (termtext::isControl(cp)) continue;
            int w = termtext::codePointWidth(cp);
            if (w == 2 && col + 1 >= width) { f.put(r, col++, " ", 1, style); break; }
            f.put(r, col, line.substr(start, i - start), w, style);
            col += w;
        }
    }
    return f;
}

std::string Frame::rowText(int row) const {
    std::string s;
    for (int c = 0; c < width_; ++c) s += at(row, c).glyph;
    return s;
}

// ------------------------------------------------------------------ ScreenRenderer

std::string ScreenRenderer::update(const Frame& next) {
    std::string out;
    const bool sizeChanged = current_.width() != next.width() || current_.height() != next.height();
    if (!valid_ || sizeChanged) {
        // Start from a known state: default style, cleared screen (= all blank cells).
        out += "\x1b[0m\x1b[H\x1b[2J";
        current_ = Frame(next.width(), next.height());
        style_ = Style{};
        styleKnown_ = true;
        cursorRow_ = cursorCol_ = 0;
        valid_ = true;
    }

    const int W = next.width();
    std::vector<char> dirty(static_cast<size_t>(W));
    for (int r = 0; r < next.height(); ++r) {
        // 1. Which columns differ? Frame::put() keeps every wide glyph's two halves
        //    consistent (the right half mirrors the left), so any change to a wide glyph
        //    shows up on its left half and runs never need to start on a right half.
        bool any = false;
        for (int c = 0; c < W; ++c) {
            dirty[c] = next.at(r, c) != current_.at(r, c);
            any |= dirty[c];
        }
        if (!any) continue;

        // 2. Emit runs of dirty columns, bridging short clean gaps.
        int c = 0;
        while (c < W) {
            if (!dirty[c]) { ++c; continue; }
            int end = c;  // exclusive end of the run
            while (end < W) {
                if (dirty[end]) { ++end; continue; }
                int gap = end;
                while (gap < W && !dirty[gap]) ++gap;
                if (gap < W && gap - end <= kMaxGapRewrite) end = gap;
                else break;
            }
            if (next.at(r, c).width == 0 && c > 0) --c;  // defensive: see the invariant above

            if (cursorRow_ != r || cursorCol_ != c)
                out += "\x1b[" + std::to_string(r + 1) + ";" + std::to_string(c + 1) + "H";
            int col = c;
            while (col < end) {
                const Cell& cell = next.at(r, col);
                if (cell.width == 0) { ++col; continue; }  // covered by the wide glyph before it
                if (!styleKnown_ || cell.style != style_) {
                    out += cell.style.sgr();
                    style_ = cell.style;
                    styleKnown_ = true;
                }
                out += cell.glyph;
                col += cell.width;
            }
            // With autowrap off the cursor sticks at the last column; otherwise it advances.
            cursorRow_ = r;
            cursorCol_ = col >= W ? -1 : col;
            c = end;
        }
    }
    current_ = next;
    return out;
}
