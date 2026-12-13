#include "Config.h"
#include "Rules.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fnmatch.h>
#include <fstream>
#include <map>
#include <sstream>
#include <unistd.h>

namespace {

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

std::string formatNumber(double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", v);
    return buf;
}

std::string parseNumber(const std::string& text, double lo, double hi, double& out) {
    std::string t = trim(text);
    char* end = nullptr;
    double v = std::strtod(t.c_str(), &end);
    if (t.empty() || end != t.c_str() + t.size() || !std::isfinite(v)) return "expected a number";
    if (v < lo || v > hi) return "must be between " + formatNumber(lo) + " and " + formatNumber(hi);
    out = v;
    return "";
}

std::string parseInteger(const std::string& text, long lo, long hi, int& out) {
    std::string t = trim(text);
    char* end = nullptr;
    long v = std::strtol(t.c_str(), &end, 10);
    if (t.empty() || end != t.c_str() + t.size()) return "expected a whole number";
    if (v < lo || v > hi) return "must be between " + std::to_string(lo) + " and " + std::to_string(hi);
    out = static_cast<int>(v);
    return "";
}

std::string parseBool(const std::string& text, bool& out) {
    std::string t = lower(trim(text));
    if (t == "true" || t == "yes" || t == "on" || t == "1") { out = true; return ""; }
    if (t == "false" || t == "no" || t == "off" || t == "0") { out = false; return ""; }
    return "expected true or false";
}

std::vector<std::string> parseList(const std::string& text) {
    std::vector<std::string> items;
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item = trim(item);
        if (!item.empty()) items.push_back(item);
    }
    return items;
}

std::string joinList(const std::vector<std::string>& items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) out += (i ? ", " : "") + items[i];
    return out;
}

// Field builders ------------------------------------------------------------

std::string numberRange(double lo, double hi) {
    return "number from " + formatNumber(lo) + " to " + formatNumber(hi) + " (decimals allowed)";
}

ConfigField numberField(std::string section, std::string key, std::string help, double lo, double hi,
                        double DivergenceConfig::*member) {
    return {std::move(section), std::move(key), std::move(help),
            [member](const DivergenceConfig& c) { return formatNumber(c.*member); },
            [member, lo, hi](DivergenceConfig& c, const std::string& v) { return parseNumber(v, lo, hi, c.*member); },
            numberRange(lo, hi), {}};
}

ConfigField analyzerNumber(std::string section, std::string key, std::string help, double lo, double hi,
                           double AnalyzerOptions::*member) {
    return {std::move(section), std::move(key), std::move(help),
            [member](const DivergenceConfig& c) { return formatNumber(c.analyzer.*member); },
            [member, lo, hi](DivergenceConfig& c, const std::string& v) {
                return parseNumber(v, lo, hi, c.analyzer.*member);
            },
            numberRange(lo, hi), {}};
}

ConfigField listField(std::string section, std::string key, std::string help,
                      std::vector<std::string> DivergenceConfig::*member, bool extensions = false) {
    return {std::move(section), std::move(key), std::move(help),
            [member](const DivergenceConfig& c) { return joinList(c.*member); },
            [member, extensions](DivergenceConfig& c, const std::string& v) -> std::string {
                auto items = parseList(v);
                if (extensions) {
                    for (auto& e : items) {
                        if (e.find('/') != std::string::npos) return "'" + e + "' must be an extension or file name";
                        if (e[0] == '.') e = lower(e);
                    }
                }
                c.*member = std::move(items);
                return "";
            },
            extensions ? "comma-separated list of extensions starting with '.' (.vue) or file names (Makefile); empty = none"
                       : "comma-separated glob patterns (* ? [..]), matched on full path or file name; empty = none",
            {}};
}

