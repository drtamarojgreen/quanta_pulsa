#include "GitHistory.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <spawn.h>
#include <sstream>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace {

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string line;
    std::istringstream in(text);
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

bool startsWith(const std::string& s, const std::string& prefix) {
    return s.compare(0, prefix.size(), prefix) == 0;
}

// Strips the "a/" or "b/" prefix git adds to diff paths; returns "" for /dev/null.
std::string stripDiffPrefix(const std::string& raw) {
    std::string p = raw;
    // Strip trailing tab-separated timestamp some diff tools add.
    auto tab = p.find('\t');
    if (tab != std::string::npos) p.erase(tab);
    if (p == "/dev/null") return "";
    if (p.size() >= 2 && p.front() == '"' && p.back() == '"') p = p.substr(1, p.size() - 2);
    if (startsWith(p, "a/") || startsWith(p, "b/")) p = p.substr(2);
    return p;
}

} // namespace

GitHistory::GitHistory(std::string repoPath) : repoPath_(std::move(repoPath)) {}

CommandResult GitHistory::git(const std::vector<std::string>& args) const {
    CommandResult result;
    int pipefd[2];
    if (pipe(pipefd) != 0) return result;

    // posix_spawn (vfork semantics) instead of fork(): fork() must copy the parent's
    // page tables, which gets slow once the in-memory codebase model is large.
    std::vector<std::string> full = {"git", "-C", repoPath_, "-c", "core.quotePath=false"};
    full.insert(full.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : full) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);  // stdout -> pipe
    posix_spawn_file_actions_addclose(&actions, pipefd[0]);
    posix_spawn_file_actions_addclose(&actions, pipefd[1]);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    pid_t pid = -1;
    int spawnErr = posix_spawnp(&pid, "git", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawnErr != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return result;
    }

    close(pipefd[1]);
    char buf[65536];
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        result.out.append(buf, static_cast<size_t>(n));
    }
    close(pipefd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return result;
}

bool GitHistory::isRepository() const {
    return git({"rev-parse", "--git-dir"}).exitCode == 0;
}

std::string GitHistory::resolve(const std::string& rev) const {
    auto r = git({"rev-parse", "--verify", "--quiet", rev + "^{commit}"});
    if (r.exitCode != 0) return "";
    auto lines = splitLines(r.out);
    return lines.empty() ? "" : lines.front();
}

std::vector<CommitInfo> GitHistory::listCommits(const HistoryQuery& query) const {
    // Unit/record separators keep subjects containing any printable text intact.
    std::vector<std::string> args = {"log", "--topo-order", "--reverse",
                                     "--format=%H%x1f%P%x1f%an%x1f%aI%x1f%s%x1e"};
    if (!query.includeMerges) args.push_back("--no-merges");
    if (query.firstParent) args.push_back("--first-parent");
    if (query.maxCount > 0) args.push_back("--max-count=" + std::to_string(query.maxCount));
    args.push_back(query.range.empty() ? "HEAD" : query.range);
    args.push_back("--");

    std::vector<CommitInfo> commits;
    auto r = git(args);
    if (r.exitCode != 0) return commits;

    std::string record;
    std::istringstream in(r.out);
    while (std::getline(in, record, '\x1e')) {
        while (!record.empty() && (record.front() == '\n' || record.front() == '\r')) record.erase(0, 1);
        if (record.empty()) continue;
        std::vector<std::string> fields;
        std::string field;
        std::istringstream rs(record);
        while (std::getline(rs, field, '\x1f')) fields.push_back(field);
        if (fields.size() < 5) continue;

        CommitInfo c;
        c.sha = fields[0];
        std::istringstream ps(fields[1]);
        std::string parent;
        while (ps >> parent) ++c.parentCount;
        c.author = fields[2];
        c.date = fields[3];
        c.subject = fields[4];
        commits.push_back(std::move(c));
    }
    return commits;
}

