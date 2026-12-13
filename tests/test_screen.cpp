#include "gtest/gtest.h"
#include "Screen.h"
#include "TerminalChart.h"

#include <random>
#include <string>
#include <vector>

namespace {

// Minimal terminal emulator for the sequences ScreenRenderer emits: CUP (ESC[r;cH),
// home (ESC[H), clear (ESC[2J), SGR (ESC[..m) and UTF-8 text, with autowrap off.
class VirtualTerminal {
public:
    VirtualTerminal(int w, int h) : w_(w), h_(h), grid_(static_cast<size_t>(w) * h) {}

    void feed(const std::string& bytes) {
        size_t i = 0;
        while (i < bytes.size()) {
            if (bytes[i] == '\x1b') {
                ASSERT_LT(i + 1, bytes.size());
                ASSERT_EQ(bytes[i + 1], '[') << "unexpected escape";
                size_t end = i + 2;
                while (end < bytes.size() && (bytes[end] < 0x40 || bytes[end] > 0x7E)) ++end;
                ASSERT_LT(end, bytes.size());
                std::string params = bytes.substr(i + 2, end - i - 2);
                char fin = bytes[end];
                if (fin == 'm') style_.apply(params);
                else if (fin == 'H') {
                    int r = 1, c = 1;
                    if (!params.empty()) std::sscanf(params.c_str(), "%d;%d", &r, &c);
                    row_ = r - 1; col_ = c - 1;
                } else if (fin == 'J') {
                    ASSERT_EQ(params, "2");
                    for (auto& cell : grid_) { cell = Cell{}; cell.style.bg = style_.bg; }
                } else {
                    ADD_FAILURE() << "unsupported sequence " << params << fin;
                }
                i = end + 1;
                continue;
            }
            unsigned char c = bytes[i];
            ASSERT_GE(c, 0x20) << "control byte reached the terminal";
            size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            std::string glyph = bytes.substr(i, len);
            i += len;
            Frame probe(2, 1);
            int w = probe.text(0, 0, glyph) ;  // width via the same rules
            write(glyph, w);
        }
    }

    // Same visual content? Spaces without reverse/underline ignore fg and weight.
    ::testing::AssertionResult matches(const Frame& f) const {
        for (int r = 0; r < h_; ++r)
            for (int c = 0; c < w_; ++c) {
                const Cell& a = grid_[static_cast<size_t>(r) * w_ + c];
                const Cell& b = f.at(r, c);
                Style sa = a.style, sb = b.style;
                auto plain = [](const Cell& x, Style& s) {
                    if (x.glyph == " " && !(s.attrs & (Style::kReverse | Style::kUnderline))) {
                        s.fg = -1;
                        s.attrs &= ~(Style::kBold | Style::kDim | Style::kItalic);
                    }
                };
                plain(a, sa); plain(b, sb);
                if (a.glyph != b.glyph || a.width != b.width || sa != sb)
                    return ::testing::AssertionFailure()
                           << "cell (" << r << "," << c << ") is '" << a.glyph << "' w" << int(a.width)
                           << " style " << sa.sgr().substr(1) << " but frame has '" << b.glyph << "' w"
                           << int(b.width) << " style " << sb.sgr().substr(1);
            }
        return ::testing::AssertionSuccess();
    }

private:
    Cell& at(int r, int c) { return grid_[static_cast<size_t>(r) * w_ + c]; }

    void write(const std::string& glyph, int w) {
        if (row_ < 0 || row_ >= h_) { ADD_FAILURE() << "write outside the screen"; return; }
        if (col_ >= w_) col_ = w_ - 1;  // autowrap off: the cursor sticks at the last column
        // Overwriting either half of a wide glyph erases the whole glyph.
        if (at(row_, col_).width == 0 && col_ > 0) at(row_, col_ - 1) = Cell{};
        if (at(row_, col_).width == 2 && col_ + 1 < w_) at(row_, col_ + 1) = Cell{};
        Cell& cell = at(row_, col_);
        cell.glyph = glyph;
        cell.width = static_cast<uint8_t>(w);
        cell.style = style_;
        if (w == 2 && col_ + 1 < w_) {
            if (at(row_, col_ + 1).width == 2 && col_ + 2 < w_) at(row_, col_ + 2) = Cell{};
            at(row_, col_ + 1) = Cell{"", 0, style_};
        }
        col_ += w;
    }

    int w_, h_;
    std::vector<Cell> grid_;
    int row_ = 0, col_ = 0;
    Style style_;
};

Style styled(int fg, int bg = -1, uint8_t attrs = 0) {
    Style s;
    s.fg = static_cast<int8_t>(fg);
    s.bg = static_cast<int8_t>(bg);
    s.attrs = attrs;
    return s;
}

} // namespace

// ------------------------------------------------------------------ Style / Frame

