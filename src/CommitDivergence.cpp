// CommitDivergence: walks a repository's git history and scores how different
// each commit's changes are from the codebase as it existed just before it.
//
// Usage: CommitDivergence [options]   (see --help)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fnmatch.h>
#include <fstream>
#include <streambuf>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <optional>
#include <unordered_map>
#include <vector>

#include "Config.h"
#include "Json.h"
#include "Version.h"
#include "GitHistory.h"
#include "Rules.h"
#include "SimilarityAnalyzer.h"
#include "TerminalChart.h"

namespace {

enum class OutputFormat { Table, Csv, Json };


struct CliOptions {
    std::string repo = ".";
    HistoryQuery query;
    DivergenceConfig cfg;          // rules: defaults <- config file <- command-line flags
    std::string configPath;        // file that was loaded (or will be written on save)
    bool configLoaded = false;
    std::string writeConfigPath;   // --write-config
    OutputFormat format = OutputFormat::Table;
    int top = 0;
    bool seed = true;
    bool estimate = false;
    bool interactive = false;
    bool verifyRules = false;      // --verify-rules: recount final totals on the tree
    bool onlyRuleHits = false;     // --only-rule-hits: list only commits meeting rule thresholds
    double ruleTimeout = 10.0;     // --rule-timeout: max seconds for one regex search (0 = no limit)
    std::string outputPath;        // --output: write the report to this file instead of stdout
    std::vector<std::string> hitRules;  // --only-rule-hits=ID,...: restrict to these rules
    int estimateSamples = 60;
};

struct CommitResult {
    CommitInfo commit;
    DivergenceMetrics metrics;
    bool baseline = false;  // scored against an empty codebase
    double zScore = 0.0;
    bool outlier = false;
    double adjusted = 0.0;  // score shrunk toward the repo mean in proportion to commit size
    std::vector<FileStat> files;
    std::vector<RuleCounts> rules;  // one per configured rule
};

// Rule problems met while matching (skipped long lines, disabled rules), for reports.
std::vector<std::string> ruleWarningsForReport;

// ------------------------------------------------------------------ CI integration

// Where the report goes, decided before parsing so even option errors honor it.
struct ReportSink {
    bool json = false;          // -f json: errors are reported as a JSON document too
    std::string outputPath;     // -o FILE
    bool written = false;       // a report (or error document) has been emitted
} gSink;
std::vector<std::string> gWarnings;  // lint + runtime warnings, for the JSON "warnings" array

// Copies everything written to std::cerr into a buffer (and still to stderr), so the
// error messages printed anywhere can be returned in a JSON error document.
class StderrTee : public std::streambuf {
public:
    explicit StderrTee(std::streambuf* target) : target_(target) {}
    const std::string& text() const { return text_; }
protected:
    int overflow(int c) override {
        if (c == EOF) return target_->pubsync() == 0 ? 0 : EOF;
        text_ += static_cast<char>(c);
        return target_->sputc(static_cast<char>(c));
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        text_.append(s, static_cast<size_t>(n));
        return target_->sputn(s, n);
    }
    int sync() override { return target_->pubsync(); }
public:
    std::streambuf* target() const { return target_; }
private:
    std::streambuf* target_;
    std::string text_;
};

// "error: ..." lines from captured stderr. A header ending in ':' (e.g. "invalid
// configuration X:") is joined with each indented detail line that follows it.
std::vector<std::string> errorsFromStderr(const std::string& text) {
    std::vector<std::string> errors;
    std::string header;
    bool headerUsed = true;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("error: ", 0) == 0) {
            if (!headerUsed) errors.push_back(header);
            std::string msg = line.substr(7);
            if (!msg.empty() && msg.back() == ':') { header = msg; headerUsed = false; }
            else { errors.push_back(msg); headerUsed = true; }
        } else if (line.rfind("  ", 0) == 0 && !header.empty() && line.find_first_not_of(' ') != std::string::npos) {
            errors.push_back(header + " " + line.substr(line.find_first_not_of(' ')));
            headerUsed = true;
        }
    }
    if (!headerUsed) errors.push_back(header);
    return errors;
}

// Writes the report to --output (via a temporary file + rename, so CI never reads a
// half-written file) or to stdout.
bool emitReport(const std::string& text) {
    gSink.written = true;
    if (gSink.outputPath.empty()) {
        std::cout << text << std::flush;
        return true;
    }
    const std::string tmp = gSink.outputPath + ".tmp" + std::to_string(getpid());
    {
        std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
        out << text;
        out.flush();
        if (!out) {
            std::remove(tmp.c_str());
            std::fprintf(stderr, "error: cannot write report to %s\n", gSink.outputPath.c_str());
            return false;
        }
    }
    if (std::rename(tmp.c_str(), gSink.outputPath.c_str()) != 0) {
        std::remove(tmp.c_str());
        std::fprintf(stderr, "error: cannot write report to %s\n", gSink.outputPath.c_str());
        return false;
    }
    return true;
}

std::string jsonErrorDocument(const std::vector<std::string>& errors, int exitCode) {
    std::string doc = "{\n  \"schema_version\": " + std::to_string(kJsonSchemaVersion) + ",\n";
    doc += std::string("  \"tool\": {\"name\": ") + jsonString(kToolName) + ", \"version\": " + jsonString(kToolVersion) + "},\n";
    doc += "  \"status\": \"error\",\n  \"exit_code\": " + std::to_string(exitCode) + ",\n  \"errors\": [";
    for (size_t i = 0; i < errors.size(); ++i) doc += (i ? ", " : "") + jsonString(errors[i]);
    doc += "],\n  \"warnings\": [";  // e.g. the lint warning that predicted a rule timeout
    for (size_t i = 0; i < gWarnings.size(); ++i) doc += (i ? ", " : "") + jsonString(gWarnings[i]);
    doc += "]\n}\n";
    return doc;
}

// Outcome of the --fail-above gate.
struct GateResult {
    bool enabled = false;
    double threshold = 0;
    std::vector<size_t> violations;  // indexes into the full results
    bool passed() const { return violations.empty(); }
};

// Per-rule totals over the analyzed history, for reports.
struct RuleReport {
    RuleSpec spec;
    long long start = 0, introduced = 0, removed = 0, end = 0;
    int hits = 0;           // commits meeting the rule's thresholds
    int topCommit = -1;     // index of the commit introducing the most matches
    int topAdded = 0;
    bool verified = false;  // tree recount available (--verify-rules)
    long long treeTotal = 0;
};

// Indexes of the rules --only-rule-hits considers; sets `error` for unknown ids.
std::vector<size_t> hitRuleIndexes(const CliOptions& o, std::string& error) {
    std::vector<size_t> idx;
    if (o.hitRules.empty()) {
        for (size_t k = 0; k < o.cfg.rules.size(); ++k) idx.push_back(k);
        return idx;
    }
    for (const auto& id : o.hitRules) {
        auto it = std::find_if(o.cfg.rules.begin(), o.cfg.rules.end(), [&](const RuleSpec& r) { return r.id == id; });
        if (it == o.cfg.rules.end()) { error = "--only-rule-hits: no rule with id '" + id + "'"; return {}; }
        idx.push_back(static_cast<size_t>(it - o.cfg.rules.begin()));
    }
    return idx;
}

bool meetsRuleThresholds(const CommitResult& r, const CliOptions& o, const std::vector<size_t>& rules) {
    for (size_t k : rules)
        if (k < r.rules.size() && ruleHit(o.cfg.rules[k], r.rules[k])) return true;
    return false;
}

std::vector<RuleReport> buildRuleReports(const DivergenceConfig& cfg, const std::vector<CommitResult>& results) {
    std::vector<RuleReport> reports;
    for (size_t k = 0; k < cfg.rules.size(); ++k) {
        RuleReport rep;
        rep.spec = cfg.rules[k];
        for (size_t i = 0; i < results.size(); ++i) {
            if (k >= results[i].rules.size()) continue;
            const RuleCounts& c = results[i].rules[k];
            rep.introduced += c.added;
            rep.removed += c.removed;
            if (ruleHit(rep.spec, c)) ++rep.hits;
            if (c.added > rep.topAdded) { rep.topAdded = c.added; rep.topCommit = static_cast<int>(i); }
        }
        if (!results.empty() && k < results.back().rules.size()) {
            rep.end = results.back().rules[k].total;
            const RuleCounts& first = results.front().rules[k];
            rep.start = first.total - first.added + first.removed;
        }
        reports.push_back(rep);
    }
    return reports;
}

