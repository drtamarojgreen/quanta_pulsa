#include "gtest/gtest.h"
#include "GitHistory.h"
#include "SimilarityAnalyzer.h"
#include "Rules.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>

namespace {

FileChange addedFile(const std::string& path, std::vector<std::string> lines, bool isNew = true) {
    FileChange fc;
    fc.path = fc.oldPath = path;
    fc.isNew = isNew;
    fc.addedBlocks.push_back(std::move(lines));
    return fc;
}

const std::vector<std::string> kExisting = {
    "int add(int a, int b) {",
    "    return a + b;",
    "}",
    "int multiply(int a, int b) {",
    "    return a * b;",
    "}",
};

} // namespace

// ------------------------------------------------------------------ Tokenizer

TEST(SimilarityTokenizer, SplitsIdentifiersNumbersAndPunctuation) {
    auto t = similarity::tokenize("foo_bar(42, x1)->y;");
    std::vector<std::string> expected = {"foo_bar", "(", "42", ",", "x1", ")", "-", ">", "y", ";"};
    EXPECT_EQ(t, expected);
}

TEST(SimilarityTokenizer, NormalizesWhitespace) {
    EXPECT_EQ(similarity::normalizeLine("   int   x =\t1;  "), "int x = 1;");
    EXPECT_TRUE(similarity::isMeaningful("return 0;"));
    EXPECT_FALSE(similarity::isMeaningful("});"));
}

TEST(SimilarityTokenizer, FileExtension) {
    EXPECT_EQ(similarity::fileExtension("src/Foo.CPP"), ".cpp");
    EXPECT_EQ(similarity::fileExtension("Makefile"), "Makefile");
    EXPECT_EQ(similarity::fileExtension("dir/.gitignore"), ".gitignore");
}

TEST(SimilarityTokenizer, ShinglesRequireEnoughTokens) {
    EXPECT_TRUE(similarity::shingles({"a", "b"}, 3).empty());
    auto s = similarity::shingles({"a", "b", "c", "d"}, 3);
    ASSERT_EQ(s.size(), 2u);
    EXPECT_NE(s[0], s[1]);
}

// ------------------------------------------------------------------ Analyzer

TEST(SimilarityAnalyzerTest, EmptyCodebaseIsFullyNovel) {
    SimilarityAnalyzer a;
    auto m = a.score({addedFile("a.cpp", kExisting)});
    EXPECT_TRUE(m.hasAdditions);
    EXPECT_DOUBLE_EQ(m.score, 100.0);
}

TEST(SimilarityAnalyzerTest, DuplicateCodeScoresLow) {
    SimilarityAnalyzer a;
    a.apply({addedFile("a.cpp", kExisting)});
    auto m = a.score({addedFile("a.cpp", kExisting, false)});
    EXPECT_DOUBLE_EQ(m.shingleNovelty, 0.0);
    EXPECT_DOUBLE_EQ(m.lineNovelty, 0.0);
    EXPECT_DOUBLE_EQ(m.vocabularyNovelty, 0.0);
    EXPECT_DOUBLE_EQ(m.fileNovelty, 0.0);
    EXPECT_LT(m.score, 10.0);
}

TEST(SimilarityAnalyzerTest, ForeignCodeScoresHigherThanSimilarCode) {
    SimilarityAnalyzer a;
    a.apply({addedFile("a.cpp", kExisting)});

    auto similar = a.score({addedFile("b.cpp", {
        "int subtract(int a, int b) {",
        "    return a - b;",
        "}",
    })});
    auto foreign = a.score({addedFile("query.sql", {
        "SELECT name, email FROM users",
        "WHERE created_at > NOW() - INTERVAL '7 days'",
        "ORDER BY email DESC;",
    })});

    EXPECT_GT(foreign.score, similar.score);
    EXPECT_GT(foreign.score, 70.0);
    EXPECT_DOUBLE_EQ(foreign.fileNovelty, 1.0);  // new extension
    // New path with a known extension: 0.5 + 0.5 * content novelty, so a file that
    // partly mirrors existing code lands strictly between a copy (0.5) and foreign code (1).
    EXPECT_GT(similar.fileNovelty, 0.5);
    EXPECT_LT(similar.fileNovelty, 1.0);
    EXPECT_EQ(similar.newFiles, 1);
}

