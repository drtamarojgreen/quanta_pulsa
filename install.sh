#!/usr/bin/env bash
# Installs CommitDivergence (the git history divergence analyzer) onto your PATH.
#
# If `CommitDivergence` is already on the PATH, reports where and stops (use --force to
# rebuild and reinstall). Otherwise it builds the application from this checkout
# (without the unit tests, so no network access is needed), installs it into
# <prefix>/bin (default: ~/.local/bin, no sudo), and, if that directory is not on your
# PATH yet, adds it to your shell's startup file.
#
# Usage: ./install.sh [options]
#   --prefix DIR        Install into DIR/bin (default: $HOME/.local)
#   --force             Rebuild and reinstall even if CommitDivergence is already on PATH
#   --no-modify-path    Never edit shell startup files; just print what to add
#   --build-dir DIR     Build directory (default: <repo>/build-install)
#   --jobs N            Parallel build jobs (default: number of CPUs)
#   --uninstall         Remove the installed binary and the PATH line this script added
#   -h, --help          Show this help

set -euo pipefail

APP="CommitDivergence"
MARKER="# Added by quanta_pulsa install.sh"

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="${HOME}/.local"
BUILD_DIR="${REPO_DIR}/build-install"
FORCE=0
MODIFY_PATH=1
UNINSTALL=0
JOBS=""

info()  { printf '%s\n' "$*"; }
warn()  { printf 'warning: %s\n' "$*" >&2; }
die()   { printf 'error: %s\n' "$*" >&2; exit 1; }

usage() { sed -n '2,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefix)          [[ $# -ge 2 ]] || die "--prefix needs a directory"; PREFIX="$2"; shift 2 ;;
        --prefix=*)        PREFIX="${1#*=}"; shift ;;
        --build-dir)       [[ $# -ge 2 ]] || die "--build-dir needs a directory"; BUILD_DIR="$2"; shift 2 ;;
        --build-dir=*)     BUILD_DIR="${1#*=}"; shift ;;
        --jobs)            [[ $# -ge 2 ]] || die "--jobs needs a number"; JOBS="$2"; shift 2 ;;
        --jobs=*)          JOBS="${1#*=}"; shift ;;
        --force)           FORCE=1; shift ;;
        --no-modify-path)  MODIFY_PATH=0; shift ;;
        --uninstall)       UNINSTALL=1; shift ;;
        -h|--help)         usage; exit 0 ;;
        *)                 die "unknown option '$1' (see --help)" ;;
    esac
done

[[ -z "$JOBS" || "$JOBS" =~ ^[1-9][0-9]*$ ]] || die "--jobs must be a positive number"
[[ -n "$PREFIX" ]] || die "--prefix must not be empty"
# Absolute, normalized prefix (the directory may not exist yet).
prefix_parent="$(cd "$(dirname "$PREFIX")" 2>/dev/null && pwd)" ||
    die "parent directory of --prefix does not exist: $(dirname "$PREFIX")"
PREFIX="${prefix_parent%/}/$(basename "$PREFIX")"
BIN_DIR="${PREFIX}/bin"
TARGET="${BIN_DIR}/${APP}"

# Is a directory on the current PATH?
on_path() {
    local dir="$1" entry
    local IFS=':'
    for entry in $PATH; do
        [[ -n "$entry" ]] || continue
        if [[ "$(cd "$entry" 2>/dev/null && pwd)" == "$dir" ]]; then return 0; fi
    done
    return 1
}

# The startup file of the user's login shell.
shell_rc_file() {
    case "$(basename "${SHELL:-}")" in
        zsh)  printf '%s\n' "${ZDOTDIR:-$HOME}/.zshrc" ;;
        bash) printf '%s\n' "${HOME}/.bashrc" ;;
        fish) printf '%s\n' "${XDG_CONFIG_HOME:-$HOME/.config}/fish/conf.d/quanta_pulsa.fish" ;;
        *)    printf '%s\n' "${HOME}/.profile" ;;
    esac
}

path_line() {
    if [[ "$(basename "${SHELL:-}")" == "fish" ]]; then
        printf 'fish_add_path %q\n' "$BIN_DIR"
    else
        printf 'export PATH="%s:$PATH"\n' "$BIN_DIR"
    fi
}

# ---------------------------------------------------------------- uninstall

if [[ $UNINSTALL -eq 1 ]]; then
    if [[ -f "$TARGET" ]]; then
        rm -f -- "$TARGET"
        info "Removed ${TARGET}"
    else
        info "No ${APP} installed at ${TARGET}"
    fi
    for rc in "${HOME}/.bashrc" "${HOME}/.zshrc" "${ZDOTDIR:-$HOME}/.zshrc" "${HOME}/.profile" \
              "${XDG_CONFIG_HOME:-$HOME/.config}/fish/conf.d/quanta_pulsa.fish"; do
        [[ -f "$rc" ]] && grep -qF "$MARKER" "$rc" || continue
        # Drop the marker line and the PATH line that follows it.
        tmp="$(mktemp)"
        awk -v m="$MARKER" '$0 == m { skip = 1; next } skip { skip = 0; next } { print }' "$rc" > "$tmp"
        cat "$tmp" > "$rc" && rm -f "$tmp"
        info "Removed the PATH entry from ${rc}"
    done
    exit 0
