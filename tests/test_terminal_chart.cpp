#include "gtest/gtest.h"
#include "TerminalChart.h"
#include "../src/TerminalText.h"

#include <filesystem>
#include <string>
#include <vector>

namespace {

std::vector<ChartCommit> makeCommits(size_t n) {
    std::vector<ChartCommit> commits;
    for (size_t i = 0; i < n; ++i) {
        ChartCommit c;
        c.commit.sha = std::string(40, "0123456789abcdef"[i % 16]);
        c.commit.date = "2026-01-" + std::string(i % 28 + 1 < 10 ? "0" : "") + std::to_string(i % 28 + 1) + "T00:00:00Z";
        c.commit.author = "Author " + std::to_string(i);
        c.commit.subject = "Commit number " + std::to_string(i);
        c.metrics.score = static_cast<double>((i * 37) % 101);
        c.metrics.hasAdditions = true;
        c.outlier = (i == 3 || i == 90);
        commits.push_back(c);
    }
    return commits;
}

// Visible width of a rendered line: count UTF-8 code points outside ESC [ ... m sequences.
int visibleWidth(const std::string& line) {
    int w = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\x1b') {
            while (i < line.size() && line[i] != 'm') ++i;
            continue;
        }
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80) ++w;
    }
    return w;
}

ChartKey decodeOne(std::string s) { return TerminalChart::decodeKey(s); }

} // namespace

TEST(TerminalChartKeys, DecodesArrowAndPagingSequences) {
    EXPECT_EQ(decodeOne("\x1b[A"), ChartKey::Up);
    EXPECT_EQ(decodeOne("\x1b[B"), ChartKey::Down);
    EXPECT_EQ(decodeOne("\x1b[C"), ChartKey::Right);
    EXPECT_EQ(decodeOne("\x1b[D"), ChartKey::Left);
    EXPECT_EQ(decodeOne("\x1bOD"), ChartKey::Left);  // application cursor mode
    EXPECT_EQ(decodeOne("\x1b[5~"), ChartKey::PageUp);
    EXPECT_EQ(decodeOne("\x1b[6~"), ChartKey::PageDown);
    EXPECT_EQ(decodeOne("\x1b[H"), ChartKey::Home);
    EXPECT_EQ(decodeOne("\x1b[4~"), ChartKey::End);
    EXPECT_EQ(decodeOne("\x1b"), ChartKey::Escape);
    EXPECT_EQ(decodeOne("q"), ChartKey::Quit);
    EXPECT_EQ(decodeOne("n"), ChartKey::NextOutlier);
    EXPECT_EQ(decodeOne("+"), ChartKey::ZoomIn);
}

TEST(TerminalChartKeys, ConsumesSequencesOneAtATime) {
    std::string buf = "\x1b[D\x1b[1;5Cq";
    EXPECT_EQ(TerminalChart::decodeKey(buf), ChartKey::Left);
    EXPECT_EQ(TerminalChart::decodeKey(buf), ChartKey::Right);  // modified arrow (Ctrl+Right)
    EXPECT_EQ(TerminalChart::decodeKey(buf), ChartKey::Quit);
    EXPECT_TRUE(buf.empty());
}

TEST(TerminalChartNavigation, StartsAtNewestAndMovesWithArrows) {
    TerminalChart chart(makeCommits(10), {});
    chart.setViewport(100, 30);
    EXPECT_EQ(chart.selected(), 9u);
    chart.handleKey(ChartKey::Left);
    chart.handleKey(ChartKey::Left);
    EXPECT_EQ(chart.selected(), 7u);
    chart.handleKey(ChartKey::Right);
    EXPECT_EQ(chart.selected(), 8u);
    chart.handleKey(ChartKey::Home);
    EXPECT_EQ(chart.selected(), 0u);
    chart.handleKey(ChartKey::Left);  // clamps at the oldest commit
    EXPECT_EQ(chart.selected(), 0u);
    EXPECT_FALSE(chart.handleKey(ChartKey::Quit));
}