TEST(SimilarityAnalyzerTest, ScoreDoesNotMutateModel) {
    SimilarityAnalyzer a;
    a.score({addedFile("a.cpp", kExisting)});
    EXPECT_TRUE(a.model().empty());
}

TEST(SimilarityAnalyzerTest, RemovalsAreReflectedInModel) {
    SimilarityAnalyzer a;
    a.apply({addedFile("a.cpp", kExisting)});
    FileChange removal;
    removal.path = removal.oldPath = "a.cpp";
    removal.isDeleted = true;
    removal.removedBlocks.push_back(kExisting);
    a.apply({removal});
    EXPECT_TRUE(a.model().empty());
    EXPECT_FALSE(a.model().hasFile("a.cpp"));
}

TEST(SimilarityAnalyzerTest, DeletionOnlyCommitHasNoAdditions) {
    SimilarityAnalyzer a;
    a.apply({addedFile("a.cpp", kExisting)});
    FileChange removal;
    removal.path = removal.oldPath = "a.cpp";
    removal.removedBlocks.push_back({"    return a + b;"});
    auto m = a.score({removal});
    EXPECT_FALSE(m.hasAdditions);
    EXPECT_EQ(m.removedLines, 1);
    EXPECT_DOUBLE_EQ(m.score, 0.0);
}

// ------------------------------------------------------------------ Diff parser

TEST(GitDiffParser, ParsesAddedRemovedAndNewFiles) {
    const std::string diff =
        "diff --git a/src/a.cpp b/src/a.cpp\n"
        "index 111..222 100644\n"
        "--- a/src/a.cpp\n"
        "+++ b/src/a.cpp\n"
        "@@ -2 +2,2 @@\n"
        "-old line\n"
        "+new line 1\n"
        "+new line 2\n"
        "@@ -10,0 +11 @@\n"
        "+--- looks like a header but is content\n"
        "diff --git a/doc.md b/doc.md\n"
        "new file mode 100644\n"
        "--- /dev/null\n"
        "+++ b/doc.md\n"
        "@@ -0,0 +1 @@\n"
        "+# Title\n"
        "\\ No newline at end of file\n"
        "diff --git a/img.png b/img.png\n"
        "new file mode 100644\n"
        "Binary files /dev/null and b/img.png differ\n"
        "diff --git a/gone.txt b/gone.txt\n"
        "deleted file mode 100644\n"
        "--- a/gone.txt\n"
        "+++ /dev/null\n"
        "@@ -1 +0,0 @@\n"
        "-bye\n";

    auto changes = GitHistory::parseUnifiedDiff(diff);
    ASSERT_EQ(changes.size(), 4u);

    EXPECT_EQ(changes[0].path, "src/a.cpp");
    ASSERT_EQ(changes[0].addedBlocks.size(), 2u);
    EXPECT_EQ(changes[0].addedBlocks[0].size(), 2u);
    EXPECT_EQ(changes[0].addedBlocks[1][0], "--- looks like a header but is content");
    ASSERT_EQ(changes[0].removedBlocks.size(), 1u);
    EXPECT_EQ(changes[0].removedBlocks[0][0], "old line");

    EXPECT_TRUE(changes[1].isNew);
    EXPECT_EQ(changes[1].path, "doc.md");
    EXPECT_EQ(changes[1].addedBlocks[0][0], "# Title");

    EXPECT_TRUE(changes[2].isBinary);
    EXPECT_TRUE(changes[3].isDeleted);
    EXPECT_EQ(changes[3].path, "gone.txt");
}