double rankValue(const CommitResult& r, RankBy by) {
    switch (by) {
        case RankBy::Impact: return r.metrics.impact;
        case RankBy::Adjusted: return r.adjusted;
        default: return r.metrics.score;
    }
}

void printUsage(const char* prog) {
    std::cout <<
        "Usage: " << prog << " [options]\n"
        "\n"
        "Replays a repository's git history and scores, for every commit, how different\n"
        "the code it adds is from the codebase as it stood immediately before the commit.\n"
        "Scores range from 0 (change closely resembles existing code) to 100 (entirely new).\n"
        "\n"
        "Configuration:\n"
        "      --config PATH       Load rules from PATH (default: <repo>/.commit-divergence.conf\n"
        "                          if it exists). Command-line flags override file values.\n"
        "      --no-config         Ignore the default config file\n"
        "      --write-config PATH Write the effective configuration to PATH and exit\n"
        "\n"
        "History selection:\n"
        "  -C, --repo PATH         Repository to analyze (default: .)\n"
        "  -r, --range RANGE       Revision range, e.g. v1.0..HEAD (default: HEAD)\n"
        "  -n, --max-count N       Only analyze the newest N commits\n"
        "      --include-merges    Also score merge commits (diffed against first parent)\n"
        "      --first-parent      Follow only the first parent (mainline history); merges are\n"
        "                          included and diffed against their first parent\n"
        "      --no-seed           Do not preload the codebase at the range base\n"
        "\n"
        "Filtering:\n"
        "      --include GLOB      Only consider paths matching GLOB (repeatable)\n"
        "      --exclude GLOB      Ignore paths matching GLOB (repeatable), e.g. '*.csv'\n"
        "  -s, --only-source       Only consider source code files (by extension); docs,\n"
        "                          data, config, markup and build files are ignored.\n"
        "                          Paths matching --include are kept as well.\n"
        "\n"
        "Analysis:\n"
        "  -k, --shingle-size K    Token k-gram size for structural similarity (default: 5)\n"
        "      --weights S,L,V,C,F[,T] Composite weights for shingle, line, vocabulary,\n"
        "                          cosine, file and (optionally) token novelty\n"
        "                          (default: 0.30,0.20,0.20,0.15,0.15,0)\n"
        "  -z, --z-threshold Z     Flag commits whose z-score is >= Z (default: 2.0)\n"
        "      --small LINES       Flag commits with fewer meaningful lines (default: 3)\n"
        "      --rank-by METRIC    score | impact | adjusted: the value used for --top,\n"
        "                          outlier z-scores and --fail-above (default: score)\n"
        "                            score    = how different the change is (size-blind)\n"
        "                            impact   = score x size: how much novel code entered\n"
        "                            adjusted = score shrunk toward the mean for small\n"
        "                                       commits, which carry little evidence\n"
        "      --shrink K          Pseudo-line count for the adjusted score (default: 8)\n"
        "\n"
        "Custom chart rules (count a code construct across history):\n"
        "      --rule ID=REGEX     Add a rule, e.g. --rule 'tests=^\\s*TEST(_F)?\\(' (repeatable).\n"
        "                          More options (label, paths, ignore_case) in [rule.ID] config\n"
        "                          sections. Matching lines added/removed are counted per commit.\n"
        "      --verify-rules      Recount each rule's final total on the tree and report drift\n"
        "      --rule-timeout SECS Stop with an explanation if one regex search takes longer\n"
        "                          than SECS (catastrophic backtracking; default 10, 0 = off)\n"
        "      --only-rule-hits[=ID,...]  List only commits that meet a rule's thresholds\n"
        "                          (min_added / min_removed; default: introduces >= 1 match).\n"
        "                          Applies to the table, CSV, JSON and the interactive chart.\n"
        "\n"
        "Output:\n"
        "  -f, --format FMT        table | csv | json (default: table). JSON is meant for CI:\n"
        "                          it carries status, exit_code and the --fail-above gate,\n"
        "                          and errors are reported as JSON too (see the README)\n"
        "  -o, --output FILE       Write the report to FILE (atomically) instead of stdout\n"
        "  -i, --interactive       Browse scores over time in an interactive terminal chart\n"
        "                          (arrow keys page through commits; c shows/edits the\n"
        "                          configuration, s saves it; q quits)\n"
        "  -t, --top N             Only list the N most divergent commits\n"
        "      --fail-above VALUE  Exit with status 3 if any non-baseline commit's --rank-by\n"
        "                          value exceeds VALUE\n"
        "  -e, --estimate          Do not analyze; sample the selected commits and estimate\n"
        "                          how long a full run with the same options would take\n"
        "      --samples N         Commits/files to time for --estimate (default: 60)\n"
        "      --version           Print the version and exit\n"
        "  -h, --help              Show this help\n"
        "\n"
        "Exit status: 0 success, 1 error (bad options, config, repository), 2 a rule exceeded\n"
        "--rule-timeout, 3 the --fail-above gate failed.\n";
}

bool parseInt(const std::string& s, int& out) {
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || v < 0 || v > 1000000000) return false;
    out = static_cast<int>(v);
    return true;
}

bool parseDouble(const std::string& s, double& out) {
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end != s.c_str() && *end == '\0' && std::isfinite(out);
}

