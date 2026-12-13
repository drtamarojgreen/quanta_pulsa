#include "TerminalChart.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "TerminalText.h"

namespace {

using namespace termtext;


const char* tierColor(ColorTier t) {
    return t == ColorTier::High ? "31" : t == ColorTier::Mid ? "33" : "32";
}

const char* barColor(const ChartCommit& c, bool isSelected, ColorTier tier) {
    if (isSelected) return "1;96";
    if (c.baseline) return "90";
    if (c.outlier) return "1;95";
    return tierColor(tier);
}

// Terminal state shared with signal handlers so the screen is always restored.
struct termios gSavedTermios;
volatile sig_atomic_t gRawActive = 0;
volatile sig_atomic_t gResized = 1;

// Alternate screen, hidden cursor, autowrap off (so writing the bottom-right cell
// can never scroll the screen under the cell-level renderer); undone on exit.
const char kEnterScreen[] = "\x1b[?1049h\x1b[?25l\x1b[?7l";
const char kLeaveScreen[] = "\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l";

void restoreTerminal() {
    if (!gRawActive) return;
    gRawActive = 0;
    (void)!write(STDOUT_FILENO, kLeaveScreen, sizeof(kLeaveScreen) - 1);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &gSavedTermios);
}

void onTerminate(int sig) {
    restoreTerminal();
    signal(sig, SIG_DFL);
    raise(sig);
}

void onResize(int) { gResized = 1; }

void writeAll(const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = write(STDOUT_FILENO, data.data() + off, data.size() - off);
        if (n < 0) { if (errno == EINTR) continue; return; }
        off += static_cast<size_t>(n);
    }
}

constexpr int kMinWidth = 50;
constexpr int kMinHeight = 20;
constexpr int kFixedRows = 7;    // title, blank, 3 axis rows, blank, footer
constexpr int kDetailBase = 7;   // detail lines excluding the file list
constexpr int kYAxisWidth = 6;   // "2719 ┤"

} // namespace

// ================================================================ TerminalChart

TerminalChart::TerminalChart(std::vector<ChartCommit> commits, ChartSummary summary)
    : commits_(std::move(commits)), summary_(std::move(summary)) {
    if (!commits_.empty()) selected_ = commits_.size() - 1;  // start at the newest commit
}

double TerminalChart::valueOf(const ChartCommit& c, ChartMetric m) {
    switch (m) {
        case ChartMetric::Impact: return c.metrics.impact;
        case ChartMetric::Adjusted: return c.adjusted;
        default: return c.metrics.score;
    }
}

double TerminalChart::viewValue(const ChartCommit& c, int view) const {
    if (view < 3) return valueOf(c, static_cast<ChartMetric>(view));
    const size_t rule = static_cast<size_t>(view - 3) / 2;
    if (rule >= c.rules.size()) return 0;
    return (view - 3) % 2 ? static_cast<double>(c.rules[rule].total) : static_cast<double>(c.rules[rule].added);
}

double TerminalChart::value(const ChartCommit& c) const { return viewValue(c, view_); }

std::string TerminalChart::viewName() const {
    if (view_ == 1) return "impact";
    if (view_ == 2) return "adjusted score";
    if (view_ < 3) return "score";
    const size_t rule = static_cast<size_t>(view_ - 3) / 2;
    const std::string label = rule < summary_.ruleLabels.size() ? summary_.ruleLabels[rule] : "rule";
    return label + ((view_ - 3) % 2 ? " total" : " introduced");
}

double TerminalChart::viewScale(int view) const {
    if (view < 3) return 100.0;
    double maxValue = 0;
    for (const auto& c : commits_) maxValue = std::max(maxValue, viewValue(c, view));
    if (maxValue <= 4) return 4;  // quarter ticks at 1, 2, 3, 4
    // Round up to a value whose quarters are readable: {1, 1.2, 1.6, 2, 2.4, 3, 4, 5, 6, 8} x 10^k.
    const double steps[] = {1, 1.2, 1.6, 2, 2.4, 3, 4, 5, 6, 8, 10};
    double magnitude = std::pow(10.0, std::floor(std::log10(maxValue)));
    for (double s : steps)
        if (s * magnitude >= maxValue) return s * magnitude;
    return 10 * magnitude;
}

