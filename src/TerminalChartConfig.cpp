// Configuration screen of the interactive chart. The selected setting is always
// editable in place: typing replaces/edits its value, moving to another setting
// (or Enter/Tab) applies it, and the allowed range is shown at the bottom.
//
// Keys on this screen: ↑/↓ PgUp/PgDn select · type to edit · ←/→ Home/End move the
// cursor (or cycle choices) · Backspace/Delete · Ctrl-U clear · Ctrl-D default ·
// Ctrl-S save · Esc revert edit / back to chart · Ctrl-Q or Ctrl-C quit.

#include "TerminalChart.h"

#include <algorithm>

#include "TerminalText.h"

using namespace termtext;

namespace {

ChartMetric metricFor(RankBy r) {
    return r == RankBy::Impact ? ChartMetric::Impact : r == RankBy::Adjusted ? ChartMetric::Adjusted : ChartMetric::Score;
}

size_t prevBoundary(const std::string& s, size_t pos) {
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) --pos;
    return pos;
}

size_t nextBoundary(const std::string& s, size_t pos) {
    if (pos >= s.size()) return s.size();
    nextCodePoint(s, pos);
    return pos;
}

// Draws an editable value: the selection highlighted, or the text with a block cursor.
// Scrolls horizontally so the cursor stays visible within `width` columns.
void drawEditor(Line& l, const std::string& text, size_t cursor, bool selectAll, int width, bool focused) {
    if (width <= 1) return;
    // Code point start offsets, plus the end position.
    std::vector<size_t> pts;
    for (size_t i = 0; i < text.size(); i = nextBoundary(text, i)) pts.push_back(i);
    pts.push_back(text.size());
    size_t cursorIdx = std::find(pts.begin(), pts.end(), cursor) - pts.begin();
    if (cursorIdx >= pts.size()) cursorIdx = pts.size() - 1;

    const size_t visible = static_cast<size_t>(width - 1);  // keep a column for an end cursor
    size_t first = cursorIdx >= visible ? cursorIdx - visible + 1 : 0;
    size_t last = std::min(pts.size() - 1, first + visible);  // exclusive code point index

    const int startCol = l.col();
    for (size_t k = first; k < last; ++k) {
        std::string cp = text.substr(pts[k], pts[k + 1] - pts[k]);
        const bool atCursor = focused && !selectAll && k == cursorIdx;
        if (selectAll && focused) l.style("1;30;46");
        else if (atCursor) l.style("1;30;47");
        else l.style(focused ? "1;97" : "1");
        l.text(cp);
        l.reset();
    }
    if (focused && cursorIdx == pts.size() - 1) {  // cursor after the last character
        l.style("1;30;47");
        l.text(" ");
        l.reset();
    }
    l.padTo(startCol + width);
}

} // namespace

void TerminalChart::enableConfig(DivergenceConfig cfg, std::string path, RecomputeFn recompute) {
    configEnabled_ = true;
    config_ = appliedConfig_ = savedConfig_ = std::move(cfg);
    configPath_ = std::move(path);
    recompute_ = std::move(recompute);
    loadEditor();
}

void TerminalChart::setStatus(std::string message, bool error) {
    status_ = std::move(message);
    statusError_ = error;
}

bool TerminalChart::isEditing() const {
    return configEnabled_ && editBuffer_ != configFields()[configRow_].get(config_);
}

void TerminalChart::loadEditor() {
    editBuffer_ = configFields()[configRow_].get(config_);
    editCursor_ = editBuffer_.size();
    editSelectAll_ = true;
}

bool TerminalChart::commitEdit() {
    if (!isEditing()) return true;
    const ConfigField& field = configFields()[configRow_];
    DivergenceConfig trial = config_;
    std::string problem = field.set(trial, editBuffer_);
    if (problem.empty()) problem = validateConfig(trial);
    if (!problem.empty()) {
        setStatus(field.key + ": " + problem + "  (Esc reverts)", true);
        return false;
    }
    config_ = trial;
    loadEditor();  // show the normalized value, e.g. "0.450" -> "0.45"
    setStatus(field.key + " = " + field.get(config_) + "   (Esc applies to the chart, Ctrl-S saves)");
    return true;
}

