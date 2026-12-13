# QuantaPulsa

## About QuantaPulsa
QuantaPulsa is a sophisticated monitoring and advisory tool designed to ensure the reliability and ethical performance of Large Language Model (LLM) agents. It continuously measures response coherence, latency, and internal consistency to detect and flag potential 'fibbing' or hallucinations in real-time. By providing early warnings and actionable insights, QuantaPulsa enables proactive corrections, enhancing the trustworthiness and effectiveness of LLM applications.

## How It Works
QuantaPulsa integrates with your LLM agents to capture and analyze their activity. It uses a multi-faceted approach to monitoring:
- **Semantic Analysis:** The tool assesses the logical and contextual coherence of the agent's responses over time.
- **Behavioral Monitoring:** It tracks operational metrics like response latency and consistency to identify deviations from baseline performance.
- **Pattern Recognition:** QuantaPulsa learns the agent's typical behavior and uses this model to flag anomalous outputs that may indicate a hallucination or a loss of context.

When an issue is detected, the system generates a detailed alert, allowing developers or supervisors to intervene and make necessary adjustments.

## Key Features
- **Real-time LLM Activity Pulse Monitoring:** Continuously track the operational status and conversational flow of your LLM agents. Get a live feed of their performance metrics on a centralized dashboard.
- **Latency and Coherence Tracking:** Monitor the time an agent takes to respond and analyze the logical consistency of its outputs. Abrupt changes in latency or a drop in coherence can be early indicators of performance issues.
- **Early Detection of Inconsistent Outputs:** QuantaPulsa's advanced algorithms are trained to spot outputs that are factually incorrect, self-contradictory, or nonsensical. This "fibbing" detection helps maintain the integrity of your agent's responses.
- **Customizable Alert Thresholds:** Configure alert sensitivity to match your specific needs. Set custom thresholds for latency, coherence scores, and inconsistency triggers to minimize false positives and focus on the most critical issues.

## Use Cases
- **Customer Support Bots:** Ensure that AI-powered customer service agents provide accurate and consistent information.
- **Content Generation:** Monitor LLMs used for creative writing or marketing copy to prevent the generation of off-brand or nonsensical content.
- **Virtual Assistants:** Keep personal and professional AI assistants reliable and on-task.
- **Critical Information Systems:** In fields like finance or healthcare, where accuracy is paramount, QuantaPulsa provides an essential layer of oversight for LLM-driven systems.

## Getting Started
1. **Integration:** Follow our documentation to integrate the QuantaPulsa SDK with your LLM agent application.
2. **Configuration:** Set up your monitoring dashboard and configure the alert thresholds based on your operational requirements.
3. **Monitoring:** Start monitoring your agent's activity in real-time and receive alerts when potential issues are detected.

## Commit Divergence Analysis (`CommitDivergence`)
`CommitDivergence` is a command line tool that replays a repository's git history and scores, for every commit, how different the code it adds is from the codebase as it stood immediately before that commit. It is useful for spotting commits that bring in foreign code, unusual styles, new languages or large unreviewed drops.

