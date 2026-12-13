#ifndef RULES_H
#define RULES_H

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "Config.h"
#include "GitHistory.h"

// Custom chart rules: count occurrences of a code construct (entry points, classes,
// test cases, ...) introduced and removed by each commit, and the running total.
//
// Matching is pluggable through RuleMatcher. The only method today is "regex", a
// line-based heuristic: each added line that matches counts +1, each removed line
// -1. A precise method (token- or syntax-tree-based) can be added later by
// implementing RuleMatcher and registering it in makeRuleMatcher(); everything
// else (config, replay, outputs, chart) works with any matcher.

struct RuleDelta {
    int added = 0;
    int removed = 0;
};

struct RuleCounts {
    int added = 0;          // matches introduced by the commit
    int removed = 0;        // matches removed by the commit
    long long total = 0;    // running total after the commit
};

// Information a matcher may use beyond the diff itself. The regex method ignores
// it; a precise method can read whole files before/after the change.
struct RuleContext {
    std::string commit;  // the commit being evaluated; its first parent is commit + "^"
    std::function<std::string(const std::string& rev, const std::string& path)> fileAt;
};

// Lines longer than this are not matched by the regex method: they are almost always
// minified or generated code, and very long lines make the (recursive) regex engine
// slow or exhaust its stack. Skipped lines are counted and reported.
constexpr size_t kMaxRuleLineLength = 20000;

class RuleMatcher {
public:
    virtual ~RuleMatcher() = default;
    // Lines this matcher declined to examine (e.g. over kMaxRuleLineLength).
    virtual long long skippedLines() const { return 0; }
    // Matches added and removed by one file's change in a commit.
    virtual RuleDelta countChange(const FileChange& change, const RuleContext& ctx) const = 0;
    // Matches in a whole file (to seed a range's starting total, or to verify totals).
    virtual int countFile(const std::string& path, const std::string& content) const = 0;
};

// Line-based regular-expression heuristic (ECMAScript syntax: \b \s \d \w, (a|b), ...).
// Counts matching lines, like `grep -c`. Known limits: constructs split across lines
// are missed, and matches inside comments or strings are counted.
class RegexRuleMatcher : public RuleMatcher {
public:
    RegexRuleMatcher(const std::string& pattern, bool ignoreCase);  // throws std::regex_error
    RuleDelta countChange(const FileChange& change, const RuleContext& ctx) const override;
    int countFile(const std::string& path, const std::string& content) const override;
    int countLines(const std::vector<std::string>& lines) const;
    long long skippedLines() const override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

// Static checks for patterns that are valid but probably wrong or dangerous (matches
// empty lines, nested quantifiers, redundant .*). Returns human-readable warnings.
std::vector<std::string> ruleWarnings(const RuleSpec& spec);

// What a rule is doing right now, for the watchdog. Updated around every regex search.
struct RuleActivity {
    std::atomic<long long> searchStartNs{0};  // steady-clock ns when the current search began; 0 = idle
    std::mutex mutex;                          // guards the strings below
    std::string rule, commit, path;
};
RuleActivity& ruleActivity();

// Stops the process with a clear message if one regex search runs longer than
// `seconds` (catastrophic backtracking cannot be interrupted any other way).
class RuleWatchdog {
public:
    RuleWatchdog(double seconds, std::function<void(const std::string& message)> onStuck);
    ~RuleWatchdog();
    RuleWatchdog(const RuleWatchdog&) = delete;
    RuleWatchdog& operator=(const RuleWatchdog&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Runs `fn` on a thread with a large stack (256 MB reserved) so deep regex recursion
// cannot crash the process; exceptions are rethrown in the caller.
void runWithLargeStack(const std::function<void()>& fn);

// Creates the matcher for a rule's method; returns nullptr and sets `error` if the
// method is unknown or the pattern is invalid (with a hint for common mistakes).
std::unique_ptr<RuleMatcher> makeRuleMatcher(const RuleSpec& spec, std::string& error);

// True when a commit's counts meet the rule's thresholds (--only-rule-hits).
inline bool ruleHit(const RuleSpec& spec, const RuleCounts& c) {
    return (spec.minAdded > 0 && c.added >= spec.minAdded) || (spec.minRemoved > 0 && c.removed >= spec.minRemoved);
}

// Ready-made rules written (commented out) into generated config files.
struct SampleRule {
    std::string description;
    RuleSpec spec;
};
const std::vector<SampleRule>& sampleRules();

// The compiled rules of a configuration.
class RuleSet {
public:
    RuleSet() = default;
    // Returns an empty set and sets `error` if any rule fails to compile.
    static RuleSet compile(const std::vector<RuleSpec>& specs, std::string& error);
    // Builds a set from ready-made matchers (custom/precise methods, tests).
    static RuleSet fromMatchers(std::vector<RuleSpec> specs, std::vector<std::shared_ptr<RuleMatcher>> matchers);

    size_t size() const { return specs_.size(); }
    bool empty() const { return specs_.empty(); }
    const RuleSpec& spec(size_t i) const { return specs_[i]; }

    bool appliesTo(size_t rule, const std::string& path) const;
    bool anyAppliesTo(const std::string& path) const;

    // Per-rule matches added/removed by one commit's file changes. Counts are netted per
    // file, so a match edited in place (removed and re-added in the same file) counts as
    // neither; the running total is unaffected by this.
    std::vector<RuleDelta> evaluate(const std::vector<FileChange>& changes, const RuleContext& ctx) const;
    int countFile(size_t rule, const std::string& path, const std::string& content) const;

    // Problems met while matching: a rule whose matcher throws is disabled for the rest
    // of the run (counts stop) instead of aborting the analysis.
    bool disabled(size_t rule) const { return !diag_->disabledReason[rule].empty(); }
    const std::string& disabledReason(size_t rule) const { return diag_->disabledReason[rule]; }
    long long skippedLines(size_t rule) const { return matchers_[rule]->skippedLines(); }
    // One line per problem, e.g. "rule 'tests': skipped 3 lines longer than 20000 characters".
    std::vector<std::string> runtimeWarnings() const;

private:
    struct Diagnostics { std::vector<std::string> disabledReason; };
    void fail(size_t rule, const std::string& reason) const;

    std::vector<RuleSpec> specs_;
    std::vector<std::shared_ptr<RuleMatcher>> matchers_;
    std::shared_ptr<Diagnostics> diag_ = std::make_shared<Diagnostics>();
};

#endif // RULES_H