// Returns 0 on success, 1 on error, 2 if help was printed.
int parseArgs(int argc, char** argv, CliOptions& o) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto value = [&](std::string& v) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "error: " << a << " requires a value\n";
                return false;
            }
            v = argv[++i];
            return true;
        };
        std::string v;

        if (a == "-h" || a == "--help") { printUsage(argv[0]); return 2; }
        else if (a == "--version") { std::cout << kToolName << " " << kToolVersion << "\n"; return 2; }
        else if (a == "-o" || a == "--output") { if (!value(o.outputPath)) return 1; }
        else if (a == "-C" || a == "--repo") { if (!value(o.repo)) return 1; }
        else if (a == "--config") { if (!value(v)) return 1; }  // handled by loadConfiguration()
        else if (a == "--no-config") {}
        else if (a == "--write-config") { if (!value(o.writeConfigPath)) return 1; }
        else if (a == "-r" || a == "--range") { if (!value(o.query.range)) return 1; }
        else if (a == "-n" || a == "--max-count") {
            if (!value(v) || !parseInt(v, o.query.maxCount)) { std::cerr << "error: invalid --max-count\n"; return 1; }
        }
        else if (a == "--include-merges") o.query.includeMerges = true;
        else if (a == "--first-parent") {
            // Following only the mainline means merges carry their branch's work, so
            // they must be included (diffed against the first parent).
            o.query.firstParent = true;
            o.query.includeMerges = true;
        }
        else if (a == "--rule") {
            if (!value(v)) return 1;
            auto eq = v.find('=');
            RuleSpec rule;
            rule.id = v.substr(0, eq);
            if (eq == std::string::npos || !isValidRuleId(rule.id) || eq + 1 >= v.size()) {
                std::cerr << "error: --rule expects ID=REGEX, e.g. --rule 'tests=^\\s*TEST(_F)?\\('\n";
                return 1;
            }
            rule.label = rule.id;
            rule.pattern = v.substr(eq + 1);
            auto& rules = o.cfg.rules;
            auto it = std::find_if(rules.begin(), rules.end(), [&](const RuleSpec& r) { return r.id == rule.id; });
            if (it != rules.end()) { it->pattern = rule.pattern; it->method = "regex"; }  // flag overrides the file
            else rules.push_back(rule);
        }
        else if (a == "--verify-rules") o.verifyRules = true;
        else if (a == "--rule-timeout") {
            if (!value(v) || !parseDouble(v, o.ruleTimeout) || o.ruleTimeout < 0) {
                std::cerr << "error: --rule-timeout expects a number of seconds (0 = no limit)\n";
                return 1;
            }
        }
        else if (a == "--only-rule-hits" || a.rfind("--only-rule-hits=", 0) == 0) {
            o.onlyRuleHits = true;
            if (a.size() > 16) {
                std::stringstream ids(a.substr(17));
                std::string id;
                while (std::getline(ids, id, ',')) if (!id.empty()) o.hitRules.push_back(id);
            }
        }
        else if (a == "--no-seed") o.seed = false;
        else if (a == "-s" || a == "--only-source") o.cfg.onlySource = true;
        else if (a == "-e" || a == "--estimate") o.estimate = true;
        else if (a == "-i" || a == "--interactive") o.interactive = true;
        else if (a == "--rank-by") {
            if (!value(v)) return 1;
            if (v == "score") o.cfg.rankBy = RankBy::Score;
            else if (v == "impact") o.cfg.rankBy = RankBy::Impact;
            else if (v == "adjusted") o.cfg.rankBy = RankBy::Adjusted;
            else { std::cerr << "error: --rank-by must be score, impact or adjusted\n"; return 1; }
        }
        else if (a == "--shrink") {
            if (!value(v) || !parseDouble(v, o.cfg.shrink) || o.cfg.shrink < 0) { std::cerr << "error: invalid --shrink\n"; return 1; }
        }
        else if (a == "--samples") {
            if (!value(v) || !parseInt(v, o.estimateSamples) || o.estimateSamples < 1) {
                std::cerr << "error: invalid --samples\n"; return 1;
            }
        }
        else if (a == "--include") { if (!value(v)) return 1; o.cfg.includes.push_back(v); }
        else if (a == "--exclude") { if (!value(v)) return 1; o.cfg.excludes.push_back(v); }
        else if (a == "-k" || a == "--shingle-size") {
            if (!value(v) || !parseInt(v, o.cfg.analyzer.shingleSize) || o.cfg.analyzer.shingleSize < 1 || o.cfg.analyzer.shingleSize > 20) {
                std::cerr << "error: invalid --shingle-size\n"; return 1;
            }
        }
        else if (a == "--weights") {
            if (!value(v)) return 1;
            std::vector<double> w;
            std::stringstream ss(v);
            std::string part;
            double d;
            while (std::getline(ss, part, ',')) {
                if (!parseDouble(part, d) || d < 0) { std::cerr << "error: invalid --weights\n"; return 1; }
                w.push_back(d);
            }
            if (w.size() != 5 && w.size() != 6) {
                std::cerr << "error: --weights needs 5 or 6 comma-separated values\n";
                return 1;
            }
            if (w.size() == 6) o.cfg.analyzer.wToken = w[5];
            o.cfg.analyzer.wShingle = w[0]; o.cfg.analyzer.wLine = w[1]; o.cfg.analyzer.wVocabulary = w[2];
            o.cfg.analyzer.wCosine = w[3]; o.cfg.analyzer.wFile = w[4];
        }
        else if (a == "-z" || a == "--z-threshold") {
            if (!value(v) || !parseDouble(v, o.cfg.zThreshold)) { std::cerr << "error: invalid --z-threshold\n"; return 1; }
        }
        else if (a == "--small") {
            if (!value(v) || !parseInt(v, o.cfg.smallLines)) { std::cerr << "error: invalid --small\n"; return 1; }
        }
        else if (a == "-f" || a == "--format") {
            if (!value(v)) return 1;
            if (v == "table") o.format = OutputFormat::Table;
            else if (v == "csv") o.format = OutputFormat::Csv;
            else if (v == "json") o.format = OutputFormat::Json;
            else { std::cerr << "error: unknown format '" << v << "'\n"; return 1; }
        }
        else if (a == "-t" || a == "--top") {
            if (!value(v) || !parseInt(v, o.top)) { std::cerr << "error: invalid --top\n"; return 1; }
        }
        else if (a == "--fail-above") {
            if (!value(v) || !parseDouble(v, o.cfg.failAbove)) { std::cerr << "error: invalid --fail-above\n"; return 1; }
        }
        else { std::cerr << "error: unknown option '" << a << "' (see --help)\n"; return 1; }
    }
    return 0;
}

bool pathSelected(const CliOptions& o, const std::string& path) { return o.cfg.selects(path); }

std::vector<FileChange> filterChanges(const CliOptions& o, std::vector<FileChange> changes) {
    changes.erase(std::remove_if(changes.begin(), changes.end(),
                                 [&](const FileChange& c) { return !pathSelected(o, c.path); }),
                  changes.end());
    return changes;
}

// Determines the revision whose tree represents "the existing codebase" before
// the first analyzed commit. Empty when history starts at a root commit.
std::string seedRevision(const GitHistory& git, const CliOptions& o, const std::vector<CommitInfo>& commits) {
    const std::string& range = o.query.range;
    if (range.find("...") == std::string::npos) {
        auto dots = range.find("..");
        if (dots != std::string::npos && dots > 0) return git.resolve(range.substr(0, dots));
    }
    if (!commits.empty() && commits.front().parentCount > 0) return git.resolve(commits.front().sha + "^");
    return "";
}

std::string truncate(const std::string& s, size_t width) {
    if (s.size() <= width) return s;
    return width > 3 ? s.substr(0, width - 3) + "..." : s.substr(0, width);
}

std::string flags(const CommitResult& r, const CliOptions& o) {
    std::vector<std::string> f;
    if (r.baseline) f.push_back("BASELINE");
    if (!r.metrics.hasAdditions) f.push_back("NO-ADD");
    else if (r.metrics.meaningfulLines < o.cfg.smallLines) f.push_back("SMALL");
    if (r.outlier) f.push_back("OUTLIER");
    std::string out;
    for (size_t i = 0; i < f.size(); ++i) out += (i ? "," : "") + f[i];
    return out;
}

std::string csvField(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) { if (c == '"') out += '"'; out += c; }
    return out + "\"";
}


struct Summary {
    int scored = 0;
    double mean = 0, stddev = 0, median = 0, max = 0;  // of the --rank-by metric
    double scoreMean = 0;                               // of the raw score (shrinkage target)
};

bool isScored(const CommitResult& r) { return !r.baseline && r.metrics.hasAdditions; }

Summary computeStats(std::vector<CommitResult>& results, const CliOptions& o) {
    Summary s;
    for (const auto& r : results) if (isScored(r)) { s.scoreMean += r.metrics.score; ++s.scored; }
    if (s.scored == 0) {
        for (auto& r : results) r.adjusted = r.metrics.score;
        return s;
    }
    s.scoreMean /= s.scored;

    // Adjusted score: a commit with n meaningful lines counts as n observations of its
    // own score plus K observations of the repo mean, so one-liners stay near typical
    // while large commits keep (almost) their raw score.
    for (auto& r : results) {
        double n = r.metrics.meaningfulLines;
        r.adjusted = isScored(r) && n + o.cfg.shrink > 0
            ? (n * r.metrics.score + o.cfg.shrink * s.scoreMean) / (n + o.cfg.shrink)
            : r.metrics.score;
    }

    std::vector<double> values;
    for (const auto& r : results) if (isScored(r)) values.push_back(rankValue(r, o.cfg.rankBy));
    for (double v : values) s.mean += v;
    s.mean /= values.size();
    for (double v : values) s.stddev += (v - s.mean) * (v - s.mean);
    s.stddev = std::sqrt(s.stddev / values.size());
    std::sort(values.begin(), values.end());
    s.median = values.size() % 2 ? values[values.size() / 2]
                                 : (values[values.size() / 2 - 1] + values[values.size() / 2]) / 2.0;
    s.max = values.back();

    for (auto& r : results) {
        if (!isScored(r)) continue;
        r.zScore = s.stddev > 1e-9 ? (rankValue(r, o.cfg.rankBy) - s.mean) / s.stddev : 0.0;
        // Tiny commits are too noisy to call outliers.
        r.outlier = s.scored >= 3 && r.zScore >= o.cfg.zThreshold && r.metrics.meaningfulLines >= o.cfg.smallLines;
    }
    return s;
}

