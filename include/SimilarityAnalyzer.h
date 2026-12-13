#ifndef SIMILARITYANALYZER_H
#define SIMILARITYANALYZER_H

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include "GitHistory.h"

// Per-commit similarity measurements. All novelty values are in [0, 1]:
// 0 = the change looks exactly like code that already exists, 1 = entirely unlike it.
struct DivergenceMetrics {
    int filesChanged = 0;
    int newFiles = 0;             // touched paths that did not exist before (renames excluded)
    int addedLines = 0;           // all added lines (incl. blank/trivial)
    int meaningfulLines = 0;      // added lines that contain at least one alphanumeric char
    int removedLines = 0;
    int meaningfulRemoved = 0;    // removed lines that contain at least one alphanumeric char
    long long codebaseLines = 0;  // meaningful lines in the codebase before this commit

    double shingleNovelty = 0.0;  // share of added token k-grams absent from the codebase
    double lineNovelty = 0.0;     // share of added (normalized) lines absent from the codebase
    double vocabularyNovelty = 0.0; // share of distinct identifiers never seen in the codebase
    double cosineSimilarity = 0.0;  // log-TF cosine between added tokens and the codebase
    // Mean over touched files: 1 for a new file type, 0.5 + 0.5 * content novelty for a
    // new file (so copies of existing code score 0.5, foreign code 1), 0 for edits.
    double fileNovelty = 0.0;

    // Token novelty: mean surprisal of the added tokens under a bigram model of the
    // codebase (each token predicted from the one before it, blended with its overall
    // frequency), divided by the surprisal of a never-seen token. 0 = perfectly
    // predictable code, 1 = every token as surprising as an unseen one. Unlike
    // vocabulary novelty it grades *how rare* tokens and token pairs are.
    double tokenNovelty = 0.0;
    double tokenBits = 0.0;       // mean surprisal in bits per added token

    double score = 0.0;           // weighted composite, 0..100

    long long codebaseFiles = 0;  // files in the codebase before this commit

    // Size scale: magnitude of the change relative to the codebase, 0..1, the mean of:
    //   lineScale = log(1 + meaningful lines changed) / log(1 + codebase lines)
    //   breadth   = log(1 + weighted files touched) / log(1 + max file weight * codebase files)
    // Files are weighted so that new files outweigh edits, and dissimilar new files outweigh
    // copies (see AnalyzerOptions::fileWeight*). Rewriting the whole codebase scores 1 on both.
    // The mix between the two is AnalyzerOptions::sizeLineShare (default: an even mean).
    double lineScale = 0.0;
    double breadth = 0.0;
    double size = 0.0;
    double impact = 0.0;          // score * size, 0..100: how much novel code entered
    bool hasAdditions = false;
};

struct AnalyzerOptions {
    int shingleSize = 5;
    // Composite weights; normalized internally so they need not sum to 1.
    double wShingle = 0.30;
    double wLine = 0.20;
    double wVocabulary = 0.20;
    double wCosine = 0.15;
    double wFile = 0.15;
    double wToken = 0.0;  // token novelty: reported, but not part of the score unless weighted

    // Files-touched weights for the breadth factor.
    double fileWeightModified = 0.5;   // edit to an existing file (or a deletion)
    double fileWeightRenamed = 0.25;   // pure rename/move, no content change
    double fileWeightNewBase = 2.0;    // new file whose content mirrors existing code
    double fileWeightNewNovel = 2.0;   // extra for a new file of entirely unseen content
    double maxFileWeight() const {
        return std::max({fileWeightModified, fileWeightRenamed, fileWeightNewBase + fileWeightNewNovel});
    }

    // Share of SIZE taken by the line scale; the rest comes from breadth.
    double sizeLineShare = 0.5;
};

// Tokenization helpers, exposed for testing.
namespace similarity {
std::vector<std::string> tokenize(const std::string& text);
std::string normalizeLine(const std::string& line);   // trimmed, whitespace-collapsed
bool isMeaningful(const std::string& normalizedLine); // has an alphanumeric character
bool isIdentifier(const std::string& token);
std::string fileExtension(const std::string& path);
// True for files written in a programming language (C/C++, Python, Go, JS/TS, ...).
// Documentation, data, markup, styles and build/config files return false.
bool isSourceFile(const std::string& path);
// Log-relative size of a change of `changedLines` against a codebase of `codebaseLines`.
double sizeScale(long long changedLines, long long codebaseLines);
// Log-relative breadth of `weightedFiles` against a codebase of `codebaseFiles` files.
double breadthScale(double weightedFiles, long long codebaseFiles, double maxFileWeight);
std::vector<uint64_t> shingles(const std::vector<std::string>& tokens, int k);
}

// Incrementally maintained model of the codebase: multisets of token shingles,
// normalized lines and tokens, plus the set of known paths and file extensions.
class CodebaseModel {
public:
    explicit CodebaseModel(int shingleSize = 5);

    void addBlock(const std::vector<std::string>& lines);
    void removeBlock(const std::vector<std::string>& lines);
    void addFile(const std::string& path);
    void removeFile(const std::string& path);

    bool empty() const { return totalTokens_ == 0; }
    int shingleSize() const { return k_; }

    int shingleCount(uint64_t h) const;
    int lineCount(const std::string& normalized) const;
    int tokenCount(const std::string& token) const;
    bool hasFile(const std::string& path) const;
    bool hasExtension(const std::string& ext) const;
    long long meaningfulLines() const { return meaningfulLines_; }
    long long fileCount() const { return static_cast<long long>(files_.size()); }
    double tokenVectorNorm() const;  // L2 norm of the log-TF vector

    // Token language model (add-0.5 smoothed unigram, Witten-Bell interpolated bigram).
    double unigramProbability(const std::string& token) const;
    double bigramProbability(const std::string& prev, const std::string& token) const;
    double unseenTokenBits() const;  // -log2 P(token never seen before)
    size_t distinctBigrams() const { return bigrams_.size(); }

    size_t distinctShingles() const { return shingles_.size(); }
    size_t distinctLines() const { return lines_.size(); }
    size_t distinctTokens() const { return tokens_.size(); }

private:
    void adjustToken(const std::string& token, int delta);
    void adjustBigrams(const std::vector<std::string>& tokens, int delta);
    static double weight(int count);

    int k_;
    std::unordered_map<uint64_t, int> shingles_;
    std::unordered_map<std::string, int> lines_;
    std::unordered_map<std::string, int> tokens_;
    std::unordered_map<uint64_t, int> bigrams_;   // hash(prev, token) -> count
    std::unordered_map<uint64_t, int> contexts_;  // hash(prev) -> times followed by a token
    std::unordered_map<std::string, int> files_;
    std::unordered_map<std::string, int> extensions_;
    long long meaningfulLines_ = 0;
    double normSquared_ = 0.0;
    long long totalTokens_ = 0;
};

class SimilarityAnalyzer {
public:
    explicit SimilarityAnalyzer(AnalyzerOptions options = {});

    // Scores a set of changes against the current model without modifying it.
    DivergenceMetrics score(const std::vector<FileChange>& changes) const;

    // Applies the changes to the model so later commits see them as "existing".
    void apply(const std::vector<FileChange>& changes);

    // Seeds the model with a full file (used to initialise from a base revision).
    void seedFile(const std::string& path, const std::string& content);

    const CodebaseModel& model() const { return model_; }
    const AnalyzerOptions& options() const { return options_; }

private:
    AnalyzerOptions options_;
    CodebaseModel model_;
};

#endif // SIMILARITYANALYZER_H
