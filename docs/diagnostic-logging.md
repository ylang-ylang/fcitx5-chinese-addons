# Local Pinyin Accuracy Diagnostic Logging

This fork includes an opt-in local diagnostic logger for measuring real-world Pinyin / Shuangpin candidate accuracy, paging friction, and post-commit corrections without changing IME behavior.

## One-Click Update & Enable

Run one command from anywhere to fetch the latest `feature/english-fuzzy-translation` commit, build and install (`makepkg`/`pacman` on Arch Linux; CMake+Ninja on Debian/Ubuntu and other distros), restart `fcitx5`, enable diagnostic logging, and install the `fcitx5-ime-ctl` helper CLI:

```bash
bash <(curl -fsSL https://raw.githubusercontent.com/ylang-ylang/fcitx5-chinese-addons/feature/english-fuzzy-translation/tools/update-ime.sh) --diag-on
```

After the first run, use `~/.local/bin/fcitx5-ime-ctl`:

```bash
fcitx5-ime-ctl status             # Installed commit, libpinyin.so, fcitx5 state, config & log size
fcitx5-ime-ctl analyze            # Run offline accuracy & friction report on local log
fcitx5-ime-ctl diag on            # Enable logging and reload running fcitx5 immediately
fcitx5-ime-ctl diag off           # Disable logging and reload running fcitx5 immediately
fcitx5-ime-ctl update             # Pull latest fork commit, rebuild, install & restart fcitx5
fcitx5-ime-ctl restart            # Restart fcitx5 (systemd user service or fcitx5 -r -d)
```

Optional flags: `--redact-on` / `--redact-off` (hash typed text and candidates locally), `--run-tests`, `--no-gui`, `--method arch|cmake`.

## Manual Configuration

Logging is **disabled by default** (`DiagnosticLogEnabled=False`) and performs zero disk I/O when off.

### Option A: `fcitx5-configtool`

Open **Addons -> Pinyin** (or **Shuangpin**), then configure:

- **Enable local accuracy diagnostic logging** (`DiagnosticLogEnabled`): check to enable.
- **Maximum diagnostic log size (bytes)** (`DiagnosticLogMaxBytes`): default `10485760` (10 MiB, range `65536..104857600`).
- **Redact typed text and candidates in diagnostic log** (`DiagnosticLogRedactText`): optional; replaces typed strings, pinyin, and candidate text with stable 64-bit hashes + UTF-8 length (`#<16-hex>:<len>`) while keeping numeric friction metrics.

### Option B: `pinyin.conf`

Edit `~/.config/fcitx5/conf/pinyin.conf`:

```ini
DiagnosticLogEnabled=True
DiagnosticLogMaxBytes=10485760
DiagnosticLogRedactText=False
```

Reload configuration (e.g. `fcitx5-remote -r`).

## Log File, Rotation, and Privacy

- **Location**: `$XDG_DATA_HOME/fcitx5/pinyin/diagnostic.jsonl` (typically `~/.local/share/fcitx5/pinyin/diagnostic.jsonl`).
- **Permissions**: Created and enforced with mode `0600` (owner read/write only).
- **Rotation**: When `diagnostic.jsonl` reaches `DiagnosticLogMaxBytes`, it is rotated to `diagnostic.jsonl.1` (at most one backup file, so total disk usage is bounded to ~2x `DiagnosticLogMaxBytes`).
- **Privacy Guards**:
  - Inputs with `CapabilityFlag::PasswordOrSensitive` are never logged, and any active post-commit tracking window on that input context is cleared immediately.
  - `surroundingText` is never read or logged.
  - All logs stay strictly local; nothing is uploaded.
  - When `DiagnosticLogRedactText=True`, raw text, pinyin, candidate strings, and preedit edits are hashed locally before writing; printable text keys in `keys` are replaced with `"<ch>"` while navigation, editing, digit, paging, and control keys are preserved.

## Event Schema (JSONL, one JSON object per line)

| `ev` | Emitted when | Key fields |
| --- | --- | --- |
| `config` | Startup / `reloadConfig` / toggled on | `shuangpin`, `page_size`, `partial_final`, `correction`, `fuzzy_flags`, `fuzzy_en`, `fuzzy_en_promote`, `fuzzy_en_min_len`, `adaptive_en`, `adaptive_en_threshold`, `cloud_en`, `cloud_idx`, `nbest`, `extra_dicts`, `user_dict_bytes`, `user_history_bytes`, `en_pref_bytes`, `redact` |
| `commit` | Any final commit (candidate, cloud, raw enter, stroke, English phrase/expansion, zh->en, predict, deactivate) | `id`, `app`, `shuangpin`, `trigger`, `raw`, `seg`, `text`, `len`, `rank`, `page`, `page_idx`, `page_size`, `type`, `force_first`, `is_custom`, `segments`, `segs` (multi-segment), `page_turns`, `cursor_moves`, `preedit_bs`, `preedit_unselect`, `preedit_edits` (cap 32), `learned`, `top_k` (`t`, `ty`, `sc`, `ff`), `keys` (`dt`, `k`, optional `py`/`cur`/`pg`/`act`; cap 256, `keys_truncated`), `snapshots` (`dt`, `reason`: `before_bs`/`before_unselect`/`after_page`, `py`, `pg`, `top_k`; cap 16), `retype_of` |
| `post_bs` | Post-commit editing window (10s after commit) with at least one BackSpace/Delete closes (`retype`, `other_key`, `reset`, `deactivate`, `timeout`); arrow/Home/End keys stay inside the window without emitting noise if no deletion happens | `commit_id`, `recent_commits`, `bs_count`, `ctrl_bs_count`, `del_count`, `arrow_moves`, `first_bs_ms`, `span_ms`, `closed_by`, `app`, `post_keys` (`dt`, `k`; cap 64) |
| `abort` | Non-empty composition cancelled via Escape / Clear | `app`, `shuangpin`, `raw`, `seg`, `page_turns`, `preedit_bs`, `preedit_unselect`, `preedit_edits`, `segs`, `top_k`, `keys`, `snapshots` |
| `forget` | `forgetCandidate` invoked | `raw`, `text`, `rank`, `app` |

## Run Offline Analysis

Use `fcitx5-ime-ctl analyze` (or run `./tools/analyze-diagnostic-log.py` directly; pure Python 3 stdlib):

```bash
fcitx5-ime-ctl analyze
```

Common options:

```bash
# Analyze a specific log file (also reads <path>.1 automatically unless --no-rotated is passed)
fcitx5-ime-ctl analyze --log ~/.local/share/fcitx5/pinyin/diagnostic.jsonl --top 25 --replay 15

# Emit structured JSON instead of Markdown
fcitx5-ime-ctl analyze --json
```

The report summarizes active config & dictionaries, headline KPIs (Top-1, Page-1, digit-select, paged, multi-segment, preedit-BS, post-commit correction, abort, per-app breakdown), high-frequency friction words with top rank-0 spoilers, post-commit backspace attribution (Confirmed IME Error vs. Send-and-Retype no-BS correction vs. User Pinyin Typo vs. excluded Semantic Rewrite), preedit correction hotspots, concrete failure cases, keystroke-to-output error replays (`--replay`), and data-backed tuning hints.