void printTable(const std::vector<CommitResult>& rows, const Summary& s, const CliOptions& o,
                size_t totalCommits, const std::string& seedRev, const std::vector<RuleReport>& rules,
                const std::vector<CommitResult>& all) {
    std::cout << std::fixed;
    std::cout << "Commit Divergence Report\n";
    std::cout << "  repository : " << o.repo << "\n";
    std::cout << "  config     : " << (o.configLoaded ? o.configPath : "built-in defaults") << "\n";
    std::cout << "  commits    : " << totalCommits << " analyzed";
    if (!seedRev.empty()) std::cout << " (codebase seeded from " << seedRev.substr(0, 10) << ")";
    std::cout << "\n";
    if (o.onlyRuleHits)
        std::cout << "  listing    : " << rows.size() << " commits meeting rule thresholds"
                  << (o.top > 0 ? " (top " + std::to_string(o.top) + ")" : "") << "\n";
    std::cout << "\n";

    std::cout << std::left << std::setw(9) << "COMMIT" << std::setw(11) << "DATE" << std::setw(15) << "AUTHOR"
              << std::right << std::setw(5) << "FILES" << std::setw(5) << "NEW" << std::setw(7) << "+ADD" << std::setw(7) << "-DEL"
              << std::setw(7) << "SHING" << std::setw(6) << "LINE" << std::setw(6) << "VOCAB"
              << std::setw(6) << "COS" << std::setw(6) << "FILE" << std::setw(6) << "TOKEN" << std::setw(7) << "SCORE"
              << std::setw(6) << "SIZE" << std::setw(6) << "BRDTH" << std::setw(7) << "IMPACT" << std::setw(6) << "ADJ"
              << "  " << std::left << std::setw(18) << "FLAGS" << "SUBJECT\n";
    std::cout << std::string(176, '-') << "\n";

    for (const auto& r : rows) {
        const auto& m = r.metrics;
        std::cout << std::left << std::setw(9) << r.commit.sha.substr(0, 8)
                  << std::setw(11) << r.commit.date.substr(0, 10)
                  << std::setw(15) << truncate(r.commit.author, 14)
                  << std::right << std::setw(5) << m.filesChanged << std::setw(5) << m.newFiles
                  << std::setw(7) << m.addedLines << std::setw(7) << m.removedLines
                  << std::setprecision(2)
                  << std::setw(7) << m.shingleNovelty << std::setw(6) << m.lineNovelty
                  << std::setw(6) << m.vocabularyNovelty << std::setw(6) << m.cosineSimilarity
                  << std::setw(6) << m.fileNovelty << std::setw(6) << m.tokenNovelty
                  << std::setprecision(1) << std::setw(7) << m.score
                  << std::setprecision(2) << std::setw(6) << m.size << std::setw(6) << m.breadth
                  << std::setprecision(1) << std::setw(7) << m.impact << std::setw(6) << r.adjusted
                  << "  " << std::left << std::setw(18) << flags(r, o)
                  << truncate(r.commit.subject, 50) << "\n";
    }

    std::cout << "\nSummary of " << rankByLabel(o.cfg.rankBy) << " (excluding baseline and deletion-only commits)\n";
    std::cout << std::setprecision(1)
              << "  scored commits : " << s.scored << "\n"
              << "  mean           : " << s.mean << "\n"
              << "  median         : " << s.median << "\n"
              << "  std deviation  : " << s.stddev << "\n"
              << "  max            : " << s.max << "\n";
    std::cout << "\nColumns: SHING/LINE/VOCAB/FILE are novelty ratios (1 = unseen); COS is cosine\n"
                 "similarity of token profiles (1 = identical). TOKEN is token novelty: how surprising the\n"
                 "added tokens are to a bigram model of the codebase (0-1). SCORE is the weighted composite.\n"
                 "SIZE (0-1) averages the change's log-relative line count and BRDTH, a weighted files-\n"
                 "touched count (new files outweigh edits, dissimilar new files most); IMPACT = SCORE x SIZE;\n"
                 "ADJ is SCORE shrunk toward the mean for small commits. Ranking/outliers use: "
              << rankByLabel(o.cfg.rankBy) << ".\n";

    if (rules.empty()) return;
    std::cout << "\nRules (matching lines added/removed per commit; HITS = commits meeting the rule's thresholds)\n";
    std::cout << "  " << std::left << std::setw(22) << "RULE" << std::right << std::setw(8) << "START"
              << std::setw(12) << "+INTRODUCED" << std::setw(10) << "-REMOVED" << std::setw(8) << "END"
              << std::setw(7) << "HITS"
              << "  " << std::left << std::setw(16) << "CHECK" << "MOST INTRODUCED BY\n";
    for (const auto& r : rules) {
        std::string check = "-";
        if (r.verified)
            check = r.treeTotal == r.end ? "tree " + std::to_string(r.treeTotal) + " ok"
                                         : "tree " + std::to_string(r.treeTotal) + " (" +
                                               (r.end > r.treeTotal ? "+" : "") + std::to_string(r.end - r.treeTotal) + ")";
        std::string top = "-";
        if (r.topCommit >= 0) {
            const auto& c = all[r.topCommit].commit;
            top = c.sha.substr(0, 8) + " +" + std::to_string(r.topAdded) + " " + truncate(c.subject, 40);
        }
        std::cout << "  " << std::left << std::setw(22) << truncate(r.spec.displayName() + " [" + r.spec.method + "]", 21)
                  << std::right << std::setw(8) << r.start << std::setw(12) << r.introduced << std::setw(10) << r.removed
                  << std::setw(8) << r.end << std::setw(7) << r.hits << "  " << std::left << std::setw(16) << check
                  << top << "\n";
    }
    for (const auto& w : ruleWarningsForReport) std::cout << "  warning: " << w << "\n";
    bool drift = false;
    for (const auto& r : rules) drift |= r.verified && r.treeTotal != r.end;
    if (drift)
        std::cout << "  Totals differ from the tree: lines that match only partly in a diff, constructs split\n"
                     "  across lines, or merged parallel history. --first-parent counts the mainline exactly.\n";
    else if (!o.verifyRules)
        std::cout << "  (--verify-rules recounts the final totals on the tree.)\n";
}

void printCsv(const std::vector<CommitResult>& rows, const CliOptions& o) {
    std::cout << "sha,date,author,subject,files_changed,new_files,added_lines,meaningful_lines,removed_lines,"
                 "shingle_novelty,line_novelty,vocabulary_novelty,cosine_similarity,file_novelty,token_novelty,token_bits,"
                 "score,codebase_lines,codebase_files,line_scale,breadth,size,impact,adjusted_score,z_score,flags";
    for (const auto& rule : o.cfg.rules)
        std::cout << ",rule_" << rule.id << "_added,rule_" << rule.id << "_removed,rule_" << rule.id << "_total";
    std::cout << "\n";
    std::cout << std::fixed << std::setprecision(4);
    for (const auto& r : rows) {
        const auto& m = r.metrics;
        std::cout << r.commit.sha << ',' << csvField(r.commit.date) << ',' << csvField(r.commit.author) << ','
                  << csvField(r.commit.subject) << ',' << m.filesChanged << ',' << m.newFiles << ',' << m.addedLines << ','
                  << m.meaningfulLines << ',' << m.removedLines << ',' << m.shingleNovelty << ','
                  << m.lineNovelty << ',' << m.vocabularyNovelty << ',' << m.cosineSimilarity << ','
                  << m.fileNovelty << ',' << m.tokenNovelty << ',' << m.tokenBits << ',' << m.score << ','
                  << m.codebaseLines << ',' << m.codebaseFiles << ','
                  << m.lineScale << ',' << m.breadth << ',' << m.size << ','
                  << m.impact << ',' << r.adjusted << ',' << r.zScore << ',' << csvField(flags(r, o));
        for (const auto& c : r.rules) std::cout << ',' << c.added << ',' << c.removed << ',' << c.total;
        std::cout << "\n";
    }
}