std::vector<FileChange> GitHistory::commitChanges(const std::string& sha) const {
    // Merges are diffed against their first parent only. Note: "-m --first-parent" is
    // NOT equivalent: diff-tree ignores --first-parent there and emits one diff per
    // parent, double-counting merged work. --diff-merges=first-parent needs git 2.31+.
    const std::vector<std::string> common = {"-p", "-M", "--root", "--no-commit-id", "--unified=0",
                                             "--no-color", "--no-ext-diff"};
    std::vector<std::string> args = {"diff-tree", "--diff-merges=first-parent"};
    args.insert(args.end(), common.begin(), common.end());
    args.push_back(sha);
    auto r = git(args);
    if (r.exitCode == 0) return parseUnifiedDiff(r.out);

    // Older git: diff merges against the first parent explicitly.
    auto parents = git({"rev-list", "--parents", "-n", "1", sha});
    if (parents.exitCode != 0) return {};
    std::istringstream ps(parents.out);
    std::string self, firstParent, other;
    ps >> self >> firstParent >> other;
    if (!other.empty()) {
        r = git({"diff", "-M", "--unified=0", "--no-color", "--no-ext-diff", firstParent, sha});
    } else {
        args = {"diff-tree"};
        args.insert(args.end(), common.begin(), common.end());
        args.push_back(sha);
        r = git(args);
    }
    return r.exitCode == 0 ? parseUnifiedDiff(r.out) : std::vector<FileChange>{};
}

std::vector<std::string> GitHistory::listFiles(const std::string& rev) const {
    auto r = git({"ls-tree", "-r", "--name-only", "-z", rev});
    std::vector<std::string> files;
    if (r.exitCode != 0) return files;
    std::string name;
    std::istringstream in(r.out);
    while (std::getline(in, name, '\0')) {
        if (!name.empty()) files.push_back(name);
    }
    return files;
}

std::vector<std::pair<std::string, size_t>> GitHistory::listFilesWithSizes(const std::string& rev) const {
    // Entry format: "<mode> <type> <object> <size>\t<path>\0"
    auto r = git({"ls-tree", "-r", "-l", "-z", rev});
    std::vector<std::pair<std::string, size_t>> files;
    if (r.exitCode != 0) return files;
    std::string entry;
    std::istringstream in(r.out);
    while (std::getline(in, entry, '\0')) {
        auto tab = entry.find('\t');
        if (tab == std::string::npos) continue;
        std::istringstream meta(entry.substr(0, tab));
        std::string mode, type, object, size;
        meta >> mode >> type >> object >> size;
        if (type != "blob") continue;
        files.emplace_back(entry.substr(tab + 1), static_cast<size_t>(std::strtoull(size.c_str(), nullptr, 10)));
    }
    return files;
}

std::string GitHistory::fileContent(const std::string& rev, const std::string& path) const {
    auto r = git({"show", rev + ":" + path});
    return r.exitCode == 0 ? r.out : "";
}

std::vector<FileChange> GitHistory::parseUnifiedDiff(const std::string& diff) {
    std::vector<FileChange> changes;
    FileChange* current = nullptr;
    bool inHunk = false;
    char lastKind = 0;  // '+' or '-' of the previous hunk line, to group contiguous runs

    for (const auto& line : splitLines(diff)) {
        if (startsWith(line, "diff --git ")) {
            changes.emplace_back();
            current = &changes.back();
            inHunk = false;
            lastKind = 0;
            // Best-effort path from the header; refined by ---/+++ or rename lines.
            auto bpos = line.rfind(" b/");
            if (bpos != std::string::npos) current->path = current->oldPath = line.substr(bpos + 3);
            continue;
        }
        if (!current) continue;

        if (startsWith(line, "@@")) {
            inHunk = true;
            lastKind = 0;
            continue;
        }

        if (inHunk) {
            if (!line.empty() && (line[0] == '+' || line[0] == '-')) {
                char kind = line[0];
                auto& blocks = (kind == '+') ? current->addedBlocks : current->removedBlocks;
                if (kind != lastKind || blocks.empty()) blocks.emplace_back();
                blocks.back().push_back(line.substr(1));
                lastKind = kind;
                continue;
            }
            if (startsWith(line, "\\")) continue;  // "\ No newline at end of file"
            if (!line.empty() && line[0] == ' ') { lastKind = 0; continue; }
            inHunk = false;  // fall through to header parsing
        }

        if (startsWith(line, "new file mode")) current->isNew = true;
        else if (startsWith(line, "deleted file mode")) current->isDeleted = true;
        else if (startsWith(line, "rename from ")) current->oldPath = line.substr(12);
        else if (startsWith(line, "rename to ")) current->path = line.substr(10);
        else if (startsWith(line, "Binary files ") || startsWith(line, "GIT binary patch")) current->isBinary = true;
        else if (startsWith(line, "--- ")) {
            auto p = stripDiffPrefix(line.substr(4));
            if (p.empty()) current->isNew = true; else current->oldPath = p;
        } else if (startsWith(line, "+++ ")) {
            auto p = stripDiffPrefix(line.substr(4));
            if (p.empty()) current->isDeleted = true; else current->path = p;
        }
    }

    for (auto& c : changes) {
        if (c.isDeleted && !c.oldPath.empty()) c.path = c.oldPath;
    }
    return changes;
}
