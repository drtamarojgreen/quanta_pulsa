#ifndef SCREEN_H
#define SCREEN_H

#include <cstdint>
#include <string>
#include <vector>

// Resolved text attributes of one cell. Colors are ANSI indexes: -1 = terminal
// default, 0-7 normal, 8-15 bright. Stored as values (not escape strings) so cells
// can be compared exactly and the renderer can emit the shortest change.
struct Style {
    int8_t fg = -1;
    int8_t bg = -1;
    uint8_t attrs = 0;

    static constexpr uint8_t kBold = 1, kDim = 2, kItalic = 4, kUnderline = 8, kReverse = 16;

    // Applies SGR parameters ("1;96", "0;7", "" = reset) on top of this style,
    // exactly as a terminal would.
    void apply(const std::string& params);
    // Escape sequence selecting this style from any previous one (starts with a reset).
    std::string sgr() const;

    bool operator==(const Style& o) const { return fg == o.fg && bg == o.bg && attrs == o.attrs; }
    bool operator!=(const Style& o) const { return !(*this == o); }
};

struct Cell {
    std::string glyph = " ";  // one UTF-8 code point; "" for the right half of a wide glyph
    uint8_t width = 1;        // 1, 2 (wide glyph), or 0 (right half of a wide glyph)
    Style style;

    bool operator==(const Cell& o) const { return width == o.width && glyph == o.glyph && style == o.style; }
    bool operator!=(const Cell& o) const { return !(*this == o); }
};

// A full screen of cells: what should be visible on the terminal.
// Invariant (relied on by ScreenRenderer): a cell of width 2 is always followed by a
// width-0 cell with an empty glyph and the same style, and a width-0 cell is always
// preceded by a width-2 cell. All mutation goes through put(), which maintains this.
class Frame {
public:
    Frame() = default;
    Frame(int width, int height);

    int width() const { return width_; }
    int height() const { return height_; }

    const Cell& at(int row, int col) const { return cells_[static_cast<size_t>(row) * width_ + col]; }

    // Writes text starting at (row, col) in `style`, clipped to the row. Wide glyphs
    // take two columns; a wide glyph that would not fit is replaced by a space.
    // Returns the column after the last cell written.
    int text(int row, int col, const std::string& utf8, const Style& style = {});
    void fill(int row, int col, int count, const Style& style = {});

    // Builds a frame from lines containing SGR escape sequences (the output of the
    // Line builder). Lines are clipped/padded to `width`; missing rows are blank.
    static Frame fromAnsiLines(const std::vector<std::string>& lines, int width, int height);

    // Plain text of a row (for tests and debugging).
    std::string rowText(int row) const;

    bool operator==(const Frame& o) const {
        return width_ == o.width_ && height_ == o.height_ && cells_ == o.cells_;
    }

private:
    void put(int row, int col, const std::string& glyph, int glyphWidth, const Style& style);

    int width_ = 0;
    int height_ = 0;
    std::vector<Cell> cells_;
};

// Turns a sequence of frames into minimal terminal output: only cells that changed
// since the previous frame are written, with cursor moves and style changes only
// where needed. Assumes autowrap is disabled (ESC[?7l) while it is in use.
class ScreenRenderer {
public:
    // Bytes that transform the terminal from the previous frame into `next`.
    std::string update(const Frame& next);

    // Forget what is on screen: the next update() clears and repaints everything.
    // Call after a resize, on user-requested redraw, or after foreign output.
    void invalidate() { valid_ = false; }

    bool valid() const { return valid_; }

private:
    Frame current_;
    bool valid_ = false;
    int cursorRow_ = -1, cursorCol_ = -1;  // -1 = unknown
    Style style_;
    bool styleKnown_ = false;
};

#endif // SCREEN_H