void printJson(const std::vector<CommitResult>& rows, const Summary& s, const CliOptions& o,
               const std::vector<CommitResult>& all, const std::string& seedRev,
               const std::vector<RuleReport>& rules, const GateResult& gate, const std::string& head) {
    auto& out = std::cout;
    const int exitCode = gate.passed() ? 0 : 3;
    auto flagList = [&](const CommitResult& r) {
        std::string list = "[";
        std::stringstream ss(flags(r, o));
        std::string f;
        bool first = true;
        while (std::getline(ss, f, ',')) { list += (first ? "" : ", ") + jsonString(f); first = false; }
        return list + "]";
    };
    out << "{\n"
        << "  \"schema_version\": " << kJsonSchemaVersion << ",\n"
        << "  \"tool\": {\"name\": " << jsonString(kToolName) << ", \"version\": " << jsonString(kToolVersion) << "},\n"
        << "  \"status\": " << jsonString(gate.passed() ? "pass" : "fail") << ",\n"
        << "  \"exit_code\": " << exitCode << ",\n"
        << "  \"repository\": " << jsonString(o.repo) << ",\n"
        << "  \"head\": " << (head.empty() ? "null" : jsonString(head)) << ",\n"
        << "  \"range\": " << (o.query.range.empty() ? "null" : jsonString(o.query.range)) << ",\n"
        << "  \"max_count\": " << (o.query.maxCount > 0 ? std::to_string(o.query.maxCount) : "null") << ",\n"
        << "  \"first_parent\": " << jsonBool(o.query.firstParent) << ",\n"
        << "  \"seed_revision\": " << (seedRev.empty() ? "null" : jsonString(seedRev)) << ",\n"
        << "  \"config\": " << (o.configLoaded ? jsonString(resolvedPath(o.configPath)) : "null") << ",\n"
        << "  \"commits_analyzed\": " << all.size() << ",\n"
        << "  \"commits_listed\": " << rows.size() << ",\n"
        << "  \"rank_by\": " << jsonString(rankByKeyword(o.cfg.rankBy)) << ",\n"
        << "  \"only_rule_hits\": " << jsonBool(o.onlyRuleHits) << ",\n";

    out << "  \"gate\": {\"enabled\": " << jsonBool(gate.enabled) << ", \"metric\": " << jsonString(rankByKeyword(o.cfg.rankBy))
        << ", \"threshold\": " << (gate.enabled ? jsonNumber(gate.threshold) : "null")
        << ", \"passed\": " << jsonBool(gate.passed()) << ", \"violations\": [";
    for (size_t k = 0; k < gate.violations.size(); ++k) {
        const CommitResult& r = all[gate.violations[k]];
        out << (k ? "," : "") << "\n    {\"sha\": " << jsonString(r.commit.sha) << ", \"subject\": " << jsonString(r.commit.subject)
            << ", \"value\": " << jsonNumber(rankValue(r, o.cfg.rankBy)) << "}";
    }
    out << (gate.violations.empty() ? "]},\n" : "\n  ]},\n");

    out << "  \"summary\": {\"metric\": " << jsonString(rankByKeyword(o.cfg.rankBy)) << ", \"scored\": " << s.scored
        << ", \"mean\": " << jsonNumber(s.mean) << ", \"median\": " << jsonNumber(s.median)
        << ", \"stddev\": " << jsonNumber(s.stddev) << ", \"max\": " << jsonNumber(s.max) << "},\n";

    out << "  \"settings\": {";
    bool firstSetting = true;
    for (const auto& f : configFields()) {
        out << (firstSetting ? "" : ", ") << jsonString(f.section + "." + f.key) << ": " << jsonString(f.get(o.cfg));
        firstSetting = false;
    }
    out << "},\n  \"commits\": [";
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        const auto& m = r.metrics;
        out << (i ? "," : "") << "\n    {"
            << "\"sha\": " << jsonString(r.commit.sha)
            << ", \"date\": " << jsonString(r.commit.date)
            << ", \"author\": " << jsonString(r.commit.author)
            << ", \"subject\": " << jsonString(r.commit.subject)
            << ", \"files_changed\": " << m.filesChanged
            << ", \"new_files\": " << m.newFiles
            << ", \"added_lines\": " << m.addedLines
            << ", \"meaningful_lines\": " << m.meaningfulLines
            << ", \"removed_lines\": " << m.removedLines
            << ", \"shingle_novelty\": " << jsonNumber(m.shingleNovelty)
            << ", \"line_novelty\": " << jsonNumber(m.lineNovelty)
            << ", \"vocabulary_novelty\": " << jsonNumber(m.vocabularyNovelty)
            << ", \"cosine_similarity\": " << jsonNumber(m.cosineSimilarity)
            << ", \"file_novelty\": " << jsonNumber(m.fileNovelty)
            << ", \"token_novelty\": " << jsonNumber(m.tokenNovelty)
            << ", \"token_bits\": " << jsonNumber(m.tokenBits)
            << ", \"score\": " << jsonNumber(m.score)
            << ", \"codebase_lines\": " << m.codebaseLines
            << ", \"codebase_files\": " << m.codebaseFiles
            << ", \"line_scale\": " << jsonNumber(m.lineScale)
            << ", \"breadth\": " << jsonNumber(m.breadth)
            << ", \"size\": " << jsonNumber(m.size)
            << ", \"impact\": " << jsonNumber(m.impact)
            << ", \"adjusted_score\": " << jsonNumber(r.adjusted)
            << ", \"z_score\": " << jsonNumber(r.zScore)
            << ", \"baseline\": " << jsonBool(r.baseline)
            << ", \"outlier\": " << jsonBool(r.outlier)
            << ", \"flags\": " << flagList(r);
        if (!r.rules.empty()) {
            out << ", \"rules\": {";
            for (size_t k = 0; k < r.rules.size() && k < o.cfg.rules.size(); ++k)
                out << (k ? ", " : "") << jsonString(o.cfg.rules[k].id) << ": {\"added\": " << r.rules[k].added
                    << ", \"removed\": " << r.rules[k].removed << ", \"total\": " << r.rules[k].total << "}";
            out << "}";
        }
        out << "}";
    }
    out << (rows.empty() ? "],\n" : "\n  ],\n") << "  \"rules\": [";
    for (size_t k = 0; k < rules.size(); ++k) {
        const auto& r = rules[k];
        out << (k ? "," : "") << "\n    {\"id\": " << jsonString(r.spec.id) << ", \"label\": "
            << jsonString(r.spec.displayName()) << ", \"method\": " << jsonString(r.spec.method)
            << ", \"pattern\": " << jsonString(r.spec.pattern) << ", \"start\": " << r.start
            << ", \"introduced\": " << r.introduced << ", \"removed\": " << r.removed << ", \"end\": " << r.end
            << ", \"min_added\": " << r.spec.minAdded << ", \"min_removed\": " << r.spec.minRemoved
            << ", \"hits\": " << r.hits
            << ", \"tree_total\": " << (r.verified ? std::to_string(r.treeTotal) : "null") << "}";
    }
    out << (rules.empty() ? "],\n" : "\n  ],\n") << "  \"warnings\": [";
    for (size_t k = 0; k < gWarnings.size(); ++k) out << (k ? ", " : "") << jsonString(gWarnings[k]);
    out << "]\n}\n";
}

// ------------------------------------------------------------------ estimation

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// Evenly spaced indices across [0, total), at most `samples` of them.
std::vector<size_t> sampleIndices(size_t total, size_t samples) {
    std::vector<size_t> idx;
    if (total == 0) return idx;
    size_t k = std::min(total, samples);
    // Midpoint of each of k equal strata, so neither end of the history is over-represented.
    for (size_t i = 0; i < k; ++i) idx.push_back(static_cast<size_t>((i + 0.5) * total / k));
    idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
    return idx;
}

struct PhaseEstimate {
    size_t items = 0;     // total work items (files or commits)
    size_t sampled = 0;
    double meanSec = 0;   // mean time per sampled item
    double estimate = 0;  // projected total seconds
    double low = 0, high = 0;  // ~95% range from the sample's standard error
};

PhaseEstimate project(size_t items, const std::vector<double>& times) {
    PhaseEstimate p;
    p.items = items;
    p.sampled = times.size();
    if (times.empty()) return p;
    for (double t : times) p.meanSec += t;
    p.meanSec /= times.size();
    double var = 0;
    for (double t : times) var += (t - p.meanSec) * (t - p.meanSec);
    double sd = times.size() > 1 ? std::sqrt(var / (times.size() - 1)) : 0.0;
    // Finite population correction: sampling everything leaves no uncertainty.
    double fpc = items > 1 ? std::sqrt(double(items - times.size()) / (items - 1)) : 0.0;
    double se = sd / std::sqrt(double(times.size())) * fpc;
    p.estimate = p.meanSec * items;
    p.low = std::max(0.0, (p.meanSec - 2 * se) * items);
    p.high = (p.meanSec + 2 * se) * items;
    return p;
}

