#include "gtest/gtest.h"
#include "Config.h"
#include "Rules.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <thread>
#include <regex>
#include <chrono>
#include <atomic>
#include <sstream>
#include <string>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / ("cd_config_test_" + name)).string();
}
} // namespace

TEST(Config, DefaultsMatchAnalyzerDefaults) {
    DivergenceConfig c;
    AnalyzerOptions a;
    EXPECT_EQ(c.analyzer.shingleSize, a.shingleSize);
    EXPECT_DOUBLE_EQ(c.analyzer.wFile, a.wFile);
    EXPECT_EQ(c.rankBy, RankBy::Score);
    EXPECT_TRUE(validateConfig(c).empty());
}

TEST(Config, SerializeParseRoundTrip) {
    DivergenceConfig c;
    c.analyzer.shingleSize = 7;
    c.analyzer.wCosine = 0.4;
    c.analyzer.fileWeightNewNovel = 5;
    c.analyzer.sizeLineShare = 0.25;
    c.rankBy = RankBy::Adjusted;
    c.shrink = 12;
    c.onlySource = true;
    c.sourceExtensions = {".vue", "Makefile"};
    c.excludes = {"*.csv", "third_party/*"};

    DivergenceConfig parsed;
    auto errors = parseConfig(serializeConfig(c), parsed);
    EXPECT_TRUE(errors.empty()) << errors.front();
    EXPECT_EQ(parsed, c);
    EXPECT_EQ(parsed.excludes.size(), 2u);
}

TEST(Config, ReportsErrorsWithLineNumbers) {
    DivergenceConfig c;
    auto errors = parseConfig("[scoring]\nshingle_size = 0\nnope = 1\n[unknown]\n[ranking]\nrank_by = best\n"
                              "small_lines = 2.5\njunk line\n", c);
    ASSERT_EQ(errors.size(), 6u);
    EXPECT_NE(errors[0].find("line 2"), std::string::npos);
    EXPECT_NE(errors[1].find("unknown key 'nope'"), std::string::npos);
    EXPECT_NE(errors[2].find("unknown section"), std::string::npos);
    EXPECT_NE(errors[3].find("rank_by"), std::string::npos);
    EXPECT_NE(errors[4].find("whole number"), std::string::npos);
    EXPECT_NE(errors[5].find("key = value"), std::string::npos);
}

TEST(Config, PartialFileKeepsOtherValuesAndAcceptsComments) {
    DivergenceConfig c;
    auto errors = parseConfig("# comment\n; also a comment\n\n[ranking]\nrank_by = IMPACT  \n", c);
    EXPECT_TRUE(errors.empty());
    EXPECT_EQ(c.rankBy, RankBy::Impact);
    EXPECT_EQ(c.analyzer.shingleSize, 5);
}

TEST(Config, RejectsAllZeroWeights) {
    DivergenceConfig c;
    auto errors = parseConfig("[scoring]\nweight_shingle=0\nweight_line=0\nweight_vocabulary=0\n"
                              "weight_cosine=0\nweight_file=0\n", c);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].find("weight"), std::string::npos);
}

TEST(Config, PathSelectionRules) {
    DivergenceConfig c;
    EXPECT_TRUE(c.selects("README.md"));
    c.onlySource = true;
    EXPECT_FALSE(c.selects("README.md"));
    EXPECT_TRUE(c.selects("src/a.cpp"));
    EXPECT_FALSE(c.selects("web/App.vue2"));
    c.sourceExtensions = {".vue2", "Makefile"};
    EXPECT_TRUE(c.selects("web/App.VUE2"));
    EXPECT_TRUE(c.selects("build/Makefile"));
    c.includes = {"docs/*.md"};
    EXPECT_TRUE(c.selects("docs/guide.md"));
    c.excludes = {"third_party/*"};
    EXPECT_FALSE(c.selects("third_party/x.cpp"));
}