TEST(TerminalChartNavigation, PagesKeepSelectionVisible) {
    TerminalChart chart(makeCommits(200), {});
    chart.setViewport(100, 30);  // 93 plot columns (6-column y-axis) at zoom 2 -> 46 commits per page
    const size_t page = 46;
    EXPECT_EQ(chart.firstVisible(), 200u - page);

    chart.handleKey(ChartKey::Up);
    EXPECT_EQ(chart.selected(), 199u - page);
    EXPECT_GE(chart.selected(), chart.firstVisible());
    EXPECT_LT(chart.selected(), chart.firstVisible() + page);

    chart.handleKey(ChartKey::Home);
    EXPECT_EQ(chart.firstVisible(), 0u);
    chart.handleKey(ChartKey::Down);
    EXPECT_EQ(chart.selected(), page);
    EXPECT_LT(chart.selected(), chart.firstVisible() + page);
}

TEST(TerminalChartNavigation, JumpsBetweenOutliers) {
    TerminalChart chart(makeCommits(120), {});
    chart.setViewport(100, 30);
    chart.handleKey(ChartKey::Home);
    chart.handleKey(ChartKey::NextOutlier);
    EXPECT_EQ(chart.selected(), 3u);
    chart.handleKey(ChartKey::NextOutlier);
    EXPECT_EQ(chart.selected(), 90u);
    chart.handleKey(ChartKey::NextOutlier);  // no more outliers: stays put
    EXPECT_EQ(chart.selected(), 90u);
    chart.handleKey(ChartKey::PrevOutlier);
    EXPECT_EQ(chart.selected(), 3u);
}

TEST(TerminalChartRender, ProducesExactFrameGeometry) {
    for (bool color : {false, true}) {
        TerminalChart chart(makeCommits(300), {"repo", 50, 50, 10, 300});
        chart.setViewport(90, 28);
        auto frame = chart.render(90, 28, color);
        ASSERT_EQ(frame.size(), 28u);
        for (const auto& line : frame) EXPECT_EQ(visibleWidth(line), 90) << line;
    }
}

TEST(TerminalChartRender, ShowsSelectedCommitDetails) {
    auto commits = makeCommits(5);
    commits[4].files = {{"src/new_module.cpp", 120, 4}};
    TerminalChart chart(commits, {"repo", 50, 50, 10, 5});
    chart.setViewport(100, 30);
    std::string all;
    for (const auto& l : chart.render(100, 30, false)) all += l + "\n";
    EXPECT_NE(all.find(commits[4].commit.sha.substr(0, 10)), std::string::npos);
    EXPECT_NE(all.find("Commit number 4"), std::string::npos);
    EXPECT_NE(all.find("src/new_module.cpp"), std::string::npos);
    EXPECT_NE(all.find("commit 5/5"), std::string::npos);
}

TEST(TerminalChartRender, SanitizesTerminalEscapesInCommitMetadata) {
    auto commits = makeCommits(3);
    commits[2].commit.subject = "evil\x1b]0;pwned\x07\x1b[2J subject";
    commits[2].commit.author = "bad\x9b" "31m author";  // raw C1 CSI byte
    TerminalChart chart(commits, {});
    chart.setViewport(100, 30);
    for (const auto& line : chart.render(100, 30, false)) {
        EXPECT_EQ(line.find('\x1b'), std::string::npos) << line;
        EXPECT_EQ(line.find('\x07'), std::string::npos) << line;
        EXPECT_EQ(line.find('\x9b'), std::string::npos) << line;
    }
}

TEST(TerminalChartRender, HandlesTinyTerminalsAndEmptyHistory) {
    TerminalChart small(makeCommits(5), {});
    auto frame = small.render(30, 10, false);
    ASSERT_EQ(frame.size(), 10u);
    EXPECT_NE(frame[0].find("too small"), std::string::npos);

    TerminalChart empty({}, {});
    empty.setViewport(80, 24);
    EXPECT_TRUE(empty.handleKey(ChartKey::Right));
    EXPECT_EQ(empty.render(80, 24, true).size(), 24u);
}

