// CI contract of the JSON report: strict validity, status/exit_code/gate, JSON error
// documents, and --output. Runs the real CommitDivergence binary on temporary repos.
#include "gtest/gtest.h"
#include "Json.h"
#include "Version.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

// ---------------------------------------------------------------- strict JSON parser

struct Value {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Value> items;
    std::vector<std::pair<std::string, Value>> members;

    const Value& operator[](const std::string& key) const {
        for (const auto& [k, v] : members) if (k == key) return v;
        static const Value missing;
        ADD_FAILURE() << "missing key '" << key << "'";
        return missing;
    }
    const Value& operator[](size_t i) const { return items.at(i); }
    bool has(const std::string& key) const {
        for (const auto& m : members) if (m.first == key) return true;
        return false;
    }
};

bool validUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len || i + len > s.size()) return false;
        for (int k = 1; k < len; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

class Parser {
public:
    explicit Parser(const std::string& text) : t_(text) {}
    Value parse() {
        if (!validUtf8(t_)) throw std::runtime_error("not valid UTF-8");
        Value v = value();
        ws();
        if (p_ != t_.size()) throw std::runtime_error("trailing data at " + std::to_string(p_));
        return v;
    }
private:
    void ws() { while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\n' || t_[p_] == '\r' || t_[p_] == '\t')) ++p_; }
    char peek() { ws(); if (p_ >= t_.size()) throw std::runtime_error("unexpected end"); return t_[p_]; }
    void expect(char c) { if (peek() != c) throw std::runtime_error(std::string("expected '") + c + "' at " + std::to_string(p_)); ++p_; }
    bool lit(const char* w) { size_t n = std::strlen(w); if (t_.compare(p_, n, w) == 0) { p_ += n; return true; } return false; }
    Value value() {
        char c = peek();
        Value v;
        if (c == '{') {
            v.kind = Value::Object; ++p_;
            if (peek() == '}') { ++p_; return v; }
            while (true) {
                std::string k = str(); expect(':');
                v.members.emplace_back(k, value());
                if (peek() == ',') { ++p_; continue; }
                expect('}'); return v;
            }
        }
        if (c == '[') {
            v.kind = Value::Array; ++p_;
            if (peek() == ']') { ++p_; return v; }
            while (true) {
                v.items.push_back(value());
                if (peek() == ',') { ++p_; continue; }
                expect(']'); return v;
            }
        }
        if (c == '"') { v.kind = Value::String; v.s = str(); return v; }
        if (lit("true")) { v.kind = Value::Bool; v.b = true; return v; }
        if (lit("false")) { v.kind = Value::Bool; return v; }
        if (lit("null")) return v;
        // number: -?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?
        size_t start = p_;
        if (t_[p_] == '-') ++p_;
        if (p_ < t_.size() && t_[p_] == '0') ++p_;
        else if (p_ < t_.size() && t_[p_] >= '1' && t_[p_] <= '9') while (p_ < t_.size() && isdigit((unsigned char)t_[p_])) ++p_;
        else throw std::runtime_error("bad value at " + std::to_string(start));
        if (p_ < t_.size() && t_[p_] == '.') { ++p_; if (!isdigit((unsigned char)t_[p_])) throw std::runtime_error("bad number"); while (isdigit((unsigned char)t_[p_])) ++p_; }
        if (p_ < t_.size() && (t_[p_] == 'e' || t_[p_] == 'E')) { ++p_; if (t_[p_] == '+' || t_[p_] == '-') ++p_; while (isdigit((unsigned char)t_[p_])) ++p_; }
        v.kind = Value::Number; v.n = std::stod(t_.substr(start, p_ - start));
        return v;
    }
    std::string str() {
        expect('"');
        std::string out;
        while (true) {
            if (p_ >= t_.size()) throw std::runtime_error("unterminated string");
            unsigned char c = t_[p_++];
            if (c == '"') return out;
            if (c < 0x20) throw std::runtime_error("raw control character in string");
            if (c != '\\') { out += static_cast<char>(c); continue; }
            char e = t_[p_++];
            switch (e) {
                case '"': out += '"'; break; case '\\': out += '\\'; break; case '/': out += '/'; break;
                case 'b': out += '\b'; break; case 'f': out += '\f'; break; case 'n': out += '\n'; break;
                case 'r': out += '\r'; break; case 't': out += '\t'; break;
                case 'u': { unsigned cp = std::stoul(t_.substr(p_, 4), nullptr, 16); p_ += 4; if (cp < 0x80) out += char(cp); else out += "?"; break; }
                default: throw std::runtime_error("bad escape");
            }
        }
    }
    const std::string& t_;
    size_t p_ = 0;
};

Value parseJson(const std::string& text) { return Parser(text).parse(); }

// ---------------------------------------------------------------- helpers

struct ToolRun { int exitCode; std::string out, err; };

ToolRun runTool(const std::string& args) {
    const std::string errFile = "/tmp/cd_json_test_stderr_" + std::to_string(getpid());
    std::string cmd = std::string(CD_BIN) + " " + args + " 2>" + errFile;
    ToolRun r{};
    FILE* p = popen(cmd.c_str(), "r");
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) r.out.append(buf, n);
    int status = pclose(p);
    r.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    std::ifstream e(errFile);
    std::stringstream ss;
    ss << e.rdbuf();
    r.err = ss.str();
    std::remove(errFile.c_str());
    return r;
}

class TempRepo {
public:
    TempRepo() {
        char tmpl[] = "/tmp/cd_json_repo_XXXXXX";
        dir_ = mkdtemp(tmpl);
        sh("git init -q -b main");
    }
    ~TempRepo() { std::filesystem::remove_all(dir_); }
    void write(const std::string& name, const std::string& body) { std::ofstream(dir_ + "/" + name) << body; }
    void commit(const std::string& msg) { sh("git add -A && git -c user.name=T -c user.email=t@e commit -q -m '" + msg + "'"); }
    void sh(const std::string& cmd) { ASSERT_EQ(std::system(("cd '" + dir_ + "' && " + cmd + " >/dev/null 2>&1").c_str()), 0) << cmd; }
    const std::string& dir() const { return dir_; }
private:
    std::string dir_;
};

void makeHistory(TempRepo& repo) {
    repo.write("a.c", "int add(int a, int b) { return a + b; }\n");
    repo.commit("first");
    repo.write("b.c", "int sub(int a, int b) { return a - b; }\nint mul(int a, int b) { return a * b; }\n");
    repo.commit("second: more math");
    repo.write("q.sql", "SELECT name FROM users WHERE active = 1 ORDER BY name;\n");
    repo.commit("third: foreign sql");
}

} // namespace