TEST(Config, FileSaveAndLoad) {
    const std::string path = tempPath("roundtrip.conf");
    DivergenceConfig c;
    c.zThreshold = 3.5;
    std::string error;
    ASSERT_TRUE(saveConfigFile(path, c, error)) << error;

    DivergenceConfig loaded;
    std::vector<std::string> errors;
    ASSERT_TRUE(loadConfigFile(path, loaded, errors));
    EXPECT_DOUBLE_EQ(loaded.zThreshold, 3.5);

    // An invalid file leaves the target untouched.
    std::ofstream(path) << "[ranking]\nz_threshold = 1\nshrink = -4\n";
    DivergenceConfig untouched;
    EXPECT_FALSE(loadConfigFile(path, untouched, errors));
    EXPECT_DOUBLE_EQ(untouched.zThreshold, 2.0);
    std::remove(path.c_str());

    EXPECT_FALSE(loadConfigFile(tempPath("missing.conf"), untouched, errors));
}

TEST(Config, DefaultPathIsInRepoRoot) {
    EXPECT_EQ(defaultConfigPath("."), ".commit-divergence.conf");
    EXPECT_EQ(defaultConfigPath("/work/repo"), "/work/repo/.commit-divergence.conf");
    EXPECT_EQ(defaultConfigPath("/work/repo/"), "/work/repo/.commit-divergence.conf");
}

TEST(Config, TokenWeightIsConfigurableAndDefaultsToZero) {
    DivergenceConfig c;
    EXPECT_DOUBLE_EQ(c.analyzer.wToken, 0.0);
    ASSERT_NE(findConfigField("scoring", "weight_token"), nullptr);
    auto errors = parseConfig("[scoring]\nweight_token = 0.25\n", c);
    EXPECT_TRUE(errors.empty());
    EXPECT_DOUBLE_EQ(c.analyzer.wToken, 0.25);
    // Token weight alone is enough to make the scoring weights valid.
    errors = parseConfig("[scoring]\nweight_shingle=0\nweight_line=0\nweight_vocabulary=0\nweight_cosine=0\n"
                         "weight_file=0\nweight_token=1\n", c);
    EXPECT_TRUE(errors.empty());
    EXPECT_NE(serializeConfig(c).find("weight_token = 1"), std::string::npos);
}

TEST(Config, RuleSectionsParseSerializeAndValidate) {
    DivergenceConfig c;
    auto errors = parseConfig("[rule.tests]\nlabel = Test cases\npattern = ^\\s*TE" "ST(_F)?\\(\n"
                              "paths = *.cc, test/*\nignore_case = true\n[rule.entry]\npattern = \\bint\\s+main\\(\n", c);
    ASSERT_TRUE(errors.empty()) << errors.front();
    ASSERT_EQ(c.rules.size(), 2u);
    EXPECT_EQ(c.rules[0].id, "tests");
    EXPECT_EQ(c.rules[0].displayName(), "Test cases");
    EXPECT_EQ(c.rules[0].pattern, "^\\s*TE" "ST(_F)?\\(");
    EXPECT_EQ(c.rules[0].paths.size(), 2u);
    EXPECT_TRUE(c.rules[0].ignoreCase);
    EXPECT_EQ(c.rules[1].displayName(), "entry");  // label defaults to the id
    EXPECT_EQ(c.rules[1].method, "regex");

    DivergenceConfig round;
    errors = parseConfig(serializeConfig(c), round);
    ASSERT_TRUE(errors.empty()) << errors.front();
    EXPECT_EQ(round, c);
    DivergenceConfig other = c;
    other.rules[0].pattern = "x";
    EXPECT_NE(other, c);  // rules take part in equality (unsaved-change detection)
}

TEST(Config, RuleErrorsAreReported) {
    DivergenceConfig c;
    auto errors = parseConfig("[rule.bad]\npattern = (unclosed\n", c);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].find("invalid regex"), std::string::npos);

    DivergenceConfig d;
    errors = parseConfig("[rule.ast]\nmethod = tree-sitter\npattern = x\n", d);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].find("not available yet"), std::string::npos);

    DivergenceConfig e;
    errors = parseConfig("[rule.has space]\npattern = x\n[rule.ok]\nunknown = 1\n[rule.empty]\n", e);
    // Every problem is reported, each with its line: the bad id, the unknown key, and
    // both rules that never got a pattern.
    ASSERT_EQ(errors.size(), 4u);
    EXPECT_NE(errors[0].find("line 1: invalid rule id"), std::string::npos) << errors[0];
    EXPECT_NE(errors[1].find("line 3: rule 'ok' needs a pattern"), std::string::npos) << errors[1];  // file order
    EXPECT_NE(errors[2].find("line 4: unknown key"), std::string::npos) << errors[2];
    EXPECT_NE(errors[3].find("line 5: rule 'empty' needs a pattern"), std::string::npos) << errors[3];
}