TEST(TerminalChartRender, CyclesPlottedMetric) {
    auto commits = makeCommits(4);
    for (auto& c : commits) { c.metrics.score = 90; c.metrics.size = 0.1; c.metrics.impact = 9; c.adjusted = 50; }
    TerminalChart chart(commits, {"repo", 0, 0, 0, 4});
    chart.setViewport(100, 30);
    auto header = [&] { return chart.render(100, 30, false)[0]; };
    EXPECT_NE(header().find("showing score"), std::string::npos);
    EXPECT_EQ(chart.value(commits[0]), 90);
    chart.handleKey(ChartKey::CycleMetric);
    EXPECT_NE(header().find("showing impact"), std::string::npos);
    EXPECT_EQ(chart.value(commits[0]), 9);
    chart.handleKey(ChartKey::CycleMetric);
    EXPECT_EQ(chart.value(commits[0]), 50);
    chart.handleKey(ChartKey::CycleMetric);
    EXPECT_EQ(chart.metric(), ChartMetric::Score);
    std::string m = "m";
    EXPECT_EQ(TerminalChart::decodeKey(m), ChartKey::CycleMetric);
}

// ------------------------------------------------------------ configuration screen

namespace {
std::string screenText(const TerminalChart& chart) {
    std::string all;
    for (const auto& l : chart.render(120, 40, false)) all += l + "\n";
    return all;
}
} // namespace

TEST(TerminalChartConfig, TypingEditsSelectedFieldWithoutEnter) {
    const std::string path = "/tmp/cd_chart_config_test.conf";
    std::remove(path.c_str());
    int recomputes = 0;
    DivergenceConfig seen;
    TerminalChart chart(makeCommits(6), {"repo", 0, 0, 0, 6});
    chart.enableConfig(DivergenceConfig{}, path, [&](const DivergenceConfig& cfg, std::vector<ChartCommit>& out) {
        ++recomputes;
        seen = cfg;
        out = makeCommits(6);
        return std::string();
    });
    chart.setViewport(120, 40);

    std::string in = "c";
    ASSERT_TRUE(chart.processInput(in));
    ASSERT_TRUE(chart.inConfigScreen());
    EXPECT_EQ(chart.editText(), "5");  // cursor is already on shingle_size

    // Typing replaces the selected value; moving down applies it. No Enter needed.
    in = "7\x1b[B";
    chart.processInput(in);
    EXPECT_EQ(chart.config().analyzer.shingleSize, 7);
    EXPECT_EQ(chart.configRow(), 1u);
    EXPECT_EQ(chart.editText(), "0.3");  // weight_shingle loaded into the editor

    // Cursor editing: End, Backspace, type -> "0.35"; Tab applies and advances.
    in = "\x1b[F5\t";
    chart.processInput(in);
    EXPECT_DOUBLE_EQ(chart.config().analyzer.wShingle, 0.35);
    EXPECT_EQ(chart.configRow(), 2u);

    // Ctrl-S commits and saves; the file has the edits.
    in = "\x13";
    chart.processInput(in);
    EXPECT_NE(chart.status().find("Saved"), std::string::npos);
    DivergenceConfig onDisk;
    std::vector<std::string> errors;
    ASSERT_TRUE(loadConfigFile(path, onDisk, errors));
    EXPECT_EQ(onDisk.analyzer.shingleSize, 7);
    EXPECT_DOUBLE_EQ(onDisk.analyzer.wShingle, 0.35);

    // Esc leaves the screen and triggers one re-analysis with the edited rules.
    in = "\x1b";
    chart.processInput(in);
    EXPECT_FALSE(chart.inConfigScreen());
    ASSERT_TRUE(chart.hasPendingRecompute());
    chart.applyPendingRecompute();
    EXPECT_EQ(recomputes, 1);
    EXPECT_EQ(seen.analyzer.shingleSize, 7);
    std::remove(path.c_str());
}

