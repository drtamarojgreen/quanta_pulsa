#ifndef VERSION_H
#define VERSION_H

// CommitDivergence release version (shown by --version and in JSON reports).
constexpr const char* kToolName = "CommitDivergence";
constexpr const char* kToolVersion = "1.0.0";

// Version of the JSON report layout. Bump when fields are removed or change meaning;
// adding fields is backward compatible and does not require a bump.
constexpr int kJsonSchemaVersion = 1;

#endif // VERSION_H