// ------------------------------------------------------------ sample rules & thresholds

namespace {
struct SampleCase {
    std::vector<std::string> match;     // each line must count
    std::vector<std::string> noMatch;   // none of these may count
};

// Note: C++ test literals are split ("TE" "ST(") so CMake's gtest_add_tests scanner,
// itself a regex, does not mistake them for test declarations.
const std::map<std::string, SampleCase>& sampleCases() {
    static const std::map<std::string, SampleCase> cases = {
        {"cpp-tests", {{"TE" "ST(Math, Adds) {", "  TE" "ST_F(Fixture, Works) {", "TE" "ST_P(Param, Case) {",
                        "TYPED_TE" "ST(Typed, Case) {"},
                       {"// see TESTING.md", "int TEST_value = 3;", "MY_TE" "ST(x)"}}},
        {"js-tests", {{"it('adds numbers', () => {", "  test(\"renders\", async () => {", "it.only(`focus`, () => {",
                       "test.skip('later', () => {}", "  test.todo('write me')"},
                      {"const it = 3;", "edit('file')", "  expect(test).toBe(1);", "describe('suite', () => {"}}},
        {"js-suites", {{"describe('Cart', () => {", "  describe.skip(\"legacy\", () => {"},
                       {"describes('x')", "it('x', () => {})", "// describe the thing"}}},
        {"python-tests", {{"def test_adds():", "    def test_method(self):", "async def test_fetch(client):",
                           "def testCamelCase(self):"},
                          {"def helper_test():", "# def test_commented()", "    test_value = 3",
                           "def attest():"}}},  // note: pytest collects any name starting with "test"
        {"python-test-classes", {{"class TestCart(unittest.TestCase):", "class MyTests(TestCase):",
                                  "class Mixed(Base, unittest.TestCase):"},
                                 {"class Cart(object):", "class TestCase:", "testcase = TestCase()"}}},
        {"java-main", {{"public static void main(String[] args) {", "    public static void main(final String... args)",
                        "  public static final void main(String args[]) {"},
                       {"private static void main(String[] a)", "public void main() {", "// main(String[] args)"}}},
        {"csharp-main", {{"static void Main(string[] args)", "public static int Main()",
                          "static async Task Main(string[] args)", "static async Task<int> Main()"},
                         {"void Main()", "static void MainLoop()", "public static string Main()"}}},
        {"kotlin-main", {{"fun main() {", "fun main(args: Array<String>) {", "suspend fun main() = coroutineScope {"},
                         {"fun mainScreen() {", "    val main = 1"}}},
        {"python-main", {{"if __name__ == \"__main__\":", "if __name__ == '__main__':", "if __name__=='__main__':"},
                         {"    if __name__ == \"__main__\":", "print(__name__)", "# if __name__ == '__main__':"}}},
        {"node-main", {{"if (require.main === module) {", "if (require.main == module) main();"},
                       {"require.main.filename", "const module = require('x')"}}},
        {"go-main", {{"func main() {", "func main()  {"}, {"func mainLoop() {", "\tfunc main() {", "func main(x int)"}}},
        {"c-main", {{"int main(int argc, char** argv) {", "int main() {", "static int main(void)"},
                    {"int mainLoop() {", "printf(\"main(\")", "uint maintenance(int x)"}}},
    };
    return cases;
}
} // namespace