// Statistics and color tiers use scored commits for the built-in measures; rule
// counts apply to every commit (a deletion-only commit can lower a total).
bool TerminalChart::inStats(const ChartCommit& c, int view) const {
    return view >= 3 || (!c.baseline && c.metrics.hasAdditions);
}

int TerminalChart::detailBase() const { return kDetailBase + (summary_.ruleLabels.empty() ? 0 : 1); }

TerminalChart::TierCuts TerminalChart::tierCuts(int view) const {
    std::vector<double> vals;
    vals.reserve(commits_.size());
    for (const auto& c : commits_)
        if (inStats(c, view)) vals.push_back(viewValue(c, view));
    TierCuts cuts;
    if (vals.empty()) return cuts;
    std::sort(vals.begin(), vals.end());
    // Value at which the top share begins; ties at the cut all join the higher tier.
    auto cutFor = [&](double topShare) {
        size_t idx = static_cast<size_t>(std::floor((1.0 - topShare) * vals.size()));
        return vals[std::min(idx, vals.size() - 1)];
    };
    cuts.high = cutFor(kHighTierShare);
    cuts.mid = cutFor(kHighTierShare + kMidTierShare);
    cuts.valid = true;
    return cuts;
}

ColorTier TerminalChart::tierOf(double v, const TierCuts& cuts) {
    // A value of 0 is never highlighted, even if most commits share it.
    if (!cuts.valid || v <= 0) return ColorTier::Low;
    if (v >= cuts.high) return ColorTier::High;
    if (v >= cuts.mid) return ColorTier::Mid;
    return ColorTier::Low;
}

ColorTier TerminalChart::colorTier(const ChartCommit& c, ChartMetric m) const {
    return tierOf(valueOf(c, m), tierCuts(m));
}

namespace {
// Axis label in at most 4 columns: 2719, 12k, 1.2M.
std::string compactNumber(double v) {
    char buf[16];
    if (v < 9999.5) std::snprintf(buf, sizeof buf, "%.0f", v);
    else if (v < 999500) std::snprintf(buf, sizeof buf, "%.0fk", v / 1000);
    else std::snprintf(buf, sizeof buf, "%.1fM", v / 1e6);
    return buf;
}
} // namespace

TerminalChart::Layout TerminalChart::layout(int width, int height) const {
    Layout l;
    int fileSlots = std::clamp(height - kFixedRows - detailBase() - 10, 0, 6);
    l.detailRows = detailBase() + fileSlots;
    l.chartRows = height - kFixedRows - l.detailRows;
    l.plotLeft = kYAxisWidth;
    l.plotWidth = std::max(1, width - kYAxisWidth - 1);
    l.visible = std::max(1, l.plotWidth / zoom_);
    return l;
}

void TerminalChart::keepSelectionVisible(int visible) {
    if (commits_.empty()) return;
    size_t v = static_cast<size_t>(std::max(1, visible));
    if (selected_ < first_) first_ = selected_;
    if (selected_ >= first_ + v) first_ = selected_ + 1 - v;
    size_t maxFirst = commits_.size() > v ? commits_.size() - v : 0;
    first_ = std::min(first_, maxFirst);
}

void TerminalChart::setViewport(int width, int height) {
    if (autoZoom_ && !commits_.empty()) {
        int plotWidth = std::max(1, width - kYAxisWidth - 1);
        zoom_ = std::clamp(plotWidth / static_cast<int>(std::min<size_t>(commits_.size(), 1000)), 2, 6);
    }
    lastVisible_ = layout(width, height).visible;
    keepSelectionVisible(lastVisible_);
}