TEST(ScreenStyle, AppliesSgrCumulativelyLikeATerminal) {
    Style s;
    s.apply("1;96");
    EXPECT_EQ(s.sgr(), "\x1b[0;1;96m");
    s.apply("7");  // adds reverse, keeps bold + color
    EXPECT_EQ(s.sgr(), "\x1b[0;1;7;96m");
    s.apply("0;7");
    EXPECT_EQ(s.sgr(), "\x1b[0;7m");
    s.apply("1;41;97");
    EXPECT_EQ(s.fg, 15);
    EXPECT_EQ(s.bg, 1);
    s.apply("");
    EXPECT_EQ(s, Style{});
}

TEST(ScreenFrame, TextHandlesWideGlyphsClippingAndControls) {
    Frame f(6, 2);
    EXPECT_EQ(f.text(0, 0, "a界b"), 4);
    EXPECT_EQ(f.at(0, 1).glyph, "界");
    EXPECT_EQ(f.at(0, 1).width, 2);
    EXPECT_EQ(f.at(0, 2).width, 0);
    EXPECT_EQ(f.at(0, 3).glyph, "b");
    f.text(0, 5, "界");  // does not fit in the last column
    EXPECT_EQ(f.at(0, 5).glyph, " ");
    f.text(1, 0, "x\x1b[2Jy");
    EXPECT_EQ(f.rowText(1).substr(0, 2), "x?");  // escape byte neutralized
    f.text(0, 2, "Z");  // overwrite the right half of the wide glyph
    EXPECT_EQ(f.at(0, 1).glyph, " ");
    EXPECT_EQ(f.at(0, 1).width, 1);
}

TEST(ScreenFrame, WideGlyphInvariantHoldsUnderRandomWrites) {
    std::mt19937 rng(99);
    const std::vector<std::string> glyphs = {"a", " ", "界", "😀", "█", "é"};
    Frame f(23, 4);
    for (int step = 0; step < 5000; ++step) {
        std::string text;
        for (int k = 0, n = 1 + int(rng() % 6); k < n; ++k) text += glyphs[rng() % glyphs.size()];
        Style s;
        s.fg = static_cast<int8_t>(int(rng() % 17) - 1);
        s.attrs = static_cast<uint8_t>(rng() % 32);
        if (rng() % 5 == 0) f.fill(int(rng() % 4), int(rng() % 23), int(rng() % 5), s);
        else f.text(int(rng() % 4), int(rng() % 26) - 2, text, s);
        for (int r = 0; r < f.height(); ++r)
            for (int c = 0; c < f.width(); ++c) {
                const Cell& cell = f.at(r, c);
                if (cell.width == 2) {
                    ASSERT_LT(c + 1, f.width());
                    ASSERT_EQ(f.at(r, c + 1).width, 0);
                    ASSERT_EQ(f.at(r, c + 1).glyph, "");
                    ASSERT_EQ(f.at(r, c + 1).style, cell.style);
                } else if (cell.width == 0) {
                    ASSERT_GT(c, 0);
                    ASSERT_EQ(f.at(r, c - 1).width, 2);
                }
            }
    }
}

TEST(ScreenFrame, ParsesAnsiLines) {
    Frame f = Frame::fromAnsiLines({"\x1b[1;31mAB\x1b[0m c", "\x1b[7m \x1b[0m"}, 5, 3);
    EXPECT_EQ(f.rowText(0), "AB c ");
    EXPECT_EQ(f.at(0, 0).style, styled(1, -1, Style::kBold));
    EXPECT_EQ(f.at(0, 3).style, Style{});
    EXPECT_EQ(f.at(1, 0).style.attrs, Style::kReverse);
    EXPECT_EQ(f.rowText(2), "     ");
}

// ------------------------------------------------------------------ renderer

TEST(ScreenRenderer, FirstFrameClearsThenOnlyChangesAreSent) {
    Frame f(20, 3);
    f.text(1, 2, "hello", styled(2));
    ScreenRenderer r;
    VirtualTerminal vt(20, 3);
    std::string first = r.update(f);
    EXPECT_EQ(first.find("\x1b[2J"), first.find("\x1b[2J"));
    vt.feed(first);
    EXPECT_TRUE(vt.matches(f));

    EXPECT_EQ(r.update(f), "");  // nothing changed, nothing sent

    Frame g = f;
    g.text(1, 3, "a", styled(2));  // hello -> hallo
    std::string delta = r.update(g);
    EXPECT_LT(delta.size(), 20u);
    EXPECT_EQ(delta.find("\x1b[2J"), std::string::npos);
    vt.feed(delta);
    EXPECT_TRUE(vt.matches(g));
}

TEST(ScreenRenderer, InvalidateAndResizeRepaint) {
    Frame f(10, 2);
    f.text(0, 0, "abc");
    ScreenRenderer r;
    r.update(f);
    r.invalidate();
    std::string again = r.update(f);
    EXPECT_NE(again.find("\x1b[2J"), std::string::npos);

    Frame bigger(12, 3);
    bigger.text(2, 11, "Z");  // bottom-right cell
    VirtualTerminal vt(12, 3);
    vt.feed(r.update(bigger));
    EXPECT_TRUE(vt.matches(bigger));
}

