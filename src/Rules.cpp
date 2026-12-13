#include "Rules.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <pthread.h>
#include <regex>
#include <sstream>
#include <thread>

namespace {
long long nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool contains(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

// Turns std::regex's terse messages into something actionable for common mistakes:
// the engine is ECMAScript, which lacks several Perl/Python/PCRE features.
std::string explainRegexError(const std::string& pattern, const std::string& what) {
    std::string hint;
    if (contains(pattern, "(?<=") || contains(pattern, "(?<!"))
        hint = "lookbehind (?<= / (?<! is not supported; match the preceding text as part of the pattern instead";
    else if (contains(pattern, "(?i") || contains(pattern, "(?m") || contains(pattern, "(?s") || contains(pattern, "(?x"))
        hint = "inline flags like (?i) are not supported; use ignore_case = true in the rule instead";
    else if (contains(pattern, "(?P<") || std::regex_search(pattern, std::regex(R"(\(\?<[A-Za-z_])")))
        hint = "named groups are not supported; use plain (...) groups";
    std::string msg = "invalid regex `" + pattern + "`: " + what;
    if (!hint.empty()) msg += " (hint: " + hint + ")";
    return msg;
}
} // namespace

struct RegexRuleMatcher::Impl {
    std::regex re;
    std::atomic<long long> skipped{0};
};

RegexRuleMatcher::RegexRuleMatcher(const std::string& pattern, bool ignoreCase) {
    auto flags = std::regex::ECMAScript | std::regex::optimize;
    if (ignoreCase) flags |= std::regex::icase;
    auto impl = std::make_shared<Impl>();
    impl->re = std::regex(pattern, flags);
    impl_ = impl;
}

int RegexRuleMatcher::countLines(const std::vector<std::string>& lines) const {
    int n = 0;
    RuleActivity& activity = ruleActivity();
    for (const auto& line : lines) {
        if (line.size() > kMaxRuleLineLength) {
            ++impl_->skipped;
            continue;
        }
        activity.searchStartNs.store(nowNs(), std::memory_order_relaxed);
        bool hit = std::regex_search(line, impl_->re);  // may throw std::regex_error
        activity.searchStartNs.store(0, std::memory_order_relaxed);
        if (hit) ++n;
    }
    return n;
}

long long RegexRuleMatcher::skippedLines() const { return impl_->skipped.load(); }

RuleDelta RegexRuleMatcher::countChange(const FileChange& change, const RuleContext&) const {
    RuleDelta d;
    for (const auto& block : change.addedBlocks) d.added += countLines(block);
    for (const auto& block : change.removedBlocks) d.removed += countLines(block);
    return d;
}

int RegexRuleMatcher::countFile(const std::string&, const std::string& content) const {
    if (content.find('\0') != std::string::npos) return 0;  // binary
    std::vector<std::string> lines;
    std::istringstream in(content);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return countLines(lines);
}

namespace {
SampleRule sample(std::string description, std::string id, std::string label, std::string pattern,
                  std::vector<std::string> paths) {
    SampleRule s;
    s.description = std::move(description);
    s.spec.id = std::move(id);
    s.spec.label = std::move(label);
    s.spec.pattern = std::move(pattern);
    s.spec.paths = std::move(paths);
    return s;
}
} // namespace

const std::vector<SampleRule>& sampleRules() {
    static const std::vector<SampleRule> samples = {
        // ---- tests
        sample("C++ tests: GoogleTest TEST / TEST_F / TEST_P / typed tests",
               "cpp-tests", "C++ tests", R"(^\s*(TEST|TEST_F|TEST_P|TYPED_TEST|TYPED_TEST_P)\s*\()",
               {"*.cc", "*.cpp", "*.cxx", "*.h", "*.hpp"}),
        sample("JavaScript/TypeScript tests: Jest, Mocha, Vitest it(...) / test(...), incl. .only/.skip",
               "js-tests", "JS tests", R"(^\s*(it|test)(\.(only|skip|concurrent|todo))?\s*\(\s*['"`])",
               {"*.test.js", "*.spec.js", "*.test.ts", "*.spec.ts", "*.test.jsx", "*.test.tsx", "*.spec.tsx",
                "*.test.mjs", "*__tests__/*"}),
        sample("JavaScript/TypeScript test suites: describe(...) blocks",
               "js-suites", "JS test suites", R"(^\s*describe(\.(only|skip))?\s*\(\s*['"`])",
               {"*.test.js", "*.spec.js", "*.test.ts", "*.spec.ts", "*.test.jsx", "*.test.tsx", "*.spec.tsx",
                "*.test.mjs", "*__tests__/*"}),
        sample("Python tests: pytest / unittest test functions and methods (def test_...)",
               "python-tests", "Python tests", R"(^\s*(async\s+)?def\s+test\w*\s*\()",
               {"test_*.py", "*_test.py", "tests.py"}),
        sample("Python test classes: unittest.TestCase subclasses",
               "python-test-classes", "Python test classes", R"(^\s*class\s+\w+\s*\([^)]*TestCase[^)]*\)\s*:)",
               {"*.py"}),
        // ---- main classes / entry points
        sample("Java main classes: classes declaring public static void main(String[] args)",
               "java-main", "Java main classes", R"(\bpublic\s+static\s+(final\s+)?void\s+main\s*\(\s*(final\s+)?String)",
               {"*.java"}),
        sample("C# entry points: static void/int/Task Main(...)",
               "csharp-main", "C# entry points", R"(\bstatic\s+(async\s+)?(void|int|Task(<int>)?)\s+Main\s*\()",
               {"*.cs"}),
        sample("Kotlin entry points: top-level fun main(...)",
               "kotlin-main", "Kotlin entry points", R"(^\s*(suspend\s+)?fun\s+main\s*\()", {"*.kt", "*.kts"}),
        sample("Python entry points: if __name__ == \"__main__\": blocks",
               "python-main", "Python entry points", R"(^if\s+__name__\s*==\s*['"]__main__['"]\s*:)", {"*.py"}),
        sample("Node.js entry points: require.main === module checks",
               "node-main", "Node entry points", R"(\brequire\.main\s*===?\s*module\b)",
               {"*.js", "*.cjs", "*.mjs", "*.ts"}),
        sample("Go entry points: func main()", "go-main", "Go entry points", R"(^func\s+main\s*\(\s*\))", {"*.go"}),
        sample("C/C++ entry points: int main(...)", "c-main", "C/C++ entry points", R"(\bint\s+main\s*\()",
               {"*.c", "*.cc", "*.cpp", "*.cxx"}),
    };
    return samples;
}