bool TerminalChart::moveConfigRow(long delta) {
    if (!commitEdit()) return false;
    const long last = static_cast<long>(configFields().size()) - 1;
    long row = std::clamp(static_cast<long>(configRow_) + delta, 0L, last);
    configRow_ = static_cast<size_t>(row);
    loadEditor();
    return true;
}

void TerminalChart::editInsert(const std::string& text) {
    if (editSelectAll_) {
        editBuffer_.clear();
        editCursor_ = 0;
        editSelectAll_ = false;
    }
    if (editBuffer_.size() + text.size() > 4096) return;
    editBuffer_.insert(editCursor_, text);
    editCursor_ += text.size();
}

void TerminalChart::editBackspace() {
    if (editSelectAll_) {
        editBuffer_.clear();
        editCursor_ = 0;
        editSelectAll_ = false;
        return;
    }
    size_t from = prevBoundary(editBuffer_, editCursor_);
    editBuffer_.erase(from, editCursor_ - from);
    editCursor_ = from;
}

void TerminalChart::editDelete() {
    if (editSelectAll_) { editBackspace(); return; }
    size_t to = nextBoundary(editBuffer_, editCursor_);
    editBuffer_.erase(editCursor_, to - editCursor_);
}

void TerminalChart::editCycleChoice(int direction) {
    const auto& choices = configFields()[configRow_].choices;
    if (choices.empty()) return;
    auto it = std::find(choices.begin(), choices.end(), editBuffer_);
    long idx = it == choices.end() ? (direction > 0 ? -1 : 0) : it - choices.begin();
    long n = static_cast<long>(choices.size());
    idx = ((idx + direction) % n + n) % n;
    editBuffer_ = choices[static_cast<size_t>(idx)];
    editCursor_ = editBuffer_.size();
    editSelectAll_ = true;
}

void TerminalChart::saveConfig() {
    if (!configEnabled_) {
        setStatus("Configuration saving is not available here", true);
        return;
    }
    if (mode_ == Mode::Config && !commitEdit()) return;  // don't save a half-typed invalid value
    std::string error;
    if (saveConfigFile(configPath_, config_, error)) {
        savedConfig_ = config_;
        setStatus("Saved configuration to " + resolvedPath(configPath_) +
                  (config_ != appliedConfig_ ? (mode_ == Mode::Config ? " (Esc applies it to the chart)"
                                                                      : " (press c, then Esc, to apply it)")
                                             : ""));
    } else {
        setStatus("Save failed: " + error, true);
    }
}

void TerminalChart::applyPendingRecompute() {
    pendingRecompute_ = false;
    if (!recompute_) return;
    std::vector<ChartCommit> fresh;
    std::string error = recompute_(config_, fresh);
    if (!error.empty()) {
        setStatus("Re-scoring failed: " + error, true);
        return;
    }
    const bool rankChanged = config_.rankBy != appliedConfig_.rankBy;
    commits_ = std::move(fresh);
    appliedConfig_ = config_;
    if (rankChanged) view_ = static_cast<int>(metricFor(config_.rankBy));
    if (!commits_.empty()) selected_ = std::min(selected_, commits_.size() - 1);
    else selected_ = first_ = 0;
    setStatus("Re-scored " + std::to_string(commits_.size()) + " commits with the edited configuration" +
              (config_ != savedConfig_ ? " (not saved yet: press s)" : ""));
}

bool TerminalChart::processInput(std::string& buf) {
    bool running = true;
    while (!buf.empty() && running) {
        if (mode_ == Mode::Config) {
            running = processConfigInput(buf);
            continue;
        }
        ChartKey key = decodeKey(buf);
        if (key == ChartKey::None) continue;
        running = handleKey(key);
    }
    return running;
}

