# CI Plan: Shared Configuration Service and Local Commit Warnings

This document plans future development of a **CommitDivergence node page**: a small web application (Node.js) on serverless infrastructure that stores team configuration files and publishes them on **public topics**. The local `CommitDivergence` application **subscribes** to topics, fetches them with `curl`, applies them under the repository's own settings, and **warns when you make or push commits**. Warnings exist **only on the developer's machine**. Section 7 explores how they can be shown on the commit itself.

This is a plan, not a specification; nothing here is implemented yet. Settled choices are listed in section 1. Remaining open questions are listed at the end.

---

## 1. Decisions made

| Topic | Decision |
|---|---|
| Configuration precedence | **Local settings have priority.** A repository may override any setting that comes from a topic, and command-line flags override everything. There are no locked keys. |
| HTTP client | The app **calls `curl`** (spawned like `git` is today); no network library is linked. |
| Pushes of new branches | **Never blocked.** They are analyzed and may warn, but a pre-push check only blocks updates to existing remote branches. |
| Where warnings appear | **Only locally**: terminal, local files, local git notes. Nothing is uploaded; there is no warnings dashboard and no team notifications. |
| Topic visibility | **All topics are public** for now: anyone can read and subscribe without an account. Publishing stays restricted to topic owners. |

---

## 2. Goals and non-goals

**Goals**
- A team maintains divergence settings and custom chart rules once, centrally, instead of copying `.commit-divergence.conf` files between repositories.
- Developers get feedback **before** a commit reaches CI: a warning after `git commit`, and a warning (or, for existing branches, an optional block) on `git push`.
- Configuration is grouped into **topics** (for example `org/defaults`, `backend/tests`, `security/entry-points`) that anyone can subscribe to and combine.
- **Warnings never leave the developer's machine.**
- Everything keeps working **offline**. The service is never on the critical path of a commit.

**Non-goals**
- Uploading warnings, reports, metrics or source code anywhere.
- Team dashboards or notifications (Slack, email, webhooks).
- Private topics and per-user access control for reading (possible later; see 13).
- Replacing CI. The existing `-f json` / `--fail-above` CI contract stays the authoritative gate; hooks are early feedback.

---

## 3. What already exists to build on

| Existing piece | Where | Role in this plan |
|---|---|---|
| INI configuration with a field table (single source of truth for names, ranges, validation) | `include/Config.h`, `src/Config.cpp` | The unit the service stores and publishes; server-side validation reuses the same code (5.4) |
| Custom chart rules with thresholds (`min_added`, `min_removed`) and sample rules | `include/Rules.h` | Topics will mostly carry rules such as "warn when a commit introduces entry points" |
| Graceful rule errors, lint warnings, 20,000-character line cap, rule timeout | `src/Rules.cpp` | Protects every subscriber from broken or hostile published rules (regex denial of service) |
| Versioned JSON report (`schema_version: 1`, `status`, `gate`, `warnings`) | `src/CommitDivergence.cpp`, `include/Version.h` | Format of the local warning store (7.3) |
| Process spawning without a shell (`posix_spawnp`) | `src/GitHistory.cpp` | Reused to run `curl` |
| Exit codes 0 / 1 / 2 / 3 and `--fail-above` | `README.md`, "CI integration" | Hooks map these to ok / error / timeout / warn or block |
| `--range`, `--first-parent`, `--only-rule-hits` | CLI | A pre-push hook analyzes exactly the pushed range |
| `install.sh` | repo root | Installs the client; will also offer to install hooks |

### Performance baseline (measured on googletest, 2,818 commits)

| Run | Time |
|---|---|
| Pre-push range `HEAD~1..HEAD` | 0.83 s |
| Pre-push range `HEAD~5..HEAD` | 0.88 s |
| Full history | 11.7 s |

About 90% of a short range is spent **seeding the base tree**: one `git show` per file, roughly 3 ms each across 242 files. A 10,000-file repository would need about 30 s, which is too slow for a hook, so **fast seeding is a prerequisite** (Phase 1).

---

## 4. Concepts