std::unique_ptr<RuleMatcher> makeRuleMatcher(const RuleSpec& spec, std::string& error) {
    if (spec.method == "regex") {
        if (spec.pattern.empty()) {
            error = "rule '" + spec.id + "' needs a pattern";
            return nullptr;
        }
        try {
            return std::make_unique<RegexRuleMatcher>(spec.pattern, spec.ignoreCase);
        } catch (const std::regex_error& e) {
            error = "rule '" + spec.id + "': " + explainRegexError(spec.pattern, e.what());
            return nullptr;
        } catch (const std::exception& e) {  // e.g. std::bad_alloc for a pathological pattern
            error = "rule '" + spec.id + "': could not compile `" + spec.pattern + "`: " + e.what();
            return nullptr;
        }
    }
    // Future precise methods (e.g. "tokens", "tree-sitter") are registered here.
    error = "rule '" + spec.id + "': method '" + spec.method + "' is not available yet (supported: regex)";
    return nullptr;
}

RuleSet RuleSet::fromMatchers(std::vector<RuleSpec> specs, std::vector<std::shared_ptr<RuleMatcher>> matchers) {
    RuleSet set;
    set.specs_ = std::move(specs);
    set.matchers_ = std::move(matchers);
    set.matchers_.resize(set.specs_.size());
    set.diag_->disabledReason.assign(set.specs_.size(), "");
    return set;
}