TEST(TerminalChartConfig, InvalidValueBlocksMovingAndEscapeReverts) {
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_unused.conf", nullptr);
    chart.setViewport(120, 40);

    std::string in = "c99\x1b[B";  // shingle_size allows 1-20
    chart.processInput(in);
    EXPECT_EQ(chart.configRow(), 0u);  // stayed on the field
    EXPECT_TRUE(chart.isEditing());
    EXPECT_NE(chart.status().find("between 1 and 20"), std::string::npos);
    EXPECT_EQ(chart.config().analyzer.shingleSize, 5);

    in = "\x1b";  // first Escape reverts the edit, staying on the screen
    chart.processInput(in);
    EXPECT_TRUE(chart.inConfigScreen());
    EXPECT_FALSE(chart.isEditing());
    EXPECT_EQ(chart.editText(), "5");
}

TEST(TerminalChartConfig, LettersAreTextOnConfigScreen) {
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_unused.conf", nullptr);
    chart.setViewport(120, 40);
    std::string in = "c";
    chart.processInput(in);
    // Navigate to filters.exclude (last field) and type a glob containing c, s, d, q.
    in = "\x1b[6~\x1b[6~\x1b[6~";
    chart.processInput(in);
    ASSERT_EQ(configFields()[chart.configRow()].key, "exclude");
    in = "docs/*, scripts/q*\r";
    EXPECT_TRUE(chart.processInput(in));
    EXPECT_TRUE(chart.inConfigScreen());
    ASSERT_EQ(chart.config().excludes.size(), 2u);
    EXPECT_EQ(chart.config().excludes[0], "docs/*");
    EXPECT_EQ(chart.config().excludes[1], "scripts/q*");
}

TEST(TerminalChartConfig, ChoicesCycleWithArrows) {
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_unused.conf", nullptr);
    chart.setViewport(120, 40);
    std::string in = "c";
    chart.processInput(in);
    while (configFields()[chart.configRow()].key != "rank_by") {
        in = "\x1b[B";
        chart.processInput(in);
    }
    in = "\x1b[C";
    chart.processInput(in);
    EXPECT_EQ(chart.editText(), "impact");
    in = "\x1b[C\x1b[C";
    chart.processInput(in);
    EXPECT_EQ(chart.editText(), "score");  // wraps around
    in = "\x1b[D\r";
    chart.processInput(in);
    EXPECT_EQ(chart.config().rankBy, RankBy::Adjusted);
}

TEST(TerminalChartConfig, BottomShowsAllowedRangeAndLiveCheck) {
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_unused.conf", nullptr);
    chart.setViewport(120, 40);
    std::string in = "c";
    chart.processInput(in);
    auto screen = [&] {
        std::string all;
        for (const auto& l : chart.render(120, 40, false)) all += l + "\n";
        return all;
    };
    EXPECT_NE(screen().find("Allowed: whole number from 1 to 20"), std::string::npos);
    in = "3";
    chart.processInput(in);
    EXPECT_NE(screen().find("✓ valid"), std::string::npos);
    in = "0";  // "30" is out of range
    chart.processInput(in);
    EXPECT_NE(screen().find("✗ must be between 1 and 20"), std::string::npos);
    in = "\x1b\x1b[B";  // revert, move to weight_shingle
    chart.processInput(in);
    EXPECT_NE(screen().find("Allowed: number from 0 to 100"), std::string::npos);
}

TEST(TerminalChartConfig, DefaultKeyAndUnsavedQuitGuard) {
    DivergenceConfig custom;
    custom.analyzer.shingleSize = 9;
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(custom, "/tmp/cd_unused.conf", nullptr);
    chart.setViewport(120, 40);

    std::string in = "c\x04";  // Ctrl-D resets shingle_size to its default
    chart.processInput(in);
    EXPECT_EQ(chart.config().analyzer.shingleSize, 5);

    in = "\x11";  // Ctrl-Q with unsaved changes only warns
    EXPECT_TRUE(chart.processInput(in));
    EXPECT_NE(chart.status().find("Unsaved"), std::string::npos);
    in = "\x11";
    EXPECT_FALSE(chart.processInput(in));
}