// ---------------------------------------------------------------- JSON helpers

TEST(JsonHelpers, EscapesAndAlwaysProducesValidUtf8) {
    EXPECT_EQ(jsonString("plain"), "\"plain\"");
    EXPECT_EQ(jsonString("q\"b\\n\nt\t"), "\"q\\\"b\\\\n\\nt\\t\"");
    EXPECT_EQ(jsonString(std::string("\x01\x1f\x7f", 3)), "\"\\u0001\\u001f\\u007f\"");
    EXPECT_EQ(jsonString("caf\xC3\xA9 \xE6\x97\xA5 \xF0\x9F\x98\x80"), "\"caf\xC3\xA9 \xE6\x97\xA5 \xF0\x9F\x98\x80\"");  // kept
    EXPECT_EQ(jsonString("bad\xFF" "byte"), "\"bad\xEF\xBF\xBD" "byte\"");              // invalid byte -> U+FFFD
    EXPECT_EQ(jsonString("\xC0\xAF"), "\"\xEF\xBF\xBD\xEF\xBF\xBD\"");                  // overlong encoding
    EXPECT_EQ(jsonString("\xED\xA0\x80"), "\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\"");  // UTF-16 surrogate
    EXPECT_EQ(jsonString("cut\xE6\x97"), "\"cut\xEF\xBF\xBD\xEF\xBF\xBD\"");            // truncated sequence
    for (const char* s : {"\xFF\xFE", "a\xC3", "\xF4\x90\x80\x80"}) EXPECT_NO_THROW(parseJson(jsonString(s))) << s;
}

TEST(JsonHelpers, NumbersAreAlwaysValidJson) {
    EXPECT_EQ(jsonNumber(1.5), "1.5000");
    EXPECT_EQ(jsonNumber(-2, 1), "-2.0");
    EXPECT_EQ(jsonNumber(std::nan("")), "null");
    EXPECT_EQ(jsonNumber(1.0 / 0.0), "null");
}

// ---------------------------------------------------------------- CLI contract

TEST(JsonReport, SuccessfulRunCarriesStatusAndSchema) {
    TempRepo repo;
    makeHistory(repo);
    ToolRun r = runTool("-C " + repo.dir() + " --no-config -f json");
    ASSERT_EQ(r.exitCode, 0) << r.err;
    Value d = parseJson(r.out);
    EXPECT_EQ(d["schema_version"].n, kJsonSchemaVersion);
    EXPECT_EQ(d["tool"]["name"].s, kToolName);
    EXPECT_EQ(d["tool"]["version"].s, kToolVersion);
    EXPECT_EQ(d["status"].s, "pass");
    EXPECT_EQ(d["exit_code"].n, 0);
    EXPECT_EQ(d["commits_analyzed"].n, 3);
    EXPECT_EQ(d["head"].s.size(), 40u);
    EXPECT_EQ(d["range"].kind, Value::Null);
    EXPECT_FALSE(d["gate"]["enabled"].b);
    EXPECT_TRUE(d["gate"]["passed"].b);
    ASSERT_EQ(d["commits"].items.size(), 3u);
    const Value& first = d["commits"][0];
    EXPECT_EQ(first["subject"].s, "first");
    ASSERT_EQ(first["flags"].kind, Value::Array);
    EXPECT_EQ(first["flags"][0].s, "BASELINE");
    for (const char* key : {"score", "impact", "adjusted_score", "size", "token_novelty", "z_score"})
        EXPECT_EQ(first[key].kind, Value::Number) << key;
    EXPECT_EQ(d["settings"]["scoring.weight_token"].s, "0");
    EXPECT_EQ(d["settings"]["ranking.rank_by"].s, "score");
    EXPECT_EQ(d["warnings"].kind, Value::Array);
}