TEST(GitDiffParser, ParsesRenames) {
    const std::string diff =
        "diff --git a/old.cpp b/new.cpp\n"
        "similarity index 100%\n"
        "rename from old.cpp\n"
        "rename to new.cpp\n";
    auto changes = GitHistory::parseUnifiedDiff(diff);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].oldPath, "old.cpp");
    EXPECT_EQ(changes[0].path, "new.cpp");
}

// ------------------------------------------------------------------ Git integration

TEST(GitHistoryIntegration, ReplaysTemporaryRepository) {
    char tmpl[] = "/tmp/commit_divergence_XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const std::string dir = tmpl;
    GitHistory git(dir);

    auto run = [&](std::vector<std::string> args) { return git.git(args).exitCode; };
    auto write = [&](const std::string& name, const std::string& body) {
        std::ofstream(dir + "/" + name) << body;
    };
    auto commit = [&](const std::string& msg) {
        ASSERT_EQ(run({"add", "-A"}), 0);
        ASSERT_EQ(run({"-c", "user.name=Test", "-c", "user.email=t@example.com",
                       "commit", "-q", "-m", msg}), 0);
    };

    ASSERT_EQ(run({"init", "-q"}), 0);
    write("math.cpp", "int add(int a, int b) {\n    return a + b;\n}\n");
    commit("initial");
    write("math.cpp", "int add(int a, int b) {\n    return a + b;\n}\nint sub(int a, int b) {\n    return a - b;\n}\n");
    commit("similar change");
    write("deploy.yaml", "apiVersion: apps/v1\nkind: Deployment\nmetadata:\n  name: web\n");
    commit("foreign change");

    auto commits = git.listCommits({});
    ASSERT_EQ(commits.size(), 3u);
    EXPECT_EQ(commits[0].subject, "initial");
    EXPECT_EQ(commits[0].parentCount, 0);

    SimilarityAnalyzer a;
    std::vector<double> scores;
    for (const auto& c : commits) {
        auto changes = git.commitChanges(c.sha);
        scores.push_back(a.score(changes).score);
        a.apply(changes);
    }
    EXPECT_DOUBLE_EQ(scores[0], 100.0);
    EXPECT_LT(scores[1], scores[2]);

    EXPECT_EQ(git.listFiles("HEAD").size(), 2u);
    EXPECT_NE(git.fileContent("HEAD", "math.cpp").find("sub"), std::string::npos);

    (void)!std::system(("rm -rf '" + dir + "'").c_str());
}

TEST(SimilarityTokenizer, ClassifiesSourceFiles) {
    EXPECT_TRUE(similarity::isSourceFile("src/main.cpp"));
    EXPECT_TRUE(similarity::isSourceFile("include/Foo.H"));
    EXPECT_TRUE(similarity::isSourceFile("tools/build.py"));
    EXPECT_TRUE(similarity::isSourceFile("web/app.tsx"));
    EXPECT_TRUE(similarity::isSourceFile("scripts/run.sh"));
    EXPECT_FALSE(similarity::isSourceFile("README.md"));
    EXPECT_FALSE(similarity::isSourceFile("logs.csv"));
    EXPECT_FALSE(similarity::isSourceFile("CMakeLists.txt"));
    EXPECT_FALSE(similarity::isSourceFile("LICENSE"));
    EXPECT_FALSE(similarity::isSourceFile("config/app.yaml"));
    EXPECT_FALSE(similarity::isSourceFile("assets/logo.png"));
}

// ------------------------------------------------------------------ Size scale

TEST(SizeScale, IsLogRelativeToCodebase) {
    EXPECT_DOUBLE_EQ(similarity::sizeScale(0, 1000), 0.0);
    EXPECT_DOUBLE_EQ(similarity::sizeScale(10, 0), 1.0);        // empty codebase
    EXPECT_DOUBLE_EQ(similarity::sizeScale(5000, 1000), 1.0);   // capped
    double oneLine = similarity::sizeScale(1, 50000);
    double thousand = similarity::sizeScale(1000, 50000);
    EXPECT_NEAR(oneLine, 0.064, 0.001);
    EXPECT_NEAR(thousand, 0.638, 0.001);
    // Same change is relatively bigger in a smaller codebase.
    EXPECT_GT(similarity::sizeScale(100, 1000), similarity::sizeScale(100, 100000));
}