TEST(SampleRules, EveryPatternCompilesAndMatchesAsDocumented) {
    for (const auto& sample : sampleRules()) {
        std::string error;
        auto matcher = makeRuleMatcher(sample.spec, error);
        ASSERT_NE(matcher, nullptr) << sample.spec.id << ": " << error;
        auto it = sampleCases().find(sample.spec.id);
        ASSERT_NE(it, sampleCases().end()) << "no test cases for sample '" << sample.spec.id << "'";
        auto* regex = dynamic_cast<RegexRuleMatcher*>(matcher.get());
        ASSERT_NE(regex, nullptr);
        for (const auto& line : it->second.match)
            EXPECT_EQ(regex->countLines({line}), 1) << sample.spec.id << " should match: " << line;
        for (const auto& line : it->second.noMatch)
            EXPECT_EQ(regex->countLines({line}), 0) << sample.spec.id << " should not match: " << line;
    }
    EXPECT_EQ(sampleCases().size(), sampleRules().size());
}

TEST(SampleRules, PathsSelectTheRightFiles) {
    auto rulesFor = [](const std::string& id) {
        for (const auto& s : sampleRules()) if (s.spec.id == id) return s.spec;
        return RuleSpec{};
    };
    std::string error;
    RuleSet js = RuleSet::compile({rulesFor("js-tests")}, error);
    EXPECT_TRUE(js.appliesTo(0, "src/cart.test.ts"));
    EXPECT_TRUE(js.appliesTo(0, "web/__tests__/cart.js"));
    EXPECT_TRUE(js.appliesTo(0, "__tests__/cart.js"));
    EXPECT_FALSE(js.appliesTo(0, "src/cart.js"));
    RuleSet py = RuleSet::compile({rulesFor("python-tests")}, error);
    EXPECT_TRUE(py.appliesTo(0, "tests/test_cart.py"));
    EXPECT_TRUE(py.appliesTo(0, "cart_test.py"));
    EXPECT_FALSE(py.appliesTo(0, "cart.py"));
}

TEST(SampleRules, UncommentedBlocksFromAGeneratedFileAreValidConfig) {
    const std::string text = serializeConfig(DivergenceConfig{});
    size_t found = 0;
    for (const auto& sample : sampleRules()) {
        const std::string header = "# [rule." + sample.spec.id + "]\n";
        size_t pos = text.find(header);
        ASSERT_NE(pos, std::string::npos) << sample.spec.id << " missing from generated config";
        // Uncomment the block exactly as a user would: strip "# " from its lines.
        std::string block;
        std::istringstream in(text.substr(pos));
        std::string line;
        while (std::getline(in, line) && line.rfind("# ", 0) == 0 && line != "#") block += line.substr(2) + "\n";
        DivergenceConfig cfg;
        auto errors = parseConfig(block, cfg);
        ASSERT_TRUE(errors.empty()) << sample.spec.id << ": " << errors.front() << "\n" << block;
        ASSERT_EQ(cfg.rules.size(), 1u);
        EXPECT_EQ(cfg.rules[0], sample.spec);
        ++found;
    }
    EXPECT_GE(found, 12u);
    // The samples are comments: a generated file defines no active rules.
    DivergenceConfig parsed;
    EXPECT_TRUE(parseConfig(text, parsed).empty());
    EXPECT_TRUE(parsed.rules.empty());
}

TEST(RuleThresholds, ParseValidateAndDecideHits) {
    DivergenceConfig c;
    auto errors = parseConfig("[rule.t]\npattern = x\nmin_added = 5\nmin_removed = 2\n", c);
    ASSERT_TRUE(errors.empty()) << errors.front();
    const RuleSpec& r = c.rules[0];
    EXPECT_EQ(r.minAdded, 5);
    EXPECT_EQ(r.minRemoved, 2);
    EXPECT_FALSE(ruleHit(r, {4, 1, 0}));
    EXPECT_TRUE(ruleHit(r, {5, 0, 0}));
    EXPECT_TRUE(ruleHit(r, {0, 2, 0}));

    RuleSpec defaults;
    EXPECT_TRUE(ruleHit(defaults, {1, 0, 0}));   // default: introduces at least one
    EXPECT_FALSE(ruleHit(defaults, {0, 9, 0}));  // removals ignored unless min_removed > 0

    DivergenceConfig never;
    errors = parseConfig("[rule.t]\npattern = x\nmin_added = 0\n", never);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].find("min_added or min_removed"), std::string::npos);
}

// ------------------------------------------------------------ graceful rule errors