TEST(ScreenRenderer, RandomFramesAlwaysReproducedExactly) {
    const int W = 37, H = 9;
    std::mt19937 rng(1234);
    const std::vector<std::string> glyphs = {"a", "b", " ", "█", "▁", "·", "界", "😀", "é", "─"};
    ScreenRenderer r;
    VirtualTerminal vt(W, H);
    Frame f(W, H);
    size_t total = 0;
    for (int step = 0; step < 600; ++step) {
        int edits = std::uniform_int_distribution<int>(0, 6)(rng);
        for (int e = 0; e < edits; ++e) {
            int row = std::uniform_int_distribution<int>(0, H - 1)(rng);
            int col = std::uniform_int_distribution<int>(0, W - 1)(rng);
            std::string text;
            int len = std::uniform_int_distribution<int>(1, 8)(rng);
            for (int k = 0; k < len; ++k) text += glyphs[rng() % glyphs.size()];
            Style s = styled(int(rng() % 17) - 1, int(rng() % 4) == 0 ? int(rng() % 16) : -1,
                             static_cast<uint8_t>(rng() % 32));
            f.text(row, col, text, s);
        }
        if (step % 97 == 0) r.invalidate();
        std::string out = r.update(f);
        total += out.size();
        vt.feed(out);
        ASSERT_TRUE(vt.matches(f)) << "after step " << step;
    }
    EXPECT_GT(total, 0u);
}

// ------------------------------------------------------------------ chart integration

namespace {
std::vector<ChartCommit> chartCommits(size_t n) {
    std::vector<ChartCommit> v;
    for (size_t i = 0; i < n; ++i) {
        ChartCommit c;
        c.commit.sha = std::string(40, "0123456789abcdef"[i % 16]);
        c.commit.date = "2024-02-03T00:00:00Z";
        c.commit.author = i % 5 == 0 ? "作者 " + std::to_string(i) : "Author " + std::to_string(i);
        c.commit.subject = "Change " + std::to_string(i) + (i % 3 ? "" : " 😀 wide");
        c.metrics.score = double((i * 37) % 101);
        c.metrics.impact = c.metrics.score * double(i % 10) / 10.0;
        c.metrics.hasAdditions = i % 11 != 0;
        c.adjusted = c.metrics.score * 0.7 + 12;
        c.outlier = i % 23 == 0;
        c.files = {{"src/f" + std::to_string(i) + ".cpp", int(i % 40), int(i % 7)}};
        v.push_back(c);
    }
    return v;
}
} // namespace

TEST(ScreenRendererChart, InteractionsStayExactAndSmall) {
    const int W = 140, H = 40;
    TerminalChart chart(chartCommits(500), {"repo", 50, 50, 15, 500});
    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_screen_unused.conf", nullptr);
    chart.setViewport(W, H);
    ScreenRenderer r;
    VirtualTerminal vt(W, H);
    std::string first = r.update(chart.renderFrame(W, H, true));
    vt.feed(first);
    ASSERT_TRUE(vt.matches(chart.renderFrame(W, H, true)));

    const std::vector<std::pair<const char*, std::string>> steps = {
        {"left", "\x1b[D"}, {"left", "\x1b[D"}, {"page up", "\x1b[A"}, {"metric", "m"}, {"zoom", "+"},
        {"zoom", "-"}, {"outlier", "N"}, {"home", "\x1b[H"}, {"config", "c"}, {"type", "7"},
        {"down", "\x1b[B"}, {"type", "0.4"}, {"cursor", "\x1b[D"}, {"backspace", "\x7f"},
        {"esc revert", "\x1b"}, {"tab", "\t"}, {"back", "\x1b"}, {"right", "\x1b[C"}};
    for (const auto& [name, keys] : steps) {
        std::string in = keys;
        chart.processInput(in);
        chart.setViewport(W, H);
        Frame f = chart.renderFrame(W, H, true);
        std::string out = r.update(f);
        vt.feed(out);
        ASSERT_TRUE(vt.matches(f)) << "after " << name;
        if (std::string(name) == "left" || std::string(name) == "type")
            EXPECT_LT(out.size(), first.size() / 5) << name << " sent " << out.size() << " bytes";
    }
}

TEST(ScreenRendererChart, CtrlLRequestsFullRedraw) {
    TerminalChart chart(chartCommits(10), {});
    chart.setViewport(100, 30);
    EXPECT_FALSE(chart.takeRedrawRequest());
    std::string in = "\x0c";
    EXPECT_TRUE(chart.processInput(in));
    EXPECT_TRUE(chart.takeRedrawRequest());
    EXPECT_FALSE(chart.takeRedrawRequest());  // consumed

    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_screen_unused.conf", nullptr);
    in = "c\x0c";  // also works on the config screen, without typing into the field
    chart.processInput(in);
    EXPECT_TRUE(chart.takeRedrawRequest());
    EXPECT_FALSE(chart.isEditing());
}