TEST(TerminalChartConfig, EscapeLeavesConfigInsteadOfQuitting) {
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, "/tmp/cd_unused.conf", nullptr);
    chart.setViewport(120, 40);
    std::string in = "c\x1b";
    EXPECT_TRUE(chart.processInput(in));
    EXPECT_FALSE(chart.inConfigScreen());
    in = "\x1b";  // on the chart screen Escape still quits
    EXPECT_FALSE(chart.processInput(in));
}

TEST(TerminalChartConfig, ConfigScreenFitsTerminal) {
    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, "/tmp/some/very/long/path/to/config/file.conf", nullptr);
    std::string in = "c" + std::string(80, 'x') + "\x1b[D\x1b[D";  // long value, cursor mid-text
    chart.processInput(in);
    for (auto [w, h] : {std::pair{60, 20}, std::pair{120, 40}, std::pair{200, 25}}) {
        auto frame = chart.render(w, h, true);
        ASSERT_EQ(frame.size(), static_cast<size_t>(h));
        for (const auto& line : frame) EXPECT_EQ(visibleWidth(line), w) << line;
    }
}

// ------------------------------------------------------------ color tiers

TEST(TerminalChartColors, RanksTopTenAndNextThirtyPercent) {
    auto commits = makeCommits(10);
    for (size_t i = 0; i < commits.size(); ++i) {
        commits[i].metrics.score = static_cast<double>(i + 1);  // 1..10
        commits[i].outlier = false;
    }
    TerminalChart chart(commits, {});
    for (size_t i = 0; i < commits.size(); ++i) {
        ColorTier expected = i == 9 ? ColorTier::High : i >= 6 ? ColorTier::Mid : ColorTier::Low;
        EXPECT_EQ(chart.colorTier(commits[i], ChartMetric::Score), expected) << "value " << i + 1;
    }
}

TEST(TerminalChartColors, TallerBarIsNeverALowerTierOnAnyMetric) {
    // The original problem: a high-score one-liner (red by score) next to a large
    // medium-score change that is taller on impact/adjusted. Ranking by the plotted
    // value must never color a taller bar below a shorter one.
    auto commits = makeCommits(60);
    for (size_t i = 0; i < commits.size(); ++i) {
        auto& c = commits[i];
        c.outlier = false;
        c.metrics.score = static_cast<double>((i * 53) % 97) + 1;
        c.metrics.size = static_cast<double>((i * 29) % 61) / 60.0;
        c.metrics.impact = c.metrics.score * c.metrics.size;
        c.adjusted = (c.metrics.score * (i % 7) + 45 * 8) / ((i % 7) + 8.0);
    }
    TerminalChart chart(commits, {});
    for (ChartMetric m : {ChartMetric::Score, ChartMetric::Impact, ChartMetric::Adjusted}) {
        for (const auto& a : commits)
            for (const auto& b : commits)
                if (TerminalChart::valueOf(a, m) > TerminalChart::valueOf(b, m))
                    EXPECT_GE(static_cast<int>(chart.colorTier(a, m)), static_cast<int>(chart.colorTier(b, m)));
    }
    // And the scenario really exists: some commit is top-tier by score but not by impact.
    bool disagreement = false;
    for (const auto& c : commits)
        disagreement |= chart.colorTier(c, ChartMetric::Score) == ColorTier::High &&
                        chart.colorTier(c, ChartMetric::Impact) != ColorTier::High;
    EXPECT_TRUE(disagreement);
}

TEST(TerminalChartColors, ExcludesBaselineAndZeroValuesFromHighlighting) {
    auto commits = makeCommits(5);
    for (auto& c : commits) { c.metrics.score = 0; c.outlier = false; }
    commits[0].baseline = true;
    commits[0].metrics.score = 100;  // must not set the cut for the others
    commits[4].metrics.score = 20;
    TerminalChart chart(commits, {});
    EXPECT_EQ(chart.colorTier(commits[4], ChartMetric::Score), ColorTier::High);
    EXPECT_EQ(chart.colorTier(commits[1], ChartMetric::Score), ColorTier::Low);  // zero is never highlighted
}

