#ifndef TERMINALCHART_H
#define TERMINALCHART_H

#include <functional>
#include <string>
#include <vector>
#include "Config.h"
#include "GitHistory.h"
#include "Rules.h"
#include "Screen.h"
#include "SimilarityAnalyzer.h"

struct FileStat {
    std::string path;
    int added = 0;
    int removed = 0;
};

// One commit as shown by the interactive chart.
struct ChartCommit {
    CommitInfo commit;
    DivergenceMetrics metrics;
    double zScore = 0.0;
    bool baseline = false;
    bool outlier = false;
    double adjusted = 0.0;  // size-adjusted score (see --rank-by adjusted)
    std::string flags;
    std::vector<FileStat> files;
    std::vector<RuleCounts> rules;  // one per ChartSummary::ruleLabels entry
};

struct ChartSummary {
    std::string repo;
    double mean = 0, median = 0, stddev = 0;
    int scored = 0;
    std::vector<std::string> ruleLabels;  // custom chart rules, in order
};

enum class ChartKey {
    None, Left, Right, Up, Down, PageUp, PageDown, Home, End,
    NextOutlier, PrevOutlier, ZoomIn, ZoomOut, CycleMetric,
    Config, Save, Enter, Default, Escape, Delete, Redraw, Quit
};

// Re-runs the analysis with an edited configuration, filling `out` with the new
// per-commit results. Returns an error message, or "" on success.
using RecomputeFn = std::function<std::string(const DivergenceConfig&, std::vector<ChartCommit>& out)>;

// The per-commit value plotted as bar height.
enum class ChartMetric { Score, Impact, Adjusted };

// Rank-based color tier of a value among the scored commits (baseline and
// deletion-only commits excluded): top 10% High (red), next 30% Mid (yellow),
// the rest Low (green). Ranking keeps colors consistent with bar heights for
// every metric, including impact, whose values rarely approach 100.
enum class ColorTier { Low, Mid, High };
constexpr double kHighTierShare = 0.10;
constexpr double kMidTierShare = 0.30;

// Interactive bar chart of commit divergence scores over time.
// State handling and rendering are pure (no terminal I/O) so they can be tested;
// run() adds the raw-mode terminal loop around them.
class TerminalChart {
public:
    TerminalChart(std::vector<ChartCommit> commits, ChartSummary summary);

    // Adapts paging/scrolling to a terminal size; call before render() and after resizes.
    void setViewport(int width, int height);

    // Enables the configuration screen ('c') and saving ('s'). `path` is where 's'
    // writes the file; `recompute` re-scores the history when edited rules are applied.
    void enableConfig(DivergenceConfig cfg, std::string path, RecomputeFn recompute);

    // Applies a key press. Returns false when the chart should close.
    bool handleKey(ChartKey key);

    // Consumes raw terminal input (keys, escape sequences, and text while editing a
    // setting). Returns false when the chart should close.
    bool processInput(std::string& buf);

    // Leaving the configuration screen with changed rules schedules a re-analysis;
    // run() draws a "re-scoring" frame and then calls applyPendingRecompute().
    bool hasPendingRecompute() const { return pendingRecompute_; }
    void applyPendingRecompute();

    // Shows a message in the status line (e.g. warnings found while analyzing).
    void showMessage(const std::string& message, bool error = false) { setStatus(message, error); }

    bool inConfigScreen() const { return mode_ == Mode::Config; }
    // True while the selected setting's text differs from its applied value.
    bool isEditing() const;
    const std::string& editText() const { return editBuffer_; }
    size_t configRow() const { return configRow_; }
    const DivergenceConfig& config() const { return config_; }
    const std::string& status() const { return status_; }

    // Renders a full frame as `height` lines of exactly `width` visible columns.
    std::vector<std::string> render(int width, int height, bool color) const;
    // The same frame as a cell grid, which run() diffs against the screen so only
    // changed cells are written to the terminal.
    Frame renderFrame(int width, int height, bool color) const;

    // True once after Ctrl-L: the caller should repaint the whole screen.
    bool takeRedrawRequest() { bool r = redrawRequested_; redrawRequested_ = false; return r; }