namespace {

std::vector<std::string> moduleFile(int i) {
    auto n = std::to_string(i);
    return {"#include \"common.h\"", "int compute" + n + "(int value, int factor) {",
            "    int result = value * factor + " + n + ";",
            "    if (result > limit" + n + ") { result = clamp(result, 0, limit" + n + "); }",
            "    return result;", "}", "void register" + n + "(Registry& registry) {",
            "    registry.add(\"mod" + n + "\", &compute" + n + ");", "}"};
}

std::vector<std::string> foreignFile(int i) {
    auto n = std::to_string(i);
    return {"static const char* kQuery" + n + " = R\"SQL(",
            "  SELECT customer_id" + n + ", SUM(amount) AS revenue_q" + n + " FROM orders_" + n,
            "  WHERE status = 'shipped' AND region IN ('emea', 'apac') GROUP BY customer_id" + n,
            "  HAVING SUM(amount) > 1000 ORDER BY revenue_q" + n + " DESC LIMIT 50;", ")SQL\";"};
}

SimilarityAnalyzer moduleCodebase(int files) {
    SimilarityAnalyzer a;
    std::vector<FileChange> base;
    for (int i = 1; i <= files; ++i) base.push_back(addedFile("src/mod" + std::to_string(i) + ".cpp", moduleFile(i)));
    a.apply(base);
    return a;
}

} // namespace

TEST(SizeScale, NewFilesOutweighEditsAndDissimilarNewFilesMost) {
    SimilarityAnalyzer a = moduleCodebase(60);
    ASSERT_EQ(a.model().fileCount(), 60);

    std::vector<FileChange> newForeign, newSimilar, edits;
    for (int i = 1; i <= 30; ++i) {
        newForeign.push_back(addedFile("src/report" + std::to_string(i) + ".cpp", foreignFile(i)));
        newSimilar.push_back(addedFile("src/mod" + std::to_string(60 + i) + ".cpp", moduleFile(60 + i)));
        auto n = std::to_string(i);
        edits.push_back(addedFile("src/mod" + n + ".cpp",
                                  {"int tuned" + n + "(int value) {", "    int scaled = value * 3 - " + n + ";",
                                   "    return scaled < 0 ? 0 : scaled;", "}", "// tuned"}, false));
    }
    auto foreign = a.score(newForeign);
    auto similar = a.score(newSimilar);
    auto edited = a.score(edits);
    auto oneLine = a.score({addedFile("src/mod40.cpp", {"const char* kOne = \"SELECT name FROM users\";"}, false)});

    EXPECT_EQ(foreign.newFiles, 30);
    EXPECT_EQ(edited.newFiles, 0);

    // Breadth: new files outweigh edits to the same number of files; foreign beats similar.
    EXPECT_GT(foreign.breadth, similar.breadth);
    EXPECT_GT(similar.breadth, edited.breadth);
    EXPECT_GT(edited.breadth, oneLine.breadth);

    // File novelty reflects each new file's content.
    EXPECT_GT(foreign.fileNovelty, similar.fileNovelty);
    EXPECT_DOUBLE_EQ(edited.fileNovelty, 0.0);

    // Impact ordering requested: many new foreign files > many new similar files
    // > edits across existing files > a one-line change.
    EXPECT_GT(foreign.impact, similar.impact);
    EXPECT_GT(similar.impact, edited.impact);
    EXPECT_GT(edited.impact, 4 * oneLine.impact);
    EXPECT_LT(oneLine.size, 0.15);
}