TEST(TerminalChartColors, NoLegendHeaderNamesThePlottedValue) {
    TerminalChart chart(makeCommits(20), {"repo", 0, 0, 0, 20});
    chart.setViewport(120, 34);
    auto has = [&](const std::string& needle) {
        for (const auto& l : chart.render(120, 34, false)) if (l.find(needle) != std::string::npos) return true;
        return false;
    };
    EXPECT_FALSE(has("top 10%"));
    EXPECT_FALSE(has("next 30%"));
    EXPECT_TRUE(has("showing score"));
    chart.handleKey(ChartKey::CycleMetric);
    EXPECT_TRUE(has("showing impact"));
}

// ------------------------------------------------------------ custom rule views

TEST(TerminalChartRules, RuleViewsCycleScaleAndShowDetails) {
    auto commits = makeCommits(12);
    long long total = 0;
    for (size_t i = 0; i < commits.size(); ++i) {
        int added = i == 4 ? 300 : int(i % 3), removed = i == 9 ? 50 : 0;
        total += added - removed;
        commits[i].rules = {{added, removed, total}};
    }
    ChartSummary summary{"repo", 0, 0, 0, 12, {"Test cases"}};
    TerminalChart chart(commits, summary);
    chart.setViewport(120, 34);
    EXPECT_EQ(chart.viewCount(), 5);

    auto screen = [&] {
        std::string all;
        for (const auto& l : chart.render(120, 34, false)) all += l + "\n";
        return all;
    };
    EXPECT_NE(screen().find("Rules Test cases"), std::string::npos);  // details line
    EXPECT_NE(screen().find("=" + std::to_string(total)), std::string::npos);

    for (int i = 0; i < 3; ++i) chart.handleKey(ChartKey::CycleMetric);
    EXPECT_EQ(chart.viewName(), "Test cases introduced");
    EXPECT_DOUBLE_EQ(chart.value(commits[4]), 300);
    EXPECT_DOUBLE_EQ(chart.viewScale(chart.view()), 300);  // 3 x 10^2 is already "nice"
    EXPECT_NE(screen().find(" 300 ┤"), std::string::npos);  // y-axis in counts, not 0-100
    EXPECT_NE(screen().find("showing Test cases introduced"), std::string::npos);

    chart.handleKey(ChartKey::CycleMetric);
    EXPECT_EQ(chart.viewName(), "Test cases total");
    EXPECT_DOUBLE_EQ(chart.value(commits.back()), double(total));
    EXPECT_NE(screen().find("showing Test cases total"), std::string::npos);
    EXPECT_NE(screen().find("now " + std::to_string(total)), std::string::npos);

    chart.handleKey(ChartKey::CycleMetric);
    EXPECT_EQ(chart.view(), 0);  // wraps back to score
}

TEST(TerminalChartRules, NiceScales) {
    auto commits = makeCommits(3);
    ChartSummary summary{"repo", 0, 0, 0, 3, {"r"}};
    auto scaleFor = [&](long long peak) {
        commits[1].rules = {{0, 0, peak}};
        commits[0].rules = commits[2].rules = {{0, 0, 0}};
        TerminalChart chart(commits, summary);
        return chart.viewScale(4);  // the rule's total view
    };
    EXPECT_DOUBLE_EQ(scaleFor(3), 4);
    EXPECT_DOUBLE_EQ(scaleFor(2719), 3000);
    EXPECT_DOUBLE_EQ(scaleFor(37), 40);
    EXPECT_DOUBLE_EQ(scaleFor(637), 800);
    EXPECT_DOUBLE_EQ(scaleFor(12000), 12000);  // already "nice": quarters of 3000
    EXPECT_DOUBLE_EQ(scaleFor(13000), 16000);
}

