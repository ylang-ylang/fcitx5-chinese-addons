#!/usr/bin/env bash
# One-command updater, installer, and diagnostic controller for
# ylang-ylang/fcitx5-chinese-addons.
#
# First-time one-liner (from anywhere):
#   bash <(curl -fsSL https://raw.githubusercontent.com/ylang-ylang/fcitx5-chinese-addons/feature/english-fuzzy-translation/tools/update-ime.sh) --diag-on
#
# After the first run, use the installed CLI helper:
#   fcitx5-ime-ctl update [--diag-on|--diag-off]
#   fcitx5-ime-ctl diag on|off|status
#   fcitx5-ime-ctl log-path
#   fcitx5-ime-ctl restart
#   fcitx5-ime-ctl status

set -euo pipefail

DEFAULT_REPO_URL="https://github.com/ylang-ylang/fcitx5-chinese-addons.git"
DEFAULT_BRANCH="feature/english-fuzzy-translation"

XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
XDG_DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"

STATE_DIR="${FCITX5_FORK_STATE_DIR:-$XDG_DATA_HOME/fcitx5-chinese-addons-fork}"
REPO_DIR="${FCITX5_FORK_DIR:-$STATE_DIR/repo}"
CACHE_DIR="$STATE_DIR/cache"
BIN_DIR="${FCITX5_FORK_BIN_DIR:-$HOME/.local/bin}"
CTL_LINK="$BIN_DIR/fcitx5-ime-ctl"
CTL_TARGET="$STATE_DIR/fcitx5-ime-ctl"

PINYIN_CONF="$XDG_CONFIG_HOME/fcitx5/conf/pinyin.conf"
DIAG_LOG="$XDG_DATA_HOME/fcitx5/pinyin/diagnostic.jsonl"

SCRIPT_SOURCE="${BASH_SOURCE[0]:-$0}"
SCRIPT_NAME="$(basename -- "$SCRIPT_SOURCE" 2>/dev/null || printf '%s' "$0")"

# Colors (disabled when stdout is not a tty or NO_COLOR is set)
if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
    C_BOLD=$'\033[1m'
    C_GREEN=$'\033[32m'
    C_YELLOW=$'\033[33m'
    C_RED=$'\033[31m'
    C_CYAN=$'\033[36m'
    C_RESET=$'\033[0m'
else
    C_BOLD=""
    C_GREEN=""
    C_YELLOW=""
    C_RED=""
    C_CYAN=""
    C_RESET=""
fi

info() { printf '%s[fcitx5-ime]%s %s\n' "$C_CYAN" "$C_RESET" "$*"; }
ok()   { printf '%s[fcitx5-ime]%s %s\n' "$C_GREEN" "$C_RESET" "$*"; }
warn() { printf '%s[fcitx5-ime] WARNING:%s %s\n' "$C_YELLOW" "$C_RESET" "$*" >&2; }
die()  { printf '%s[fcitx5-ime] ERROR:%s %s\n' "$C_RED" "$C_RESET" "$*" >&2; exit 1; }

run_tty() {
    if [ ! -t 0 ] && ( : </dev/tty ) 2>/dev/null; then
        "$@" </dev/tty
    else
        "$@"
    fi
}

ensure_sudo() {
    if [ "$(id -u)" -eq 0 ]; then
        return 0
    fi
    if ! command -v sudo >/dev/null 2>&1; then
        die "sudo is required to install into system directories."
    fi
    if ! sudo -n true 2>/dev/null; then
        info "Requesting sudo permission for system installation..."
        run_tty sudo -v
    fi
}

usage() {
    cat <<'EOF'
Usage:
  fcitx5-ime-ctl <command> [options]
  update-ime.sh [update] [options]

Commands:
  update [options]          Fetch latest fork commit, build, install, restart fcitx5
  diag <on|off|status>      Toggle or inspect DiagnosticLogEnabled in pinyin.conf
  log-path                  Print the local diagnostic.jsonl path
  restart                   Cleanly restart running fcitx5 (systemd user, Sway, or detached)
  status                    Show installed commit, libpinyin.so, fcitx5, config & log status
  help                      Show this help

Update options:
  --diag-on                 Enable DiagnosticLogEnabled=True after update & restart
  --diag-off                Disable DiagnosticLogEnabled=False after update & restart
  --redact-on               Set DiagnosticLogRedactText=True
  --redact-off              Set DiagnosticLogRedactText=False
  --branch <name>           Git branch (default: feature/english-fuzzy-translation)
  --repo-url <url>          Git remote URL
  --repo-dir <dir>          Local git clone directory
  --no-fetch                Build current local --repo-dir without fetching from remote
  --method <auto|arch|cmake> Install method (default: auto -> Arch makepkg or CMake)
  --prefix <dir>            CMake install prefix override (for --method cmake)
  --libdir <dir>            CMake install libdir override (for --method cmake)
  --gui / --no-gui          Force-enable or disable Qt6 config GUI & browser
  --run-tests               Build and run ctest before installing
  --no-restart              Do not restart fcitx5 after installing
  --force                   Rebuild & reinstall even if already at latest commit

Diag options:
  --redact-on / --redact-off  Also set DiagnosticLogRedactText=True|False
  --no-reload                 Edit pinyin.conf without calling fcitx5-remote -r
EOF
}

# ---------------------------------------------------------------------------
# INI helpers for ~/.config/fcitx5/conf/pinyin.conf
# Top-level keys live BEFORE the first [Section] header (e.g. [Fuzzy]).
# ---------------------------------------------------------------------------