// Consumes one key from `buf` on the configuration screen. Printable input is text
// for the selected setting; commands use control keys so they never collide with it.
bool TerminalChart::processConfigInput(std::string& buf) {
    unsigned char c = static_cast<unsigned char>(buf[0]);
    if (c == 0x1b) return handleKey(decodeKey(buf));  // arrows, PgUp/PgDn, Home/End, Delete, Esc

    if (c >= 0x20 && c != 0x7f) {
        // A whole UTF-8 sequence is inserted at once.
        size_t len = 1;
        if (c >= 0x80) {
            size_t i = 0;
            nextCodePoint(buf, i);
            len = std::max<size_t>(1, i);
        }
        std::string text = buf.substr(0, len);
        buf.erase(0, len);
        status_.clear();
        quitArmed_ = false;
        editInsert(text);
        return true;
    }

    buf.erase(0, 1);
    switch (c) {
        case 0x13: return handleKey(ChartKey::Save);      // Ctrl-S
        case 0x0c: return handleKey(ChartKey::Redraw);    // Ctrl-L
        case 0x04: return handleKey(ChartKey::Default);   // Ctrl-D
        case 0x11: case 0x03: return handleKey(ChartKey::Quit);  // Ctrl-Q, Ctrl-C
        case '\r': case '\n': return handleKey(ChartKey::Enter);
        case '\t': return handleKey(ChartKey::Down);      // Tab: apply and go to the next setting
        case 0x7f: case 0x08: status_.clear(); editBackspace(); return true;
        case 0x15:                                        // Ctrl-U
            status_.clear();
            editBuffer_.clear();
            editCursor_ = 0;
            editSelectAll_ = false;
            return true;
        default: return true;
    }
}

bool TerminalChart::handleConfigKey(ChartKey key) {
    const ConfigField& field = configFields()[configRow_];
    const bool choice = !field.choices.empty();
    switch (key) {
        case ChartKey::Up: moveConfigRow(-1); break;
        case ChartKey::Down: moveConfigRow(+1); break;
        case ChartKey::PageUp: moveConfigRow(-8); break;
        case ChartKey::PageDown: moveConfigRow(+8); break;
        case ChartKey::Left:
            if (choice) editCycleChoice(-1);
            else { editCursor_ = editSelectAll_ ? 0 : prevBoundary(editBuffer_, editCursor_); editSelectAll_ = false; }
            break;
        case ChartKey::Right:
            if (choice) editCycleChoice(+1);
            else {
                editCursor_ = editSelectAll_ ? editBuffer_.size() : nextBoundary(editBuffer_, editCursor_);
                editSelectAll_ = false;
            }
            break;
        case ChartKey::Home: editCursor_ = 0; editSelectAll_ = false; break;
        case ChartKey::End: editCursor_ = editBuffer_.size(); editSelectAll_ = false; break;
        case ChartKey::Delete: editDelete(); break;
        case ChartKey::Enter: commitEdit(); break;
        case ChartKey::Default: {
            editBuffer_ = field.get(DivergenceConfig{});
            if (commitEdit()) setStatus(field.key + " reset to default (" + field.get(config_) + ")");
            break;
        }
        case ChartKey::Config:
        case ChartKey::Escape:
            if (isEditing()) {  // first Escape reverts the uncommitted edit
                loadEditor();
                setStatus("Edit reverted");
                break;
            }
            mode_ = Mode::Chart;
            if (config_ != appliedConfig_) {
                pendingRecompute_ = true;
                setStatus("Re-scoring " + std::to_string(commits_.size()) + " commits with the edited configuration…");
            }
            break;
        default: break;
    }
    return true;
}