std::vector<ConfigField> buildFields() {
    std::vector<ConfigField> f;

    f.push_back({"scoring", "shingle_size", "Token k-gram size for structural similarity (1-20)",
                 [](const DivergenceConfig& c) { return std::to_string(c.analyzer.shingleSize); },
                 [](DivergenceConfig& c, const std::string& v) { return parseInteger(v, 1, 20, c.analyzer.shingleSize); },
                 "whole number from 1 to 20 (larger = stricter structural matching)", {}});
    f.push_back(analyzerNumber("scoring", "weight_shingle", "Score weight: share of added token k-grams never seen before",
                               0, 100, &AnalyzerOptions::wShingle));
    f.push_back(analyzerNumber("scoring", "weight_line", "Score weight: share of added lines that do not exist yet",
                               0, 100, &AnalyzerOptions::wLine));
    f.push_back(analyzerNumber("scoring", "weight_vocabulary", "Score weight: share of identifiers never seen before",
                               0, 100, &AnalyzerOptions::wVocabulary));
    f.push_back(analyzerNumber("scoring", "weight_cosine", "Score weight: 1 - cosine similarity of token profiles",
                               0, 100, &AnalyzerOptions::wCosine));
    f.push_back(analyzerNumber("scoring", "weight_file", "Score weight: new file types / new files of unfamiliar content",
                               0, 100, &AnalyzerOptions::wFile));
    f.push_back(analyzerNumber("scoring", "weight_token",
                               "Score weight: token novelty (how surprising added tokens are); 0 = shown only",
                               0, 100, &AnalyzerOptions::wToken));

    f.push_back(analyzerNumber("size", "line_share", "Share of SIZE from the line scale; the rest is breadth (0-1)",
                               0, 1, &AnalyzerOptions::sizeLineShare));
    f.push_back(analyzerNumber("size", "file_weight_modified", "Breadth weight of an edited or deleted file",
                               0, 100, &AnalyzerOptions::fileWeightModified));
    f.push_back(analyzerNumber("size", "file_weight_renamed", "Breadth weight of a pure rename/move",
                               0, 100, &AnalyzerOptions::fileWeightRenamed));
    f.push_back(analyzerNumber("size", "file_weight_new", "Breadth weight of a new file that mirrors existing code",
                               0, 100, &AnalyzerOptions::fileWeightNewBase));
    f.push_back(analyzerNumber("size", "file_weight_new_novel", "Extra breadth weight for a new file of entirely unseen content",
                               0, 100, &AnalyzerOptions::fileWeightNewNovel));

    f.push_back({"ranking", "rank_by", "Value used for ranking, outliers and fail_above: score, impact or adjusted",
                 [](const DivergenceConfig& c) { return std::string(rankByKeyword(c.rankBy)); },
                 [](DivergenceConfig& c, const std::string& v) -> std::string {
                     std::string t = lower(trim(v));
                     if (t == "score") c.rankBy = RankBy::Score;
                     else if (t == "impact") c.rankBy = RankBy::Impact;
                     else if (t == "adjusted") c.rankBy = RankBy::Adjusted;
                     else return "expected score, impact or adjusted";
                     return "";
                 },
                 "one of: score (how different), impact (score x size), adjusted (score, small commits shrunk)",
                 {"score", "impact", "adjusted"}});
    f.push_back(numberField("ranking", "shrink", "Pseudo-lines pulling small commits toward the mean (adjusted score)",
                            0, 1e6, &DivergenceConfig::shrink));
    f.push_back(numberField("ranking", "z_threshold", "Flag commits as OUTLIER at or above this z-score",
                            -100, 100, &DivergenceConfig::zThreshold));
    f.push_back({"ranking", "small_lines", "Commits with fewer meaningful lines are SMALL and never OUTLIER",
                 [](const DivergenceConfig& c) { return std::to_string(c.smallLines); },
                 [](DivergenceConfig& c, const std::string& v) { return parseInteger(v, 0, 1000000, c.smallLines); },
                 "whole number from 0 to 1000000", {}});
    f.push_back(numberField("ranking", "fail_above", "Exit with status 3 if a commit's rank value exceeds this (-1 = off)",
                            -1, 100, &DivergenceConfig::failAbove));
    f.back().range = "number from 0 to 100, or -1 to disable the check";

    f.push_back({"filters", "only_source", "Only analyze source code files (true/false)",
                 [](const DivergenceConfig& c) { return std::string(c.onlySource ? "true" : "false"); },
                 [](DivergenceConfig& c, const std::string& v) { return parseBool(v, c.onlySource); },
                 "true or false (also yes/no, on/off, 1/0)", {"true", "false"}});
    f.push_back(listField("filters", "source_extensions",
                          "Extra source types for only_source: extensions (.vue) or file names (Makefile)",
                          &DivergenceConfig::sourceExtensions, true));
    f.push_back(listField("filters", "include", "Comma-separated globs of paths to keep (also kept with only_source)",
                          &DivergenceConfig::includes));
    f.push_back(listField("filters", "exclude", "Comma-separated globs of paths to ignore, e.g. *.csv, third_party/*",
                          &DivergenceConfig::excludes));
    return f;
}