TEST(RuleErrors, AllBadRulesReportedWithPatternLines) {
    DivergenceConfig c;
    auto errors = parseConfig("[rule.a]\nlabel = A\npattern = (unclosed\n"
                              "[rule.good]\npattern = ok\n"
                              "[rule.b]\npattern = [z-a]\n", c);
    ASSERT_EQ(errors.size(), 2u);
    EXPECT_NE(errors[0].find("line 3: rule 'a': invalid regex `(unclosed`"), std::string::npos) << errors[0];
    EXPECT_NE(errors[1].find("line 7: rule 'b': invalid regex `[z-a]`"), std::string::npos) << errors[1];
}

TEST(RuleErrors, DuplicateSectionsAreRejectedNotMerged) {
    DivergenceConfig c;
    auto errors = parseConfig("[rule.x]\npattern = a\n\n[rule.x]\npattern = b\n", c);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].find("line 4: [rule.x] is already defined on line 1"), std::string::npos) << errors[0];
}

TEST(RuleErrors, HintsForUnsupportedRegexFeatures) {
    auto errorFor = [](const std::string& pattern) {
        RuleSpec spec;
        spec.id = "r";
        spec.pattern = pattern;
        std::string error;
        EXPECT_EQ(makeRuleMatcher(spec, error), nullptr) << pattern;
        return error;
    };
    EXPECT_NE(errorFor("(?<=foo)bar").find("lookbehind"), std::string::npos);
    EXPECT_NE(errorFor("(?i)test").find("ignore_case = true"), std::string::npos);
    EXPECT_NE(errorFor("(?<name>x)").find("named groups"), std::string::npos);
    // Every message names the rule and quotes the pattern.
    std::string e = errorFor("(x");
    EXPECT_NE(e.find("rule 'r'"), std::string::npos);
    EXPECT_NE(e.find("`(x`"), std::string::npos);
}

TEST(RuleErrors, WarningsForValidButRiskyPatterns) {
    auto warningsFor = [](const std::string& pattern) {
        RuleSpec spec;
        spec.id = "r";
        spec.pattern = pattern;
        std::string all;
        for (const auto& w : ruleWarnings(spec)) all += w + "\n";
        return all;
    };
    EXPECT_NE(warningsFor(".*").find("matches an empty line"), std::string::npos);
    EXPECT_NE(warningsFor("x?").find("matches an empty line"), std::string::npos);
    EXPECT_NE(warningsFor("(a+)+b").find("nested quantifiers"), std::string::npos);
    EXPECT_NE(warningsFor("(\\w+\\s*)*x").find("nested quantifiers"), std::string::npos);
    EXPECT_NE(warningsFor(".*main").find("leading or trailing .*"), std::string::npos);
    EXPECT_EQ(warningsFor("\\bint\\s+main\\s*\\("), "");
    EXPECT_EQ(warningsFor("(\\+)+"), "");          // escaped quantifier inside the group is fine
    EXPECT_EQ(warningsFor("foo\\.*"), "");          // an escaped dot followed by * is not ".*"
    // Compile fine but mean something else than in Perl/PCRE:
    EXPECT_NE(warningsFor("\\Afoo").find("not anchors"), std::string::npos);
    EXPECT_NE(warningsFor("foo\\z").find("not anchors"), std::string::npos);
    EXPECT_EQ(warningsFor("\\\\A"), "");          // an escaped backslash then a literal A
    EXPECT_NE(warningsFor("a++b").find("possessive"), std::string::npos);
    EXPECT_EQ(warningsFor("a\\++"), "");            // a literal + repeated is fine
    for (const auto& sample : sampleRules())       // the shipped samples are clean
        EXPECT_TRUE(ruleWarnings(sample.spec).empty()) << sample.spec.id << ": " << ruleWarnings(sample.spec)[0];
}

TEST(RuleErrors, LongLinesAreSkippedAndReportedInsteadOfCrashing) {
    RuleSpec spec;
    spec.id = "dots";
    spec.pattern = ".*main";  // recursion grows with line length in std::regex
    std::string error;
    RuleSet rules = RuleSet::compile({spec}, error);
    ASSERT_TRUE(error.empty());
    FileChange fc;
    fc.path = fc.oldPath = "bundle.min.js";
    fc.isNew = true;
    std::string minified = "var a=";
    while (minified.size() < 300000) minified += "x,";
    fc.addedBlocks.push_back({minified + "main", "function main() {}"});

    std::vector<RuleDelta> d;
    runWithLargeStack([&] { d = rules.evaluate({fc}, RuleContext{}); });
    EXPECT_EQ(d[0].added, 1);  // the normal line still counts
    EXPECT_EQ(rules.skippedLines(0), 1);
    auto warnings = rules.runtimeWarnings();
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings[0].find("skipped 1 line longer than 20000"), std::string::npos) << warnings[0];
}