TEST(SizeScale, BreadthIsLogRelativeToWeightedFileCount) {
    const AnalyzerOptions o;
    const double maxW = o.maxFileWeight();
    EXPECT_DOUBLE_EQ(maxW, 4.0);
    EXPECT_DOUBLE_EQ(similarity::breadthScale(0, 100, maxW), 0.0);
    EXPECT_DOUBLE_EQ(similarity::breadthScale(3, 0, maxW), 1.0);
    // Replacing the entire codebase with dissimilar new files is the maximum.
    EXPECT_DOUBLE_EQ(similarity::breadthScale(maxW * 100, 100, maxW), 1.0);
    EXPECT_LT(similarity::breadthScale(o.fileWeightModified, 100, maxW), 0.1);
}

TEST(SizeScale, FileWeightsAndSizeMixAreConfigurable) {
    std::vector<FileChange> newFiles;
    for (int i = 0; i < 10; ++i)
        newFiles.push_back(addedFile("src/new" + std::to_string(i) + ".cpp", {"int f" + std::to_string(i) + "();"}));
    std::vector<FileChange> base;
    for (int i = 0; i < 20; ++i)
        base.push_back(addedFile("src/b" + std::to_string(i) + ".cpp", {"int g" + std::to_string(i) + "();"}));

    SimilarityAnalyzer defaults;
    defaults.apply(base);
    AnalyzerOptions heavy;
    heavy.fileWeightNewBase = 10;
    heavy.sizeLineShare = 0.0;  // size == breadth
    SimilarityAnalyzer tuned(heavy);
    tuned.apply(base);

    auto d = defaults.score(newFiles);
    auto t = tuned.score(newFiles);
    EXPECT_DOUBLE_EQ(t.size, t.breadth);
    EXPECT_NE(d.breadth, t.breadth);
}

TEST(SizeScale, ModelLineCountTracksRemovals) {
    SimilarityAnalyzer a;
    a.apply({addedFile("a.cpp", kExisting)});
    EXPECT_EQ(a.model().meaningfulLines(), 4);  // the two bare "}" lines are not meaningful
    FileChange removal;
    removal.path = removal.oldPath = "a.cpp";
    removal.removedBlocks.push_back({"    return a + b;", "not in codebase"});
    a.apply({removal});
    EXPECT_EQ(a.model().meaningfulLines(), 3);  // unknown lines don't drive the count negative
}

// ------------------------------------------------------------------ Token novelty

TEST(TokenNovelty, LanguageModelProbabilities) {
    SimilarityAnalyzer a;
    a.apply({addedFile("a.cpp", {"x = y ;", "x = y ;", "x = z ;"})});
    const CodebaseModel& m = a.model();
    // Frequent tokens are more probable than rare ones; unseen tokens least of all.
    EXPECT_GT(m.unigramProbability("x"), m.unigramProbability("z"));
    EXPECT_GT(m.unigramProbability("z"), m.unigramProbability("never_seen"));
    EXPECT_NEAR(-std::log2(m.unigramProbability("never_seen")), m.unseenTokenBits(), 1e-9);
    // Context matters: after "=", "y" (seen twice) beats "z" (once) beats ";" (never).
    EXPECT_GT(m.bigramProbability("=", "y"), m.bigramProbability("=", "z"));
    EXPECT_GT(m.bigramProbability("=", "z"), m.bigramProbability("=", ";"));
    EXPECT_GT(m.distinctBigrams(), 0u);

    // Removing the code removes its pairs again.
    FileChange removal;
    removal.path = removal.oldPath = "a.cpp";
    removal.isDeleted = true;
    removal.removedBlocks.push_back({"x = y ;", "x = y ;", "x = z ;"});
    a.apply({removal});
    EXPECT_EQ(a.model().distinctBigrams(), 0u);
}