bool globMatch(const std::string& pattern, const std::string& path) { return pathMatchesGlob(pattern, path); }

// Sets one key of a [rule.<id>] section; returns an error message or "".
std::string setRuleKey(RuleSpec& rule, const std::string& key, const std::string& value) {
    if (key == "label") rule.label = value;
    else if (key == "method") rule.method = lower(value);
    else if (key == "pattern") rule.pattern = value;
    else if (key == "paths") rule.paths = parseList(value);
    else if (key == "ignore_case") return parseBool(value, rule.ignoreCase);
    else if (key == "min_added") return parseInteger(value, 0, 1000000, rule.minAdded);
    else if (key == "min_removed") return parseInteger(value, 0, 1000000, rule.minRemoved);
    else return "unknown key '" + key + "' in [rule." + rule.id +
                "] (expected label, method, pattern, paths, ignore_case, min_added, min_removed)";
    return "";
}

} // namespace

bool pathMatchesGlob(const std::string& pattern, const std::string& path) {
    if (fnmatch(pattern.c_str(), path.c_str(), 0) == 0) return true;
    auto slash = path.find_last_of('/');
    return slash != std::string::npos && fnmatch(pattern.c_str(), path.c_str() + slash + 1, 0) == 0;
}

bool isValidRuleId(const std::string& id) {
    return !id.empty() && std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

const char* rankByKeyword(RankBy r) {
    return r == RankBy::Impact ? "impact" : r == RankBy::Adjusted ? "adjusted" : "score";
}

const char* rankByLabel(RankBy r) {
    return r == RankBy::Impact ? "impact" : r == RankBy::Adjusted ? "adjusted score" : "score";
}

bool DivergenceConfig::isSource(const std::string& path) const {
    if (similarity::isSourceFile(path)) return true;
    if (sourceExtensions.empty()) return false;
    const std::string ext = similarity::fileExtension(path);  // ".ext" lowercased, or the file name
    return std::find(sourceExtensions.begin(), sourceExtensions.end(), ext) != sourceExtensions.end();
}

bool DivergenceConfig::selects(const std::string& path) const {
    for (const auto& g : excludes) if (globMatch(g, path)) return false;
    if (includes.empty() && !onlySource) return true;
    if (onlySource && isSource(path)) return true;
    for (const auto& g : includes) if (globMatch(g, path)) return true;
    return false;
}

bool DivergenceConfig::operator==(const DivergenceConfig& other) const {
    for (const auto& f : configFields())
        if (f.get(*this) != f.get(other)) return false;
    return rules == other.rules;
}

const std::vector<ConfigField>& configFields() {
    static const std::vector<ConfigField> fields = buildFields();
    return fields;
}

const ConfigField* findConfigField(const std::string& section, const std::string& key) {
    for (const auto& f : configFields())
        if (f.section == section && f.key == key) return &f;
    return nullptr;
}

std::string validateConfig(const DivergenceConfig& c) {
    const auto& a = c.analyzer;
    if (a.wShingle + a.wLine + a.wVocabulary + a.wCosine + a.wFile + a.wToken <= 0)
        return "at least one scoring weight must be greater than 0";
    if (a.maxFileWeight() <= 0) return "at least one size file weight must be greater than 0";
    for (size_t i = 0; i < c.rules.size(); ++i) {
        for (size_t j = 0; j < i; ++j)
            if (c.rules[j].id == c.rules[i].id) return "rule '" + c.rules[i].id + "' is defined twice";
        std::string error;
        if (!makeRuleMatcher(c.rules[i], error)) return error;
        if (c.rules[i].minAdded <= 0 && c.rules[i].minRemoved <= 0)
            return "rule '" + c.rules[i].id + "': min_added or min_removed must be at least 1";
    }
    return "";
}

std::vector<std::string> parseConfig(const std::string& text, DivergenceConfig& cfg) {
    std::vector<std::string> errors;
    std::string section;
    std::map<std::string, int> ruleSectionLine;  // id -> line of its [rule.id] header in this text
    std::map<std::string, int> rulePatternLine;  // id -> line of its pattern key
    std::istringstream in(text);
    std::string raw;
    int lineNo = 0;
    while (std::getline(in, raw)) {
        ++lineNo;
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        auto err = [&](const std::string& msg) { errors.push_back("line " + std::to_string(lineNo) + ": " + msg); };

        if (line.front() == '[') {
            if (line.back() != ']') { err("malformed section header"); continue; }
            std::string name = trim(line.substr(1, line.size() - 2));
            if (lower(name).rfind("rule.", 0) == 0) {
                std::string id = name.substr(5);
                if (!isValidRuleId(id)) { err("invalid rule id '" + id + "' (use letters, digits, _ and -)"); section = "!"; continue; }
                if (ruleSectionLine.count(id)) {
                    err("[rule." + id + "] is already defined on line " + std::to_string(ruleSectionLine[id]) +
                        "; merge the two sections or rename one");
                    section = "!";
                    continue;
                }
                ruleSectionLine[id] = lineNo;
                section = "rule." + id;
                auto it = std::find_if(cfg.rules.begin(), cfg.rules.end(), [&](const RuleSpec& r) { return r.id == id; });
                if (it == cfg.rules.end()) { RuleSpec r; r.id = id; cfg.rules.push_back(r); }
                continue;
            }
            section = lower(name);
            bool known = std::any_of(configFields().begin(), configFields().end(),
                                     [&](const ConfigField& f) { return f.section == section; });
            if (!known) err("unknown section [" + section + "]");
            continue;
        }
        auto eq = line.find('=');
        if (eq == std::string::npos) { err("expected 'key = value'"); continue; }
        std::string key = lower(trim(line.substr(0, eq)));
        std::string value = trim(line.substr(eq + 1));
        if (section == "!") continue;  // inside a rejected section: already reported
        if (section.rfind("rule.", 0) == 0) {
            const std::string id = section.substr(5);
            auto it = std::find_if(cfg.rules.begin(), cfg.rules.end(), [&](const RuleSpec& r) { return r.id == id; });
            std::string problem = setRuleKey(*it, key, value);
            if (!problem.empty()) err(problem);
            if (key == "pattern") rulePatternLine[id] = lineNo;
            continue;
        }
        const ConfigField* field = findConfigField(section, key);
        if (!field) {
            err("unknown key '" + key + "'" + (section.empty() ? " (outside any section)" : " in [" + section + "]"));
            continue;
        }
        std::string problem = field->set(cfg, value);
        if (!problem.empty()) err(key + ": " + problem);
    }
    // Check every rule defined in this text, so all broken rules are reported at once,
    // each with the line of its pattern (or its section header).
    for (const auto& rule : cfg.rules) {
        auto header = ruleSectionLine.find(rule.id);
        if (header == ruleSectionLine.end()) continue;  // defined elsewhere (e.g. an earlier file)
        auto patternLine = rulePatternLine.find(rule.id);
        const int at = patternLine != rulePatternLine.end() ? patternLine->second : header->second;
        std::string error;
        if (!makeRuleMatcher(rule, error)) errors.push_back("line " + std::to_string(at) + ": " + error);
        else if (rule.minAdded <= 0 && rule.minRemoved <= 0)
            errors.push_back("line " + std::to_string(header->second) + ": rule '" + rule.id +
                             "': min_added or min_removed must be at least 1");
    }
    // Report in file order (per-line problems and per-rule checks are found in two passes).
    auto lineOf = [](const std::string& e) { return e.rfind("line ", 0) == 0 ? std::atoi(e.c_str() + 5) : 1 << 30; };
    std::stable_sort(errors.begin(), errors.end(),
                     [&](const std::string& a, const std::string& b) { return lineOf(a) < lineOf(b); });
    if (errors.empty()) {
        std::string problem = validateConfig(cfg);
        if (!problem.empty()) errors.push_back(problem);
    }
    return errors;
}

std::string ruleBlock(const RuleSpec& r) {
    std::ostringstream out;
    out << "[rule." << r.id << "]\n"
        << "label = " << r.label << "\n"
        << "method = " << r.method << "\n"
        << "pattern = " << r.pattern << "\n"
        << "paths = " << joinList(r.paths) << "\n"
        << "ignore_case = " << (r.ignoreCase ? "true" : "false") << "\n"
        << "min_added = " << r.minAdded << "\n"
        << "min_removed = " << r.minRemoved << "\n";
    return out.str();
}

std::string serializeConfig(const DivergenceConfig& cfg) {
    std::ostringstream out;
    out << "# CommitDivergence configuration\n"
           "# Format: [section] headers and `key = value` lines; '#' starts a comment.\n"
           "# Missing keys use built-in defaults. Command-line flags override this file.\n";
    std::string section;
    for (const auto& f : configFields()) {
        if (f.section != section) {
            section = f.section;
            out << "\n[" << section << "]\n";
        }
        out << "# " << f.help << "\n# Allowed: " << f.range << "\n" << f.key << " = " << f.get(cfg) << "\n";
    }

    out << "\n# Custom chart rules count a code construct across history (introduced, removed,\n"
           "# running total). method = regex is a line-based heuristic: each added line matching\n"
           "# `pattern` (ECMAScript regex) counts +1, each removed one -1. `paths` limits files.\n"
           "# min_added / min_removed set the thresholds used by --only-rule-hits.\n"
           "#\n"
           "# Sample rules: to enable one, copy its block and remove the leading \"# \".\n";
    for (const auto& sample : sampleRules()) {
        out << "#\n# " << sample.description << "\n";
        std::istringstream block(ruleBlock(sample.spec));
        std::string line;
        while (std::getline(block, line)) out << "# " << line << "\n";
    }
    for (const auto& r : cfg.rules) out << "\n" << ruleBlock(r);
    return out.str();
}

bool loadConfigFile(const std::string& path, DivergenceConfig& cfg, std::vector<std::string>& errors) {
    std::ifstream in(path);
    if (!in) {
        errors.push_back("cannot read " + path);
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    DivergenceConfig parsed = cfg;  // only commit a fully valid file
    errors = parseConfig(ss.str(), parsed);
    if (!errors.empty()) return false;
    cfg = parsed;
    return true;
}

bool saveConfigFile(const std::string& path, const DivergenceConfig& cfg, std::string& error) {
    std::string problem = validateConfig(cfg);
    if (!problem.empty()) { error = problem; return false; }
    const std::string tmp = path + ".tmp" + std::to_string(getpid());
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) { error = "cannot write " + tmp; return false; }
        out << serializeConfig(cfg);
        out.flush();
        if (!out) { error = "write failed for " + tmp; std::remove(tmp.c_str()); return false; }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        error = "cannot replace " + path;
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

std::string resolvedPath(const std::string& path) {
    std::error_code ec;
    auto resolved = std::filesystem::weakly_canonical(std::filesystem::absolute(path, ec), ec);
    return ec ? path : resolved.string();
}

std::string defaultConfigPath(const std::string& repo) {
    if (repo.empty() || repo == ".") return kConfigFileName;
    return repo + (repo.back() == '/' ? "" : "/") + kConfigFileName;
}
