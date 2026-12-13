#include "SimilarityAnalyzer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <unordered_set>

namespace similarity {

namespace {
bool isIdentStart(unsigned char c) { return std::isalpha(c) || c == '_'; }
bool isIdentChar(unsigned char c) { return std::isalnum(c) || c == '_'; }
} // namespace

std::vector<std::string> tokenize(const std::string& text) {
    std::vector<std::string> tokens;
    size_t i = 0, n = text.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isspace(c)) { ++i; continue; }
        size_t start = i;
        if (isIdentStart(c)) {
            while (i < n && isIdentChar(static_cast<unsigned char>(text[i]))) ++i;
        } else if (std::isdigit(c)) {
            while (i < n && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '.')) ++i;
        } else {
            ++i;  // single punctuation / operator character
        }
        tokens.emplace_back(text, start, i - start);
    }
    return tokens;
}

std::string normalizeLine(const std::string& line) {
    std::string out;
    out.reserve(line.size());
    bool pendingSpace = false;
    for (unsigned char c : line) {
        if (std::isspace(c)) {
            pendingSpace = !out.empty();
        } else {
            if (pendingSpace) out.push_back(' ');
            pendingSpace = false;
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool isMeaningful(const std::string& normalizedLine) {
    return std::any_of(normalizedLine.begin(), normalizedLine.end(),
                       [](unsigned char c) { return std::isalnum(c); });
}

bool isIdentifier(const std::string& token) {
    return token.size() >= 2 && isIdentStart(static_cast<unsigned char>(token[0]));
}

std::string fileExtension(const std::string& path) {
    auto slash = path.find_last_of('/');
    std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    auto dot = base.find_last_of('.');
    if (dot == std::string::npos || dot == 0) return base;  // e.g. "Makefile", ".gitignore"
    std::string ext = base.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
    return ext;
}

bool isSourceFile(const std::string& path) {
    static const std::unordered_set<std::string> kSourceExtensions = {
        // C family
        ".c", ".h", ".cc", ".cpp", ".cxx", ".c++", ".hh", ".hpp", ".hxx", ".h++", ".inl", ".ipp",
        ".tcc", ".m", ".mm", ".cu", ".cuh",
        // JVM / .NET
        ".java", ".kt", ".kts", ".scala", ".groovy", ".clj", ".cljs", ".cljc", ".cs", ".fs", ".fsx", ".vb",
        // Systems / compiled
        ".go", ".rs", ".swift", ".zig", ".nim", ".d", ".dart", ".f", ".f90", ".f95", ".for",
        ".ada", ".adb", ".ads", ".pas", ".asm", ".s",
        // Scripting
        ".py", ".pyi", ".pyx", ".rb", ".php", ".pl", ".pm", ".lua", ".r", ".jl", ".tcl",
        ".sh", ".bash", ".zsh", ".fish", ".ps1", ".psm1", ".bat", ".cmd",
        // Web languages (code, not markup/styles)
        ".js", ".jsx", ".mjs", ".cjs", ".ts", ".tsx", ".mts", ".cts", ".vue", ".svelte",
        // Functional
        ".hs", ".lhs", ".ml", ".mli", ".elm", ".ex", ".exs", ".erl", ".hrl", ".lisp", ".el",
        ".scm", ".rkt",
        // Hardware / query / shaders
        ".v", ".sv", ".svh", ".vhd", ".vhdl", ".sql", ".glsl", ".hlsl", ".metal", ".proto",
        ".sol",
    };
    return kSourceExtensions.count(fileExtension(path)) > 0;
}

double sizeScale(long long changedLines, long long codebaseLines) {
    if (changedLines <= 0) return 0.0;
    if (codebaseLines <= 0) return 1.0;
    return std::min(1.0, std::log1p(double(changedLines)) / std::log1p(double(codebaseLines)));
}

double breadthScale(double weightedFiles, long long codebaseFiles, double maxFileWeight) {
    if (weightedFiles <= 0) return 0.0;
    if (codebaseFiles <= 0 || maxFileWeight <= 0) return 1.0;
    return std::min(1.0, std::log1p(weightedFiles) / std::log1p(maxFileWeight * double(codebaseFiles)));
}

std::vector<uint64_t> shingles(const std::vector<std::string>& tokens, int k) {
    std::vector<uint64_t> out;
    if (k <= 0 || tokens.size() < static_cast<size_t>(k)) return out;
    out.reserve(tokens.size() - k + 1);
    for (size_t i = 0; i + k <= tokens.size(); ++i) {
        uint64_t h = 1469598103934665603ULL;  // FNV-1a
        for (int j = 0; j < k; ++j) {
            for (unsigned char c : tokens[i + j]) { h ^= c; h *= 1099511628211ULL; }
            h ^= 0x1f; h *= 1099511628211ULL;   // token separator
        }
        out.push_back(h);
    }
    return out;
}

} // namespace similarity

namespace {

std::vector<std::string> blockTokens(const std::vector<std::string>& lines) {
    std::vector<std::string> tokens;
    for (const auto& l : lines) {
        auto t = similarity::tokenize(l);
        tokens.insert(tokens.end(), t.begin(), t.end());
    }
    return tokens;
}

uint64_t fnv(const std::string& s, uint64_t h = 1469598103934665603ULL) {
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    return h;
}
uint64_t tokenHash(const std::string& t) { return fnv(t); }
uint64_t pairHash(const std::string& a, const std::string& b) {
    uint64_t h = fnv(a);
    h ^= 0x1f; h *= 1099511628211ULL;  // separator so ("ab","c") != ("a","bc")
    return fnv(b, h);
}

constexpr double kUnigramAlpha = 0.5;     // add-alpha smoothing for unseen tokens
constexpr double kBigramConfidence = 5.0; // Witten-Bell-style: trust bigrams after ~5 observations

template <typename Map, typename Key>
void adjust(Map& m, const Key& key, int delta) {
    auto it = m.find(key);
    if (delta > 0) {
        if (it == m.end()) m.emplace(key, delta); else it->second += delta;
    } else if (it != m.end()) {
        it->second += delta;
        if (it->second <= 0) m.erase(it);
    }
}

template <typename Map, typename Key>
int lookup(const Map& m, const Key& key) {
    auto it = m.find(key);
    return it == m.end() ? 0 : it->second;
}

} // namespace

// ---------------------------------------------------------------- CodebaseModel

CodebaseModel::CodebaseModel(int shingleSize) : k_(std::max(1, shingleSize)) {}

double CodebaseModel::weight(int count) { return count > 0 ? 1.0 + std::log(count) : 0.0; }

void CodebaseModel::adjustToken(const std::string& token, int delta) {
    int before = lookup(tokens_, token);
    if (delta < 0 && before == 0) return;
    adjust(tokens_, token, delta);
    int after = lookup(tokens_, token);
    normSquared_ += weight(after) * weight(after) - weight(before) * weight(before);
    totalTokens_ += after - before;
}

void CodebaseModel::adjustBigrams(const std::vector<std::string>& tokens, int delta) {
    for (size_t i = 1; i < tokens.size(); ++i) {
        adjust(bigrams_, pairHash(tokens[i - 1], tokens[i]), delta);
        adjust(contexts_, tokenHash(tokens[i - 1]), delta);
    }
}

double CodebaseModel::unigramProbability(const std::string& token) const {
    double c = lookup(tokens_, token);
    return (c + kUnigramAlpha) / (double(totalTokens_) + kUnigramAlpha * double(tokens_.size() + 1));
}

double CodebaseModel::bigramProbability(const std::string& prev, const std::string& token) const {
    double context = lookup(contexts_, tokenHash(prev));
    double unigram = unigramProbability(token);
    if (context <= 0) return unigram;
    double pair = lookup(bigrams_, pairHash(prev, token));
    double lambda = context / (context + kBigramConfidence);
    return lambda * (pair / context) + (1.0 - lambda) * unigram;
}

double CodebaseModel::unseenTokenBits() const {
    return -std::log2(kUnigramAlpha / (double(totalTokens_) + kUnigramAlpha * double(tokens_.size() + 1)));
}

void CodebaseModel::addBlock(const std::vector<std::string>& lines) {
    for (const auto& l : lines) {
        auto norm = similarity::normalizeLine(l);
        if (similarity::isMeaningful(norm)) { adjust(lines_, norm, 1); ++meaningfulLines_; }
    }
    auto tokens = blockTokens(lines);
    for (const auto& t : tokens) adjustToken(t, 1);
    adjustBigrams(tokens, 1);
    for (auto h : similarity::shingles(tokens, k_)) adjust(shingles_, h, 1);
}

void CodebaseModel::removeBlock(const std::vector<std::string>& lines) {
    for (const auto& l : lines) {
        auto norm = similarity::normalizeLine(l);
        if (similarity::isMeaningful(norm) && lookup(lines_, norm) > 0) {
            adjust(lines_, norm, -1);
            --meaningfulLines_;
        }
    }
    auto tokens = blockTokens(lines);
    for (const auto& t : tokens) adjustToken(t, -1);
    adjustBigrams(tokens, -1);
    for (auto h : similarity::shingles(tokens, k_)) adjust(shingles_, h, -1);
}

void CodebaseModel::addFile(const std::string& path) {
    adjust(files_, path, 1);
    adjust(extensions_, similarity::fileExtension(path), 1);
}

void CodebaseModel::removeFile(const std::string& path) {
    if (lookup(files_, path) == 0) return;
    adjust(files_, path, -1);
    adjust(extensions_, similarity::fileExtension(path), -1);
}

int CodebaseModel::shingleCount(uint64_t h) const { return lookup(shingles_, h); }
int CodebaseModel::lineCount(const std::string& n) const { return lookup(lines_, n); }
int CodebaseModel::tokenCount(const std::string& t) const { return lookup(tokens_, t); }
bool CodebaseModel::hasFile(const std::string& p) const { return lookup(files_, p) > 0; }
bool CodebaseModel::hasExtension(const std::string& e) const { return lookup(extensions_, e) > 0; }
double CodebaseModel::tokenVectorNorm() const { return std::sqrt(std::max(0.0, normSquared_)); }

// ----------------------------------------------------------- SimilarityAnalyzer

SimilarityAnalyzer::SimilarityAnalyzer(AnalyzerOptions options)
    : options_(options), model_(options.shingleSize) {}

DivergenceMetrics SimilarityAnalyzer::score(const std::vector<FileChange>& changes) const {
    DivergenceMetrics m;

    size_t shingleTotal = 0, shingleNovel = 0;
    size_t lineNovel = 0;
    std::unordered_map<std::string, int> addedTokenTf;
    std::unordered_set<std::string> addedIdentifiers;
    double fileNoveltySum = 0.0;
    int fileNoveltyCount = 0;
    double weightedFiles = 0.0;
    double surprisalBits = 0.0;
    size_t surprisalTokens = 0;

    for (const auto& fc : changes) {
        ++m.filesChanged;
        for (const auto& b : fc.removedBlocks) {
            m.removedLines += static_cast<int>(b.size());
            for (const auto& l : b)
                if (similarity::isMeaningful(similarity::normalizeLine(l))) ++m.meaningfulRemoved;
        }
        if (fc.isDeleted) { weightedFiles += options_.fileWeightModified; continue; }

        // Per-file counters, so each new file's own content can be judged.
        size_t fileShingles = 0, fileShinglesNovel = 0, fileLines = 0, fileLinesNovel = 0;
        for (const auto& block : fc.addedBlocks) {
            m.addedLines += static_cast<int>(block.size());
            for (const auto& l : block) {
                auto norm = similarity::normalizeLine(l);
                if (!similarity::isMeaningful(norm)) continue;
                ++fileLines;
                if (model_.lineCount(norm) == 0) ++fileLinesNovel;
            }
            auto tokens = blockTokens(block);
            for (size_t ti = 0; ti < tokens.size(); ++ti) {
                const auto& t = tokens[ti];
                ++addedTokenTf[t];
                if (similarity::isIdentifier(t)) addedIdentifiers.insert(t);
                double p = ti > 0 ? model_.bigramProbability(tokens[ti - 1], t) : model_.unigramProbability(t);
                surprisalBits += -std::log2(p);
                ++surprisalTokens;
            }
            for (auto h : similarity::shingles(tokens, model_.shingleSize())) {
                ++fileShingles;
                if (model_.shingleCount(h) == 0) ++fileShinglesNovel;
            }
        }
        m.meaningfulLines += static_cast<int>(fileLines);
        lineNovel += fileLinesNovel;
        shingleTotal += fileShingles;
        shingleNovel += fileShinglesNovel;

        // How unlike existing code this file's additions are (0.5 when nothing to compare).
        const double content = fileShingles > 0 ? double(fileShinglesNovel) / fileShingles
                             : fileLines > 0 ? double(fileLinesNovel) / fileLines : 0.5;
        const bool renamed = fc.oldPath != fc.path && model_.hasFile(fc.oldPath);
        const bool newPath = !model_.hasFile(fc.path) && !renamed;

        if (newPath) {
            ++m.newFiles;
            weightedFiles += options_.fileWeightNewBase + options_.fileWeightNewNovel * content;
        } else if (renamed && fc.addedBlocks.empty() && fc.removedBlocks.empty()) {
            weightedFiles += options_.fileWeightRenamed;
        } else {
            weightedFiles += options_.fileWeightModified;
        }

        if (!fc.isBinary || fc.isNew) {
            double fn = 0.0;
            if (newPath && !model_.hasExtension(similarity::fileExtension(fc.path))) fn = 1.0;
            else if (newPath) fn = 0.5 + 0.5 * content;
            fileNoveltySum += fn;
            ++fileNoveltyCount;
        }
    }

    m.hasAdditions = !addedTokenTf.empty();

    // Weighted average over the components that are defined for this commit.
    double weighted = 0.0, weightSum = 0.0;
    auto contribute = [&](bool defined, double weight, double value) {
        if (defined && weight > 0) { weighted += weight * value; weightSum += weight; }
    };

    if (shingleTotal > 0) m.shingleNovelty = double(shingleNovel) / shingleTotal;
    contribute(shingleTotal > 0, options_.wShingle, m.shingleNovelty);

    if (m.meaningfulLines > 0) m.lineNovelty = double(lineNovel) / m.meaningfulLines;
    contribute(m.meaningfulLines > 0, options_.wLine, m.lineNovelty);

    if (!addedIdentifiers.empty()) {
        size_t unseen = 0;
        for (const auto& id : addedIdentifiers) if (model_.tokenCount(id) == 0) ++unseen;
        m.vocabularyNovelty = double(unseen) / addedIdentifiers.size();
    }
    contribute(!addedIdentifiers.empty(), options_.wVocabulary, m.vocabularyNovelty);

    if (!addedTokenTf.empty()) {
        double dot = 0.0, normA = 0.0;
        for (const auto& [tok, tf] : addedTokenTf) {
            double wa = 1.0 + std::log(tf);
            normA += wa * wa;
            int c = model_.tokenCount(tok);
            if (c > 0) dot += wa * (1.0 + std::log(c));
        }
        double normC = model_.tokenVectorNorm();
        m.cosineSimilarity = (normA > 0 && normC > 0) ? dot / (std::sqrt(normA) * normC) : 0.0;
    }
    contribute(!addedTokenTf.empty(), options_.wCosine, 1.0 - m.cosineSimilarity);

    if (surprisalTokens > 0) {
        m.tokenBits = surprisalBits / double(surprisalTokens);
        m.tokenNovelty = model_.empty() ? 1.0 : std::min(1.0, m.tokenBits / model_.unseenTokenBits());
    }
    contribute(surprisalTokens > 0, options_.wToken, m.tokenNovelty);

    if (fileNoveltyCount > 0) m.fileNovelty = fileNoveltySum / fileNoveltyCount;
    contribute(fileNoveltyCount > 0 && m.hasAdditions, options_.wFile, m.fileNovelty);

    m.score = weightSum > 0 ? 100.0 * weighted / weightSum : 0.0;

    m.codebaseLines = model_.meaningfulLines();
    m.codebaseFiles = model_.fileCount();
    m.lineScale = similarity::sizeScale(m.meaningfulLines + m.meaningfulRemoved, m.codebaseLines);
    m.breadth = similarity::breadthScale(weightedFiles, m.codebaseFiles, options_.maxFileWeight());
    const double share = std::clamp(options_.sizeLineShare, 0.0, 1.0);
    m.size = share * m.lineScale + (1.0 - share) * m.breadth;
    m.impact = m.score * m.size;
    return m;
}

void SimilarityAnalyzer::apply(const std::vector<FileChange>& changes) {
    for (const auto& fc : changes) {
        for (const auto& b : fc.removedBlocks) model_.removeBlock(b);
        for (const auto& b : fc.addedBlocks) model_.addBlock(b);

        if (fc.isDeleted) {
            model_.removeFile(fc.path);
        } else if (fc.oldPath != fc.path && model_.hasFile(fc.oldPath)) {
            model_.removeFile(fc.oldPath);
            model_.addFile(fc.path);
        } else if (!model_.hasFile(fc.path)) {
            model_.addFile(fc.path);
        }
    }
}

void SimilarityAnalyzer::seedFile(const std::string& path, const std::string& content) {
    model_.addFile(path);
    if (content.find('\0') != std::string::npos) return;  // binary
    std::vector<std::string> lines;
    std::istringstream in(content);
    std::string line;
    while (std::getline(in, line)) lines.push_back(line);
    model_.addBlock(lines);
}