TEST(TokenNovelty, GradesRarityNotJustNovelty) {
    // The controlled scenarios from the exploration: common vs rare familiar tokens,
    // a renamed clone, and a foreign language. Vocabulary novelty cannot separate
    // the first two (all identifiers already exist); token novelty must.
    SimilarityAnalyzer a = moduleCodebase(60);
    auto common = a.score({addedFile("src/common.cpp", {
        "int compute1(int value) {", "    int result = value * value + value;",
        "    if (result > value) { result = value * result; }", "    return result * value + value;", "}"})});
    auto rare = a.score({addedFile("src/rare.cpp", {
        "int compute2(int value) {", "    int result = compute7(limit13, compute41(limit2, limit58));",
        "    result = register22(compute19(limit31, limit7), compute3(limit44, limit9));",
        "    return compute11(result, compute60(limit25, limit4));", "}"})});
    auto renamed = a.score({addedFile("src/renamed.cpp", {
        "#include \"common.h\"", "int harvest(int sprocket, int lattice) {",
        "    int quorum = sprocket * lattice + 61;",
        "    if (quorum > ceilingX) { quorum = bound(quorum, 0, ceilingX); }", "    return quorum;", "}"})});
    auto sql = a.score({addedFile("src/report.cpp", foreignFile(1))});

    EXPECT_DOUBLE_EQ(common.vocabularyNovelty, 0.0);
    EXPECT_DOUBLE_EQ(rare.vocabularyNovelty, 0.0);
    EXPECT_LT(common.tokenNovelty, rare.tokenNovelty);    // rarity is what differs
    EXPECT_LT(renamed.tokenNovelty, sql.tokenNovelty);
    EXPECT_GT(sql.tokenNovelty, 0.8);
    EXPECT_LT(common.tokenNovelty, 0.45);
    for (const auto* m : {&common, &rare, &renamed, &sql}) {
        EXPECT_GE(m->tokenNovelty, 0.0);
        EXPECT_LE(m->tokenNovelty, 1.0);
        EXPECT_GT(m->tokenBits, 0.0);
    }
}

TEST(TokenNovelty, OnlyAffectsScoreWhenWeighted) {
    SimilarityAnalyzer unweighted = moduleCodebase(20);
    AnalyzerOptions weighted;
    weighted.wToken = 1.0;
    SimilarityAnalyzer withToken(weighted);
    std::vector<FileChange> base;
    for (int i = 1; i <= 20; ++i) base.push_back(addedFile("src/mod" + std::to_string(i) + ".cpp", moduleFile(i)));
    withToken.apply(base);

    std::vector<FileChange> change = {addedFile("src/report.cpp", foreignFile(3))};
    auto off = unweighted.score(change);
    auto on = withToken.score(change);
    EXPECT_DOUBLE_EQ(off.tokenNovelty, on.tokenNovelty);  // always measured
    EXPECT_NE(off.score, on.score);                      // only scored when weighted

    // With weight 0 the score is exactly the weighted mean of the five original parts.
    const AnalyzerOptions d;
    double expected = 100.0 * (d.wShingle * off.shingleNovelty + d.wLine * off.lineNovelty +
                               d.wVocabulary * off.vocabularyNovelty + d.wCosine * (1 - off.cosineSimilarity) +
                               d.wFile * off.fileNovelty) /
                      (d.wShingle + d.wLine + d.wVocabulary + d.wCosine + d.wFile);
    EXPECT_NEAR(off.score, expected, 1e-9);
}

TEST(TokenNovelty, EmptyCodebaseIsFullyNovel) {
    SimilarityAnalyzer a;
    auto m = a.score({addedFile("a.cpp", kExisting)});
    EXPECT_DOUBLE_EQ(m.tokenNovelty, 1.0);
}