- **Topic.** A public, named channel such as `backend/tests`, owned by one or more maintainers. It carries a versioned **configuration profile**, a **policy**, and optional announcement text shown by `remote sync`.
- **Configuration profile.** A fragment of `.commit-divergence.conf` (settings and/or `[rule.*]` sections) in the existing format. Each published version is immutable and identified by an increasing number and a SHA-256 content hash.
- **Policy.** Per topic: `mode = warn | block`. `block` only affects pushes that update an **existing** remote branch (6.4). It is a default the subscriber can always lower locally (see precedence).
- **Subscription.** The local client's ordered list of topics. Because topics are public and nothing is uploaded, subscriptions exist **only on the client**; the service does not know who subscribes.
- **Warning.** Produced locally when a commit meets a rule threshold or exceeds the score gate. It is shown and stored on the developer's machine only (section 7).

### Configuration precedence (client)

Local settings win. The effective configuration is built from, lowest priority first:

```
built-in defaults
  < subscribed topics (in subscription order; later topics win)
    < repository .commit-divergence.conf
      < command-line flags
```

This extends today's order (defaults < repository config < flags) by inserting topics at the bottom, so **adding a subscription never changes a setting the repository already defines**. A topic's `mode = block` is itself an ordinary setting: a repository or the user can set `hook_mode = warn` (6.1) to downgrade it.

`CommitDivergence remote status --explain KEY` shows where each effective value comes from (default, topic `X` version `N`, repository file, or flag), so precedence is easy to debug.

---

## 5. Server side (the node page)

### 5.1 Platform

The design is provider-neutral. With public reads and no uploads, the service is mostly **static content plus an authenticated publish function**:

| Concern | AWS reference | Cloudflare alternative |
|---|---|---|
| Web UI (node page) | Static site on S3 + CloudFront (built with a Node.js toolchain) | Pages |
| Public reads (`GET`) | CloudFront in front of S3 objects (cacheable, no function needed) | R2 + Pages/Workers cache |
| Publish API | API Gateway + Lambda (Node.js 20) | Workers |
| Config versions | S3 with object versioning | R2 |
| Topic metadata | One JSON object per topic in the same bucket, or DynamoDB | R2 or KV |
| Owner authentication (publishing only) | Cognito or external OIDC | Access or external OIDC |

**Open:** provider (13).

### 5.2 Data model

| Entity | Key fields |
|---|---|
| Topic | `id` (e.g. `backend/tests`), `title`, `description`, `owners[]`, `policy {mode}`, `latest_version`, `announcement` |
| ConfigVersion | `topic_id`, `version`, `sha256`, `content` (INI text), `author`, `created_at`, `changelog`, `signature` |

There are no user, subscription or warning records.

### 5.3 API (version 1)

| Method and path | Purpose | Auth |
|---|---|---|
| `GET /v1/topics.json` | Index of all topics (id, title, latest version) | none (public) |
| `GET /v1/topics/{id}/topic.json` | Topic metadata, policy, announcement, latest version | none |
| `GET /v1/topics/{id}/config.conf` | Latest config version as INI; supports `ETag` / `If-None-Match` | none |
| `GET /v1/topics/{id}/versions/{n}.conf` | A specific immutable version (cache forever) | none |
| `GET /v1/topics/{id}/versions/{n}.sig` | Signature of that version | none |
| `PUT /v1/topics/{id}/config` | Publish a new version (validated server-side first) | owner |
| `POST /v1/topics`, `PATCH /v1/topics/{id}` | Create a topic or change metadata and policy | owner / admin |

Public reads are plain files behind a CDN, so they are cheap, fast and cacheable. Only publishing runs code.

### 5.4 Validation: one parser, two runtimes

Published configuration must be validated with **exactly** the rules the client applies. Plan: compile `src/Config.cpp` and `src/Rules.cpp` to **WebAssembly** (Emscripten) and call it from the Node.js publish function. The function:
- returns the same per-line errors the CLI prints;
- rejects a version that fails validation;
- rejects a version that triggers risky-pattern lint warnings (nested quantifiers, patterns matching empty lines) unless the owner explicitly acknowledges them.

`configFields()` stays the single source of truth; a hand-written JavaScript validator would drift.

### 5.5 Node page features

1. **Topics (public):** browse and search topics, read the current profile with syntax highlighting, diff any two versions, and copy the subscribe command.
2. **Editor (owners):** edit a profile with the same field metadata as the TUI config screen (allowed ranges, defaults, live validation through the WASM build). Includes `sampleRules()` as one-click templates.
3. **Publish flow (owners):** validate, write a changelog note, then publish. Versions are immutable, so **rollback** means republishing an old version.
4. **Topic settings (owners):** title, description, policy mode, announcement, co-owners.