![Table report: the most divergent commits of googletest's last 400 mainline commits, with every metric per commit, a score summary and a rules summary whose totals were verified against the tree](images/report.png)

*The table report (`--top 8 --verify-rules`) on googletest: the most divergent commits with every per-commit measure, the score summary, and two custom rules whose final totals match the tree.*

### Installing
```bash
./install.sh            # build (if needed) and put CommitDivergence on your PATH
CommitDivergence --help
```
`install.sh` first checks whether `CommitDivergence` is already on your `PATH`. If it is, the script reports where and stops (`--force` rebuilds and reinstalls). Otherwise it:

1. checks the prerequisites (CMake 3.10+, a C++17 compiler, `make` or `ninja`, `git`) and lists anything missing;
2. builds a Release binary in `build-install/` without the unit tests, so no network access is needed and your development `build/` is untouched;
3. installs it into `~/.local/bin` (change with `--prefix DIR`, which installs into `DIR/bin`). It never uses `sudo` itself: an unwritable prefix is reported with alternatives;
4. if that directory is not on your `PATH`, appends one marked line to your shell's startup file (`~/.bashrc`, `~/.zshrc`, fish `conf.d`, or `~/.profile`). Running it again never duplicates the line. Use `--no-modify-path` to only print the line to add;
5. runs the installed binary to confirm it works, and warns if another `CommitDivergence` earlier on your `PATH` would take precedence.

`./install.sh --uninstall` removes the binary and the `PATH` line. Other options: `--build-dir`, `--jobs`, `--help`.

### Building
```bash
cmake -S . -B build
cmake --build build --target CommitDivergence runCommitDivergenceTests
./build/runCommitDivergenceTests
```
The unit tests download GoogleTest when CMake configures. To build only the application, configure with `-DQUANTA_PULSA_BUILD_TESTS=OFF`.

### Usage
```bash
./build/CommitDivergence                       # whole history of the current repo
./build/CommitDivergence -C ../other-repo -n 50  # newest 50 commits of another repo
./build/CommitDivergence -r v1.0..HEAD --exclude '*.csv' --top 10
./build/CommitDivergence -f json > divergence.json
./build/CommitDivergence -n 1 --fail-above 85  # CI gate: exit 3 if the last commit is too divergent
./build/CommitDivergence --only-source -n 500  # ignore docs, data, config and build files
./build/CommitDivergence --only-source -n 5000 --estimate  # predict run time without analyzing
./build/CommitDivergence --only-source -i      # interactive chart of scores over time
./build/CommitDivergence --write-config my.conf  # write the effective rules to a file
```
Run `./build/CommitDivergence --help` for all options (`--config`, `--no-config`, `--write-config`, `--only-source`, `--estimate`, `--include`/`--exclude` globs, `--first-parent`, `--include-merges`, `--shingle-size`, `--weights` (5 values, or 6 to include token novelty), `--z-threshold`, `--format table|csv|json`, `--output FILE`, `--version`).

### CI integration (JSON output)
`--format json` (`-f json`) produces a machine-readable report for CI pipelines. `--output FILE` (`-o`) writes it to a file atomically, so the artifact never mixes with log output and is never half-written. Every run produces a JSON document, including runs that fail:

| `status` | `exit_code` | Meaning |
|---|---|---|
| `pass` | 0 | Analysis finished; the `--fail-above` gate (if set) passed |
| `fail` | 3 | Analysis finished, but at least one commit exceeded `--fail-above`; `gate.violations` lists them |
| `error` | 1 | Bad option, invalid configuration or rule, or not a git repository; `errors` lists every problem |
| `error` | 2 | A rule exceeded `--rule-timeout` (catastrophic backtracking) |

A typical pull-request check analyzes only the branch's commits and fails when one is unusually divergent:

```bash
CommitDivergence -r origin/main..HEAD --only-source --rank-by adjusted --fail-above 85 -f json -o divergence.json
```

GitHub Actions:
```yaml
- name: Commit divergence check
  run: |
    ./install.sh --prefix "$HOME/.local" --no-modify-path
    "$HOME/.local/bin/CommitDivergence" -r origin/${{ github.base_ref }}..HEAD \
        --rank-by adjusted --fail-above 85 -f json -o divergence.json
- uses: actions/upload-artifact@v4
  if: always()
  with: { name: divergence-report, path: divergence.json }
```
(Check out with `fetch-depth: 0` so the base branch history is available.)

GitLab CI:
```yaml
divergence:
  script:
    - ./install.sh --prefix "$HOME/.local" --no-modify-path
    - $HOME/.local/bin/CommitDivergence -r origin/$CI_MERGE_REQUEST_TARGET_BRANCH_NAME..HEAD --fail-above 85 -f json -o divergence.json
  artifacts: { when: always, paths: [divergence.json] }
```

Reading the report, for example with `jq`:
```bash
jq -r '.status' divergence.json                                   # pass | fail | error
jq -r '.gate.violations[] | "\(.sha[:10]) \(.value) \(.subject)"' divergence.json
jq -r '.errors[]?' divergence.json                                 # why a run errored
jq '[.commits[] | select(.flags | index("OUTLIER"))] | length' divergence.json
```

**Report fields (schema version 1).**

| Field | Content |
|---|---|
| `schema_version`, `tool.name`, `tool.version` | Layout version (bumped only when fields are removed or change meaning) and tool version (also `--version`) |
| `status`, `exit_code` | Outcome, as in the table above |
| `repository`, `head`, `range`, `max_count`, `first_parent`, `seed_revision`, `config` | What was analyzed: the last analyzed commit, the revision range, and the config file used (absolute path, or `null` for built-in defaults) |
| `commits_analyzed`, `commits_listed`, `rank_by`, `only_rule_hits` | Counts, ranking metric (`score`, `impact` or `adjusted`), and whether `--only-rule-hits` filtered the list |
| `gate` | `{enabled, metric, threshold, passed, violations: [{sha, subject, value}]}` for `--fail-above` |
| `summary` | `{metric, scored, mean, median, stddev, max}` of the ranking metric |
| `settings` | Every effective setting as `"section.key": "value"`, for reproducing a run |
| `commits[]` | Per commit: `sha`, `date`, `author`, `subject`, line and file counts, all novelty measures, `score`, `size`, `breadth`, `impact`, `adjusted_score`, `z_score`, `baseline`, `outlier`, `flags` (array, e.g. `["OUTLIER"]`) and `rules` (`{id: {added, removed, total}}`) |
| `rules[]` | Per rule: `id`, `label`, `method`, `pattern`, `start`, `introduced`, `removed`, `end`, thresholds, `hits`, `tree_total` (with `--verify-rules`) |
| `warnings[]` | Lint and runtime warnings (risky patterns, skipped long lines, disabled rules) |
| `errors[]` | Only in `error` documents: every problem found |

The output is strict JSON. Every string is valid UTF-8, with invalid bytes such as raw file-name bytes replaced by U+FFFD, and every number is finite (`null` where a value cannot be computed). Errors are still printed to stderr for humans; with `-f json` the same messages also appear in the JSON document. The CI contract is covered by tests that run the real binary and parse its output with a strict JSON parser (`tests/test_json_output.cpp`).

### Configuration file
Every rule is customizable in an INI-style file. That covers score weights, k-gram size, size and breadth weights, ranking (`rank_by`, `shrink`, `z_threshold`, `small_lines`, `fail_above`) and filters (`only_source`, extra `source_extensions`, `include`/`exclude` globs). The tool loads `<repo>/.commit-divergence.conf` automatically when it exists. Use `--config PATH` to load a different file, or `--no-config` to ignore it. Settings are applied in this order: built-in defaults, then the config file, then command-line flags (`--include`/`--exclude` add to the file's lists). The report shows which file was used.

```ini
[scoring]
# Token k-gram size for structural similarity (1-20)
shingle_size = 5
weight_shingle = 0.3
...
[ranking]
rank_by = adjusted
[filters]
only_source = true
source_extensions = .vue, Makefile
exclude = *.csv, third_party/*
```

`--write-config PATH` writes the effective configuration (defaults, file and flags combined) with a comment on every key. This repository ships a `.commit-divergence.conf` containing the defaults as a starting point. Missing keys keep their defaults. Unknown keys, out-of-range values and all-zero weights are rejected with line numbers, and the run stops instead of guessing.

In the interactive chart, **`c`** opens the configuration screen. It lists every setting with its value and help; `*` marks values that differ from the default. **The selected setting is always editable: just type.** Its value starts fully selected, so typing replaces it. `←`/`→` and Home/End move the cursor, and Backspace/Delete edit. For on/off and named options (`only_source`, `rank_by`), `←`/`→` cycles the choices. Moving to another setting (`↑`/`↓`, PgUp/PgDn, Tab) or pressing Enter applies the value. An invalid value keeps you on the setting and says why. The bottom of the screen shows what the setting does, its **allowed values** (e.g. "whole number from 1 to 20", "number from 0 to 1", "one of: score, impact, adjusted") and its default, plus a live ✓/✗ check while you type. Letters are text on this screen, so commands use control keys: **Ctrl-S** saves (to the loaded config file or `<repo>/.commit-divergence.conf`; the confirmation and the screen title show the exact absolute path), **Ctrl-D** resets the setting to its default, **Ctrl-U** clears it, **Esc** reverts an unapplied edit (a second Esc returns to the chart), and **Ctrl-Q**/Ctrl-C quits. On the chart screen, **`s`** also saves. Returning to the chart re-scores the whole history with the edited rules. Diffs are cached in interactive mode, so this takes about a second on googletest's 2,818 commits, compared with ~10s for the first analysis. Quitting with unsaved changes asks for confirmation.

![Configuration screen: every setting grouped by section, the selected weight_token being edited to 0.15, with its allowed range, default and a live validity check at the bottom](images/config-screen.png)

*The configuration screen (`c`) while editing `weight_token`: typing replaces the value, `*` marks settings that differ from the defaults, and the bottom lines show the allowed range, the default and a live ✓ check.*

### Custom chart rules
Rules count a code construct across the history: entry points, class definitions, test cases, or anything else a pattern can describe. For each commit a rule reports how many matches it **introduced** and **removed**, plus the **running total**. Define rules in the config file:

```ini
[rule.tests]
label = Test cases
pattern = ^\s*(TEST|TEST_F|TEST_P|TYPED_TEST|TYPED_TEST_P)\s*\(
paths = *.cc, *.cpp, *.h

[rule.entry]
label = Entry points
pattern = \bint\s+main\s*\(
paths = *.cc, *.cpp, *.c

[rule.classes]
label = Class definitions
pattern = ^\s*class\s+[A-Za-z_]\w*\s*(final\s*)?[:{]
```

**Sample rules.** Generated config files (`--write-config`, or saving from the chart) contain commented, ready-to-use rules. To enable one, copy its block and remove the leading `# `. Each sample is covered by tests: it must match realistic examples, reject look-alikes, and parse cleanly once uncommented.

| Sample id | Counts | Files |
|---|---|---|
| `cpp-tests` | GoogleTest `TEST` / `TEST_F` / `TEST_P` / typed tests | `*.cc *.cpp *.cxx *.h *.hpp` |
| `js-tests` | Jest/Mocha/Vitest `it('…')` / `test('…')`, incl. `.only` `.skip` `.concurrent` `.todo` | `*.test.js|ts|jsx|tsx|mjs`, `*.spec.js|ts|tsx`, `__tests__/` |
| `js-suites` | `describe('…')` blocks | same as `js-tests` |
| `python-tests` | pytest/unittest `def test…(` (incl. `async def`, methods) | `test_*.py *_test.py tests.py` |
| `python-test-classes` | `class X(unittest.TestCase):` | `*.py` |
| `java-main` | Java main classes: `public static void main(String…)` | `*.java` |
| `csharp-main` | `static void/int/Task Main(` | `*.cs` |
| `kotlin-main` | top-level `fun main(` | `*.kt *.kts` |
| `python-main` | `if __name__ == "__main__":` | `*.py` |
| `node-main` | `require.main === module` | `*.js *.cjs *.mjs *.ts` |
| `go-main` | `func main()` | `*.go` |
| `c-main` | `int main(` | `*.c *.cc *.cpp *.cxx` |

**Listing only commits that hit a rule.** `--only-rule-hits` lists only the commits that meet at least one rule's thresholds (`min_added`, `min_removed`). `--only-rule-hits=js-tests,python-tests` restricts this to specific rules. It applies to the table, CSV, JSON and the interactive chart, and combines with `--top`. Running totals are still computed over the full history, so they stay correct. The rules summary shows **HITS**, the number of commits meeting each rule's thresholds.

For a quick question, add one from the command line: `--rule 'tests=^\s*TEST(_F)?\('`. A command-line rule replaces the pattern of a config rule with the same id.

| Key | Meaning |
|---|---|
| `pattern` | ECMAScript regular expression (`\b`, `\s`, `\d`, `\w`, `(a|b)`), matched against each line |
| `paths` | Comma-separated globs of files to look at (default: all files). Rules ignore the scoring filters (`only_source`, `include`/`exclude`) |
| `label` | Name shown in reports and the chart (default: the id) |
| `ignore_case` | `true`/`false` |
| `method` | Matching method. Only `regex` exists today. Any other value is rejected as "not available yet" |
| `min_added` | Threshold for `--only-rule-hits`: the commit introduces at least this many matches (default 1; 0 = ignore) |
| `min_removed` | Threshold for `--only-rule-hits`: the commit removes at least this many matches (default 0 = ignore) |

**Where results appear:**
- The table report ends with a rules summary: start, introduced, removed, end, and the commit that introduced the most.
- CSV has `rule_<id>_added`, `rule_<id>_removed` and `rule_<id>_total` columns. JSON has a per-commit `rules` object and a top-level `rules` summary.
- In the interactive chart, `m` cycles through **"<rule> introduced"** (bars per commit, colored by rank) and **"<rule> total"** (running total in one color). The y-axis is scaled to the counts. The details panel shows each rule's `+added -removed =total` for the selected commit.

![Rule view: googletest's running total of test cases over the first months of its history, with an outlier commit that added an Xcode project selected and its rule counts in the details panel](images/chart-rule-total.png)

*A rule view: the running total of googletest's test cases (`tests total`, y-axis in counts) early in its history. The details panel lists each rule's count for the selected commit (`tests =618 · classes =127`).*

**How the regex method counts, and its limits.** It is a line-based heuristic. Each added line that matches counts +1 and each removed line −1, netted per file, so a matching line edited in place (reformatted, parameter renamed) counts as neither. It misses constructs split across lines and counts matches inside comments and strings. This project's own test build trips over the same thing: CMake's `gtest_add_tests` finds tests with a similar regex.

**Exact totals.** Use **`--first-parent`** (which now includes merges, diffed against their first parent). On googletest every rule's total then matches the tree at every point checked. Across all non-merge commits, parallel histories can make mid-history totals drift. **`--verify-rules`** recounts each rule's final total on the tree with the same matcher and shows any difference. When analyzing a range (`-n`, `A..B`), totals start from the count in the base tree.

**Errors and safety.** Rule problems are reported rather than crashing or hanging the tool:

- **Malformed rules stop the run before any analysis**, and every problem is listed at once in file order. Each entry gives the config line of the rule's `pattern`, the quoted pattern, and a hint for features this regex engine (ECMAScript) lacks: lookbehind `(?<=…)`, inline flags such as `(?i)` (use `ignore_case = true`), and named groups. Unknown keys, invalid ids, missing patterns and duplicate `[rule.x]` sections are reported the same way.
- **Risky but valid patterns produce warnings and the run continues.** This covers patterns that match an empty line (they count every changed line), nested quantifiers like `(a+)+` (catastrophic backtracking), a redundant leading or trailing `.*`, `\A`/`\Z`/`\z` (here they match the letters, not the start or end of text), and possessive quantifiers `a++`.
- **Very long lines (over 20,000 characters, usually minified or generated code) are skipped and counted** in a warning. Matching runs on a thread with a large stack, so deep regex recursion cannot crash the process. Without these safeguards, `.*main` on a 300 KB minified line used to end in a segmentation fault.
- **A rule whose matcher fails while running is disabled and reported**; the other rules keep counting.
- **A single regex search that runs longer than `--rule-timeout` seconds (default 10, `0` = no limit) ends the run** with a message naming the rule, file and commit. The terminal is restored first. A search stuck in catastrophic backtracking cannot be interrupted any other way.
- **Warnings appear on stderr in every output mode**, in the table's rules section, as `rule_warnings` in JSON, and in the interactive chart's status line.

**Adding a precise method later.** Matching goes through the `RuleMatcher` interface (`include/Rules.h`), which has two functions (`RuleSet::fromMatchers` builds a rule set from ready-made matchers). `countChange` receives the file change plus a context that can fetch whole files before and after the commit, which a token- or syntax-tree-based method would need. `countFile` counts a whole file. A new method implements the interface and registers its name in `makeRuleMatcher()`. Configuration, history replay, outputs and the chart need no changes.

### Source-only mode
`--only-source` (`-s`) restricts the analysis, including codebase seeding, to files written in a programming language, identified by extension. That covers C/C++, Java/Kotlin/C#, Go, Rust, Swift, Python, Ruby, PHP, JS/TS, shell, SQL, Verilog and others. Markdown, text, CSV/JSON/YAML, HTML/CSS, licenses and build files such as `CMakeLists.txt` are ignored. Combine it with `--include GLOB` to add extra paths (for example `--only-source --include '*.html'`) and with `--exclude GLOB` to drop some (for example `--exclude 'third_party/*'`).

### Interactive chart
`--interactive` (`-i`) opens a full-screen chart in the terminal once the analysis finishes. It shows one bar per commit in chronological order, with the dates of the visible window under the x-axis and a dashed line at the mean score. Bars are colored by how the plotted value ranks among the scored commits: **red for the top 10%, yellow for the next 30%, green for the rest**. The header names the plotted value ("showing impact"). Because the colors come from the same value as the heights, a taller bar is never a lower color tier, whichever value is plotted. (Colors used to come from the raw score, so in impact or adjusted mode a short red one-liner could sit next to a tall yellow feature.) Outliers are magenta, the selected commit cyan, baseline commits gray, and deletion-only commits appear as a `·` on the axis. In the details panel, score, impact and adjusted are each colored by their own rank. The small metric bars are fixed 0–1 ratios and keep fixed colors. A panel below the chart shows the selected commit: SHA, date, author, subject, score with impact, adjusted score, z-score and flags, the size breakdown, all six metrics, each custom rule's counts, and the files it touched (largest first).

![Interactive chart: one bar per googletest commit colored by rank, a dotted mean line, and an outlier commit selected with its score, size and six metric bars in the details panel](images/chart-score.png)

*The interactive chart on googletest (`--only-source -i`), showing scores. The selected commit, a one-line typo fix, is an outlier by raw score (76.1, red) but has very low impact (9.0) because it is tiny, which is the difference that `m` makes visible.*

| Keys | Action |
|---|---|
| `←` / `→` (`h` / `l`) | Previous / next commit |
| `↑` / `↓`, `PgUp` / `PgDn` (`k` / `j`) | Previous (older) / next (newer) page of commits |
| `Home` / `End` (`g` / `G`) | Oldest / newest commit |
| `n` / `N` | Next / previous outlier |
| `m` | Switch the plotted value: score → impact → adjusted score → each rule's introduced / total |
| `c` | Show and edit the configuration (type to edit; Esc returns and re-scores) |
| `s` | Save the configuration |
| `+` / `-` | Zoom in / out (1–6 columns per commit) |
| `Ctrl-L` | Repaint the whole screen (if anything ever looks garbled) |
| `q`, `Esc`, `Ctrl-Q`, `Ctrl-C` | Quit |

The screen is drawn with **cell-level redrawing** (`include/Screen.h`). Each frame is a grid of cells (character, width, resolved style). `ScreenRenderer` compares it with what is already on the terminal and sends only the changed cells, with cursor moves and style changes only where needed. Moving the selection sends about 200 bytes and typing into a setting about 300, instead of resending the whole 5–13 KB screen. That keeps the chart responsive over SSH and slow links. The whole screen is repainted on start, after a resize, and on `Ctrl-L`. Autowrap is turned off while the chart is open, so the bottom-right cell can be written without scrolling. New screens can draw into a `Frame` directly at any (row, column) with `Frame::text`/`fill` and get the same minimal updates. The test suite includes a small terminal emulator that checks that the renderer's output always reproduces the intended frame exactly. It covers random frames with wide characters, resizes, and chart and configuration interactions.

The chart adapts to terminal resizes and needs at least 50×20 characters. It uses plain ANSI escape codes (no curses dependency) and respects `NO_COLOR`. Commit authors and messages are sanitized before display, so control characters in a commit can't inject terminal escape sequences.

### Estimating run time
`--estimate` (`-e`) predicts how long a run with the same options would take, without doing the full analysis. It times a sample of the work (`--samples`, default 60) and scales it up:

* **Seeding** (one `git show` per file at the range base): sampled files are fit to time ≈ a + b·size and the fit is summed over the real size of every selected file (`git ls-tree -l`), so a few large files cannot skew the result.
* **Commits** (diff, score and model update): commits are sampled from the midpoints of evenly sized groups across the range. A root commit, usually a bulk import, is timed exactly instead of being extrapolated.

It prints a point estimate and a range of about ±2 standard errors (also available with `-f json`). On googletest (2,818 non-merge commits) the estimates landed within ~10% of real runs, and every real time fell inside the predicted range. As a rule of thumb, expect about **4 ms per commit plus 3 ms per file in the tree at the base revision** on a warm disk cache. Commits with very large diffs cost more.

### How it works
The tool keeps an incremental model of the codebase: multisets of token k-grams ("shingles"), normalized source lines and tokens, plus the set of known files and file types. Commits are processed oldest-first. Each commit's added lines are scored against the model before the commit's additions and removals are applied to it. When a range or `--max-count` is given, the model is first seeded from the tree at the range base, so the first analyzed commit is still compared against real code.

Each commit gets six measurements:

| Metric | Meaning |
|---|---|
| Shingle novelty | Fraction of added token k-grams (default k=5) not present anywhere in the codebase. Captures structural or copy-paste similarity. |
| Line novelty | Fraction of added non-trivial lines (whitespace-normalized) that do not already exist. |
| Vocabulary novelty | Fraction of distinct identifiers in the change never seen before. |
| Cosine similarity | Cosine between log-TF token profiles of the change and the codebase. Captures overall style and language. |
| File novelty | Per touched file: 1.0 for a never-seen file type; for a new file 0.5 + 0.5 × the novelty of *that file's own* content (copies of existing code ≈ 0.5, foreign code ≈ 1.0); 0 for edits to existing files. |
| Token novelty | How surprising the added tokens are to a statistical model of the codebase: the mean surprisal (−log₂ P) of each token given the token before it (bigram model blended with token frequency), divided by the surprisal of a never-seen token. 0 = perfectly predictable code, 1 = every token as unfamiliar as a new one. Unlike vocabulary novelty, it grades *how rare* tokens and token pairs are. It still separates commits whose identifiers have all been seen before (common vs rare names, familiar words in foreign combinations such as shell or SQL inside C++). **Reported but not part of the score by default** (`weight_token = 0`). |

The **score** (0–100) is a weighted mean of the novelty values, using `1 - cosine` for the cosine term (default weights 0.30 / 0.20 / 0.20 / 0.15 / 0.15, token novelty 0). Metrics that are undefined for a commit are left out and the remaining weights are renormalized. Mean, median and standard deviation are computed over scored commits. Commits whose z-score reaches `--z-threshold` are flagged `OUTLIER`. Other flags: `BASELINE` (scored against an empty codebase, such as the root commit), `NO-ADD` (deletions only) and `SMALL` (too few lines to be meaningful).

### Size scale, impact and adjusted score
The divergence score is a set of ratios ("what share of the added code is new"), so it ignores size. On googletest its correlation with log(change size) is 0.03. One-line commits are also the noisiest: each ratio is close to 0 or 1, so a single new line can score 89, above a 23,000-line feature drop. Three additional values per commit address this:

| Value | Definition | Answers |
|---|---|---|
| **SIZE** (0–1) | Mean of the line scale, `log(1 + meaningful lines changed) / log(1 + codebase lines)`, and **BRDTH** (see below) | How big and how broad is the change relative to the codebase? Rewriting everything = 1. |
| **BRDTH** (0–1) | `log(1 + weighted files touched) / log(1 + 4 × files in the codebase)` | How much of the codebase's file structure does it touch? Weights per file: edit or deletion 0.5, pure rename 0.25, new file 2 + 2 × (novelty of its own content), i.e. 2 for a copy of existing code and 4 for entirely foreign code. So many new files outweigh edits to as many existing files, especially when their content is unlike anything already there. |
| **IMPACT** (0–100) | `SCORE × SIZE` | How much novel code did this commit bring in? Large, foreign drops rank first and one-liners cannot. |
| **ADJ** (0–100) | `(n·SCORE + K·mean) / (n + K)`, with n = meaningful lines added and K = `--shrink` (default 8) | How different is the change, given how much evidence it carries? Small commits are pulled toward the repo mean; large commits keep their score. |

`--rank-by score|impact|adjusted` chooses which value drives `--top`, z-scores and `OUTLIER` flags, and `--fail-above`. All of these values (plus `NEW`, the number of new files) always appear in the table, CSV and JSON output. In the interactive chart, `m` switches the plotted value. On googletest, `--rank-by impact` puts the major feature drops first (type-parameterized tests, the initial Google Mock import), while `--rank-by adjusted` keeps medium-size real outliers, such as a 46-file include-guard rename, and drops the one-line Travis tweaks that led the raw ranking.

Notes: merge commits are skipped unless `--include-merges` is given, and are then diffed against their first parent. Renames are detected and do not count as new code. Binary files only affect file novelty. In branchy histories the model is the accumulation of all replayed commits, which approximates the codebase. Use `--first-parent` for an exact mainline replay.