bool TerminalChart::handleKey(ChartKey key) {
    const bool armed = quitArmed_;
    quitArmed_ = false;
    if (key != ChartKey::None) status_.clear();

    if (key == ChartKey::Quit || (key == ChartKey::Escape && mode_ == Mode::Chart)) {
        if (configEnabled_ && (config_ != savedConfig_ || isEditing()) && !armed) {
            quitArmed_ = true;
            setStatus("Unsaved configuration changes: press q again to quit, or s to save", true);
            return true;
        }
        return false;
    }
    if (key == ChartKey::Save) {
        saveConfig();
        return true;
    }
    if (key == ChartKey::Redraw) {
        redrawRequested_ = true;
        return true;
    }
    if (mode_ == Mode::Config) return handleConfigKey(key);
    if (key == ChartKey::Config) {
        if (configEnabled_) { mode_ = Mode::Config; loadEditor(); }
        else setStatus("Configuration editing is not available here", true);
        return true;
    }
    if (commits_.empty()) return true;
    const size_t last = commits_.size() - 1;
    const size_t page = static_cast<size_t>(std::max(1, lastVisible_));

    switch (key) {
        case ChartKey::Left: if (selected_ > 0) --selected_; break;
        case ChartKey::Right: if (selected_ < last) ++selected_; break;
        case ChartKey::Up:
        case ChartKey::PageUp:  // previous (older) page
            selected_ = selected_ > page ? selected_ - page : 0;
            first_ = first_ > page ? first_ - page : 0;
            break;
        case ChartKey::Down:
        case ChartKey::PageDown:  // next (newer) page
            selected_ = std::min(last, selected_ + page);
            first_ += page;
            break;
        case ChartKey::Home: selected_ = 0; break;
        case ChartKey::End: selected_ = last; break;
        case ChartKey::NextOutlier:
            for (size_t i = selected_ + 1; i <= last; ++i)
                if (commits_[i].outlier) { selected_ = i; break; }
            break;
        case ChartKey::PrevOutlier:
            for (size_t i = selected_; i-- > 0;)
                if (commits_[i].outlier) { selected_ = i; break; }
            break;
        case ChartKey::ZoomIn: zoom_ = std::min(6, zoom_ + 1); autoZoom_ = false; break;
        case ChartKey::ZoomOut: zoom_ = std::max(1, zoom_ - 1); autoZoom_ = false; break;
        case ChartKey::CycleMetric:
            view_ = (view_ + 1) % viewCount();
            break;
        default: break;
    }
    keepSelectionVisible(lastVisible_);
    return true;
}