TEST(TerminalChartRules, FramesFitWithRules) {
    auto commits = makeCommits(40);
    for (auto& c : commits) c.rules = {{1, 0, 5}, {0, 2, 123456}};
    TerminalChart chart(commits, {"repo", 0, 0, 0, 40, {"Test cases", "A very long rule label that will not fit"}});
    for (int v = 0; v < chart.viewCount(); ++v) {
        chart.setViewport(90, 28);
        auto frame = chart.render(90, 28, true);
        ASSERT_EQ(frame.size(), 28u);
        for (const auto& line : frame) EXPECT_EQ(visibleWidth(line), 90) << line;
        chart.handleKey(ChartKey::CycleMetric);
    }
}

TEST(TerminalChartConfig, SaveReportsTheExactAbsolutePath) {
    namespace fs = std::filesystem;
    // Configure the chart with a *relative* path that wanders through "..", and check
    // the status names the resolved absolute file that was actually written.
    const fs::path dir = fs::temp_directory_path() / "cd_save_path_test";
    fs::create_directories(dir);
    const fs::path target = fs::weakly_canonical(dir / "my.conf");
    fs::remove(target);
    const std::string relative = fs::relative(dir, fs::current_path()).string() + "/../" +
                                 dir.filename().string() + "/./my.conf";
    ASSERT_NE(relative.front(), '/');

    TerminalChart chart(makeCommits(3), {});
    chart.enableConfig(DivergenceConfig{}, relative, nullptr);
    chart.setViewport(160, 40);
    std::string in = "c";
    chart.processInput(in);
    std::string title = chart.render(160, 40, false)[0];
    EXPECT_NE(title.find(target.string()), std::string::npos) << title;

    in = "\x13";  // Ctrl-S
    chart.processInput(in);
    EXPECT_TRUE(fs::exists(target));
    EXPECT_NE(chart.status().find("Saved configuration to " + target.string()), std::string::npos) << chart.status();
    EXPECT_EQ(chart.status().find(".."), std::string::npos);
    fs::remove_all(dir);
}

TEST(TerminalText, WrapTextBreaksAfterSlashesAndKeepsEverything) {
    const std::string path = "Saved configuration to /very/long/directory/name/for/testing/my.conf";
    auto lines = termtext::wrapText(path, 30);
    ASSERT_GT(lines.size(), 1u);
    std::string joined;
    for (const auto& l : lines) {
        EXPECT_LE(l.size(), 30u);
        joined += l;
    }
    EXPECT_EQ(joined, path);                 // nothing dropped
    EXPECT_EQ(lines[0], "Saved configuration to /very/");  // broke after a '/', not mid-word
    EXPECT_EQ(lines[1].rfind("long/", 0), 0u);
    EXPECT_EQ(termtext::wrapText("short", 30).size(), 1u);
}

namespace {
// Concatenates the given rows (without the frame's padding) to search wrapped text.
std::string joinedRows(const std::vector<std::string>& frame, size_t from) {
    std::string all;
    for (size_t r = from; r < frame.size(); ++r) {
        std::string row = frame[r];
        while (!row.empty() && row.back() == ' ') row.pop_back();
        all += row.size() > 1 ? row.substr(1) : row;  // drop the leading margin space
    }
    return all;
}
} // namespace

TEST(TerminalChartConfig, LongSavedPathIsShownInFullOnNarrowScreens) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "cd_a_rather_long_directory_name_for_wrapping" / "nested_folder";
    fs::create_directories(dir);
    const std::string target = fs::weakly_canonical(dir / "commit-divergence.conf").string();

    for (bool fromChart : {false, true}) {
        TerminalChart chart(makeCommits(3), {});
        chart.enableConfig(DivergenceConfig{}, target, nullptr);
        chart.setViewport(60, 24);
        std::string in = fromChart ? "s" : "c\x13";
        chart.processInput(in);
        auto frame = chart.render(60, 24, false);
        ASSERT_GT(target.size() + 23, 58u);  // the message cannot fit on one line
        EXPECT_NE(joinedRows(frame, 18).find(target), std::string::npos)
            << (fromChart ? "chart footer" : "config screen") << ": " << joinedRows(frame, 18);
        for (const auto& line : frame) EXPECT_EQ(visibleWidth(line), 60);
    }
    fs::remove_all(dir.parent_path());
}