---

## 6. Client side (CommitDivergence)

### 6.1 New configuration

User-level file `~/.config/commit-divergence/config` (also readable as part of the precedence chain; repository files override it):

```ini
[remote]
# Base URL of the node page
endpoint = https://divergence.example.com/v1
# Topics in precedence order (later wins); repository settings still win over all of them
topics = org/defaults, backend/tests
# Refresh topic configs at most this often (seconds); 0 = every run
refresh = 3600

[hooks]
# warn | block | off. Overrides the topics' policy mode (local settings win)
hook_mode = warn
# Record warnings as git notes on the commit (section 7)
git_notes = true
```

No credentials are needed: topics are public, and the client only reads.

### 6.2 New commands

| Command | Behavior |
|---|---|
| `CommitDivergence remote subscribe TOPIC` / `unsubscribe TOPIC` | Edits `[remote] topics` in the user config |
| `CommitDivergence remote sync` | Fetches all subscribed topics now; prints versions, changes and announcements |
| `CommitDivergence remote status [--explain KEY]` | Endpoint, subscribed topics with cached versions and age; where a setting's value comes from |
| `CommitDivergence remote list` | Lists public topics from `topics.json` |
| `CommitDivergence hooks install [--pre-push] [--post-commit]` | Writes thin hook scripts into `.git/hooks` (or `core.hooksPath`), preserving existing hooks, and sets the git config described in 7.4 |
| `CommitDivergence hooks uninstall` | Removes only what `install` added (hooks, git config, optionally the notes ref) |
| `CommitDivergence warnings [REV...] [--all] [--clear]` | Shows (or deletes) locally recorded warnings (7.3) |

`install.sh` gains an optional `--with-hooks` step that runs `hooks install` in the current repository.

### 6.3 Fetching with curl

The client spawns `curl` without a shell, using the existing `posix_spawnp` helper, and never builds a command line from untrusted text:

```
curl --fail --silent --show-error --location --proto =https \
     --connect-timeout 1 --max-time 2 \
     --etag-compare <cache>/etag --etag-save <cache>/etag.new \
     --output <cache>/config.conf.new \
     https://divergence.example.com/v1/topics/backend%2Ftests/config.conf
```

- **Conditional requests:** `--etag-compare` / `--etag-save` (curl 7.68+) make an unchanged topic a `304` with no body. On older curl, the client falls back to `-D <headers>` and an explicit `If-None-Match` header.
- **Timeouts:** 1 s to connect, 2 s total per request, so a hook never waits on the network for long.
- **Proxies and corporate CAs** work as they do for curl itself (`HTTPS_PROXY`, `CURL_CA_BUNDLE`, `~/.curlrc`). That is a practical advantage of calling curl instead of linking a library.
- **Failure handling:** any non-zero curl exit code (offline, DNS, TLS, HTTP 4xx/5xx with `--fail`), or a missing `curl` binary, means: keep the last good cached version, print one short warning such as `topics: using cached backend/tests v12 (offline, 3h old)`, and continue.
- **Atomic updates:** downloads go to `*.new` files and replace the cache only after signature and validation checks pass (6.5).

### 6.4 Git hooks

| Hook | What is analyzed | Behavior |
|---|---|---|
| `post-commit` | The new commit (`-n 1`) | Shows warnings and records them (section 7). Never blocks (the commit already exists) |
| `pre-push` | Each pushed ref from stdin (`<local ref> <local sha> <remote ref> <remote sha>`) | See below |
| `pre-commit` / `prepare-commit-msg` (later phase) | The staged changes (`git diff --cached`) as a pseudo-commit | Preview before committing (7.2, option 5); needs a "staged" input mode |

`pre-push` cases:

| Pushed ref | Range analyzed | May block? |
|---|---|---|
| Update of an existing remote branch (`remote sha` ≠ zeros) | `<remote sha>..<local sha>` | Only if the effective `hook_mode` is `block` and a threshold is exceeded |
| **New branch** (`remote sha` = 40 zeros) | Commits not on any remote branch (`<local sha> --not --remotes`) | **Never**; warnings only |
| Branch deletion (`local sha` = zeros) | nothing | Never |
| Tags | nothing (by default) | Never |
| Anything under `refs/notes/commit-divergence` | nothing | **Always refused**, to keep warning notes local (7.4) |