std::vector<std::string> TerminalChart::render(int width, int height, bool color) const {
    std::vector<std::string> lines;
    if (width < kMinWidth || height < kMinHeight) {
        for (int r = 0; r < std::max(1, height); ++r) {
            Line l(std::max(1, width), color);
            if (r == 0) l.text("Terminal too small: need at least " + std::to_string(kMinWidth) + "x" +
                               std::to_string(kMinHeight) + ". Press q to quit.");
            lines.push_back(l.finish());
        }
        return lines;
    }

    if (mode_ == Mode::Config) return renderConfig(width, height, color);

    const Layout L = layout(width, height);
    const size_t n = commits_.size();
    const size_t first = first_;
    const size_t last = std::min(n, first + static_cast<size_t>(L.visible));  // exclusive
    const int barWidth = zoom_ == 1 ? 1 : zoom_ - 1;
    const std::string metricName = viewName();
    const bool ruleView = isRuleView();
    const bool totalView = ruleView && (view_ - 3) % 2 == 1;  // running total: one color, no mean line
    const double scale = viewScale(view_);

    // Color tiers per view for this frame: bars use the plotted one, details use each.
    const TierCuts plotCuts = tierCuts(view_);
    const TierCuts scoreCuts = tierCuts(ChartMetric::Score);
    const TierCuts impactCuts = tierCuts(ChartMetric::Impact);
    const TierCuts adjustedCuts = tierCuts(ChartMetric::Adjusted);

    // Statistics of the plotted view (built-in measures: scored commits only).
    std::vector<double> vals;
    for (const auto& c : commits_) if (inStats(c, view_)) vals.push_back(value(c));
    double sum = 0, peak = 0;
    for (double v : vals) { sum += v; peak = std::max(peak, v); }
    double mean = 0, median = 0;
    if (!vals.empty()) {
        for (double v : vals) mean += v;
        mean /= vals.size();
        std::sort(vals.begin(), vals.end());
        median = vals.size() % 2 ? vals[vals.size() / 2] : (vals[vals.size() / 2 - 1] + vals[vals.size() / 2]) / 2;
    }

    // ---- title
    {
        Line l(width, color);
        l.style("7;1");
        l.text(" Commit Divergence ");
        l.style("0;7");
        l.text("· " + summary_.repo + " · " + std::to_string(n) + " commits · ");
        l.style("1;7");
        l.text(std::string("showing ") + metricName);
        l.style("0;7");
        if (totalView)
            l.text(" · now " + compactNumber(commits_.empty() ? 0 : value(commits_.back())) + " · peak " +
                   compactNumber(peak) + " ");
        else if (ruleView)
            l.text(" · " + compactNumber(sum) + " introduced in all · most in one commit " + compactNumber(peak) + " ");
        else
            l.text(" · mean " + fmt("%.1f", mean) + " · median " + fmt("%.1f", median) + " ");
        l.padTo(width);
        lines.push_back(l.finish());
        lines.push_back(Line(width, color).finish());
    }

    // ---- chart body
    const int R = L.chartRows;
    const int meanRow = !vals.empty() && !totalView
        ? std::clamp(R - 1 - static_cast<int>(mean / scale * R), 0, R - 1) : -1;
    std::vector<double> labelRow(R, -1);
    for (double q : {1.0, 0.75, 0.5, 0.25}) {
        int row = std::clamp(static_cast<int>(std::lround((1.0 - q) * R)), 0, R - 1);
        labelRow[row] = q * scale;
    }

    for (int r = 0; r < R; ++r) {
        Line l(width, color);
        l.style("90");
        if (labelRow[r] >= 0) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%4s ", compactNumber(labelRow[r]).c_str());
            l.text(buf);
            l.glyph("┤");
        } else {
            l.text("     ");
            l.glyph("│");
        }
        l.reset();

        const int cellBottom = (R - 1 - r) * 8;  // in eighths of a row
        for (size_t i = first; i < last; ++i) {
            const ChartCommit& c = commits_[i];
            const bool sel = (i == selected_);
            const int total = static_cast<int>(std::lround(std::clamp(value(c) / scale, 0.0, 1.0) * R * 8));
            const int fill = std::clamp(total - cellBottom, 0, 8);

            if (!ruleView && !c.metrics.hasAdditions) {
                l.style(sel ? "1;96" : "90");
                l.glyph(r == R - 1 ? "·" : (r == meanRow ? "┄" : " "), barWidth);
                l.reset();
            } else if (fill > 0) {
                l.style(totalView ? (sel ? "1;96" : "34") : barColor(c, sel, tierOf(value(c), plotCuts)));
                l.glyph(kVerticalEighths[fill], barWidth);
                l.reset();
            } else if (r == meanRow) {
                l.style("90");
                l.glyph("┄", barWidth);
                l.reset();
            } else {
                l.glyph(" ", barWidth);
            }
            if (zoom_ > 1) {
                if (r == meanRow) { l.style("90"); l.glyph("┄"); l.reset(); }
                else l.glyph(" ");
            }
        }
        lines.push_back(l.finish());
    }

    // ---- x axis, selection marker, dates
    {
        Line axis(width, color);
        axis.style("90");
        axis.text("   0 ");
        axis.glyph("└");
        for (size_t i = first; i < last; ++i) {
            bool tick = ((i - first) % 10 == 0);
            axis.glyph(tick ? "┬" : "─");
            axis.glyph("─", zoom_ - 1);
        }
        lines.push_back(axis.finish());

        Line marker(width, color);
        if (selected_ >= first && selected_ < last) {
            marker.padTo(L.plotLeft + static_cast<int>(selected_ - first) * zoom_);
            marker.style("1;96");
            marker.glyph("▲");
            marker.reset();
        }
        lines.push_back(marker.finish());

        Line dates(width, color);
        dates.style("90");
        if (first < last) {
            const int plotEnd = L.plotLeft + static_cast<int>(last - first) * zoom_;
            std::string d0 = commits_[first].commit.date.substr(0, 10);
            std::string d1 = commits_[last - 1].commit.date.substr(0, 10);
            dates.padTo(L.plotLeft);
            dates.text(d0);
            if (last - first > 1 && plotEnd - L.plotLeft >= 24) {
                dates.padTo(plotEnd - static_cast<int>(d1.size()));
                dates.text(d1);
            }
        }
        lines.push_back(dates.finish());

        lines.push_back(Line(width, color).finish());
    }

    // ---- details of the selected commit
    std::vector<std::string> detail;
    if (n > 0) {
        const ChartCommit& c = commits_[selected_];
        const DivergenceMetrics& m = c.metrics;
        {
            Line l(width, color);
            l.style("1;96"); l.text(" ▶ " + c.commit.sha.substr(0, 10)); l.reset();
            l.text("  " + c.commit.date.substr(0, 10) + "  ");
            std::string pos = "commit " + std::to_string(selected_ + 1) + "/" + std::to_string(n) + " ";
            l.style("1");
            l.text(truncateText(c.commit.author, std::max(0, l.remaining() - static_cast<int>(pos.size()) - 1)));
            l.reset();
            l.padTo(width - static_cast<int>(pos.size()));
            l.style("90"); l.text(pos); l.reset();
            detail.push_back(l.finish());
        }
        {
            Line l(width, color);
            l.text("   " + truncateText(c.commit.subject, width - 4));
            detail.push_back(l.finish());
        }
        {
            Line l(width, color);
            const bool ranked = !c.baseline && c.metrics.hasAdditions;
            auto styleFor = [&](double v, const TierCuts& cuts) {
                return ranked ? std::string("1;") + tierColor(tierOf(v, cuts)) : std::string("90");
            };
            l.text("   Score ");
            l.style(styleFor(m.score, scoreCuts).c_str());
            l.text(fmt("%5.1f", m.score));
            l.reset();
            l.text(" ");
            horizontalBar(l, m.score / 100.0, 20, ranked ? tierColor(tierOf(m.score, scoreCuts)) : "90");
            l.style("90"); l.text("  impact "); l.reset();
            l.style(styleFor(m.impact, impactCuts).c_str());
            l.text(fmt("%.1f", m.impact));
            l.reset();
            l.style("90"); l.text("  adj "); l.reset();
            l.style(styleFor(c.adjusted, adjustedCuts).c_str());
            l.text(fmt("%.1f", c.adjusted));
            l.reset();
            l.style("90"); l.text("  z "); l.reset();
            l.text(fmt("%+.2f", c.zScore) + "  ");
            if (!c.flags.empty()) { l.style(c.outlier ? "1;95" : "33"); l.text(c.flags); l.reset(); }
            detail.push_back(l.finish());
        }
        {
            Line l(width, color);
            l.style("90");
            l.text("   " + std::to_string(m.filesChanged) + (m.filesChanged == 1 ? " file" : " files"));
            if (m.newFiles > 0) l.text(" (" + std::to_string(m.newFiles) + " new)");
            l.text("  ");
            l.reset();
            l.style("32"); l.text("+" + std::to_string(m.addedLines)); l.reset();
            l.text(" ");
            l.style("31"); l.text("-" + std::to_string(m.removedLines)); l.reset();
            l.style("90"); l.text("   size "); l.reset();
            l.text(fmt("%.2f", m.size));
            l.style("90");
            l.text(" = avg(lines "); l.reset(); l.text(fmt("%.2f", m.lineScale));
            l.style("90"); l.text(", breadth "); l.reset(); l.text(fmt("%.2f", m.breadth));
            l.style("90"); l.text(")");
            l.text("  (" + std::to_string(m.meaningfulLines + m.meaningfulRemoved) + "/" +
                   std::to_string(m.codebaseLines) + " lines, " + std::to_string(m.filesChanged) + "/" +
                   std::to_string(m.codebaseFiles) + " files)");
            l.reset();
            detail.push_back(l.finish());
        }
        struct Metric { const char* name; double value; bool similarity; };
        const Metric metrics[] = {
            {"shingle novelty", m.shingleNovelty, false}, {"line novelty", m.lineNovelty, false},
            {"vocab novelty", m.vocabularyNovelty, false}, {"cosine similarity", m.cosineSimilarity, true},
            {"file novelty", m.fileNovelty, false}, {"token novelty", m.tokenNovelty, false},
        };
        const int colWidth = (width - 3) / 2;
        const int bar = std::clamp(colWidth - 26, 4, 16);
        for (int row = 0; row < 3; ++row) {
            Line l(width, color);
            for (int col = 0; col < 2; ++col) {
                int idx = row * 2 + col;
                if (idx >= 6) break;
                l.padTo(3 + col * colWidth);
                char label[32];
                std::snprintf(label, sizeof label, "%-18s", metrics[idx].name);
                l.style("90"); l.text(label); l.reset();
                l.text(fmt("%.2f ", metrics[idx].value));
                // Similarity reads the other way round: high = like existing code.
                double novelty = metrics[idx].similarity ? 1.0 - metrics[idx].value : metrics[idx].value;
                horizontalBar(l, metrics[idx].value, bar, scoreColor(novelty * 100));
            }
            detail.push_back(l.finish());
        }

        // Custom rules: what this commit introduced/removed and the running total.
        if (!summary_.ruleLabels.empty()) {
            Line l(width, color);
            l.style("90");
            l.text("   Rules ");
            l.reset();
            for (size_t k = 0; k < summary_.ruleLabels.size() && k < c.rules.size(); ++k) {
                const RuleCounts& rc = c.rules[k];
                if (k) { l.style("90"); l.text(" · "); l.reset(); }
                l.text(summary_.ruleLabels[k] + " ");
                if (rc.added) { l.style("1;32"); l.text("+" + std::to_string(rc.added)); l.reset(); l.text(" "); }
                if (rc.removed) { l.style("1;31"); l.text("-" + std::to_string(rc.removed)); l.reset(); l.text(" "); }
                l.style("1");
                l.text("=" + std::to_string(rc.total));
                l.reset();
            }
            detail.push_back(l.finish());
        }

        // Files touched, largest additions first.
        std::vector<FileStat> files = c.files;
        std::stable_sort(files.begin(), files.end(),
                         [](const FileStat& a, const FileStat& b) { return a.added + a.removed > b.added + b.removed; });
        const int slots = L.detailRows - detailBase();
        for (int k = 0; k < slots; ++k) {
            Line l(width, color);
            if (k < static_cast<int>(files.size())) {
                if (k == slots - 1 && static_cast<int>(files.size()) > slots) {
                    l.style("90");
                    l.text("   … " + std::to_string(files.size() - k) + " more files");
                    l.reset();
                } else {
                    char counts[32];
                    std::snprintf(counts, sizeof counts, "%+6d ", files[k].added);
                    l.text("  ");
                    l.style("32"); l.text(counts); l.reset();
                    std::snprintf(counts, sizeof counts, "%-6s ", ("-" + std::to_string(files[k].removed)).c_str());
                    l.style("31"); l.text(counts); l.reset();
                    l.text(truncateText(files[k].path, l.remaining()));
                }
            }
            detail.push_back(l.finish());
        }
    }
    detail.resize(L.detailRows, Line(width, color).finish());
    lines.insert(lines.end(), detail.begin(), detail.end());

    // ---- footer: transient status message, otherwise key help
    {
        Line l(width, color);
        if (!status_.empty()) {
            // Long messages (e.g. the saved file's full path) wrap upward over the rows
            // above the footer instead of being cut off.
            auto wrapped = wrapText(status_, width - 2);
            const size_t rows = std::min<size_t>(wrapped.size(), 3);
            for (size_t k = 0; k + 1 < rows; ++k) {
                Line w(width, color);
                w.style(statusError_ ? "1;41;97" : "1;42;30");
                w.text(" " + wrapped[k]);
                w.padTo(width);
                lines[lines.size() - (rows - 1) + k] = w.finish();
            }
            l.style(statusError_ ? "1;41;97" : "1;42;30");
            l.text(" " + (wrapped.empty() ? std::string() : wrapped[rows - 1]) + " ");
        } else {
            l.style("7");
            l.text(" ←/→ commit  ↑/↓ page  Home/End  n/N outlier  m metric  +/- zoom");
            l.text(configEnabled_ ? "  c config  s save  q quit " : "  q quit ");
        }
        l.padTo(width);
        lines.push_back(l.finish());
    }

    lines.resize(static_cast<size_t>(height), Line(width, color).finish());
    return lines;
}