    // Takes over the terminal until the user quits. Returns 0 on success,
    // 1 if stdin/stdout are not a terminal.
    int run();

    // What the bars show: a "view". Views 0-2 are score, impact and adjusted score;
    // each custom rule adds two more: "<rule> introduced" (per commit) and
    // "<rule> total" (running total). 'm' cycles through all of them.
    void setMetric(ChartMetric m) { view_ = static_cast<int>(m); }
    ChartMetric metric() const { return view_ < 3 ? static_cast<ChartMetric>(view_) : ChartMetric::Score; }
    int view() const { return view_; }
    int viewCount() const { return 3 + 2 * static_cast<int>(summary_.ruleLabels.size()); }
    bool isRuleView() const { return view_ >= 3; }
    std::string viewName() const;
    double viewValue(const ChartCommit& c, int view) const;
    double viewScale(int view) const;  // top of the y-axis: 100, or a rounded-up count
    double value(const ChartCommit& c) const;                       // plotted view
    static double valueOf(const ChartCommit& c, ChartMetric m);
    ColorTier colorTier(const ChartCommit& c, ChartMetric m) const;

    size_t selected() const { return selected_; }
    size_t firstVisible() const { return first_; }
    int zoom() const { return zoom_; }

    // Escape-sequence decoder, exposed for tests. Consumes bytes from the front of `buf`.
    static ChartKey decodeKey(std::string& buf);

private:
    enum class Mode { Chart, Config };

    bool handleConfigKey(ChartKey key);
    bool processConfigInput(std::string& buf);
    void loadEditor();                 // put the selected field's value in the editor
    bool commitEdit();                 // validate + store the editor text; false if invalid
    bool moveConfigRow(long delta);    // commit, then move (stays put if invalid)
    void editInsert(const std::string& text);
    void editBackspace();
    void editDelete();
    void editCycleChoice(int direction);
    void setStatus(std::string message, bool error = false);
    void saveConfig();
    std::vector<std::string> renderConfig(int width, int height, bool color) const;

    struct Layout {
        int plotLeft = 0, plotWidth = 0, chartRows = 0, detailRows = 0, visible = 0;
    };
    Layout layout(int width, int height) const;
    void keepSelectionVisible(int visible);

    struct TierCuts { double high = 0, mid = 0; bool valid = false; };
    TierCuts tierCuts(ChartMetric m) const { return tierCuts(static_cast<int>(m)); }
    TierCuts tierCuts(int view) const;
    bool inStats(const ChartCommit& c, int view) const;
    int detailBase() const;
    static ColorTier tierOf(double v, const TierCuts& cuts);

    std::vector<ChartCommit> commits_;
    ChartSummary summary_;
    size_t selected_ = 0;
    size_t first_ = 0;
    int zoom_ = 2;              // terminal columns per commit (1..6)
    bool autoZoom_ = true;
    int view_ = 0;

    // Configuration screen state.
    Mode mode_ = Mode::Chart;
    bool configEnabled_ = false;
    DivergenceConfig config_;         // being edited
    DivergenceConfig appliedConfig_;  // what the displayed results were computed with
    DivergenceConfig savedConfig_;    // what is on disk (or was loaded)
    std::string configPath_;
    RecomputeFn recompute_;
    size_t configRow_ = 0;
    std::string editBuffer_;          // text of the selected setting, edited in place
    size_t editCursor_ = 0;           // byte offset of the cursor (on a UTF-8 boundary)
    bool editSelectAll_ = true;       // whole value selected: typing replaces it
    std::string status_;
    bool statusError_ = false;
    bool pendingRecompute_ = false;
    bool quitArmed_ = false;
    bool redrawRequested_ = false;          // second 'q' needed when changes are unsaved      // fit short histories to the width until the user zooms
    int lastVisible_ = 40;      // commits per page at the last render/resize
};

// Restores the terminal (cooked mode, normal screen, cursor) if a chart is running.
// Safe to call from any thread before the process exits abnormally.
void restoreTerminalNow();

#endif // TERMINALCHART_H