// Projects the cost of all items from sampled (size, seconds) pairs with a least-squares
// fit seconds = a + b * size, so a few huge files cannot skew the per-item average.
PhaseEstimate projectBySize(const std::vector<size_t>& allSizes, const std::vector<size_t>& sampleSizes,
                            const std::vector<double>& times) {
    PhaseEstimate p = project(allSizes.size(), times);
    const size_t k = times.size();
    if (k < 3) return p;
    double mx = 0, my = 0;
    for (size_t i = 0; i < k; ++i) { mx += sampleSizes[i]; my += times[i]; }
    mx /= k; my /= k;
    double sxx = 0, sxy = 0;
    for (size_t i = 0; i < k; ++i) {
        sxx += (sampleSizes[i] - mx) * (sampleSizes[i] - mx);
        sxy += (sampleSizes[i] - mx) * (times[i] - my);
    }
    if (sxx <= 0) return p;
    double b = std::max(0.0, sxy / sxx);
    double a = std::max(0.0, my - b * mx);
    double totalBytes = 0, sse = 0;
    for (size_t s : allSizes) totalBytes += s;
    for (size_t i = 0; i < k; ++i) { double e = times[i] - (a + b * sampleSizes[i]); sse += e * e; }
    double residualSd = std::sqrt(sse / (k - 2));
    double n = allSizes.size();
    double fpc = n > 1 ? std::sqrt((n - k) / (n - 1)) : 0.0;
    double margin = 2 * residualSd * std::sqrt(n) * fpc;  // per-item noise accumulates as sqrt(n)
    p.estimate = a * n + b * totalBytes;
    p.meanSec = n > 0 ? p.estimate / n : 0;
    p.low = std::max(0.0, p.estimate - margin);
    p.high = p.estimate + margin;
    return p;
}

std::string humanDuration(double sec) {
    std::ostringstream out;
    out << std::fixed;
    if (sec < 1) out << std::setprecision(0) << sec * 1000 << " ms";
    else if (sec < 120) out << std::setprecision(1) << sec << " s";
    else if (sec < 7200) out << std::setprecision(1) << sec / 60 << " min";
    else out << std::setprecision(1) << sec / 3600 << " h";
    return out.str();
}

int runEstimate(const GitHistory& git, const CliOptions& o, const std::vector<CommitInfo>& commits,
                double listSeconds) {
    auto estimateStart = Clock::now();
    const size_t samples = static_cast<size_t>(o.estimateSamples);

    // Phase 1: seeding (one `git show` per selected file at the base revision).
    std::string seedRev = o.seed ? seedRevision(git, o, commits) : "";
    std::vector<double> seedTimes;
    std::vector<size_t> seedSizes, seedSampleSizes;
    size_t seedFiles = 0;
    if (!seedRev.empty()) {
        std::vector<std::string> files;
        for (const auto& [f, size] : git.listFilesWithSizes(seedRev)) {
            if (!pathSelected(o, f)) continue;
            files.push_back(f);
            seedSizes.push_back(size);
        }
        seedFiles = files.size();
        SimilarityAnalyzer scratch(o.cfg.analyzer);
        for (size_t i : sampleIndices(files.size(), samples)) {
            auto t0 = Clock::now();
            scratch.seedFile(files[i], git.fileContent(seedRev, files[i]));
            seedTimes.push_back(secondsSince(t0));
            seedSampleSizes.push_back(seedSizes[i]);
        }
    }

    // Phase 2: per-commit diff extraction + scoring + model update.
    // A root commit is typically a bulk import far larger than anything after it, so it
    // is timed exactly as its own stratum rather than extrapolated across the history.
    std::vector<double> commitTimes;
    size_t sampledLines = 0;
    double rootSeconds = 0;
    {
        SimilarityAnalyzer scratch(o.cfg.analyzer);
        auto timeCommit = [&](const CommitInfo& c) {
            auto t0 = Clock::now();
            auto changes = filterChanges(o, git.commitChanges(c.sha));
            auto m = scratch.score(changes);
            scratch.apply(changes);
            sampledLines += m.addedLines + m.removedLines;
            return secondsSince(t0);
        };
        size_t first = 0;
        if (commits.front().parentCount == 0) {
            rootSeconds = timeCommit(commits.front());
            first = 1;
        }
        for (size_t i : sampleIndices(commits.size() - first, samples))
            commitTimes.push_back(timeCommit(commits[first + i]));
    }

    PhaseEstimate seed = projectBySize(seedSizes, seedSampleSizes, seedTimes);
    PhaseEstimate work = project(commits.size() - (rootSeconds > 0 ? 1 : 0), commitTimes);
    double total = listSeconds + rootSeconds + seed.estimate + work.estimate;
    double low = listSeconds + rootSeconds + seed.low + work.low;
    double high = listSeconds + rootSeconds + seed.high + work.high;
    double spent = secondsSince(estimateStart);

    if (o.format == OutputFormat::Json) {
        std::cout << std::fixed << std::setprecision(4)
                  << "{\n  \"repository\": " << jsonString(o.repo) << ",\n"
                  << "  \"commits\": " << commits.size() << ",\n"
                  << "  \"seed_revision\": " << (seedRev.empty() ? "null" : jsonString(seedRev)) << ",\n"
                  << "  \"seed_files\": " << seedFiles << ",\n"
                  << "  \"list_seconds\": " << listSeconds << ",\n"
                  << "  \"root_commit_seconds\": " << rootSeconds << ",\n"
                  << "  \"seed\": {\"sampled\": " << seed.sampled << ", \"mean_seconds\": " << seed.meanSec
                  << ", \"estimate_seconds\": " << seed.estimate << "},\n"
                  << "  \"commits_phase\": {\"sampled\": " << work.sampled << ", \"mean_seconds\": " << work.meanSec
                  << ", \"estimate_seconds\": " << work.estimate << "},\n"
                  << "  \"estimate_seconds\": " << total << ",\n"
                  << "  \"range_seconds\": [" << low << ", " << high << "],\n"
                  << "  \"estimation_seconds\": " << spent << "\n}\n";
        return 0;
    }

    std::cout << std::fixed << std::setprecision(1);
    std::cout << "Commit Divergence Run Estimate\n"
              << "  repository     : " << o.repo << "\n"
              << "  commits        : " << commits.size() << (o.cfg.onlySource ? " (source files only)" : "") << "\n";
    if (!seedRev.empty())
        std::cout << "  seed revision  : " << seedRev.substr(0, 10) << " (" << seedFiles << " selected files)\n";
    std::cout << "\n"
              << "  " << std::left << std::setw(26) << "phase" << std::right << std::setw(8) << "items"
              << std::setw(9) << "sampled" << std::setw(12) << "per item" << std::setw(12) << "estimate" << "\n"
              << "  " << std::string(67, '-') << "\n";
    auto row = [](const std::string& name, const PhaseEstimate& p) {
        std::cout << "  " << std::left << std::setw(26) << name << std::right << std::setw(8) << p.items
                  << std::setw(9) << p.sampled << std::setw(12) << humanDuration(p.meanSec)
                  << std::setw(12) << humanDuration(p.estimate) << "\n";
    };
    std::cout << "  " << std::left << std::setw(26) << "list commits" << std::right << std::setw(8) << "-"
              << std::setw(9) << "-" << std::setw(12) << "-" << std::setw(12) << humanDuration(listSeconds) << "\n";
    if (!seedRev.empty()) row("seed codebase (per file)", seed);
    if (rootSeconds > 0)
        std::cout << "  " << std::left << std::setw(26) << "root commit (timed)" << std::right << std::setw(8) << 1
                  << std::setw(9) << 1 << std::setw(12) << humanDuration(rootSeconds)
                  << std::setw(12) << humanDuration(rootSeconds) << "\n";
    row("analyze (per commit)", work);
    std::cout << "\n  ESTIMATED TOTAL: ~" << humanDuration(total)
              << "  (likely " << humanDuration(low) << " - " << humanDuration(high) << ")\n"
              << "  estimation itself took " << humanDuration(spent) << "; timings assume a warm disk cache.\n";
    if (work.sampled > 0)
        std::cout << "  sampled commits averaged " << (sampledLines / (work.sampled + (rootSeconds > 0)))
                  << " changed lines each.\n";
    return 0;
}

// ------------------------------------------------------------------ replay