std::vector<std::string> TerminalChart::renderConfig(int width, int height, bool color) const {
    const auto& fields = configFields();
    const DivergenceConfig defaults;
    const ConfigField& current = fields[configRow_];
    std::vector<std::string> lines;

    // ---- title
    {
        Line l(width, color);
        l.style("7;1");
        l.text(" Configuration ");
        l.style("0;7");
        l.text("· " + resolvedPath(configPath_) + " ");
        if (config_ != savedConfig_ || isEditing()) { l.style("1;43;30"); l.text(" unsaved "); l.style("0;7"); l.text(" "); }
        if (config_ != appliedConfig_) { l.style("1;44;97"); l.text(" not applied yet "); l.style("0;7"); }
        l.padTo(width);
        lines.push_back(l.finish());
        lines.push_back(Line(width, color).finish());
    }

    // ---- rows: section headers + fields
    struct Row { int field; std::string section; };
    std::vector<Row> rows;
    std::string section;
    int selectedRow = 0;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (fields[i].section != section) {
            section = fields[i].section;
            rows.push_back({-1, section});
        }
        if (i == configRow_) selectedRow = static_cast<int>(rows.size());
        rows.push_back({static_cast<int>(i), ""});
    }

    constexpr int kBottomRows = 5;  // blank, field help, allowed range, check/status, footer
    const int listRows = std::max(1, height - 2 - kBottomRows);
    const int start = selectedRow < listRows ? 0 : selectedRow - listRows + 1;
    const int keyWidth = 24;
    const int valueWidth = std::clamp(width / 4, 12, 32);

    for (int r = 0; r < listRows; ++r) {
        Line l(width, color);
        const int idx = start + r;
        if (idx < static_cast<int>(rows.size())) {
            const Row& row = rows[idx];
            if (row.field < 0) {
                l.style("1;36");
                l.text(" [" + row.section + "]");
                l.reset();
            } else {
                const ConfigField& f = fields[row.field];
                const bool sel = static_cast<size_t>(row.field) == configRow_;
                const bool changed = (sel ? editBuffer_ : f.get(config_)) != f.get(defaults);
                l.style(sel ? "1;96" : "0");
                l.text(sel ? " ▶ " : "   ");
                l.text(changed ? "*" : " ");
                l.text(f.key);
                l.reset();
                l.padTo(3 + 1 + keyWidth);
                if (sel) {
                    drawEditor(l, editBuffer_, editCursor_, editSelectAll_, valueWidth, true);
                } else {
                    l.style(changed ? "1;33" : "0");
                    l.text(truncateText(f.get(config_), valueWidth - 1));
                    l.reset();
                    l.padTo(4 + keyWidth + valueWidth);
                }
                l.style("90");
                l.text(truncateText(f.help, l.remaining()));
                l.reset();
            }
        }
        lines.push_back(l.finish());
    }
    lines.push_back(Line(width, color).finish());

    // ---- bottom: what the setting does, what it accepts, and whether the text is valid
    {
        Line a(width, color);
        a.style("1");
        a.text(" " + current.section + "." + current.key);
        a.reset();
        a.style("90");
        a.text("  " + current.help);
        a.reset();
        lines.push_back(a.finish());

        Line b(width, color);
        b.style("1;36");
        b.text(" Allowed: ");
        b.reset();
        b.text(current.range);
        b.style("90");
        b.text("   default: " + current.get(defaults));
        if (!current.choices.empty()) b.text("   ←/→ cycles the options");
        b.reset();
        lines.push_back(b.finish());

        Line c(width, color);
        if (!status_.empty()) {
            c.style(statusError_ ? "1;31" : "1;32");
            c.text(" " + status_);
            c.reset();
        } else if (isEditing()) {
            DivergenceConfig trial = config_;
            std::string problem = current.set(trial, editBuffer_);
            if (problem.empty()) problem = validateConfig(trial);
            if (problem.empty()) {
                c.style("1;32");
                c.text(" ✓ valid: applied when you move to another setting (or press Enter)");
            } else {
                c.style("1;31");
                c.text(" ✗ " + problem);
            }
            c.reset();
        } else {
            c.style("90");
            c.text(" Type to replace the value · * = differs from the built-in default");
            c.reset();
        }
        lines.push_back(c.finish());

        // A status too long for one line (e.g. a save confirmation with a long path)
        // wraps upward over the help and "Allowed" lines so nothing is cut off.
        if (!status_.empty()) {
            auto wrapped = wrapText(status_, width - 2);
            if (wrapped.size() > 1) {
                const size_t rows = std::min<size_t>(wrapped.size(), 3);
                for (size_t k = 0; k < rows; ++k) {
                    Line w(width, color);
                    w.style(statusError_ ? "1;31" : "1;32");
                    w.text(" " + wrapped[k]);
                    w.reset();
                    lines[lines.size() - rows + k] = w.finish();
                }
            }
        }
    }

    // ---- footer
    {
        Line l(width, color);
        l.style("7");
        l.text(" ↑/↓ select  type to edit  ←/→ cursor  ^U clear  ^D default  ^S save  Esc revert/back  ^Q quit ");
        l.padTo(width);
        lines.push_back(l.finish());
    }
    lines.resize(static_cast<size_t>(height), Line(width, color).finish());
    return lines;
}