RuleSet RuleSet::compile(const std::vector<RuleSpec>& specs, std::string& error) {
    RuleSet set;
    for (const auto& spec : specs) {
        auto matcher = makeRuleMatcher(spec, error);
        if (!matcher) return RuleSet{};
        set.specs_.push_back(spec);
        set.matchers_.push_back(std::move(matcher));
    }
    set.diag_->disabledReason.assign(set.specs_.size(), "");
    return set;
}

void RuleSet::fail(size_t rule, const std::string& reason) const {
    if (diag_->disabledReason[rule].empty()) diag_->disabledReason[rule] = reason;
}

std::vector<std::string> RuleSet::runtimeWarnings() const {
    std::vector<std::string> out;
    for (size_t i = 0; i < specs_.size(); ++i) {
        if (disabled(i))
            out.push_back("rule '" + specs_[i].id + "' was disabled: " + diag_->disabledReason[i] +
                          " (its counts stop at that point)");
        if (long long n = skippedLines(i))
            out.push_back("rule '" + specs_[i].id + "': skipped " + std::to_string(n) + " line" + (n == 1 ? "" : "s") +
                          " longer than " + std::to_string(kMaxRuleLineLength) +
                          " characters (minified or generated code?)");
    }
    return out;
}

bool RuleSet::appliesTo(size_t rule, const std::string& path) const {
    const auto& globs = specs_[rule].paths;
    if (globs.empty()) return true;
    for (const auto& g : globs)
        if (pathMatchesGlob(g, path)) return true;
    return false;
}

bool RuleSet::anyAppliesTo(const std::string& path) const {
    for (size_t i = 0; i < specs_.size(); ++i)
        if (appliesTo(i, path)) return true;
    return false;
}

std::vector<RuleDelta> RuleSet::evaluate(const std::vector<FileChange>& changes, const RuleContext& ctx) const {
    std::vector<RuleDelta> out(specs_.size());
    for (const auto& fc : changes) {
        if (fc.isBinary) continue;
        for (size_t i = 0; i < specs_.size(); ++i) {
            if (disabled(i) || !appliesTo(i, fc.path)) continue;
            {
                std::lock_guard<std::mutex> lock(ruleActivity().mutex);
                ruleActivity().rule = specs_[i].id;
                ruleActivity().commit = ctx.commit;
                ruleActivity().path = fc.path;
            }
            // Net within the file: a match removed and re-added in the same file is an
            // edit (reformatting, renaming a parameter), not an introduction.
            RuleDelta d;
            try {
                d = matchers_[i]->countChange(fc, ctx);
            } catch (const std::exception& e) {
                fail(i, std::string("matching failed in ") + fc.path +
                            (ctx.commit.empty() ? "" : " at " + ctx.commit.substr(0, 10)) + ": " + e.what());
                continue;
            }
            out[i].added += std::max(0, d.added - d.removed);
            out[i].removed += std::max(0, d.removed - d.added);
        }
    }
    return out;
}

int RuleSet::countFile(size_t rule, const std::string& path, const std::string& content) const {
    if (disabled(rule) || !appliesTo(rule, path)) return 0;
    {
        std::lock_guard<std::mutex> lock(ruleActivity().mutex);
        ruleActivity().rule = specs_[rule].id;
        ruleActivity().commit.clear();
        ruleActivity().path = path;
    }
    try {
        return matchers_[rule]->countFile(path, content);
    } catch (const std::exception& e) {
        fail(rule, "matching failed in " + path + ": " + e.what());
        return 0;
    }
}

// ------------------------------------------------------------------ lint