void restoreTerminalNow() { restoreTerminal(); }

Frame TerminalChart::renderFrame(int width, int height, bool color) const {
    return Frame::fromAnsiLines(render(width, height, color), width, height);
}

ChartKey TerminalChart::decodeKey(std::string& buf) {
    if (buf.empty()) return ChartKey::None;
    auto take = [&](size_t len, ChartKey k) { buf.erase(0, len); return k; };

    unsigned char c = static_cast<unsigned char>(buf[0]);
    if (c != 0x1b) {
        switch (c) {
            case 'q': case 'Q': case 0x03: case 0x11: return take(1, ChartKey::Quit);
            case 0x0c: return take(1, ChartKey::Redraw);  // Ctrl-L
            case 'h': return take(1, ChartKey::Left);
            case 'l': return take(1, ChartKey::Right);
            case 'k': return take(1, ChartKey::Up);
            case 'j': return take(1, ChartKey::Down);
            case 'g': return take(1, ChartKey::Home);
            case 'G': return take(1, ChartKey::End);
            case 'n': return take(1, ChartKey::NextOutlier);
            case 'm': case 'M': return take(1, ChartKey::CycleMetric);
            case 'c': case 'C': return take(1, ChartKey::Config);
            case 's': case 'S': return take(1, ChartKey::Save);
            case 'd': case 'D': return take(1, ChartKey::Default);
            case '\r': case '\n': return take(1, ChartKey::Enter);
            case 'N': return take(1, ChartKey::PrevOutlier);
            case '+': case '=': return take(1, ChartKey::ZoomIn);
            case '-': case '_': return take(1, ChartKey::ZoomOut);
            default: return take(1, ChartKey::None);
        }
    }

    if (buf.size() == 1) return take(1, ChartKey::Escape);  // lone Escape
    if (buf[1] == 'O' && buf.size() >= 3) {               // SS3 (application cursor mode)
        switch (buf[2]) {
            case 'A': return take(3, ChartKey::Up);
            case 'B': return take(3, ChartKey::Down);
            case 'C': return take(3, ChartKey::Right);
            case 'D': return take(3, ChartKey::Left);
            case 'H': return take(3, ChartKey::Home);
            case 'F': return take(3, ChartKey::End);
            default: return take(3, ChartKey::None);
        }
    }
    if (buf[1] == '[') {
        // CSI: parameters (0x30-0x3F) then a final byte (0x40-0x7E).
        size_t end = 2;
        while (end < buf.size() && (buf[end] < 0x40 || buf[end] > 0x7E)) ++end;
        if (end >= buf.size()) return take(buf.size(), ChartKey::None);  // truncated sequence
        std::string params = buf.substr(2, end - 2);
        char final = buf[end];
        size_t len = end + 1;
        switch (final) {
            case 'A': return take(len, ChartKey::Up);
            case 'B': return take(len, ChartKey::Down);
            case 'C': return take(len, ChartKey::Right);
            case 'D': return take(len, ChartKey::Left);
            case 'H': return take(len, ChartKey::Home);
            case 'F': return take(len, ChartKey::End);
            case '~':
                if (params == "5") return take(len, ChartKey::PageUp);
                if (params == "6") return take(len, ChartKey::PageDown);
                if (params == "1" || params == "7") return take(len, ChartKey::Home);
                if (params == "4" || params == "8") return take(len, ChartKey::End);
                if (params == "3") return take(len, ChartKey::Delete);
                return take(len, ChartKey::None);
            default: return take(len, ChartKey::None);
        }
    }
    return take(1, ChartKey::Escape);  // Escape followed by an ordinary key
}