TEST(GitHistoryIntegration, MergeIsDiffedAgainstFirstParentOnly) {
    char tmpl[] = "/tmp/commit_divergence_merge_XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const std::string dir = tmpl;
    GitHistory git(dir);
    auto run = [&](std::vector<std::string> args) { return git.git(args).exitCode; };
    auto write = [&](const std::string& name, const std::string& body) { std::ofstream(dir + "/" + name) << body; };
    auto commit = [&](const std::string& msg) {
        ASSERT_EQ(run({"add", "-A"}), 0);
        ASSERT_EQ(run({"-c", "user.name=T", "-c", "user.email=t@e", "commit", "-q", "-m", msg}), 0);
    };
    ASSERT_EQ(run({"init", "-q", "-b", "main"}), 0);
    write("base.txt", "base\n");
    commit("base");
    ASSERT_EQ(run({"checkout", "-q", "-b", "side"}), 0);
    write("side.txt", "side work\n");
    commit("side");
    ASSERT_EQ(run({"checkout", "-q", "main"}), 0);
    write("main.txt", "main work\n");
    commit("main");
    ASSERT_EQ(run({"-c", "user.name=T", "-c", "user.email=t@e", "merge", "-q", "--no-ff", "-m", "merge", "side"}), 0);

    // Relative to its first parent (main), the merge only brings in side.txt.
    auto changes = git.commitChanges("HEAD");
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].path, "side.txt");

    HistoryQuery q;
    q.firstParent = true;
    q.includeMerges = true;
    EXPECT_EQ(git.listCommits(q).size(), 3u);  // base, main, merge
    (void)!std::system(("rm -rf '" + dir + "'").c_str());
}

// ------------------------------------------------------------------ Custom rules

TEST(Rules, RegexCountsMatchingLinesWithPathFilter) {
    RuleSpec spec;
    spec.id = "tests";
    spec.pattern = "^\\s*TE" "ST(_F)?\\s*\\(";
    spec.paths = {"*_test.cc"};
    std::string error;
    RuleSet rules = RuleSet::compile({spec}, error);
    ASSERT_TRUE(error.empty()) << error;

    FileChange t = addedFile("src/foo_test.cc", {"TE" "ST(Foo, A) {", "  // TE" "ST(not counted twice)", "}",
                                                  "  TE" "ST_F(Fixture, B) {", "int x = 1;"});
    t.removedBlocks.push_back({"TE" "ST(Foo, Old) {"});
    FileChange other = addedFile("src/foo.cc", {"TE" "ST(Ignored, ByPath) {"});
    auto d = rules.evaluate({t, other}, RuleContext{});
    ASSERT_EQ(d.size(), 1u);
    // 2 added and 1 removed in the same file net to +1 (the regex heuristic counts lines).
    EXPECT_EQ(d[0].added, 1);
    EXPECT_EQ(d[0].removed, 0);
    EXPECT_EQ(rules.countFile(0, "src/foo_test.cc", "TE" "ST(A,B){}\nTE" "ST_F(C,D){}\nint y;\n"), 2);
    EXPECT_EQ(rules.countFile(0, "src/foo.cc", "TE" "ST(A,B){}\n"), 0);  // path not selected
}

TEST(Rules, InPlaceEditsAreNotIntroductions) {
    RuleSpec spec;
    spec.id = "entry";
    spec.pattern = R"(\bint\s+main\s*\()";
    std::string error;
    RuleSet rules = RuleSet::compile({spec}, error);
    // Reformatting a main() signature: removed and re-added in the same file.
    FileChange reformat = addedFile("a.cc", {"int main(int argc, char** argv) {"}, false);
    reformat.removedBlocks.push_back({"int main(int argc,char**argv){"});
    // A main moved from b.cc to c.cc: removed in one file, introduced in another.
    FileChange from = addedFile("b.cc", {}, false);
    from.addedBlocks.clear();
    from.removedBlocks.push_back({"int main() {"});
    FileChange to = addedFile("c.cc", {"int main() {"});
    auto d = rules.evaluate({reformat, from, to}, RuleContext{});
    EXPECT_EQ(d[0].added, 1);
    EXPECT_EQ(d[0].removed, 1);
}