get_ini_top_key() {
    local file="$1"
    local key="$2"
    [ -f "$file" ] || return 1
    awk -v k="$key" '
        /^[[:space:]]*\[/ { exit }
        {
            line = $0
            sub(/\r$/, "", line)
            if (index(line, k "=") == 1) {
                val = substr(line, length(k) + 2)
                found = 1
            }
        }
        END {
            if (found) {
                print val
                exit 0
            }
            exit 1
        }
    ' "$file"
}

set_ini_top_key() {
    local file="$1"
    local key="$2"
    local val="$3"
    local dir tmp

    dir="$(dirname -- "$file")"
    mkdir -p "$dir"

    if [ ! -f "$file" ]; then
        tmp="$(mktemp "$dir/.pinyin.conf.XXXXXX")"
        printf '%s=%s\n' "$key" "$val" > "$tmp"
        chmod 0644 "$tmp"
        mv -f "$tmp" "$file"
        return 0
    fi

    # One-time backup before first modification
    if [ ! -f "${file}.bak" ]; then
        cp -p "$file" "${file}.bak"
        info "Saved one-time backup: ${file}.bak"
    fi

    tmp="$(mktemp "$dir/.pinyin.conf.XXXXXX")"
    awk -v k="$key" -v v="$val" '
        BEGIN {
            in_section = 0
            replaced = 0
            inserted = 0
            n = 0
        }
        {
            line = $0
            sub(/\r$/, "", line)
            lines[++n] = line
        }
        END {
            first_sec = 0
            for (i = 1; i <= n; i++) {
                if (lines[i] ~ /^[[:space:]]*\[/) {
                    first_sec = i
                    break
                }
            }

            limit = (first_sec > 0 ? first_sec - 1 : n)
            for (i = 1; i <= limit; i++) {
                if (index(lines[i], k "=") == 1) {
                    lines[i] = k "=" v
                    replaced = 1
                }
            }

            if (replaced) {
                for (i = 1; i <= n; i++) {
                    print lines[i]
                }
                exit 0
            }

            if (first_sec == 0) {
                for (i = 1; i <= n; i++) {
                    print lines[i]
                }
                print k "=" v
                exit 0
            }

            # Insert right after the last non-blank line before first [Section]
            insert_after = first_sec - 1
            while (insert_after > 0 && lines[insert_after] ~ /^[[:space:]]*$/) {
                insert_after--
            }
            for (i = 1; i <= insert_after; i++) {
                print lines[i]
            }
            print k "=" v
            for (i = insert_after + 1; i <= n; i++) {
                print lines[i]
            }
        }
    ' "$file" > "$tmp"

    # Preserve original permissions when possible
    chmod --reference="$file" "$tmp" 2>/dev/null || true
    mv -f "$tmp" "$file"
}

# ---------------------------------------------------------------------------
# Discovery helpers
# ---------------------------------------------------------------------------

find_libpinyin_so() {
    local candidate=""
    local inst_method=""
    inst_method="$(cat "$STATE_DIR/installed-method" 2>/dev/null || true)"

    if [ "$inst_method" = "cmake" ] && [ -f "$STATE_DIR/install_manifest.txt" ]; then
        candidate="$(grep -E '/fcitx5/libpinyin\.so$' "$STATE_DIR/install_manifest.txt" | head -n 1 || true)"
        if [ -n "$candidate" ] && [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    fi
    if command -v pacman >/dev/null 2>&1; then
        candidate="$(pacman -Ql fcitx5-chinese-addons 2>/dev/null | awk '/\/fcitx5\/libpinyin\.so$/ {print $2; exit}' || true)"
        if [ -n "$candidate" ] && [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    fi
    if command -v dpkg >/dev/null 2>&1; then
        candidate="$(dpkg -L fcitx5-chinese-addons 2>/dev/null | grep -E '/fcitx5/libpinyin\.so$' | head -n 1 || true)"
        if [ -n "$candidate" ] && [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    fi
    if [ -f "$STATE_DIR/install_manifest.txt" ]; then
        candidate="$(grep -E '/fcitx5/libpinyin\.so$' "$STATE_DIR/install_manifest.txt" | head -n 1 || true)"
        if [ -n "$candidate" ] && [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    fi
    if command -v pkg-config >/dev/null 2>&1; then
        local pc_libdir
        pc_libdir="$(pkg-config --variable=libdir Fcitx5Core 2>/dev/null || true)"
        if [ -n "$pc_libdir" ] && [ -f "$pc_libdir/fcitx5/libpinyin.so" ]; then
            printf '%s\n' "$pc_libdir/fcitx5/libpinyin.so"
            return 0
        fi
    fi
    for candidate in \
        /usr/lib/fcitx5/libpinyin.so \
        /usr/lib64/fcitx5/libpinyin.so \
        /usr/lib/x86_64-linux-gnu/fcitx5/libpinyin.so \
        /usr/lib/aarch64-linux-gnu/fcitx5/libpinyin.so \
        /usr/local/lib/fcitx5/libpinyin.so \
        /usr/local/lib64/fcitx5/libpinyin.so; do
        if [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

fcitx5_pids() {
    if command -v pgrep >/dev/null 2>&1; then
        pgrep -u "$(id -u)" -x fcitx5 2>/dev/null || true
    fi
}

adopt_session_env_pair() {
    local key="$1"
    local val="$2"
    [ -n "$val" ] || return 1
    case "$key" in
        WAYLAND_DISPLAY|DISPLAY|XDG_RUNTIME_DIR|DBUS_SESSION_BUS_ADDRESS|SWAYSOCK|XDG_CURRENT_DESKTOP)
            if [ -z "${!key:-}" ]; then
                export "$key=$val"
                return 0
            fi
            ;;
        XDG_SESSION_TYPE)
            if [ -z "${!key:-}" ] || { [ "${!key}" = "tty" ] && [ "$val" != "tty" ]; }; then
                export "$key=$val"
                return 0
            fi
            ;;
    esac
    return 1
}

adopt_fcitx5_session_env() {
    local quiet="${1:-}"
    local pid entry key val
    local adopted=()

    pid="$(fcitx5_pids | head -n 1)"
    if [ -n "$pid" ] && [ -r "/proc/$pid/environ" ]; then
        while IFS= read -r -d '' entry || [ -n "$entry" ]; do
            key="${entry%%=*}"
            val="${entry#*=}"
            if adopt_session_env_pair "$key" "$val"; then
                adopted+=("$key=$val")
            fi
        done < "/proc/$pid/environ"

        if [ "$quiet" != "--quiet" ] && [ "${#adopted[@]}" -gt 0 ]; then
            info "Adopted session environment from running fcitx5 (PID $pid): ${adopted[*]}"
        fi
        return 0
    fi

    # Fallback when fcitx5 is not running: adopt graphical env from systemd user manager
    if [ -z "${WAYLAND_DISPLAY:-}" ] && [ -z "${DISPLAY:-}" ] && [ -z "${SWAYSOCK:-}" ] \
        && command -v systemctl >/dev/null 2>&1 && [ -n "${XDG_RUNTIME_DIR:-}" ]; then
        while IFS= read -r entry; do
            case "$entry" in
                *=*)
                    key="${entry%%=*}"
                    val="${entry#*=}"
                    if adopt_session_env_pair "$key" "$val"; then
                        adopted+=("$key=$val")
                    fi
                    ;;
            esac
        done < <(systemctl --user show-environment 2>/dev/null || true)

        if [ "$quiet" != "--quiet" ] && [ "${#adopted[@]}" -gt 0 ]; then
            info "Adopted session environment from systemd user manager: ${adopted[*]}"
        fi
    fi
}

fcitx5_is_responsive() {
    command -v fcitx5-remote >/dev/null 2>&1 && fcitx5-remote --check >/dev/null 2>&1
}

fcitx5_uses_systemd() {
    command -v systemctl >/dev/null 2>&1 \
        && systemctl --user is-active --quiet fcitx5.service 2>/dev/null
}

sway_ipc_available() {
    [ -n "${SWAYSOCK:-}" ] \
        && [ -S "$SWAYSOCK" ] \
        && command -v swaymsg >/dev/null 2>&1 \
        && swaymsg -s "$SWAYSOCK" -t get_version >/dev/null 2>&1
}

systemd_user_available() {
    local state=""
    command -v systemd-run >/dev/null 2>&1 \
        && command -v systemctl >/dev/null 2>&1 \
        && [ -n "${XDG_RUNTIME_DIR:-}" ] \
        && [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ] || return 1
    state="$(systemctl --user is-system-running 2>/dev/null || true)"
    case "$state" in
        running|degraded) return 0 ;;
        *) return 1 ;;
    esac
}

filter_new_pids() {
    local cur_list="$1"
    local old_list="$2"
    local p old matched out=""

    for p in $cur_list; do
        matched=0
        for old in $old_list; do
            if [ "$p" = "$old" ]; then
                matched=1
                break
            fi
        done
        if [ "$matched" -eq 0 ]; then
            out="${out:+$out }$p"
        fi
    done

    printf '%s\n' "$out"
}

launch_fcitx5_detached() {
    local fcitx5_bin="$1"

    # 1. Prefer Sway's own IPC exec so fcitx5 stays in Sway's session cgroup & env
    if sway_ipc_available; then
        info "Restarting fcitx5 via Sway session (swaymsg exec)..."
        if swaymsg -q -s "$SWAYSOCK" -- exec "$fcitx5_bin" -d --replace </dev/null >/dev/null 2>&1; then
            return 0
        fi
        warn "swaymsg exec failed; falling back to next launch method."
    fi

    # 2. Otherwise run as a transient systemd user unit under user@UID.service
    #    (detached from SSH session-*.scope, immune to KillUserProcesses=yes)
    if systemd_user_available; then
        info "Restarting fcitx5 via systemd user transient unit (systemd-run --user)..."
        local sd_args=(
            --user
            --quiet
            --collect
            --no-block
            "--description=Fcitx5 input method"
        )
        local var
        for var in WAYLAND_DISPLAY DISPLAY XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS SWAYSOCK XDG_SESSION_TYPE XDG_CURRENT_DESKTOP; do
            if [ -n "${!var:-}" ]; then
                if [ "$var" = "XDG_SESSION_TYPE" ] && [ "${!var}" = "tty" ]; then
                    continue
                fi
                sd_args+=("--setenv=${var}=${!var}")
            fi
        done
        if systemd-run "${sd_args[@]}" -- "$fcitx5_bin" --replace </dev/null >/dev/null 2>&1; then
            return 0
        fi
        warn "systemd-run --user failed; falling back to direct launch."
    fi

    # 3. Fallback for non-systemd environments
    info "Restarting fcitx5 (fcitx5 -d --replace)..."
    if command -v nohup >/dev/null 2>&1; then
        nohup "$fcitx5_bin" -d --replace </dev/null >/dev/null 2>&1 || warn "fcitx5 -d --replace returned non-zero."
    else
        "$fcitx5_bin" -d --replace </dev/null >/dev/null 2>&1 || warn "fcitx5 -d --replace returned non-zero."
    fi
}

check_stale_loaded_libpinyin() {
    local pid
    for pid in $(fcitx5_pids); do
        if [ -r "/proc/$pid/maps" ] && grep -q 'libpinyin\.so.*(deleted)' "/proc/$pid/maps" 2>/dev/null; then
            return 0
        fi
    done
    return 1
}

human_size() {
    local bytes="$1"
    if [ "$bytes" -ge 1048576 ]; then
        awk -v b="$bytes" 'BEGIN { printf "%.2f MiB", b / 1048576 }'
    elif [ "$bytes" -ge 1024 ]; then
        awk -v b="$bytes" 'BEGIN { printf "%.1f KiB", b / 1024 }'
    else
        printf '%s B' "$bytes"
    fi
}

# ---------------------------------------------------------------------------
# Helper CLI installation
# ---------------------------------------------------------------------------

install_helper_cli() {
    local src_repo="$1"
    local src_ctl="$src_repo/tools/update-ime.sh"
    local tmp

    mkdir -p "$STATE_DIR" "$BIN_DIR"

    if [ -f "$src_ctl" ]; then
        tmp="$(mktemp "$STATE_DIR/.fcitx5-ime-ctl.XXXXXX")"
        cp "$src_ctl" "$tmp"
        chmod 0755 "$tmp"
        mv -f "$tmp" "$CTL_TARGET"
        ln -sfn "$CTL_TARGET" "$CTL_LINK"
    fi
}

warn_if_bin_dir_not_in_path() {
    case ":${PATH:-}:" in
        *":$BIN_DIR:"*) ;;
        *)
            warn "$BIN_DIR is not in PATH. Run '$CTL_LINK' or add 'export PATH=\"$BIN_DIR:\$PATH\"' to your shell profile."
            ;;
    esac
}

# ---------------------------------------------------------------------------
# fcitx5 lifecycle
# ---------------------------------------------------------------------------

restart_fcitx5() {
    local old_pids pid i waited_old=0

    old_pids="$(fcitx5_pids | tr '\n' ' ')"
    adopt_fcitx5_session_env

    if fcitx5_uses_systemd; then
        info "Restarting fcitx5 via systemd user service (fcitx5.service)..."
        systemctl --user restart fcitx5.service
    elif [ -n "${old_pids// /}" ] || [ -n "${DISPLAY:-}" ] || [ -n "${WAYLAND_DISPLAY:-}" ] || [ -n "${SWAYSOCK:-}" ]; then
        local fcitx5_bin=""
        fcitx5_bin="$(command -v fcitx5 2>/dev/null || true)"
        if [ -z "$fcitx5_bin" ]; then
            warn "fcitx5 binary not found in PATH; skipping restart."
            return 0
        fi
        launch_fcitx5_detached "$fcitx5_bin"
    else
        info "fcitx5 is not running and no DISPLAY/WAYLAND_DISPLAY is set; skipping restart."
        return 0
    fi

    # Wait for old PIDs to exit so old PinyinEngine::save() cannot race later config edits
    if [ -n "${old_pids// /}" ]; then
        for i in $(seq 1 30); do
            local still_alive=0
            for pid in $old_pids; do
                if kill -0 "$pid" 2>/dev/null; then
                    still_alive=1
                fi
            done
            if [ "$still_alive" -eq 0 ]; then
                waited_old=1
                break
            fi
            sleep 0.2
        done
        if [ "$waited_old" -eq 0 ]; then
            warn "Previous fcitx5 process ($old_pids) is still exiting."
        fi
    fi

    # Wait briefly for a new fcitx5 process to accept DBus commands
    local cur_pids="" new_pids=""
    for i in $(seq 1 30); do
        cur_pids="$(fcitx5_pids | tr '\n' ' ' | sed 's/ $//')"
        new_pids="$(filter_new_pids "$cur_pids" "$old_pids")"
        if [ -n "$new_pids" ] && fcitx5_is_responsive; then
            ok "fcitx5 restarted and responding (PID: $new_pids)."
            return 0
        fi
        sleep 0.2
    done

    cur_pids="$(fcitx5_pids | tr '\n' ' ' | sed 's/ $//')"
    new_pids="$(filter_new_pids "$cur_pids" "$old_pids")"
    if [ -n "$new_pids" ]; then
        ok "fcitx5 process is running (PID: $new_pids)."
    elif [ -n "$cur_pids" ]; then
        warn "Previous fcitx5 process ($cur_pids) is still running and no replacement process appeared."
    else
        warn "fcitx5 did not appear to start in this session; start fcitx5 manually when ready."
    fi
}

reload_fcitx5_config() {
    adopt_fcitx5_session_env --quiet
    if fcitx5_is_responsive; then
        if fcitx5-remote -r >/dev/null 2>&1; then
            ok "Reloaded running fcitx5 config (fcitx5-remote -r)."
        else
            warn "fcitx5-remote -r failed; restart fcitx5 to apply pinyin.conf changes."
        fi
    else
        info "fcitx5 is not currently running; changes in $PINYIN_CONF will apply on next start."
    fi
}

# ---------------------------------------------------------------------------
# Source sync
# ---------------------------------------------------------------------------

sync_source_repo() {
    local repo_url="$1"
    local branch="$2"
    local repo_dir="$3"
    local no_fetch="$4"
    local is_managed="$5"
    local old_sha="" new_sha=""

    command -v git >/dev/null 2>&1 || die "git is required."

    if [ "$no_fetch" = "1" ]; then
        [ -d "$repo_dir/.git" ] || die "--no-fetch specified, but '$repo_dir' is not a git repository."
        new_sha="$(git -C "$repo_dir" rev-parse --short HEAD)"
        info "Using local checkout at $repo_dir ($new_sha) without fetching."
        SYNC_OLD_SHA="$new_sha"
        SYNC_NEW_SHA="$new_sha"
        return 0
    fi

    mkdir -p "$(dirname -- "$repo_dir")"

    if [ ! -d "$repo_dir/.git" ]; then
        info "Cloning $repo_url (branch: $branch) into $repo_dir..."
        git clone --branch "$branch" --single-branch "$repo_url" "$repo_dir"
        new_sha="$(git -C "$repo_dir" rev-parse --short HEAD)"
        SYNC_OLD_SHA=""
        SYNC_NEW_SHA="$new_sha"
        ok "Cloned at $new_sha."
        return 0
    fi

    if [ "$is_managed" != "1" ] && [ -n "$(git -C "$repo_dir" status --porcelain)" ]; then
        die "Refusing to reset dirty custom repo '$repo_dir'. Commit/stash changes or pass --no-fetch."
    fi

    old_sha="$(git -C "$repo_dir" rev-parse --short HEAD 2>/dev/null || true)"
    info "Fetching $branch from $repo_url..."
    git -C "$repo_dir" remote set-url origin "$repo_url" 2>/dev/null || true
    git -C "$repo_dir" fetch --prune origin "$branch"

    local old_full="" new_full=""
    old_full="$(git -C "$repo_dir" rev-parse HEAD 2>/dev/null || true)"
    new_full="$(git -C "$repo_dir" rev-parse FETCH_HEAD)"

    git -C "$repo_dir" checkout -B "$branch" FETCH_HEAD >/dev/null 2>&1
    git -C "$repo_dir" reset --hard FETCH_HEAD >/dev/null

    new_sha="$(git -C "$repo_dir" rev-parse --short HEAD)"
    SYNC_OLD_SHA="$old_sha"
    SYNC_NEW_SHA="$new_sha"

    if [ "$old_full" = "$new_full" ]; then
        info "Source already at latest commit: $new_sha"
    elif [ -n "$old_full" ] && git -C "$repo_dir" merge-base --is-ancestor "$old_full" "$new_full" 2>/dev/null; then
        ok "Updated source: $old_sha -> $new_sha"
    else
        ok "Updated source (rebased/upstream-synced): ${old_sha:-none} -> $new_sha"
    fi
}

# ---------------------------------------------------------------------------
# Dependency version detection & Fcitx5 5.1.20/5.1.21 compatibility shim
# ---------------------------------------------------------------------------

ver_compare() {
    awk -v a="$1" -v b="$2" '
        BEGIN {
            sub(/[-+~].*$/, "", a)
            sub(/[-+~].*$/, "", b)
            na = split(a, va, ".")
            nb = split(b, vb, ".")
            n = (na > nb ? na : nb)
            for (i = 1; i <= n; i++) {
                xa = (i <= na ? va[i] + 0 : 0)
                xb = (i <= nb ? vb[i] + 0 : 0)
                if (xa < xb) { print -1; exit 0 }
                if (xa > xb) { print 1; exit 0 }
            }
            print 0
        }
    '
}

ver_lt() { [ "$(ver_compare "$1" "$2")" -lt 0 ]; }
ver_ge() { [ "$(ver_compare "$1" "$2")" -ge 0 ]; }

find_cmake_config_file() {
    local filename="$1"
    local d sub found=""
    for d in /usr/lib /usr/lib64 /usr/local/lib /usr/local/lib64; do
        [ -d "$d" ] || continue
        for sub in "$d/cmake" "$d"/*-linux-*/cmake; do
            [ -d "$sub" ] || continue
            found="$(find "$sub" -maxdepth 2 -name "$filename" -print -quit 2>/dev/null || true)"
            if [ -n "$found" ]; then
                printf '%s\n' "$found"
                return 0
            fi
        done
    done
    return 1
}

detect_cmake_pkg_version() {
    local filename="$1"
    local path=""
    path="$(find_cmake_config_file "$filename" 2>/dev/null || true)"
    [ -n "$path" ] || return 1
    sed -n 's/^[[:space:]]*set(PACKAGE_VERSION[[:space:]]\+"\([^"]\+\)".*/\1/p' "$path" | head -n 1
}

detect_fcitx5_core_version() {
    local v=""
    if command -v pkg-config >/dev/null 2>&1; then
        v="$(pkg-config --modversion Fcitx5Core 2>/dev/null || true)"
    fi
    if [ -z "$v" ]; then
        v="$(detect_cmake_pkg_version 'Fcitx5CoreConfigVersion.cmake' 2>/dev/null || true)"
    fi
    if [ -z "$v" ] && command -v pacman >/dev/null 2>&1; then
        v="$(pacman -Q fcitx5 2>/dev/null | awk '{print $2}' | sed 's/-.*//' || true)"
    fi
    [ -n "$v" ] || return 1
    printf '%s\n' "$v"
}

detect_libime_version() {
    local v=""
    v="$(detect_cmake_pkg_version 'LibIMEPinyinConfigVersion.cmake' 2>/dev/null || true)"
    if [ -z "$v" ] && command -v pacman >/dev/null 2>&1; then
        v="$(pacman -Q libime 2>/dev/null | awk '{print $2}' | sed 's/-.*//' || true)"
    fi
    [ -n "$v" ] || return 1
    printf '%s\n' "$v"
}

detect_required_cmake_var() {
    local src_dir="$1"
    local var_name="$2"
    sed -n "s/^[[:space:]]*set(${var_name}[[:space:]]\\+\\([0-9.]\\+\\)).*/\\1/p" "$src_dir/CMakeLists.txt" | head -n 1
}

fcitx5_has_regex_constrain() {
    local inc="" candidate
    if command -v pkg-config >/dev/null 2>&1; then
        inc="$(pkg-config --variable=includedir Fcitx5Config 2>/dev/null || true)"
    fi
    for candidate in \
        "${inc:+$inc/fcitx-config/option.h}" \
        /usr/include/Fcitx5/Config/fcitx-config/option.h \
        /usr/local/include/Fcitx5/Config/fcitx-config/option.h; do
        [ -n "$candidate" ] && [ -f "$candidate" ] || continue
        if grep -q 'class.*RegexConstrain' "$candidate" 2>/dev/null; then
            return 0
        fi
        return 1
    done
    return 1
}

apply_fcitx5_compat_shim() {
    local src_dir="$1"
    local staged_dir="$2"
    local installed_fcitx_ver="$3"
    local required_fcitx_ver="$4"

    rm -rf "$staged_dir"
    mkdir -p "$staged_dir"
    tar -C "$src_dir" --exclude='.git' -cf - . | tar -C "$staged_dir" -xf -

    awk -v req="$required_fcitx_ver" -v inst="$installed_fcitx_ver" '
        BEGIN { replaced = 0 }
        $0 == "set(REQUIRED_FCITX_VERSION " req ")" {
            print "set(REQUIRED_FCITX_VERSION " inst ")"
            replaced = 1
            next
        }
        { print }
        END { if (!replaced) exit 1 }
    ' "$staged_dir/CMakeLists.txt" > "$staged_dir/CMakeLists.txt.tmp" \
        || die "Failed to relax REQUIRED_FCITX_VERSION in staged CMakeLists.txt."
    mv -f "$staged_dir/CMakeLists.txt.tmp" "$staged_dir/CMakeLists.txt"

    if ! fcitx5_has_regex_constrain; then
        cat > "$staged_dir/im/fcitx5_regex_constrain_compat.h" <<'EOF'
#ifndef _FCITX5_CHINESE_ADDONS_REGEX_CONSTRAIN_COMPAT_H_
#define _FCITX5_CHINESE_ADDONS_REGEX_CONSTRAIN_COMPAT_H_

#include <fcitx-config/option.h>
#include <fcitx-config/rawconfig.h>
#include <regex>
#include <string>

namespace fcitx {
class RegexConstrain {
public:
    using Type = std::string;
    bool check(const std::string &value) const {
        try {
            std::regex re(value);
        } catch (const std::regex_error &) {
            return false;
        }
        return true;
    }
    void dumpDescription(RawConfig &config) const {
        config.setValueByPath("IsRegex", "True");
    }
};
} // namespace fcitx

#endif
EOF
        local f patched=0
        while IFS= read -r f; do
            awk '
                BEGIN { inserted = 0 }
                $0 == "#include <fcitx-config/option.h>" && !inserted {
                    print $0
                    print "#include \"../fcitx5_regex_constrain_compat.h\""
                    inserted = 1
                    next
                }
                { print }
                END { if (!inserted) exit 1 }
            ' "$f" > "${f}.tmp" || die "Failed to inject RegexConstrain compat include into $f."
            mv -f "${f}.tmp" "$f"
            patched=$((patched + 1))
        done < <(grep -rl 'RegexConstrain' "$staged_dir/im" --exclude='fcitx5_regex_constrain_compat.h' || true)

        if [ "$patched" -eq 0 ]; then
            warn "RegexConstrain compat shim header written, but no files under im/ referenced RegexConstrain."
        fi
    fi
}

inspect_build_deps() {
    local src_dir="$1"
    local req_fcitx req_libime inst_fcitx inst_libime

    req_fcitx="$(detect_required_cmake_var "$src_dir" "REQUIRED_FCITX_VERSION")"
    req_libime="$(detect_required_cmake_var "$src_dir" "REQUIRED_LIBIME_VERSION")"
    inst_fcitx="$(detect_fcitx5_core_version 2>/dev/null || true)"
    inst_libime="$(detect_libime_version 2>/dev/null || true)"

    COMPAT_REQUIRED_FCITX="$req_fcitx"
    COMPAT_INSTALLED_FCITX="$inst_fcitx"
    COMPAT_NEED_SHIM="0"

    info "Detected build deps: Fcitx5Core=${inst_fcitx:-not yet installed} (source requires ${req_fcitx:-unknown}), LibIME=${inst_libime:-not yet installed} (source requires ${req_libime:-unknown})."

    if [ -n "$inst_libime" ] && [ -n "$req_libime" ] && ver_lt "$inst_libime" "$req_libime"; then
        die "Installed LibIME ($inst_libime) is older than required ($req_libime). Upgrade libime and re-run."
    fi

    if [ -n "$inst_fcitx" ] && [ -n "$req_fcitx" ] && ver_lt "$inst_fcitx" "$req_fcitx"; then
        if [ "$req_fcitx" = "5.1.22" ] && ver_ge "$inst_fcitx" "5.1.20"; then
            COMPAT_NEED_SHIM="1"
            info "Applying Fcitx5Core ${inst_fcitx} compatibility shim (relax REQUIRED_FCITX_VERSION 5.1.22 -> ${inst_fcitx} + inline RegexConstrain) in staged build tree; git clone stays clean."
        elif ver_lt "$inst_fcitx" "5.1.20"; then
            die "Installed Fcitx5Core ($inst_fcitx) is older than minimum compatible version 5.1.20. Upgrade fcitx5 and re-run."
        else
            warn "Source requires Fcitx5Core $req_fcitx (> 5.1.22) while system has $inst_fcitx; auto-compat shim only covers 5.1.22's RegexConstrain. Continuing without patching."
        fi
    fi
}

# ---------------------------------------------------------------------------
# Build & Install: Arch Linux (pacman + makepkg)
# ---------------------------------------------------------------------------

detect_arch_gui_flags() {
    local gui_mode="$1"
    ARCH_ENABLE_GUI="OFF"
    ARCH_ENABLE_BROWSER="OFF"

    if [ "$gui_mode" = "off" ]; then
        return 0
    fi
    if [ "$gui_mode" = "on" ]; then
        ARCH_ENABLE_GUI="ON"
        ARCH_ENABLE_BROWSER="ON"
        return 0
    fi

    # auto: match installed Arch fcitx5-chinese-addons / fcitx5-qt or active desktop session
    if pacman -Q fcitx5-chinese-addons >/dev/null 2>&1; then
        ARCH_ENABLE_GUI="ON"
        if pacman -Q qt6-webengine >/dev/null 2>&1; then
            ARCH_ENABLE_BROWSER="ON"
        fi
    elif pacman -Q fcitx5-qt >/dev/null 2>&1; then
        ARCH_ENABLE_GUI="ON"
        if pacman -Q qt6-webengine >/dev/null 2>&1; then
            ARCH_ENABLE_BROWSER="ON"
        fi
    elif [ -n "${DISPLAY:-}" ] || [ -n "${WAYLAND_DISPLAY:-}" ]; then
        ARCH_ENABLE_GUI="ON"
        ARCH_ENABLE_BROWSER="ON"
    else
        info "Headless Arch environment without fcitx5-qt detected: disabling Qt6 GUI (pass --gui to enable)."
    fi
}

clean_build_path() {
    local old_path="${1:-${PATH:-}}"
    local new_path="" entry
    local -a entries=()

    if [ -n "$old_path" ]; then
        IFS=':' read -ra entries <<< "$old_path"
        for entry in "${entries[@]}"; do
            [ -n "$entry" ] || continue
            case "$entry" in
                /home/linuxbrew/.linuxbrew|/home/linuxbrew/.linuxbrew/*|*/.linuxbrew|*/.linuxbrew/*)
                    continue
                    ;;
            esac
            new_path="${new_path:+$new_path:}$entry"
        done
    fi

    printf '%s\n' "${new_path:-/usr/local/bin:/usr/bin:/bin}"
}

install_arch() {
    local src_dir="$1"
    local gui_mode="$2"
    local run_tests="$3"
    local PATH
    PATH="$(clean_build_path)"

    if [ "$(id -u)" -eq 0 ]; then
        die "Arch makepkg cannot run as root. Run as your regular user (with sudo), or pass --method cmake."
    fi
    command -v pacman >/dev/null 2>&1 || die "pacman not found."
    command -v makepkg >/dev/null 2>&1 || die "makepkg not found (install base-devel)."

    ensure_sudo

    # Populate pacman sync DB only if completely missing (fresh container)
    if ! ls /var/lib/pacman/sync/*.db >/dev/null 2>&1; then
        info "Initializing pacman sync database..."
        run_tty sudo pacman -Sy --noconfirm
    fi

    # Ensure base-devel tools needed by makepkg (fakeroot, compiler, pkgconf) exist
    if ! command -v fakeroot >/dev/null 2>&1 || ! command -v g++ >/dev/null 2>&1 || ! command -v pkg-config >/dev/null 2>&1; then
        info "Installing base-devel required by makepkg..."
        run_tty sudo pacman -S --needed --noconfirm base-devel
    fi

    detect_arch_gui_flags "$gui_mode"
    inspect_build_deps "$src_dir"

    local base_ver rev_count short_sha pkgver
    base_ver="$(sed -n 's/^project(fcitx5-chinese-addons[[:space:]]\+VERSION[[:space:]]\+\([0-9.]\+\).*/\1/p' "$src_dir/CMakeLists.txt" | head -n 1)"
    base_ver="${base_ver:-5.1.13}"
    rev_count="$(git -C "$src_dir" rev-list --count HEAD 2>/dev/null || printf '0')"
    short_sha="$(git -C "$src_dir" rev-parse --short HEAD 2>/dev/null || printf 'local')"
    pkgver="${base_ver}.r${rev_count}.g${short_sha}"

    local depends_arr=("'curl'" "'libime'" "'opencc'")
    if [ "$ARCH_ENABLE_GUI" = "ON" ]; then
        depends_arr+=("'fcitx5-qt'")
        if [ "$ARCH_ENABLE_BROWSER" = "ON" ]; then
            depends_arr+=("'qt6-webengine'")
        fi
    fi

    local makedepends_arr=("'cmake'" "'ninja'" "'extra-cmake-modules'" "'boost'" "'fcitx5-lua'")
    if grep -q "nlohmann_json" "$src_dir/CMakeLists.txt" "$src_dir/modules/cloudpinyin/CMakeLists.txt" 2>/dev/null; then
        makedepends_arr+=("'nlohmann-json'")
    fi

    local cmake_test_flag="OFF"
    if [ "$run_tests" = "1" ]; then
        cmake_test_flag="ON"
    fi

    local build_arch_dir="$STATE_DIR/build-arch"
    mkdir -p "$build_arch_dir" "$CACHE_DIR"
    rm -rf "$build_arch_dir/pkg" "$build_arch_dir/src" "$build_arch_dir"/*.pkg.tar.*

    local arch_name
    arch_name="$(uname -m)"

    local pkgbuild="$build_arch_dir/PKGBUILD"
    cat > "$pkgbuild" <<EOF
# Auto-generated by tools/update-ime.sh for ylang-ylang/fcitx5-chinese-addons
pkgname=fcitx5-chinese-addons
pkgver=${pkgver}
pkgrel=1
pkgdesc="Fcitx5 Chinese addons (ylang-ylang fork: fuzzy English, local meanings, diagnostic logging)"
arch=('${arch_name}')
url="https://github.com/ylang-ylang/fcitx5-chinese-addons"
license=('GPL-2.0-or-later')
conflicts=('fcitx' 'fcitx5-chinese-addons-git')
depends=(${depends_arr[*]})
makedepends=(${makedepends_arr[*]})
optdepends=('fcitx5-lua: Lua and imeapi support from pinyin')
options=('!debug')
source=()

_src_dir=$(printf '%q' "$src_dir")
_cache_dir=$(printf '%q' "$CACHE_DIR")

$(declare -f clean_build_path)

prepare() {
  local PATH
  PATH="\$(clean_build_path)"
  local req_fcitx inst_fcitx cmp_lt cmp_ge opt_h f
  req_fcitx="\$(sed -n 's/^[[:space:]]*set(REQUIRED_FCITX_VERSION[[:space:]]\\+\\([0-9.]\\+\\)).*/\\1/p' "\$_src_dir/CMakeLists.txt" | head -n 1)"
  inst_fcitx="\$(pkg-config --modversion Fcitx5Core 2>/dev/null || sed -n 's/^[[:space:]]*set(PACKAGE_VERSION[[:space:]]\\+"\\([^"]\\+\\)".*/\\1/p' /usr/lib/cmake/Fcitx5Core/Fcitx5CoreConfigVersion.cmake 2>/dev/null | head -n 1)"
  [ -n "\$req_fcitx" ] && [ -n "\$inst_fcitx" ] || return 0

  cmp_lt="\$(awk -v a="\$inst_fcitx" -v b="\$req_fcitx" 'BEGIN{sub(/[-+~].*/,"",a);sub(/[-+~].*/,"",b);na=split(a,va,".");nb=split(b,vb,".");n=(na>nb?na:nb);for(i=1;i<=n;i++){xa=(i<=na?va[i]+0:0);xb=(i<=nb?vb[i]+0:0);if(xa<xb){print 1;exit}if(xa>xb){print 0;exit}}print 0}')"
  cmp_ge="\$(awk -v a="\$inst_fcitx" -v b="5.1.20" 'BEGIN{sub(/[-+~].*/,"",a);sub(/[-+~].*/,"",b);na=split(a,va,".");nb=split(b,vb,".");n=(na>nb?na:nb);for(i=1;i<=n;i++){xa=(i<=na?va[i]+0:0);xb=(i<=nb?vb[i]+0:0);if(xa<xb){print 0;exit}if(xa>xb){print 1;exit}}print 1}')"

  if [ "\$req_fcitx" = "5.1.22" ] && [ "\$cmp_lt" = "1" ] && [ "\$cmp_ge" = "1" ]; then
    echo "[fcitx5-ime] PKGBUILD prepare(): staging Fcitx5Core \$inst_fcitx compat tree (5.1.22 -> \$inst_fcitx + inline RegexConstrain)..."
    rm -rf "\$srcdir/src-compat"
    mkdir -p "\$srcdir/src-compat"
    tar -C "\$_src_dir" --exclude='.git' -cf - . | tar -C "\$srcdir/src-compat" -xf -

    awk -v req="\$req_fcitx" -v inst="\$inst_fcitx" '
      BEGIN { replaced = 0 }
      \$0 == "set(REQUIRED_FCITX_VERSION " req ")" { print "set(REQUIRED_FCITX_VERSION " inst ")"; replaced = 1; next }
      { print }
      END { if (!replaced) exit 1 }
    ' "\$srcdir/src-compat/CMakeLists.txt" > "\$srcdir/src-compat/CMakeLists.txt.tmp"
    mv -f "\$srcdir/src-compat/CMakeLists.txt.tmp" "\$srcdir/src-compat/CMakeLists.txt"

    opt_h="\$(pkg-config --variable=includedir Fcitx5Config 2>/dev/null || printf '/usr/include/Fcitx5/Config')/fcitx-config/option.h"
    if [ ! -f "\$opt_h" ] || ! grep -q 'class.*RegexConstrain' "\$opt_h" 2>/dev/null; then
      cat > "\$srcdir/src-compat/im/fcitx5_regex_constrain_compat.h" <<'COMPAT_HDR'
#ifndef _FCITX5_CHINESE_ADDONS_REGEX_CONSTRAIN_COMPAT_H_
#define _FCITX5_CHINESE_ADDONS_REGEX_CONSTRAIN_COMPAT_H_

#include <fcitx-config/option.h>
#include <fcitx-config/rawconfig.h>
#include <regex>
#include <string>

namespace fcitx {
class RegexConstrain {
public:
    using Type = std::string;
    bool check(const std::string &value) const {
        try {
            std::regex re(value);
        } catch (const std::regex_error &) {
            return false;
        }
        return true;
    }
    void dumpDescription(RawConfig &config) const {
        config.setValueByPath("IsRegex", "True");
    }
};
} // namespace fcitx

#endif
COMPAT_HDR
      while IFS= read -r f; do
        awk '
          BEGIN { inserted = 0 }
          \$0 == "#include <fcitx-config/option.h>" && !inserted {
            print \$0
            print "#include \"../fcitx5_regex_constrain_compat.h\""
            inserted = 1
            next
          }
          { print }
          END { if (!inserted) exit 1 }
        ' "\$f" > "\${f}.tmp"
        mv -f "\${f}.tmp" "\$f"
      done < <(grep -rl 'RegexConstrain' "\$srcdir/src-compat/im" --exclude='fcitx5_regex_constrain_compat.h' || true)
    fi
  fi
}

build() {
  local PATH
  PATH="\$(clean_build_path)"
  local _build_src="\$_src_dir"
  if [ -d "\$srcdir/src-compat" ]; then
    _build_src="\$srcdir/src-compat"
  fi

  for tar in "\$_cache_dir"/py_stroke-*.tar.gz "\$_cache_dir"/py_table-*.tar.gz "\$_src_dir/modules/pinyinhelper"/py_stroke-*.tar.gz "\$_src_dir/modules/pinyinhelper"/py_table-*.tar.gz; do
    if [ -f "\$tar" ] && [ ! -f "\$_build_src/modules/pinyinhelper/\$(basename "\$tar")" ]; then
      cp -f "\$tar" "\$_build_src/modules/pinyinhelper/"
    fi
  done

  local _pkg_config_args=()
  if [ -x /usr/bin/pkg-config ]; then
    _pkg_config_args+=(-DPKG_CONFIG_EXECUTABLE=/usr/bin/pkg-config)
  fi

  cmake -B "\$srcdir/build" -S "\$_build_src" -GNinja \\
    \${_pkg_config_args[@]+"\"\${_pkg_config_args[@]}\""} \\
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \\
    -DCMAKE_INSTALL_PREFIX=/usr \\
    -DCMAKE_INSTALL_LIBDIR=/usr/lib \\
    -DFCITX5_CHINESE_ADDONS_BUILD_COMMIT="${short_sha}" \\
    -DENABLE_GUI=${ARCH_ENABLE_GUI} \\
    -DENABLE_BROWSER=${ARCH_ENABLE_BROWSER} \\
    -DENABLE_TEST=${cmake_test_flag}
  ninja -C "\$srcdir/build"

  mkdir -p "\$_cache_dir"
  for tar in "\$_build_src/modules/pinyinhelper"/py_stroke-*.tar.gz "\$_build_src/modules/pinyinhelper"/py_table-*.tar.gz; do
    if [ -f "\$tar" ]; then
      cp -f "\$tar" "\$_cache_dir/"
    fi
  done
}
EOF

    if [ "$run_tests" = "1" ]; then
        cat >> "$pkgbuild" <<'EOF'

check() {
  ctest --test-dir "$srcdir/build" --output-on-failure
}
EOF
    fi

    cat >> "$pkgbuild" <<'EOF'

package() {
  DESTDIR="$pkgdir" ninja -C "$srcdir/build" install
}
EOF

    local makepkg_args=(-sif --noconfirm)
    if [ "$run_tests" = "1" ]; then
        makepkg_args+=(--check)
    fi

    info "Building & installing Arch package fcitx5-chinese-addons ${pkgver}-1 (GUI=${ARCH_ENABLE_GUI}, Browser=${ARCH_ENABLE_BROWSER}, Tests=${cmake_test_flag})..."
    (
        cd "$build_arch_dir"
        run_tty makepkg "${makepkg_args[@]}"
    )

    # Clean up intermediate build trees to save disk space
    rm -rf "$build_arch_dir/pkg" "$build_arch_dir/src" "$build_arch_dir"/*.pkg.tar.*
    ok "Installed Arch package: $(pacman -Q fcitx5-chinese-addons 2>/dev/null || printf 'fcitx5-chinese-addons %s-1' "$pkgver")"

    local repo_ver=""
    repo_ver="$(pacman -Si fcitx5-chinese-addons 2>/dev/null | awk -F': ' '/^Version/ {print $2; exit}' || true)"
    if [ -n "$repo_ver" ] && command -v vercmp >/dev/null 2>&1 && [ "$(vercmp "$repo_ver" "${pkgver}-1")" -gt 0 ]; then
        info "Note: Arch official extra/fcitx5-chinese-addons ($repo_ver) is newer than ${pkgver}-1; if 'pacman -Syu' replaces it later, re-run 'fcitx5-ime-ctl update'."
    fi
}

# ---------------------------------------------------------------------------
# Build & Install: Debian / Ubuntu / Generic CMake
# ---------------------------------------------------------------------------

detect_cmake_layout() {
    local user_prefix="$1"
    local user_libdir="$2"

    CMAKE_PREFIX="$user_prefix"
    CMAKE_LIBDIR="$user_libdir"

    if [ -n "$user_prefix" ]; then
        CMAKE_LIBDIR="${CMAKE_LIBDIR:-$CMAKE_PREFIX/lib}"
        return 0
    fi

    if [ -z "$CMAKE_PREFIX" ] || [ -z "$CMAKE_LIBDIR" ]; then
        local existing_so=""
        if command -v dpkg >/dev/null 2>&1; then
            existing_so="$(dpkg -L fcitx5-chinese-addons 2>/dev/null | grep -E '/fcitx5/libpinyin\.so$' | head -n 1 || true)"
        fi
        if [ -n "$existing_so" ]; then
            local detected_libdir
            detected_libdir="$(dirname -- "$(dirname -- "$existing_so")")"
            CMAKE_LIBDIR="${CMAKE_LIBDIR:-$detected_libdir}"
            CMAKE_PREFIX="${CMAKE_PREFIX:-/usr}"
        elif command -v pkg-config >/dev/null 2>&1 && pkg-config --exists Fcitx5Core 2>/dev/null; then
            CMAKE_PREFIX="${CMAKE_PREFIX:-$(pkg-config --variable=prefix Fcitx5Core 2>/dev/null || printf '/usr/local')}"
            CMAKE_LIBDIR="${CMAKE_LIBDIR:-$(pkg-config --variable=libdir Fcitx5Core 2>/dev/null || printf '%s/lib' "$CMAKE_PREFIX")}"
        else
            CMAKE_PREFIX="${CMAKE_PREFIX:-/usr/local}"
            CMAKE_LIBDIR="${CMAKE_LIBDIR:-$CMAKE_PREFIX/lib}"
        fi
    fi
}

has_cmake_config() {
    find_cmake_config_file "$1" >/dev/null 2>&1
}

print_apt_deps_hint() {
    if command -v apt-get >/dev/null 2>&1; then
        printf 'Hint (Debian/Ubuntu):\n  sudo apt-get update && sudo apt-get install -y build-essential cmake ninja-build extra-cmake-modules gettext pkg-config libfcitx5core-dev libfcitx5utils-dev libfcitx5config-dev fcitx5-modules-dev libimecore-dev libimepinyin-dev libimetable-dev libopencc-dev libcurl4-openssl-dev libboost-dev\n' >&2
    fi
}

check_cmake_prereqs() {
    local missing=()
    command -v cmake >/dev/null 2>&1 || missing+=("cmake")
    if ! command -v g++ >/dev/null 2>&1 && ! command -v clang++ >/dev/null 2>&1 && ! command -v c++ >/dev/null 2>&1; then
        missing+=("c++ compiler")
    fi
    command -v pkg-config >/dev/null 2>&1 || missing+=("pkg-config")
    command -v msgfmt >/dev/null 2>&1 || missing+=("gettext")
    if command -v pkg-config >/dev/null 2>&1; then
        pkg-config --exists Fcitx5Core 2>/dev/null || missing+=("Fcitx5Core dev headers")
        pkg-config --exists opencc 2>/dev/null || missing+=("opencc dev headers")
        pkg-config --exists libcurl 2>/dev/null || missing+=("libcurl dev headers")
    fi
    if ! has_cmake_config 'LibIMEPinyinConfig.cmake'; then
        missing+=("LibIMEPinyin CMake dev package")
    fi

    if [ "${#missing[@]}" -gt 0 ]; then
        warn "Missing build prerequisites: ${missing[*]}"
        print_apt_deps_hint
        die "Install the missing build dependencies above and re-run."
    fi
}

install_cmake() {
    local src_dir="$1"
    local gui_mode="$2"
    local run_tests="$3"
    local user_prefix="$4"
    local user_libdir="$5"
    local PATH
    PATH="$(clean_build_path)"

    check_cmake_prereqs
    inspect_build_deps "$src_dir"
    detect_cmake_layout "$user_prefix" "$user_libdir"

    local enable_gui="OFF"
    local enable_browser="OFF"
    if [ "$gui_mode" = "on" ]; then
        enable_gui="ON"
        enable_browser="ON"
    elif [ "$gui_mode" = "auto" ]; then
        if has_cmake_config 'Fcitx5Qt6WidgetsAddonsConfig.cmake'; then
            enable_gui="ON"
            if has_cmake_config 'Qt6WebEngineWidgetsConfig.cmake'; then
                enable_browser="ON"
            fi
        fi
    fi

    local cmake_test_flag="OFF"
    [ "$run_tests" = "1" ] && cmake_test_flag="ON"

    local build_dir="$STATE_DIR/build-cmake"
    local staged_src_dir="$STATE_DIR/build-cmake-src"
    local build_src_dir="$src_dir"
    mkdir -p "$build_dir" "$CACHE_DIR"

    if [ "${COMPAT_NEED_SHIM:-0}" = "1" ]; then
        apply_fcitx5_compat_shim "$src_dir" "$staged_src_dir" "$COMPAT_INSTALLED_FCITX" "$COMPAT_REQUIRED_FCITX"
        build_src_dir="$staged_src_dir"
    fi

    local tar
    for tar in "$CACHE_DIR"/py_stroke-*.tar.gz "$CACHE_DIR"/py_table-*.tar.gz "$src_dir/modules/pinyinhelper"/py_stroke-*.tar.gz "$src_dir/modules/pinyinhelper"/py_table-*.tar.gz; do
        if [ -f "$tar" ] && [ ! -f "$build_src_dir/modules/pinyinhelper/$(basename -- "$tar")" ]; then
            cp -f "$tar" "$build_src_dir/modules/pinyinhelper/"
        fi
    done

    local gen_args=()
    if command -v ninja >/dev/null 2>&1; then
        gen_args=(-GNinja)
    fi

    local pkg_config_args=()
    if [ -x /usr/bin/pkg-config ]; then
        pkg_config_args=(-DPKG_CONFIG_EXECUTABLE=/usr/bin/pkg-config)
    fi

    local short_sha
    short_sha="$(git -C "$src_dir" rev-parse --short HEAD 2>/dev/null || printf 'unknown')"

    info "Configuring CMake (prefix=$CMAKE_PREFIX, libdir=$CMAKE_LIBDIR, GUI=$enable_gui, Browser=$enable_browser, Tests=$cmake_test_flag)..."
    if ! cmake -B "$build_dir" -S "$build_src_dir" ${gen_args[@]+"${gen_args[@]}"} ${pkg_config_args[@]+"${pkg_config_args[@]}"} \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_INSTALL_PREFIX="$CMAKE_PREFIX" \
        -DCMAKE_INSTALL_LIBDIR="$CMAKE_LIBDIR" \
        -DFCITX5_CHINESE_ADDONS_BUILD_COMMIT="${short_sha}" \
        -DENABLE_GUI="$enable_gui" \
        -DENABLE_BROWSER="$enable_browser" \
        -DENABLE_TEST="$cmake_test_flag"; then
        rm -rf "$staged_src_dir"
        print_apt_deps_hint
        die "CMake configuration failed."
    fi

    local jobs
    jobs="$(nproc 2>/dev/null || printf '4')"
    info "Building fcitx5-chinese-addons..."
    cmake --build "$build_dir" --parallel "$jobs"

    for tar in "$build_src_dir/modules/pinyinhelper"/py_stroke-*.tar.gz "$build_src_dir/modules/pinyinhelper"/py_table-*.tar.gz; do
        [ -f "$tar" ] && cp -f "$tar" "$CACHE_DIR/"
    done

    if [ "$run_tests" = "1" ]; then
        info "Running test suite..."
        ctest --test-dir "$build_dir" --output-on-failure
    fi

    info "Installing into $CMAKE_PREFIX..."
    if [ -w "$CMAKE_PREFIX" ] || [ "$(id -u)" -eq 0 ]; then
        cmake --install "$build_dir"
    else
        ensure_sudo
        run_tty sudo cmake --install "$build_dir"
    fi

    if [ -f "$build_dir/install_manifest.txt" ]; then
        cp -f "$build_dir/install_manifest.txt" "$STATE_DIR/install_manifest.txt"
    fi

    rm -rf "$build_dir" "$staged_src_dir"
    ok "Installed via CMake into $CMAKE_PREFIX (libdir: $CMAKE_LIBDIR)."
}

# ---------------------------------------------------------------------------
# Subcommands
# ---------------------------------------------------------------------------

cmd_diag() {
    local action="${1:-status}"
    shift || true

    local redact_action=""
    local no_reload="0"

    while [ "$#" -gt 0 ]; do
        case "$1" in
            --redact-on)  redact_action="True" ;;
            --redact-off) redact_action="False" ;;
            --no-reload)  no_reload="1" ;;
            -h|--help)    usage; return 0 ;;
            *)            die "Unknown diag option: $1" ;;
        esac
        shift
    done

    case "$action" in
        on|enable|true|True)
            set_ini_top_key "$PINYIN_CONF" "DiagnosticLogEnabled" "True"
            if [ -n "$redact_action" ]; then
                set_ini_top_key "$PINYIN_CONF" "DiagnosticLogRedactText" "$redact_action"
            fi
            ok "Enabled diagnostic logging in $PINYIN_CONF (DiagnosticLogEnabled=True)."
            if [ "$no_reload" != "1" ]; then
                reload_fcitx5_config
            fi
            info "Log file: $DIAG_LOG"
            ;;
        off|disable|false|False)
            set_ini_top_key "$PINYIN_CONF" "DiagnosticLogEnabled" "False"
            if [ -n "$redact_action" ]; then
                set_ini_top_key "$PINYIN_CONF" "DiagnosticLogRedactText" "$redact_action"
            fi
            ok "Disabled diagnostic logging in $PINYIN_CONF (DiagnosticLogEnabled=False)."
            if [ "$no_reload" != "1" ]; then
                reload_fcitx5_config
            fi
            ;;
        status)
            local enabled redact max_bytes
            enabled="$(get_ini_top_key "$PINYIN_CONF" "DiagnosticLogEnabled" 2>/dev/null || printf 'False (default)')"
            redact="$(get_ini_top_key "$PINYIN_CONF" "DiagnosticLogRedactText" 2>/dev/null || printf 'False (default)')"
            max_bytes="$(get_ini_top_key "$PINYIN_CONF" "DiagnosticLogMaxBytes" 2>/dev/null || printf '10485760 (default)')"
            printf 'Config file : %s\n' "$PINYIN_CONF"
            printf 'Enabled     : %s\n' "$enabled"
            printf 'Redact text : %s\n' "$redact"
            printf 'Max bytes   : %s\n' "$max_bytes"
            printf 'Log file    : %s\n' "$DIAG_LOG"
            ;;
        *)
            die "Usage: fcitx5-ime-ctl diag <on|off|status> [--redact-on|--redact-off] [--no-reload]"
            ;;
    esac
}

cmd_log_path() {
    printf '%s\n' "$DIAG_LOG"
}

cmd_status() {
    local installed_sha installed_branch local_sha local_subj so_path="" diag_support="unknown"
    installed_sha="$(cat "$STATE_DIR/installed-commit" 2>/dev/null || printf 'not recorded')"
    installed_branch="$(cat "$STATE_DIR/installed-branch" 2>/dev/null || printf '%s' "$DEFAULT_BRANCH")"

    printf '%s=== fcitx5-chinese-addons (ylang-ylang fork) ===%s\n' "$C_BOLD" "$C_RESET"
    printf 'Installed commit : %s (branch: %s)\n' "$installed_sha" "$installed_branch"

    if [ -d "$REPO_DIR/.git" ]; then
        local_sha="$(git -C "$REPO_DIR" rev-parse --short HEAD 2>/dev/null || printf 'unknown')"
        local_subj="$(git -C "$REPO_DIR" log -1 --pretty=%s 2>/dev/null || true)"
        printf 'Local clone      : %s (%s: %s)\n' "$REPO_DIR" "$local_sha" "$local_subj"
    else
        printf 'Local clone      : not initialized (%s)\n' "$REPO_DIR"
    fi

    if command -v pacman >/dev/null 2>&1; then
        local pkg_ver
        pkg_ver="$(pacman -Q fcitx5-chinese-addons 2>/dev/null || printf 'not installed via pacman')"
        printf 'Arch package     : %s\n' "$pkg_ver"
    fi

    if so_path="$(find_libpinyin_so 2>/dev/null)"; then
        if grep -a -q "DiagnosticLogEnabled" "$so_path" 2>/dev/null; then
            diag_support="yes"
        else
            diag_support="NO (older/upstream build)"
        fi
        printf 'Installed plugin : %s (diag support: %s)\n' "$so_path" "$diag_support"
    else
        printf 'Installed plugin : libpinyin.so not found\n'
    fi

    local pids
    pids="$(fcitx5_pids | tr '\n' ' ' | sed 's/ $//')"
    if [ -n "$pids" ]; then
        adopt_fcitx5_session_env --quiet
        local resp="no"
        fcitx5_is_responsive && resp="yes"
        printf 'fcitx5 process   : running (PID: %s, DBus responsive: %s)\n' "$pids" "$resp"
        if check_stale_loaded_libpinyin; then
            warn "Running fcitx5 still has an old (deleted) libpinyin.so mapped! Run: fcitx5-ime-ctl restart"
        fi
    else
        printf 'fcitx5 process   : not running\n'
    fi

    local enabled redact
    enabled="$(get_ini_top_key "$PINYIN_CONF" "DiagnosticLogEnabled" 2>/dev/null || printf 'False (default)')"
    redact="$(get_ini_top_key "$PINYIN_CONF" "DiagnosticLogRedactText" 2>/dev/null || printf 'False (default)')"
    printf 'Diagnostic config: Enabled=%s, RedactText=%s (%s)\n' "$enabled" "$redact" "$PINYIN_CONF"

    if [ -f "$DIAG_LOG" ]; then
        local sz lines perm
        sz="$(wc -c < "$DIAG_LOG" | tr -d ' ')"
        lines="$(wc -l < "$DIAG_LOG" | tr -d ' ')"
        perm="$(stat -c '%a' "$DIAG_LOG" 2>/dev/null || printf '?')"
        printf 'Diagnostic log   : %s (%s, %s lines, mode %s)\n' "$DIAG_LOG" "$(human_size "$sz")" "$lines" "$perm"
        if [ -f "${DIAG_LOG}.1" ]; then
            local sz1 lines1
            sz1="$(wc -c < "${DIAG_LOG}.1" | tr -d ' ')"
            lines1="$(wc -l < "${DIAG_LOG}.1" | tr -d ' ')"
            printf 'Rotated log      : %s.1 (%s, %s lines)\n' "$DIAG_LOG" "$(human_size "$sz1")" "$lines1"
        fi
    else
        printf 'Diagnostic log   : %s (not created yet)\n' "$DIAG_LOG"
    fi

    if [ -x "$CTL_LINK" ]; then
        printf 'CLI helper       : %s\n' "$CTL_LINK"
    fi
}

cmd_update() {
    local orig_args=("$@")
    local repo_url="$DEFAULT_REPO_URL"
    local branch="$DEFAULT_BRANCH"
    local repo_dir="$REPO_DIR"
    local custom_repo_dir="0"
    local no_fetch="0"
    local method="auto"
    local prefix=""
    local libdir=""
    local gui_mode="auto"
    local run_tests="0"
    local no_restart="0"
    local force_rebuild="0"
    local diag_action=""
    local redact_action=""

    while [ "$#" -gt 0 ]; do
        case "$1" in
            --diag-on)    diag_action="on" ;;
            --diag-off)   diag_action="off" ;;
            --redact-on)  redact_action="True" ;;
            --redact-off) redact_action="False" ;;
            --branch)     [ "$#" -ge 2 ] || die "--branch requires a value"; branch="$2"; shift ;;
            --repo-url)   [ "$#" -ge 2 ] || die "--repo-url requires a value"; repo_url="$2"; shift ;;
            --repo-dir)   [ "$#" -ge 2 ] || die "--repo-dir requires a value"; repo_dir="$2"; custom_repo_dir="1"; shift ;;
            --no-fetch)   no_fetch="1" ;;
            --method)     [ "$#" -ge 2 ] || die "--method requires auto|arch|cmake"; method="$2"; shift ;;
            --prefix)     [ "$#" -ge 2 ] || die "--prefix requires a value"; prefix="$2"; shift ;;
            --libdir)     [ "$#" -ge 2 ] || die "--libdir requires a value"; libdir="$2"; shift ;;
            --gui)        gui_mode="on" ;;
            --no-gui)     gui_mode="off" ;;
            --run-tests)  run_tests="1" ;;
            --no-restart) no_restart="1" ;;
            --force)      force_rebuild="1" ;;
            -y|--yes)     ;; # accepted for convenience; install path is already non-interactive
            -h|--help)    usage; return 0 ;;
            *)            die "Unknown update option: $1 (try --help)" ;;
        esac
        shift
    done

    local is_managed="1"
    [ "$custom_repo_dir" = "1" ] && is_managed="0"

    sync_source_repo "$repo_url" "$branch" "$repo_dir" "$no_fetch" "$is_managed"
    install_helper_cli "$repo_dir"

    if [ "${FCITX5_IME_REEXEC:-0}" != "1" ] \
        && [ -f "$SCRIPT_SOURCE" ] \
        && [ -x "$CTL_TARGET" ] \
        && ! cmp -s "$SCRIPT_SOURCE" "$CTL_TARGET" 2>/dev/null; then
        info "Updated helper script ($SYNC_NEW_SHA); re-running with the new version..."
        FCITX5_IME_REEXEC=1 exec "$CTL_TARGET" update --no-fetch ${orig_args[@]+"${orig_args[@]}"}
    fi

    local installed_sha="" so_path="" need_build="1"
    installed_sha="$(cat "$STATE_DIR/installed-commit" 2>/dev/null || true)"
    so_path="$(find_libpinyin_so 2>/dev/null || true)"

    if [ "$force_rebuild" != "1" ] && [ -n "$installed_sha" ] && [ "$installed_sha" = "$SYNC_NEW_SHA" ] && [ -n "$so_path" ]; then
        ok "Already installed at latest commit ($SYNC_NEW_SHA). Skipping rebuild (pass --force to rebuild)."
        need_build="0"
    fi

    if [ "$need_build" = "1" ]; then
        if [ "$method" = "auto" ]; then
            if command -v pacman >/dev/null 2>&1 && command -v makepkg >/dev/null 2>&1 && [ "$(id -u)" -ne 0 ]; then
                method="arch"
            else
                method="cmake"
            fi
        fi

        case "$method" in
            arch)  install_arch "$repo_dir" "$gui_mode" "$run_tests" ;;
            cmake) install_cmake "$repo_dir" "$gui_mode" "$run_tests" "$prefix" "$libdir" ;;
            *)     die "Invalid --method '$method' (expected auto, arch, or cmake)." ;;
        esac

        mkdir -p "$STATE_DIR"
        printf '%s\n' "$SYNC_NEW_SHA" > "$STATE_DIR/installed-commit"
        printf '%s\n' "$branch" > "$STATE_DIR/installed-branch"
        printf '%s\n' "$method" > "$STATE_DIR/installed-method"

        so_path="$(find_libpinyin_so 2>/dev/null || true)"
        if [ -n "$so_path" ] && grep -a -q "DiagnosticLogEnabled" "$so_path" 2>/dev/null; then
            ok "Verified DiagnosticLogEnabled in $so_path."
        elif [ -n "$so_path" ]; then
            warn "Installed $so_path does not appear to contain DiagnosticLogEnabled."
        else
            warn "Could not locate installed libpinyin.so for post-install verification."
        fi

        # CRITICAL ORDER: restart fcitx5 BEFORE editing pinyin.conf so the old
        # PinyinEngine::save() on shutdown cannot overwrite DiagnosticLogEnabled!
        if [ "$no_restart" != "1" ]; then
            restart_fcitx5
        else
            info "Skipping fcitx5 restart (--no-restart)."
        fi
    fi

    if [ -n "$diag_action" ]; then
        local diag_args=("$diag_action")
        if [ "$redact_action" = "True" ]; then
            diag_args+=(--redact-on)
        elif [ "$redact_action" = "False" ]; then
            diag_args+=(--redact-off)
        fi
        if [ "$no_restart" = "1" ]; then
            diag_args+=(--no-reload)
        fi
        cmd_diag "${diag_args[@]}"
    elif [ -n "$redact_action" ]; then
        set_ini_top_key "$PINYIN_CONF" "DiagnosticLogRedactText" "$redact_action"
        ok "Updated DiagnosticLogRedactText=$redact_action in $PINYIN_CONF."
        [ "$no_restart" != "1" ] && reload_fcitx5_config
    fi

    warn_if_bin_dir_not_in_path
    printf '\n'
    cmd_status
    printf '\n'
    printf '%sQuick commands:%s\n' "$C_BOLD" "$C_RESET"
    printf '  fcitx5-ime-ctl status             # Check version, running state & log size\n'
    printf '  fcitx5-ime-ctl diag on|off        # Toggle diagnostic logging immediately\n'
    printf '  fcitx5-ime-ctl log-path           # Print local diagnostic.jsonl path\n'
    printf '  fcitx5-ime-ctl update             # Pull latest fork commit, rebuild & restart\n'
}

main() {
    local subcmd=""

    if [ "$#" -eq 0 ]; then
        if [ "$SCRIPT_NAME" = "fcitx5-ime-ctl" ]; then
            cmd_status
            printf '\nRun "fcitx5-ime-ctl help" for all commands.\n'
            return 0
        else
            subcmd="update"
        fi
    else
        case "$1" in
            update|diag|log-path|restart|status|help)
                subcmd="$1"
                shift
                ;;
            -h|--help)
                usage
                return 0
                ;;
            -*)
                # Allow `update-ime.sh --diag-on` or `bash <(curl ...) --diag-on`
                subcmd="update"
                ;;
            *)
                die "Unknown command: $1 (try 'help')"
                ;;
        esac
    fi

    case "$subcmd" in
        update)   cmd_update "$@" ;;
        diag)     cmd_diag "$@" ;;
        log-path) cmd_log_path "$@" ;;
        restart)  restart_fcitx5 ;;
        status)   cmd_status ;;
        help)     usage ;;
    esac
}

main "$@"