TEST(RuleErrors, LargeStackSurvivesDeepRecursionAndPropagatesExceptions) {
    // Lines just under the cap are still matched; on the default 8 MB stack this pattern
    // crashes from ~19k characters, so the cap alone would not be enough.
    std::regex re("(x,|y)+$");
    std::string line;
    while (line.size() < kMaxRuleLineLength - 2) line += "x,";
    bool matched = false;
    runWithLargeStack([&] { matched = std::regex_search(line, re); });
    EXPECT_TRUE(matched);
    EXPECT_THROW(runWithLargeStack([] { throw std::runtime_error("boom"); }), std::runtime_error);
}

TEST(RuleErrors, MatcherFailuresDisableOnlyThatRule) {
    struct Throwing : RuleMatcher {
        RuleDelta countChange(const FileChange&, const RuleContext&) const override {
            throw std::regex_error(std::regex_constants::error_complexity);
        }
        int countFile(const std::string&, const std::string&) const override { return 0; }
    };
    std::string error;
    RuleSpec good;
    good.id = "good";
    good.pattern = "x";
    RuleSpec bad = good;
    bad.id = "bad";
    auto healthy = std::shared_ptr<RuleMatcher>(makeRuleMatcher(good, error));
    RuleSet rules = RuleSet::fromMatchers({good, bad}, {healthy, std::make_shared<Throwing>()});
    FileChange fc;
    fc.path = fc.oldPath = "a.cc";
    fc.addedBlocks.push_back({"x", "x"});
    auto d = rules.evaluate({fc}, RuleContext{"abcdef1234567", nullptr});
    EXPECT_EQ(d[0].added, 2);           // the healthy rule keeps counting
    EXPECT_EQ(d[1].added, 0);
    EXPECT_FALSE(rules.disabled(0));
    ASSERT_TRUE(rules.disabled(1));     // the failing one is disabled, with a reason
    EXPECT_NE(rules.disabledReason(1).find("a.cc at abcdef1234"), std::string::npos) << rules.disabledReason(1);
    d = rules.evaluate({fc}, RuleContext{});  // and stays disabled without throwing again
    EXPECT_EQ(d[0].added, 2);
    EXPECT_EQ(d[1].added, 0);
    auto warnings = rules.runtimeWarnings();
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings[0].find("rule 'bad' was disabled"), std::string::npos);
}

TEST(RuleErrors, WatchdogReportsAStuckSearch) {
    std::string message;
    std::atomic<bool> fired{false};
    {
        RuleWatchdog dog(0.3, [&](const std::string& m) { message = m; fired = true; });
        {
            std::lock_guard<std::mutex> lock(ruleActivity().mutex);
            ruleActivity().rule = "slow";
            ruleActivity().commit = "0123456789abcdef";
            ruleActivity().path = "src/x.cc";
        }
        // Simulate a search that started long ago and never finished.
        ruleActivity().searchStartNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count() - 2'000'000'000LL;
        for (int i = 0; i < 50 && !fired; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ruleActivity().searchStartNs = 0;
    }
    ASSERT_TRUE(fired);
    EXPECT_NE(message.find("rule 'slow'"), std::string::npos);
    EXPECT_NE(message.find("src/x.cc"), std::string::npos);
    EXPECT_NE(message.find("0123456789"), std::string::npos);
    EXPECT_NE(message.find("--rule-timeout"), std::string::npos);

    // An idle or quick search never fires.
    std::atomic<bool> quiet{false};
    { RuleWatchdog dog(0.2, [&](const std::string&) { quiet = true; }); std::this_thread::sleep_for(std::chrono::milliseconds(500)); }
    EXPECT_FALSE(quiet);
}
