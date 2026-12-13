// Internal helpers for drawing terminal UIs: UTF-8 aware, escape-safe line building.
// Not part of the public API; shared by the chart and configuration screens.
#ifndef TERMINALTEXT_H
#define TERMINALTEXT_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace termtext {

// ------------------------------------------------------------ UTF-8 helpers

// Decodes one UTF-8 code point at s[i], advancing i. Invalid bytes yield U+FFFD.
inline uint32_t nextCodePoint(const std::string& s, size_t& i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    int len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
    if (len == 0 || i + len > s.size()) { ++i; return 0xFFFD; }
    uint32_t cp = len == 1 ? c : c & (0xFF >> (len + 1));
    for (int k = 1; k < len; ++k) {
        unsigned char cc = static_cast<unsigned char>(s[i + k]);
        if ((cc & 0xC0) != 0x80) { ++i; return 0xFFFD; }
        cp = (cp << 6) | (cc & 0x3F);
    }
    i += len;
    return cp;
}

inline void appendCodePoint(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
    }
}

inline int codePointWidth(uint32_t cp) {
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
        (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1FAFF) || (cp >= 0x20000 && cp <= 0x3FFFD))
        return 2;
    return 1;
}

// Commit metadata is untrusted: control characters (C0, DEL, C1) could inject
// terminal escape sequences, so they are replaced before anything is printed.
inline bool isControl(uint32_t cp) { return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F); }

// Builds one screen line of exactly `width` visible columns.
class Line {
public:
    Line(int width, bool color) : width_(width), color_(color) {}

    void style(const char* sgr) { if (color_) { out_ += "\x1b["; out_ += sgr; out_ += 'm'; } }
    void reset() { style("0"); }

    void text(const std::string& s) {
        size_t i = 0;
        while (i < s.size()) {
            uint32_t cp = nextCodePoint(s, i);
            if (isControl(cp)) cp = '?';
            int w = codePointWidth(cp);
            if (col_ + w > width_) break;
            appendCodePoint(out_, cp);
            col_ += w;
        }
    }

    // `g` must be a single-column glyph.
    void glyph(const char* g, int count = 1) {
        for (int k = 0; k < count && col_ < width_; ++k) { out_ += g; ++col_; }
    }

    void padTo(int column) { glyph(" ", std::min(column, width_) - col_); }
    int col() const { return col_; }
    int remaining() const { return width_ - col_; }

    std::string finish() {
        reset();
        padTo(width_);
        return out_;
    }

private:
    std::string out_;
    int col_ = 0;
    int width_;
    bool color_;
};

inline std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

// Width-aware truncation with an ellipsis; output is re-sanitized by Line::text.
inline std::string truncateText(const std::string& s, int width) {
    int total = 0;
    for (size_t i = 0; i < s.size();) total += codePointWidth(nextCodePoint(s, i));
    if (total <= width) return s;
    if (width <= 0) return "";
    int col = 0;
    size_t i = 0;
    while (i < s.size()) {
        size_t before = i;
        int w = codePointWidth(nextCodePoint(s, i));
        if (col + w > width - 1) return s.substr(0, before) + "…";
        col += w;
    }
    return s;
}

inline const char* kVerticalEighths[] = {" ", "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
inline const char* kHorizontalEighths[] = {"", "▏", "▎", "▍", "▌", "▋", "▊", "▉", "█"};

inline void horizontalBar(Line& line, double fraction, int width, const char* sgr) {
    fraction = std::clamp(fraction, 0.0, 1.0);
    int eighths = static_cast<int>(std::lround(fraction * width * 8));
    line.style(sgr);
    line.glyph("█", eighths / 8);
    int used = eighths / 8;
    if (eighths % 8 && used < width) { line.glyph(kHorizontalEighths[eighths % 8]); ++used; }
    line.reset();
    line.style("90");
    line.glyph("·", width - used);
    line.reset();
}

inline const char* scoreColor(double score) {
    return score >= 70 ? "31" : score >= 40 ? "33" : "32";
}

// Splits `s` into lines of at most `width` columns, preferring to break after '/' or
// ' ' so paths stay readable; never drops characters.
inline std::vector<std::string> wrapText(const std::string& s, int width) {
    std::vector<std::string> out;
    if (width <= 0) return out;
    std::string line;
    int col = 0;
    size_t lastBreak = std::string::npos;  // byte offset in `line` just after a '/' or ' '
    size_t i = 0;
    while (i < s.size()) {
        size_t start = i;
        int w = codePointWidth(nextCodePoint(s, i));
        if (col + w > width) {
            if (lastBreak != std::string::npos && lastBreak > 0 && lastBreak < line.size()) {
                out.push_back(line.substr(0, lastBreak));
                line = line.substr(lastBreak);
            } else {
                out.push_back(line);
                line.clear();
            }
            col = 0;
            for (size_t k = 0; k < line.size();) col += codePointWidth(nextCodePoint(line, k));
            lastBreak = std::string::npos;
        }
        line += s.substr(start, i - start);
        col += w;
        if (s[start] == '/' || s[start] == ' ') lastBreak = line.size();
    }
    if (!line.empty()) out.push_back(line);
    return out;
}

} // namespace termtext

#endif // TERMINALTEXT_H