int TerminalChart::run() {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return 1;
    if (tcgetattr(STDIN_FILENO, &gSavedTermios) != 0) return 1;

    struct termios raw = gSavedTermios;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(IXON | ICRNL);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    gRawActive = 1;
    std::atexit(restoreTerminal);
    signal(SIGTERM, onTerminate);
    signal(SIGHUP, onTerminate);
    signal(SIGWINCH, onResize);
    writeAll(kEnterScreen);

    const bool color = std::getenv("NO_COLOR") == nullptr;
    int width = 80, height = 24;
    bool dirty = true;
    bool running = true;
    std::string input;
    ScreenRenderer screen;

    while (running) {
        if (gResized) {
            gResized = 0;
            struct winsize ws{};
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
                width = ws.ws_col;
                height = ws.ws_row;
            }
            setViewport(width, height);
            screen.invalidate();  // the terminal reflowed/cleared content unpredictably
            dirty = true;
        }
        if (takeRedrawRequest()) {
            screen.invalidate();
            dirty = true;
        }
        if (dirty || pendingRecompute_) {
            writeAll(screen.update(renderFrame(width, height, color)));
            dirty = false;
            // The frame above shows the "re-scoring" status; now do the work and redraw.
            if (pendingRecompute_) {
                applyPendingRecompute();
                setViewport(width, height);
                dirty = true;
                continue;
            }
        }

        struct pollfd pfd{STDIN_FILENO, POLLIN, 0};
        int ready = poll(&pfd, 1, 250);
        if (ready <= 0) continue;  // timeout or EINTR (e.g. SIGWINCH)

        char buf[256];
        ssize_t got = read(STDIN_FILENO, buf, sizeof buf);
        if (got <= 0) continue;
        input.append(buf, static_cast<size_t>(got));
        // A lone ESC may be the start of a sequence split across reads; wait briefly.
        if (input == "\x1b") {
            struct pollfd more{STDIN_FILENO, POLLIN, 0};
            if (poll(&more, 1, 30) > 0) {
                got = read(STDIN_FILENO, buf, sizeof buf);
                if (got > 0) input.append(buf, static_cast<size_t>(got));
            }
        }
        running = processInput(input);
        setViewport(width, height);
        dirty = true;
    }

    restoreTerminal();
    return 0;
}