// Replays the selected commits through a fresh analyzer. In interactive mode the raw
// diffs and seed files are cached, so re-running with an edited configuration only
// re-scores in memory instead of asking git again.
class HistoryReplay {
public:
    HistoryReplay(const GitHistory& git, const std::vector<CommitInfo>& commits, std::string seedRev,
                  bool cache, bool progress)
        : git_(git), commits_(commits), seedRev_(std::move(seedRev)), cache_(cache), progress_(progress) {
        if (cache_) diffs_.resize(commits_.size());
        if (!seedRev_.empty()) seedFiles_ = git_.listFiles(seedRev_);
    }

    const std::string& seedRevision() const { return seedRev_; }

    // Rule problems met during the last run (skipped long lines, disabled rules).
    const std::vector<std::string>& ruleWarnings() const { return ruleWarnings_; }

    // Matching runs on a thread with a large stack so that deep regex recursion on
    // long lines cannot crash the process.
    std::vector<CommitResult> run(const DivergenceConfig& cfg, bool collectFiles) {
        std::vector<CommitResult> results;
        runWithLargeStack([&] { results = runOnThisThread(cfg, collectFiles); });
        return results;
    }

private:
    std::vector<CommitResult> runOnThisThread(const DivergenceConfig& cfg, bool collectFiles) {
        SimilarityAnalyzer analyzer(cfg.analyzer);
        std::string ruleError;
        const RuleSet rules = RuleSet::compile(cfg.rules, ruleError);  // validated on load
        std::vector<long long> totals(rules.size(), 0);
        if (!seedRev_.empty()) {
            if (progress_) std::cerr << "Seeding codebase from " << seedRev_.substr(0, 10)
                                     << " (" << seedFiles_.size() << " files)...\n";
            for (const auto& f : seedFiles_) {
                const bool scored = cfg.selects(f), counted = rules.anyAppliesTo(f);
                if (!scored && !counted) continue;
                const std::string content = seedContent(f);
                if (scored) analyzer.seedFile(f, content);
                for (size_t k = 0; k < rules.size(); ++k) totals[k] += rules.countFile(k, f, content);
            }
        }
        RuleContext ruleContext;
        ruleContext.fileAt = [this](const std::string& rev, const std::string& path) {
            return git_.fileContent(rev, path);
        };

        std::vector<CommitResult> results;
        results.reserve(commits_.size());
        for (size_t i = 0; i < commits_.size(); ++i) {
            if (progress_ && (i % 25 == 0))
                std::cerr << "\rAnalyzing commit " << (i + 1) << "/" << commits_.size() << std::flush;

            const std::vector<FileChange>& raw = diff(i);
            std::vector<FileChange> changes;
            for (const auto& fc : raw) if (cfg.selects(fc.path)) changes.push_back(fc);

            CommitResult r;
            r.commit = commits_[i];
            if (!rules.empty()) {
                // Rules see every changed file their own `paths` select, independent of
                // the score filters.
                ruleContext.commit = commits_[i].sha;
                auto deltas = rules.evaluate(raw, ruleContext);
                for (size_t k = 0; k < rules.size(); ++k) {
                    totals[k] += deltas[k].added - deltas[k].removed;
                    r.rules.push_back({deltas[k].added, deltas[k].removed, totals[k]});
                }
            }
            r.baseline = analyzer.model().empty();
            r.metrics = analyzer.score(changes);
            analyzer.apply(changes);
            if (collectFiles) {
                for (const auto& fc : changes) {
                    FileStat fs{fc.path, 0, 0};
                    for (const auto& b : fc.addedBlocks) fs.added += static_cast<int>(b.size());
                    for (const auto& b : fc.removedBlocks) fs.removed += static_cast<int>(b.size());
                    r.files.push_back(std::move(fs));
                }
            }
            results.push_back(std::move(r));
        }
        if (progress_) std::cerr << "\r" << std::string(40, ' ') << "\r";
        progress_ = false;  // later (interactive) re-runs draw their own status
        ruleWarnings_ = rules.runtimeWarnings();
        return results;
    }

    const std::vector<FileChange>& diff(size_t i) {
        if (!cache_) {
            scratch_ = git_.commitChanges(commits_[i].sha);
            return scratch_;
        }
        if (!diffs_[i]) diffs_[i] = git_.commitChanges(commits_[i].sha);
        return *diffs_[i];
    }

    std::string seedContent(const std::string& path) {
        if (!cache_) return git_.fileContent(seedRev_, path);
        auto it = seedCache_.find(path);
        if (it == seedCache_.end()) it = seedCache_.emplace(path, git_.fileContent(seedRev_, path)).first;
        return it->second;
    }

    const GitHistory& git_;
    const std::vector<CommitInfo>& commits_;
    std::string seedRev_;
    bool cache_;
    bool progress_;
    std::vector<std::string> seedFiles_;
    std::vector<std::optional<std::vector<FileChange>>> diffs_;
    std::vector<FileChange> scratch_;
    std::unordered_map<std::string, std::string> seedCache_;
    std::vector<std::string> ruleWarnings_;
};

std::vector<ChartCommit> toChart(std::vector<CommitResult>& results, const CliOptions& o) {
    std::vector<ChartCommit> chart;
    chart.reserve(results.size());
    for (auto& r : results) {
        ChartCommit c;
        c.commit = r.commit;
        c.metrics = r.metrics;
        c.zScore = r.zScore;
        c.baseline = r.baseline;
        c.outlier = r.outlier;
        c.adjusted = r.adjusted;
        c.flags = flags(r, o);
        c.files = std::move(r.files);
        c.rules = r.rules;
        chart.push_back(std::move(c));
    }
    return chart;
}

ChartMetric chartMetricFor(RankBy r) {
    return r == RankBy::Impact ? ChartMetric::Impact : r == RankBy::Adjusted ? ChartMetric::Adjusted : ChartMetric::Score;
}

// Finds and loads the configuration file before flags are applied, so flags win.
// Returns false (after printing errors) if an explicit or present file is invalid.
bool loadConfiguration(int argc, char** argv, CliOptions& o) {
    std::string repo = ".", explicitPath;
    bool skip = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if ((a == "-C" || a == "--repo") && i + 1 < argc) repo = argv[++i];
        else if (a == "--config" && i + 1 < argc) explicitPath = argv[++i];
        else if (a == "--no-config") skip = true;
    }
    o.configPath = explicitPath.empty() ? defaultConfigPath(repo) : explicitPath;
    if (explicitPath.empty() && (skip || access(o.configPath.c_str(), F_OK) != 0)) return true;

    std::vector<std::string> errors;
    if (!loadConfigFile(o.configPath, o.cfg, errors)) {
        std::cerr << "error: invalid configuration " << o.configPath << ":\n";
        for (const auto& e : errors) std::cerr << "  " << e << "\n";
        return false;
    }
    o.configLoaded = true;
    return true;
}

} // namespace

int run(int argc, char** argv);

int main(int argc, char** argv) {
    // Decide the report destination first, so option and config errors can also be
    // delivered as a JSON document when CI asked for JSON.
    for (int i = 1; i + 1 < argc; ++i) {
        std::string a = argv[i];
        if ((a == "-f" || a == "--format") && std::string(argv[i + 1]) == "json") gSink.json = true;
        if (a == "-o" || a == "--output") gSink.outputPath = argv[i + 1];
    }
    StderrTee tee(std::cerr.rdbuf());
    std::cerr.rdbuf(&tee);

    int rc = 1;
    // Last resort: anything unexpected becomes a clear message, not an abort.
    try {
        rc = run(argc, argv);
    } catch (const std::exception& e) {
        restoreTerminalNow();
        std::cerr << "error: " << e.what() << "\n";
    } catch (...) {
        restoreTerminalNow();
        std::cerr << "error: unexpected failure\n";
    }
    if (rc != 0 && gSink.json && !gSink.written) {
        auto errors = errorsFromStderr(tee.text());
        if (errors.empty()) errors.push_back("exited with status " + std::to_string(rc));
        emitReport(jsonErrorDocument(errors, rc));
    }
    std::cerr.rdbuf(tee.target());
    return rc;
}