TEST(Rules, UnknownMethodAndBadPatternAreRejected) {
    RuleSpec spec;
    spec.id = "x";
    spec.pattern = "[unclosed";
    std::string error;
    EXPECT_EQ(makeRuleMatcher(spec, error), nullptr);
    EXPECT_NE(error.find("invalid regex"), std::string::npos);
    spec.pattern = "ok";
    spec.method = "tree-sitter";
    EXPECT_EQ(makeRuleMatcher(spec, error), nullptr);
    EXPECT_NE(error.find("not available yet"), std::string::npos);
}

// A precise method plugs in by implementing RuleMatcher; RuleSet and everything above
// it work unchanged. This stand-in counts whole-file occurrences via the context.
TEST(Rules, MatcherInterfaceSupportsContextAwareMethods) {
    struct WholeFileMatcher : RuleMatcher {
        RuleDelta countChange(const FileChange& change, const RuleContext& ctx) const override {
            int after = countFile(change.path, ctx.fileAt(ctx.commit, change.path));
            int before = countFile(change.path, ctx.fileAt(ctx.commit + "^", change.path));
            return {std::max(0, after - before), std::max(0, before - after)};
        }
        int countFile(const std::string&, const std::string& content) const override {
            int n = 0;
            for (size_t p = content.find("main("); p != std::string::npos; p = content.find("main(", p + 1)) ++n;
            return n;
        }
    };
    WholeFileMatcher m;
    RuleContext ctx;
    ctx.commit = "C";
    ctx.fileAt = [](const std::string& rev, const std::string&) {
        return rev == "C" ? std::string("main(\n/* multi\nline */ main(") : std::string("main(");
    };
    FileChange fc = addedFile("x.cc", {"anything"}, false);
    RuleDelta d = m.countChange(fc, ctx);
    EXPECT_EQ(d.added, 1);
    EXPECT_EQ(d.removed, 0);
}

TEST(GitHistoryIntegration, RuleTotalsMatchTreeOnFirstParentHistory) {
    char tmpl[] = "/tmp/commit_divergence_rules_XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const std::string dir = tmpl;
    GitHistory git(dir);
    auto run = [&](std::vector<std::string> args) { return git.git(args).exitCode; };
    auto write = [&](const std::string& name, const std::string& body) { std::ofstream(dir + "/" + name) << body; };
    auto commit = [&](const std::string& msg) {
        ASSERT_EQ(run({"add", "-A"}), 0);
        ASSERT_EQ(run({"-c", "user.name=T", "-c", "user.email=t@e", "commit", "-q", "-m", msg}), 0);
    };
    ASSERT_EQ(run({"init", "-q", "-b", "main"}), 0);
    write("a_test.cc", "TE" "ST(A, One) {}\n");
    commit("one test");
    ASSERT_EQ(run({"checkout", "-q", "-b", "feature"}), 0);
    write("b_test.cc", "TE" "ST(B, Two) {}\nTE" "ST(B, Three) {}\n");
    commit("two tests on a branch");
    ASSERT_EQ(run({"checkout", "-q", "main"}), 0);
    write("a_test.cc", "TE" "ST(A, One) {}\nTE" "ST(A, Four) {}\n");
    commit("another test on main");
    ASSERT_EQ(run({"-c", "user.name=T", "-c", "user.email=t@e", "merge", "-q", "--no-ff", "-m", "merge", "feature"}), 0);

    RuleSpec spec;
    spec.id = "tests";
    spec.pattern = "^\\s*TEST\\(";
    std::string error;
    RuleSet rules = RuleSet::compile({spec}, error);
    HistoryQuery q;
    q.firstParent = true;
    q.includeMerges = true;
    long long total = 0;
    for (const auto& c : git.listCommits(q)) {
        RuleContext ctx;
        ctx.commit = c.sha;
        auto d = rules.evaluate(git.commitChanges(c.sha), ctx);
        total += d[0].added - d[0].removed;
    }
    EXPECT_EQ(total, 4);  // exactly what the final tree contains
    (void)!std::system(("rm -rf '" + dir + "'").c_str());
}