TEST(JsonReport, FailingGateReportsViolationsAndExitsThree) {
    TempRepo repo;
    makeHistory(repo);
    ToolRun r = runTool("-C " + repo.dir() + " --no-config -f json --fail-above 1");
    EXPECT_EQ(r.exitCode, 3);
    Value d = parseJson(r.out);
    EXPECT_EQ(d["status"].s, "fail");
    EXPECT_EQ(d["exit_code"].n, 3);
    EXPECT_TRUE(d["gate"]["enabled"].b);
    EXPECT_DOUBLE_EQ(d["gate"]["threshold"].n, 1.0);
    EXPECT_FALSE(d["gate"]["passed"].b);
    ASSERT_EQ(d["gate"]["violations"].items.size(), 2u);  // both non-baseline commits score above 1
    EXPECT_GT(d["gate"]["violations"][0]["value"].n, 1.0);
    EXPECT_NE(r.err.find("divergence check failed: 2 commits"), std::string::npos) << r.err;

    ToolRun ok = runTool("-C " + repo.dir() + " --no-config -f json --fail-above 100");
    EXPECT_EQ(ok.exitCode, 0);
    EXPECT_EQ(parseJson(ok.out)["status"].s, "pass");
}

TEST(JsonReport, ErrorsAreJsonDocuments) {
    TempRepo repo;
    makeHistory(repo);
    const std::string conf = repo.dir() + "/../cd_json_bad_" + std::to_string(getpid()) + ".conf";
    std::ofstream(conf) << "[rule.x]\npattern = (\n[rule.y]\npattern = [\n";
    struct Case { std::string args; int exitCode; std::string expect; } cases[] = {
        {"--frobnicate -f json", 1, "unknown option '--frobnicate'"},
        {"-C /tmp -f json", 1, "is not a git repository"},
        {"-C " + repo.dir() + " --config " + conf + " -f json", 1, "line 2: rule 'x': invalid regex"},
    };
    for (const auto& c : cases) {
        ToolRun r = runTool(c.args);
        EXPECT_EQ(r.exitCode, c.exitCode) << c.args;
        Value d = parseJson(r.out);
        EXPECT_EQ(d["status"].s, "error") << c.args;
        EXPECT_EQ(d["exit_code"].n, c.exitCode);
        ASSERT_FALSE(d["errors"].items.empty()) << c.args;
        EXPECT_NE(d["errors"][0].s.find(c.expect), std::string::npos) << d["errors"][0].s;
    }
    // Both broken rules are listed, each as its own error.
    Value d = parseJson(runTool("-C " + repo.dir() + " --config " + conf + " -f json").out);
    EXPECT_EQ(d["errors"].items.size(), 2u);
    std::remove(conf.c_str());

    // Without -f json, errors stay plain text on stderr and stdout is empty.
    ToolRun plain = runTool("-C /tmp");
    EXPECT_EQ(plain.exitCode, 1);
    EXPECT_TRUE(plain.out.empty());
}

TEST(JsonReport, OutputFlagWritesFileAndKeepsStdoutClean) {
    TempRepo repo;
    makeHistory(repo);
    const std::string file = repo.dir() + "/report.json";
    ToolRun r = runTool("-C " + repo.dir() + " --no-config -f json -o " + file);
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_TRUE(r.out.empty());
    std::ifstream in(file);
    std::stringstream ss;
    ss << in.rdbuf();
    EXPECT_EQ(parseJson(ss.str())["status"].s, "pass");

    // Errors are written to the file too, so a CI artifact always exists.
    const std::string errFile = repo.dir() + "/error.json";
    ToolRun e = runTool("-C /tmp -f json -o " + errFile);
    EXPECT_EQ(e.exitCode, 1);
    std::ifstream ein(errFile);
    std::stringstream es;
    es << ein.rdbuf();
    EXPECT_EQ(parseJson(es.str())["status"].s, "error");
}

TEST(JsonReport, RulesAndWarningsInReport) {
    TempRepo repo;
    makeHistory(repo);
    ToolRun r = runTool("-C " + repo.dir() + " --no-config -f json --rule 'fns=\\bint\\s+\\w+\\(' --rule 'all=.*'");
    ASSERT_EQ(r.exitCode, 0) << r.err;
    Value d = parseJson(r.out);
    ASSERT_EQ(d["rules"].items.size(), 2u);
    EXPECT_EQ(d["rules"][0]["id"].s, "fns");
    EXPECT_EQ(d["rules"][0]["end"].n, 3);
    EXPECT_EQ(d["commits"][1]["rules"]["fns"]["added"].n, 2);
    ASSERT_FALSE(d["warnings"].items.empty());  // `.*` matches empty lines
    EXPECT_NE(d["warnings"][0].s.find("rule 'all'"), std::string::npos);
}

TEST(JsonReport, VersionFlag) {
    ToolRun r = runTool("--version");
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.out, std::string(kToolName) + " " + kToolVersion + "\n");
}
