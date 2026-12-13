#ifndef CONFIG_H
#define CONFIG_H

#include <functional>
#include <string>
#include <vector>
#include "SimilarityAnalyzer.h"

// Which per-commit value drives ranking (--top), z-scores/outliers and --fail-above.
enum class RankBy { Score, Impact, Adjusted };

const char* rankByKeyword(RankBy r);  // "score" | "impact" | "adjusted"
const char* rankByLabel(RankBy r);    // human-readable name

// A custom chart rule (see Rules.h): counts a code construct across history.
// Configured as a [rule.<id>] section.
struct RuleSpec {
    std::string id;                  // [A-Za-z0-9_-]+, from the section name
    std::string label;               // shown in reports and the chart (defaults to id)
    std::string method = "regex";    // matching method; only "regex" exists today
    std::string pattern;             // for regex: ECMAScript syntax, matched per line
    std::vector<std::string> paths;  // glob patterns; empty = every file
    bool ignoreCase = false;
    // Thresholds for --only-rule-hits: a commit "hits" the rule when it introduces at
    // least min_added matches, or (if min_removed > 0) removes at least min_removed.
    int minAdded = 1;
    int minRemoved = 0;

    std::string displayName() const { return label.empty() ? id : label; }
    bool operator==(const RuleSpec& o) const {
        return id == o.id && label == o.label && method == o.method && pattern == o.pattern &&
               paths == o.paths && ignoreCase == o.ignoreCase && minAdded == o.minAdded &&
               minRemoved == o.minRemoved;
    }
};

// Every customizable rule of the divergence analysis. Built-in defaults are the
// member initializers; a config file and then command-line flags override them.
struct DivergenceConfig {
    AnalyzerOptions analyzer;

    RankBy rankBy = RankBy::Score;
    double shrink = 8.0;       // pseudo-lines pulling small commits toward the mean
    double zThreshold = 2.0;   // flag OUTLIER at or above this z-score
    int smallLines = 3;        // fewer meaningful lines => SMALL, never OUTLIER
    double failAbove = -1.0;   // CI gate; negative disables it

    bool onlySource = false;
    std::vector<std::string> sourceExtensions;  // extra entries treated as source code
    std::vector<std::string> includes;          // glob patterns
    std::vector<std::string> excludes;          // glob patterns

    std::vector<RuleSpec> rules;                // custom chart rules, in file order

    // Path filter combining exclude, only-source (+ extra extensions) and include rules.
    bool selects(const std::string& path) const;
    bool isSource(const std::string& path) const;

    bool operator==(const DivergenceConfig& other) const;
    bool operator!=(const DivergenceConfig& other) const { return !(*this == other); }
};

// One editable setting. The same table drives file parsing, file writing and the
// interactive editor, so they can never disagree about names, help or validation.
struct ConfigField {
    std::string section;
    std::string key;
    std::string help;
    std::function<std::string(const DivergenceConfig&)> get;
    // Parses and stores `value`; returns an error message, or "" on success.
    std::function<std::string(DivergenceConfig&, const std::string&)> set;
    // Human-readable description of the allowed values, e.g. "number from 0 to 100".
    std::string range;
    // For fields with a fixed set of values (booleans, enums): the options in order.
    std::vector<std::string> choices;
};

const std::vector<ConfigField>& configFields();
const ConfigField* findConfigField(const std::string& section, const std::string& key);

// Cross-field checks (e.g. not all score weights zero). Returns "" when valid.
std::string validateConfig(const DivergenceConfig& cfg);

// INI-style text: "[section]" headers, "key = value" lines, '#' or ';' comments.
// Parsing starts from `cfg`'s current values; returns errors as "line N: message".
std::vector<std::string> parseConfig(const std::string& text, DivergenceConfig& cfg);
// The "[rule.<id>]" section text for one rule, as written by serializeConfig().
std::string ruleBlock(const RuleSpec& rule);
std::string serializeConfig(const DivergenceConfig& cfg);

// File helpers. Saving writes a temp file and renames it into place.
bool loadConfigFile(const std::string& path, DivergenceConfig& cfg, std::vector<std::string>& errors);
bool saveConfigFile(const std::string& path, const DivergenceConfig& cfg, std::string& error);

constexpr const char* kConfigFileName = ".commit-divergence.conf";

// Glob match on the full path or the file name (fnmatch semantics).
bool pathMatchesGlob(const std::string& pattern, const std::string& path);
// Valid rule ids: letters, digits, '_' and '-'.
bool isValidRuleId(const std::string& id);
std::string defaultConfigPath(const std::string& repo);
// Absolute, normalized form of `path` with symlinks resolved as far as the path exists
// (e.g. "../repo/./x.conf" -> "/home/me/repo/x.conf"). Used whenever a path is shown.
std::string resolvedPath(const std::string& path);

#endif // CONFIG_H