**Escape hatches:** `git push --no-verify` always skips the hook (git's own behavior), and `COMMIT_DIVERGENCE_SKIP=1` skips it as well.

### 6.5 Trust in published configuration

Topics are public, but a topic still changes what runs on every subscriber's machine at commit time. The client therefore:
- verifies an **Ed25519 signature** for each version against a key pinned at first subscription (shown with its fingerprint for confirmation);
- validates the fetched profile with the local parser before using it;
- keeps the existing runtime protections (line cap, large-stack matching, `--rule-timeout` watchdog).

An invalid, unsigned or mismatched version never replaces the cached one; the previous version stays in effect and a warning is shown.

### 6.6 Hook time budget

Target: **under 1 s for `post-commit` and under 3 s for `pre-push`** on a 10,000-file repository with a warm cache. Hooks enforce an overall deadline in addition to `--rule-timeout`. When it is exceeded they print `commit-divergence: skipped (time budget exceeded)` instead of delaying the developer.

---

## 7. How warnings can appear on a commit

Warnings must stay on the developer's machine, yet be easy to find on the commit they belong to. Seven mechanisms were evaluated, and the risky ones were checked in a sandbox repository with a local bare remote (git 2.43):

| # | Mechanism | Where the developer sees it | Stays local? (tested) | Survives amend/rebase? | Verdict |
|---|---|---|---|---|---|
| 1 | Hook output (`post-commit`, `pre-push`) | Terminal, right after `git commit` / during `git push` | Yes | n/a (ephemeral) | **Use** |
| 2 | **git notes** in a dedicated ref `refs/notes/commit-divergence` | `git log`, `git show`, `git log --oneline --notes`, tools that show notes | Not pushed by a normal `git push`. **Pushed by `git push --mirror`** and by explicit `refs/notes/*` refspecs | Only with `notes.rewriteRef` set (then yes, verified for `--amend` and a forced rebase); dropped otherwise | **Use, with guards** (7.4) |
| 3 | Local warning store `.git/commit-divergence/warnings/<sha>.json` | `CommitDivergence warnings`, the interactive chart, editor integrations | **Always**: files under `.git/` are never transferred, even by `--mirror` | Re-keyed by a `post-rewrite` hook | **Use as the source of truth** |
| 4 | Commit-message trailer (`Divergence-Warning: …`) | Commit message | **No**: verified present on the remote after pushing | Yes | **Reject** |
| 5 | `prepare-commit-msg` adding `#` comment lines | The commit-message editor, before committing | Editor flow: yes (git strips `#` lines). **`git commit -m`: no**, the comment was stored in the message and pushed (verified) | n/a | **Later, only for editor commits** |
| 6 | Desktop notification (`notify-send`, `osascript`) | OS notification after a commit | Yes | n/a | Optional, off by default |
| 7 | Editor/IDE integration reading the store | Gutter or commit view in the editor | Yes | via the store | Future |

### 7.1 Recommended combination

1. **Immediate:** terminal output from the hooks (mechanism 1).
2. **Durable source of truth:** the local warning store (mechanism 3), which `CommitDivergence warnings` and the interactive chart read. The chart's details panel would show, for example, `⚠ 2 local warnings (backend/tests)` for the selected commit.
3. **"On the commit" view:** git notes in `refs/notes/commit-divergence` (mechanism 2), written from the store, so the warning shows up in everyday `git log` and `git show`.
4. **Later:** a preview in the commit-message editor (mechanism 5), only when git reports the editor flow.

### 7.2 What it looks like

Terminal after `git commit`:

```
commit-divergence: 2 warnings for a1b2c3d (topics: backend/tests, org/defaults)
  tests introduced: +0 while 4 files changed   [backend/tests: min_added=1 on *_test.cc]
  adjusted score 88.2 > 85                     [org/defaults]
  details: CommitDivergence warnings a1b2c3d
```

`git log` with the note installed:

```
commit a1b2c3d4e5f6...
Author: Dev <dev@example.com>
Date:   Mon Dec 14 10:02:11 2026 -0700

    Add payment retry logic

Notes (commit-divergence):
    2 warnings (local only, recorded 2026-12-14 10:02)
    - tests introduced: +0 while 4 files changed [backend/tests]
    - adjusted score 88.2 > 85 [org/defaults]
```

Commit-message editor preview (later phase), shown only in the editor flow and stripped by git:

```
Add payment retry logic

# commit-divergence (preview of staged changes, not saved in the message):
#   tests introduced: +0 while 4 files changed [backend/tests]
```

### 7.3 Local warning store

- Path: `.git/commit-divergence/warnings/<full sha>.json`, one file per commit with warnings.
- Content: the existing JSON report format (`schema_version`), reduced to the commit, plus the topic versions in effect and the hook that produced it.
- A `post-rewrite` hook (git passes `<old sha> <new sha>` pairs after `--amend` and rebase) moves entries to the new SHAs.
- `CommitDivergence warnings --clear [REV]` deletes entries; `hooks uninstall` offers to delete the store.
- Size is bounded: entries for commits that no longer exist in any ref are pruned when the store exceeds a limit.

### 7.4 Keeping git notes local

The sandbox showed that notes stay local only by default. The plan adds three guards:

1. **Dedicated ref.** Notes go to `refs/notes/commit-divergence`, never the default `refs/notes/commits`, so they cannot mix with notes a team shares deliberately.
2. **Pre-push refusal.** The `pre-push` hook rejects any push that includes `refs/notes/commit-divergence` (this covers `git push --mirror` and explicit refspecs) with a clear message. `--no-verify` can still bypass it, which is the user's explicit choice.
3. **Display and rewrite settings.** `hooks install` sets, in the repository's local git config only:
   - `notes.displayRef = refs/notes/commit-divergence` (plain `git log` shows the notes; verified);
   - `notes.rewriteRef = refs/notes/commit-divergence` (notes follow `--amend` and rebase; verified).

   `hooks uninstall` removes exactly these settings.

Notes are regenerated from the store, so deleting the notes ref loses nothing. With `[hooks] git_notes = false`, only mechanisms 1 and 3 are used.

### 7.5 Guarding the commit-message preview

`prepare-commit-msg` receives the message source as its second argument: empty for a plain `git commit` (editor flow), `message` for `-m`/`-F`, `template`, `merge`, `squash` or `commit`. Verified: `-m` commits pass `message`. The preview hook writes comment lines **only when the source is empty or `template`** and git's cleanup mode strips comments. For `-m` commits it falls back to terminal output, because those comments would be stored and pushed (verified).

---

## 8. Security and privacy

1. **Nothing leaves the machine except topic downloads.** The client only sends `GET` requests for public files. The service learns nothing about repositories, commits or warnings. Like any web server, its access logs see the client IP address and which topics were fetched.
2. **Supply-chain safety of published rules.** Owners-only publishing with an audit log, server-side validation including the regex lint (5.4), signed versions checked by the client (6.5), and the client's existing runtime protections. Rules stay declarative regexes: the `RuleMatcher` extension point must **not** be exposed to published content as executable code.
3. **Local precedence as a safety valve.** Because local settings always win, a repository can neutralize a bad or overly strict topic immediately (`hook_mode = warn`, or overriding a rule), without waiting for the topic owner.
4. **Availability.** The service is advisory; every client path has an offline fallback, and hooks never fail because the service or `curl` is unavailable.
5. **Owner accounts.** OIDC for publishing; no accounts are needed to read or subscribe.

---

## 9. Phases

### Phase 1: Client prerequisites (no server)
- **Fast seeding:** read the base tree through one `git cat-file --batch` process instead of one `git show` per file. The current `GitHistory::git()` helper only reads output, so it needs bidirectional pipes.
- **Model snapshot cache:** serialize `CodebaseModel` at a commit to `~/.cache/commit-divergence/models/<repo>/<sha>`, so a range run replays only new commits.
- **Layered config loading:** user config, cached topic files and repository config merged with the precedence in section 4, plus `remote status --explain`.
- **Acceptance:** a pre-push-style range on a 10,000-file repository under 3 s warm. Every existing test passes. Precedence (including "a subscription never changes a setting the repository defines") is covered by unit tests.

### Phase 2: Hooks and local warnings
- `hooks install/uninstall`, `post-commit` and `pre-push` scripts, stdin range parsing with the new-branch, deletion and notes-ref rules from 6.4.
- The warning store, `CommitDivergence warnings`, git notes with the three guards, and the `post-rewrite` re-keying.
- The interactive chart shows local warnings in the details panel.
- **Acceptance:** integration tests drive real `git commit` / `git push` against a local bare remote and verify:
  - pushes of new branches are never blocked;
  - `block` stops an update to an existing branch, and `--no-verify` bypasses it;
  - notes appear in `git log` and survive `--amend` and rebase;
  - `git push --mirror` cannot carry the notes ref past the hook;
  - nothing appears on the remote.

### Phase 3: Service MVP and subscriptions
- Static public topic files behind a CDN, owner publish function with WASM validation, signatures, and a minimal node page (topic list, profile view, version diff, publish form).
- Client: `[remote]`, `remote subscribe/unsubscribe/sync/status/list`, curl fetching with ETags, cache, offline fallback and signature checks.
- **Acceptance:**
  - a profile published on the page reaches a subscribed client on its next run;
  - with the network disconnected (or `curl` removed from `PATH`), hooks keep working from the cache;
  - an invalid profile is rejected at publish time with the same line-numbered errors as the CLI;
  - a repository setting always wins over the same key in a topic.

### Phase 4: Commit-time previews
- A staged-changes analysis mode, the `pre-commit` check, and the `prepare-commit-msg` editor preview with the source-argument guard from 7.5.
- Optional desktop notifications.
- **Acceptance:** the preview appears in the editor flow and is never stored in a commit message, which a test checks for `-m`, `-F`, `--amend`, merges and squashes.

### Phase 5: Optional extensions
- A background daemon holding a WebSocket/SSE connection for instant topic updates.
- Per-repository topic lists (`[remote] topics` in the repository config, reviewed like code).
- A precise rule method (token- or syntax-tree-based) through `RuleMatcher`.
- Private topics with read authentication, if a team needs them later.
- Editor/IDE integrations reading the warning store.

---

## 10. Testing strategy

- **Shared contract tests:** the WASM validator and the native CLI run the same fixture configs and must produce identical errors and warnings.
- **Client fetching:** a local HTTPS stub server (with a test CA passed to curl) returns `200`, `304`, `404`, slow responses and corrupt or wrongly signed payloads. Further tests cover a missing `curl` binary and very old curl without `--etag-compare`.
- **Precedence:** table-driven tests over defaults / topics / repository / flags, including `hook_mode` downgrades.
- **Hooks and local-only guarantees:** real repositories and bare remotes, following the existing `tests/test_json_output.cpp` pattern of running the real binary. After every scenario, assert that the remote contains no `refs/notes/commit-divergence` and no commit message contains warning text.
- **Service:** publish-function tests against local emulators (for example LocalStack or Miniflare), and schema tests for `topics.json` and `topic.json`.
- **End-to-end:** publish on a staging page, subscribe, make a commit, see the warning in the terminal and in `git log`, then push and confirm the remote is unchanged apart from the commits.

---

## 11. Rough operating cost

With public static reads and no uploads, cost is driven almost entirely by CDN requests. A 50-developer team at about 20 commits and 5 pushes per developer per day, with `refresh = 3600`, makes on the order of 1,000–2,000 mostly `304` requests per day. That is well inside free tiers on both reference platforms. Storage is kilobytes, and the only compute is the occasional publish.

---

## 12. Prior art and references

- `git help hooks`: `post-commit`, `pre-push` (stdin format), `prepare-commit-msg` (source argument), `post-rewrite` (old/new SHA pairs).
- `git help notes`: `notes.displayRef`, `notes.rewriteRef`, `notes.rewrite.<command>`.
- curl: `--etag-save` / `--etag-compare` (7.68+), `--fail`, `--max-time`, `--proto`.

---

## 13. Open questions

1. Serverless provider and the OIDC provider for topic owners.
2. Whether `git_notes` should default to on (more visible) or off (no new refs in the repository until asked).
3. Whether `block` mode is worth keeping at all, given that new branches are never blocked and local settings can downgrade it, or whether the hooks should be warn-only.
4. Whether `pre-push` should analyze tags.
5. When to revisit private topics (they would bring back read authentication and credential storage).
