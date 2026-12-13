#ifndef GITHISTORY_H
#define GITHISTORY_H

#include <string>
#include <vector>

// A contiguous run of added or removed lines inside a single diff hunk.
using LineBlock = std::vector<std::string>;

struct FileChange {
    std::string path;          // Path after the change ("b/" side)
    std::string oldPath;       // Path before the change ("a/" side)
    bool isNew = false;
    bool isDeleted = false;
    bool isBinary = false;
    std::vector<LineBlock> addedBlocks;
    std::vector<LineBlock> removedBlocks;
};

struct CommitInfo {
    std::string sha;
    std::string author;
    std::string date;          // ISO-8601 author date
    std::string subject;
    int parentCount = 0;
};

struct HistoryQuery {
    std::string range;         // e.g. "v1.0..HEAD"; empty = full history of HEAD
    int maxCount = 0;          // 0 = unlimited (newest N commits otherwise)
    bool includeMerges = false;
    bool firstParent = false;
};

struct CommandResult {
    int exitCode = -1;
    std::string out;
};

class GitHistory {
public:
    explicit GitHistory(std::string repoPath);

    // Runs `git -C <repo> <args...>` without a shell and captures stdout.
    CommandResult git(const std::vector<std::string>& args) const;

    bool isRepository() const;

    // Commits in chronological (oldest-first) order.
    std::vector<CommitInfo> listCommits(const HistoryQuery& query) const;

    // Changes introduced by a commit (merges are diffed against first parent).
    std::vector<FileChange> commitChanges(const std::string& sha) const;

    // Resolves a revision to a full SHA; empty if it does not exist.
    std::string resolve(const std::string& rev) const;

    std::vector<std::string> listFiles(const std::string& rev) const;
    // Regular files (blobs) at `rev` with their sizes in bytes.
    std::vector<std::pair<std::string, size_t>> listFilesWithSizes(const std::string& rev) const;
    std::string fileContent(const std::string& rev, const std::string& path) const;

    // Parses `git diff --unified=0` style output. Pure function, exposed for tests.
    static std::vector<FileChange> parseUnifiedDiff(const std::string& diff);

private:
    std::string repoPath_;
};

#endif // GITHISTORY_H