int run(int argc, char** argv) {
    CliOptions opts;
    if (!loadConfiguration(argc, argv, opts)) return 1;
    int rc = parseArgs(argc, argv, opts);
    if (rc == 2) return 0;
    if (rc != 0) return 1;
    {
        // Report every broken rule at once (config rules were already checked per line
        // when the file was read; this also covers --rule flags).
        std::vector<std::string> ruleErrors;
        for (const auto& rule : opts.cfg.rules) {
            std::string error;
            if (!makeRuleMatcher(rule, error)) ruleErrors.push_back(error);
        }
        if (!ruleErrors.empty()) {
            for (const auto& e : ruleErrors) std::cerr << "error: " << e << "\n";
            std::cerr << "Rules use ECMAScript regular expressions matched against each line; "
                         "see the [rule.ID] section in the README.\n";
            return 1;
        }
        if (std::string problem = validateConfig(opts.cfg); !problem.empty()) {
            std::cerr << "error: " << problem << "\n";
            return 1;
        }
        for (const auto& rule : opts.cfg.rules)
            for (const auto& w : ruleWarnings(rule)) {
                std::cerr << "warning: " << w << "\n";
                gWarnings.push_back(w);
            }
    }
    if (!opts.writeConfigPath.empty()) {
        std::string error;
        if (!saveConfigFile(opts.writeConfigPath, opts.cfg, error)) {
            std::cerr << "error: " << error << "\n";
            return 1;
        }
        std::cerr << "Wrote configuration to " << resolvedPath(opts.writeConfigPath) << "\n";
        return 0;
    }

    std::vector<size_t> hitRules;
    if (opts.onlyRuleHits) {
        if (opts.cfg.rules.empty()) {
            std::cerr << "error: --only-rule-hits needs at least one rule ([rule.ID] in the config, or --rule)\n";
            return 1;
        }
        std::string error;
        hitRules = hitRuleIndexes(opts, error);
        if (!error.empty()) { std::cerr << "error: " << error << "\n"; return 1; }
    }

    GitHistory git(opts.repo);
    if (!git.isRepository()) {
        std::cerr << "error: '" << opts.repo << "' is not a git repository (or git is not installed)\n";
        return 1;
    }

    auto listStart = Clock::now();
    auto commits = git.listCommits(opts.query);
    double listSeconds = secondsSince(listStart);
    if (commits.empty()) {
        std::cerr << "error: no commits found"
                  << (opts.query.range.empty() ? "" : " in range '" + opts.query.range + "'") << "\n";
        return 1;
    }

    if (opts.estimate) return runEstimate(git, opts, commits, listSeconds);
    if (opts.interactive && (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))) {
        std::cerr << "error: --interactive needs a terminal on stdin and stdout\n";
        return 1;
    }

    // A single regex search that never finishes (catastrophic backtracking) cannot be
    // interrupted; the watchdog ends the run with an explanation instead of hanging.
    std::unique_ptr<RuleWatchdog> watchdog;
    if (!opts.cfg.rules.empty())
        watchdog = std::make_unique<RuleWatchdog>(opts.ruleTimeout, [](const std::string& message) {
            restoreTerminalNow();
            if (gSink.json) emitReport(jsonErrorDocument({message}, 2));
            std::fprintf(stderr, "\nerror: %s\n", message.c_str());
            std::fflush(stderr);
            std::_Exit(2);
        });

    const bool progress = isatty(STDERR_FILENO) && commits.size() > 50;
    HistoryReplay replay(git, commits, opts.seed ? seedRevision(git, opts, commits) : "",
                         /*cache=*/opts.interactive, progress);
    const std::string& seedRev = replay.seedRevision();

    std::vector<CommitResult> results = replay.run(opts.cfg, opts.interactive);
    Summary summary = computeStats(results, opts);

    if (opts.interactive) {
        ChartSummary chartSummary{opts.repo, summary.mean, summary.median, summary.stddev, summary.scored, {}};
        for (const auto& rule : opts.cfg.rules) chartSummary.ruleLabels.push_back(rule.displayName());
        std::vector<CommitResult> shown = results;
        if (opts.onlyRuleHits)
            shown.erase(std::remove_if(shown.begin(), shown.end(), [&](const CommitResult& r) {
                return !meetsRuleThresholds(r, opts, hitRules);
            }), shown.end());
        TerminalChart ui(toChart(shown, opts), chartSummary);
        if (!replay.ruleWarnings().empty()) {
            std::string msg = "Rule warnings: ";
            for (size_t k = 0; k < replay.ruleWarnings().size(); ++k) msg += (k ? " | " : "") + replay.ruleWarnings()[k];
            ui.showMessage(msg, true);
        }
        ui.setMetric(chartMetricFor(opts.cfg.rankBy));
        ui.enableConfig(opts.cfg, opts.configPath,
                        [&](const DivergenceConfig& cfg, std::vector<ChartCommit>& out) -> std::string {
                            CliOptions edited = opts;
                            edited.cfg = cfg;
                            auto rerun = replay.run(cfg, true);
                            computeStats(rerun, edited);
                            if (edited.onlyRuleHits)
                                rerun.erase(std::remove_if(rerun.begin(), rerun.end(), [&](const CommitResult& r) {
                                    return !meetsRuleThresholds(r, edited, hitRules);
                                }), rerun.end());
                            out = toChart(rerun, edited);
                            return "";
                        });
        return ui.run();
    }

    std::vector<RuleReport> ruleReports = buildRuleReports(opts.cfg, results);
    if (opts.verifyRules && !ruleReports.empty()) {
        // Recount every rule on the tree of the last analyzed commit with the same matcher.
        std::string error;
        RuleSet rules = RuleSet::compile(opts.cfg.rules, error);
        const std::string& tip = commits.back().sha;
        runWithLargeStack([&] {
            for (const auto& path : git.listFiles(tip)) {
                if (!rules.anyAppliesTo(path)) continue;
                const std::string content = git.fileContent(tip, path);
                for (size_t k = 0; k < rules.size(); ++k) ruleReports[k].treeTotal += rules.countFile(k, path, content);
            }
        });
        for (auto& r : ruleReports) r.verified = true;
    }

    std::vector<CommitResult> rows;
    for (const auto& r : results)
        if (!opts.onlyRuleHits || meetsRuleThresholds(r, opts, hitRules)) rows.push_back(r);
    if (opts.top > 0) {
        const RankBy by = opts.cfg.rankBy;
        std::stable_sort(rows.begin(), rows.end(), [by](const CommitResult& a, const CommitResult& b) {
            if (a.baseline != b.baseline) return !a.baseline;  // baseline scores are trivially 100
            return rankValue(a, by) > rankValue(b, by);
        });
        if (rows.size() > static_cast<size_t>(opts.top)) rows.resize(opts.top);
    }

    for (const auto& w : replay.ruleWarnings()) {
        std::cerr << "warning: " << w << "\n";
        gWarnings.push_back(w);
    }
    ruleWarningsForReport = replay.ruleWarnings();

    // The gate is decided before printing so the JSON report can carry its outcome.
    const auto& cfg = opts.cfg;
    GateResult gate;
    gate.enabled = cfg.failAbove >= 0;
    gate.threshold = cfg.failAbove;
    if (gate.enabled)
        for (size_t i = 0; i < results.size(); ++i)
            if (isScored(results[i]) && rankValue(results[i], cfg.rankBy) > cfg.failAbove) gate.violations.push_back(i);

    std::ostringstream report;
    std::streambuf* console = std::cout.rdbuf(report.rdbuf());
    switch (opts.format) {
        case OutputFormat::Table: printTable(rows, summary, opts, results.size(), seedRev, ruleReports, results); break;
        case OutputFormat::Csv: printCsv(rows, opts); break;
        case OutputFormat::Json:
            printJson(rows, summary, opts, results, seedRev, ruleReports, gate, commits.back().sha);
            break;
    }
    std::cout.rdbuf(console);
    if (!emitReport(report.str())) return 1;

    if (!gate.passed()) {
        const CommitResult& r = results[gate.violations.front()];
        std::cerr << "divergence check failed: " << gate.violations.size() << " commit"
                  << (gate.violations.size() == 1 ? "" : "s") << " above " << std::fixed << std::setprecision(1)
                  << cfg.failAbove << " (" << rankByLabel(cfg.rankBy) << "), first: " << r.commit.sha.substr(0, 10)
                  << " at " << rankValue(r, cfg.rankBy) << "\n";
        return 3;
    }
    return 0;
}