fi

# ---------------------------------------------------------------- already installed?

if existing="$(command -v "$APP" 2>/dev/null)" && [[ $FORCE -eq 0 ]]; then
    info "${APP} is already on your PATH: ${existing}"
    info "Nothing to do. Use --force to rebuild and reinstall from ${REPO_DIR}."
    exit 0
fi

# ---------------------------------------------------------------- prerequisites

missing=()
command -v cmake >/dev/null 2>&1 || missing+=("cmake (3.10 or newer)")
command -v git   >/dev/null 2>&1 || missing+=("git (the tool runs git at analysis time)")
CXX_BIN="${CXX:-}"
if [[ -z "$CXX_BIN" ]]; then
    for c in c++ g++ clang++; do
        if command -v "$c" >/dev/null 2>&1; then CXX_BIN="$c"; break; fi
    done
fi
[[ -n "$CXX_BIN" ]] && command -v "$CXX_BIN" >/dev/null 2>&1 || missing+=("a C++17 compiler (g++ 8+ or clang++ 7+)")
if ! command -v make >/dev/null 2>&1 && ! command -v ninja >/dev/null 2>&1; then
    missing+=("make or ninja")
fi
if [[ ${#missing[@]} -gt 0 ]]; then
    printf 'error: missing build prerequisites:\n' >&2
    printf '  - %s\n' "${missing[@]}" >&2
    printf 'Install them (e.g. "sudo apt install cmake g++ git make" or "sudo dnf install cmake gcc-c++ git make") and rerun.\n' >&2
    exit 1
fi
[[ -f "${REPO_DIR}/CMakeLists.txt" && -f "${REPO_DIR}/src/CommitDivergence.cpp" ]] ||
    die "run this script from a quanta_pulsa checkout (CMakeLists.txt not found in ${REPO_DIR})"

# The install location must be writable without sudo; never escalate silently.
probe="$BIN_DIR"
while [[ ! -e "$probe" ]]; do probe="$(dirname "$probe")"; done
if [[ ! -w "$probe" ]]; then
    die "${probe} is not writable. Choose a writable prefix (e.g. --prefix \"\$HOME/.local\"), or run with sudo for a system prefix such as /usr/local."
fi

# ---------------------------------------------------------------- build & install

if [[ -z "$JOBS" ]]; then
    JOBS="$( (command -v nproc >/dev/null && nproc) || sysctl -n hw.ncpu 2>/dev/null || echo 2)"
fi

info "Building ${APP} (Release, ${JOBS} jobs) in ${BUILD_DIR}..."
cmake -S "$REPO_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DQUANTA_PULSA_BUILD_TESTS=OFF \
      -DCMAKE_CXX_COMPILER="$CXX_BIN" > "${BUILD_DIR}.configure.log" 2>&1 || {
    tail -n 30 "${BUILD_DIR}.configure.log" >&2
    die "CMake configuration failed (full log: ${BUILD_DIR}.configure.log)"
}
rm -f "${BUILD_DIR}.configure.log"
cmake --build "$BUILD_DIR" --target "$APP" --parallel "$JOBS" ||
    die "build failed; see the compiler output above"

mkdir -p "$BIN_DIR"
cmake --install "$BUILD_DIR" --prefix "$PREFIX" --component Unspecified > /dev/null ||
    die "installing into ${PREFIX} failed"
[[ -x "$TARGET" ]] || die "expected ${TARGET} after installing, but it is not there"
"$TARGET" --help > /dev/null 2>&1 || die "${TARGET} was installed but does not run"
info "Installed ${TARGET}"

# ---------------------------------------------------------------- PATH

if on_path "$BIN_DIR"; then
    resolved="$(command -v "$APP" || true)"
    if [[ -n "$resolved" && "$resolved" != "$TARGET" ]]; then
        warn "another ${APP} earlier on your PATH takes precedence: ${resolved}"
    fi
    info "${BIN_DIR} is already on your PATH. Run: ${APP} --help"
    exit 0
fi

line="$(path_line)"
if [[ $MODIFY_PATH -eq 0 ]]; then
    info "${BIN_DIR} is not on your PATH. Add this line to your shell startup file:"
    info "  ${line}"
    exit 0
fi

rc="$(shell_rc_file)"
mkdir -p "$(dirname "$rc")"
if [[ -f "$rc" ]] && grep -qF "$MARKER" "$rc" && grep -qF "$BIN_DIR" "$rc"; then
    info "${rc} already adds ${BIN_DIR} to PATH."
else
    printf '\n%s\n%s\n' "$MARKER" "$line" >> "$rc"
    info "Added ${BIN_DIR} to PATH in ${rc}"
fi
info "Open a new terminal, or run:  source ${rc}"
info "Then run: ${APP} --help"
