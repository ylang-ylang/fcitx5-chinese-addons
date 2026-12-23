# Local Pinyin Accuracy Diagnostic Logging

This fork includes an opt-in local diagnostic logger for measuring real-world Pinyin / Shuangpin candidate accuracy, paging friction, and post-commit corrections without changing IME behavior.

## Enable Logging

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
  - When `DiagnosticLogRedactText=True`, raw text, pinyin, candidate strings, and preedit edits are hashed locally before writing.

## Event Schema (JSONL, one JSON object per line)

| `ev` | Emitted when | Key fields |
| --- | --- | --- |
| `config` | Startup / `reloadConfig` / toggled on | `shuangpin`, `page_size`, `partial_final`, `correction`, `fuzzy_flags`, `fuzzy_en`, `fuzzy_en_promote`, `fuzzy_en_min_len`, `adaptive_en`, `adaptive_en_threshold`, `cloud_en`, `cloud_idx`, `nbest`, `extra_dicts`, `user_dict_bytes`, `user_history_bytes`, `en_pref_bytes`, `redact` |
| `commit` | Any final commit (candidate, cloud, raw enter, stroke, English phrase/expansion, zh->en, predict, deactivate) | `id`, `app`, `shuangpin`, `trigger`, `raw`, `seg`, `text`, `len`, `rank`, `page`, `page_idx`, `page_size`, `type`, `force_first`, `is_custom`, `segments`, `segs` (multi-segment), `page_turns`, `cursor_moves`, `preedit_bs`, `preedit_unselect`, `preedit_edits`, `learned`, `top_k` (`t`, `ty`, `sc`, `ff`), `retype_of` |
| `post_bs` | BackSpace / Ctrl+BackSpace within 10s after commit closes (`retype`, `other_key`, `reset`, `deactivate`, `timeout`) | `commit_id`, `recent_commits`, `bs_count`, `ctrl_bs_count`, `first_bs_ms`, `span_ms`, `closed_by`, `app` |
| `abort` | Non-empty composition cancelled via Escape / Clear | `app`, `shuangpin`, `raw`, `seg`, `page_turns`, `preedit_bs`, `preedit_unselect`, `preedit_edits`, `segs`, `top_k` |
| `forget` | `forgetCandidate` invoked | `raw`, `text`, `rank`, `app` |

## Run Offline Analysis

Use the pure-Python (stdlib-only) analyzer:

```bash
./tools/analyze-diagnostic-log.py
```

Common options:

```bash
# Analyze a specific log file (also reads <path>.1 automatically unless --no-rotated is passed)
./tools/analyze-diagnostic-log.py --log ~/.local/share/fcitx5/pinyin/diagnostic.jsonl --top 25

# Emit structured JSON instead of Markdown
./tools/analyze-diagnostic-log.py --json
```

The report summarizes active config & dictionaries, headline KPIs (Top-1, Page-1, digit-select, paged, multi-segment, preedit-BS, post-commit correction, abort, per-app breakdown), high-frequency friction words with top rank-0 spoilers, post-commit backspace attribution (Confirmed IME Error vs. User Pinyin Typo vs. excluded Semantic Rewrite), preedit correction hotspots, concrete failure cases, and data-backed tuning hints.