std::vector<std::string> ruleWarnings(const RuleSpec& spec) {
    std::vector<std::string> out;
    if (spec.method != "regex" || spec.pattern.empty()) return out;
    const std::string where = "rule '" + spec.id + "': ";
    try {
        auto flags = std::regex::ECMAScript;
        if (spec.ignoreCase) flags |= std::regex::icase;
        std::regex re(spec.pattern, flags);
        if (std::regex_search(std::string(), re))
            out.push_back(where + "`" + spec.pattern + "` matches an empty line, so it counts every changed line");
    } catch (const std::exception&) {
        return out;  // invalid patterns are reported as errors elsewhere
    }
    // A quantified group that itself contains an unescaped quantifier, e.g. (a+)+ or (\w+\s*)*.
    if (std::regex_search(spec.pattern, std::regex(R"(\([^()]*[^\\][+*][^()]*\)[+*{])")))
        out.push_back(where + "nested quantifiers like (a+)+ can make matching extremely slow "
                              "(catastrophic backtracking); prefer a single quantifier");
    const std::string& p = spec.pattern;
    // These compile, but mean something else in this engine than in Perl/PCRE.
    if (std::regex_search(p, std::regex(R"((^|[^\\])(\\\\)*\\[AZz])")))
        out.push_back(where + "\\A, \\Z and \\z are not anchors here (they match the letters A/Z/z); "
                              "use ^ and $ instead (each line is matched separately)");
    if (std::regex_search(p, std::regex(R"((^|[^\\])[*+?}]\+)")))
        out.push_back(where + "possessive quantifiers (*+, ++, ?+) are not supported and are read as a repeated "
                              "quantifier, which can be very slow; drop the extra +");
    if (p.rfind(".*", 0) == 0 || p.rfind("^.*", 0) == 0 ||
        (p.size() > 2 && p.compare(p.size() - 2, 2, ".*") == 0 && p[p.size() - 3] != '\\'))
        out.push_back(where + "a leading or trailing .* is unnecessary (patterns match anywhere in a line) "
                              "and slows matching; remove it");
    return out;
}

// ------------------------------------------------------------------ watchdog

RuleActivity& ruleActivity() {
    static RuleActivity activity;
    return activity;
}

struct RuleWatchdog::Impl {
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    std::thread thread;
};

RuleWatchdog::RuleWatchdog(double seconds, std::function<void(const std::string&)> onStuck)
    : impl_(std::make_unique<Impl>()) {
    if (seconds <= 0) return;
    const long long limitNs = static_cast<long long>(seconds * 1e9);
    impl_->thread = std::thread([impl = impl_.get(), limitNs, seconds, onStuck = std::move(onStuck)] {
        std::unique_lock<std::mutex> lock(impl->mutex);
        while (!impl->wake.wait_for(lock, std::chrono::milliseconds(200), [&] { return impl->stop; })) {
            long long start = ruleActivity().searchStartNs.load(std::memory_order_relaxed);
            if (start == 0 || nowNs() - start < limitNs) continue;
            std::string rule, commit, path;
            {
                std::lock_guard<std::mutex> g(ruleActivity().mutex);
                rule = ruleActivity().rule;
                commit = ruleActivity().commit;
                path = ruleActivity().path;
            }
            char secs[32];
            std::snprintf(secs, sizeof secs, "%g", seconds);
            onStuck("rule '" + rule + "' spent more than " + secs + "s matching a single line in " + path +
                    (commit.empty() ? "" : " (commit " + commit.substr(0, 10) + ")") +
                    ". The pattern probably backtracks catastrophically (e.g. nested quantifiers like (a+)+); "
                    "simplify it, or raise the limit with --rule-timeout.");
            return;
        }
    });
}

RuleWatchdog::~RuleWatchdog() {
    if (!impl_->thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    impl_->thread.join();
}

// ------------------------------------------------------------------ large stack

void runWithLargeStack(const std::function<void()>& fn) {
    struct Job {
        const std::function<void()>* fn;
        std::exception_ptr error;
    } job{&fn, nullptr};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(256) << 20);  // reserved lazily; only touched pages are used
    pthread_t thread;
    auto entry = [](void* p) -> void* {
        auto* j = static_cast<Job*>(p);
        try {
            (*j->fn)();
        } catch (...) {
            j->error = std::current_exception();
        }
        return nullptr;
    };
    const bool started = pthread_create(&thread, &attr, entry, &job) == 0;
    pthread_attr_destroy(&attr);
    if (!started) {  // e.g. address-space limits: run on the current stack instead
        fn();
        return;
    }
    pthread_join(thread, nullptr);
    if (job.error) std::rethrow_exception(job.error);
}
