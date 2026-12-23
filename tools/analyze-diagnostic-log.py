#!/usr/bin/env python3
"""Offline analyzer for fcitx5-chinese-addons local accuracy diagnostic logs.

Pure Python 3 standard library; zero external dependencies.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import sys
from typing import Any


def default_log_path() -> Path:
    xdg = os.environ.get("XDG_DATA_HOME")
    base = Path(xdg) if xdg else Path.home() / ".local" / "share"
    return base / "fcitx5" / "pinyin" / "diagnostic.jsonl"


def osa_distance(a: str, b: str) -> int:
    """Optimal String Alignment (restricted Damerau-Levenshtein) distance."""
    if a == b:
        return 0
    la, lb = len(a), len(b)
    if la == 0:
        return lb
    if lb == 0:
        return la
    prev_prev = [0] * (lb + 1)
    prev = list(range(lb + 1))
    curr = [0] * (lb + 1)
    for i in range(1, la + 1):
        curr[0] = i
        ai = a[i - 1]
        for j in range(1, lb + 1):
            cost = 0 if ai == b[j - 1] else 1
            best = min(prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost)
            if i > 1 and j > 1 and ai == b[j - 2] and a[i - 2] == b[j - 1]:
                best = min(best, prev_prev[j - 2] + 1)
            curr[j] = best
        prev_prev, prev, curr = prev, curr, prev_prev
    return prev[lb]


def is_redacted_token(value: str) -> bool:
    if not value.startswith("#") or ":" not in value:
        return False
    hex_part, _, len_part = value[1:].partition(":")
    if len(hex_part) != 16 or not len_part.isdigit():
        return False
    return all(ch in "0123456789abcdef" for ch in hex_part)


def extract_typo_pair(before: str, after: str) -> str | None:
    """Extract a concise 1-2 char substitution/transposition/extra-char pattern."""
    if not before or not after or before == after:
        return None
    if is_redacted_token(before) or is_redacted_token(after):
        return None
    dist = osa_distance(before, after)
    if dist < 1 or dist > 2:
        return None
    # Trim common prefix and suffix.
    start = 0
    while start < len(before) and start < len(after) and before[start] == after[start]:
        start += 1
    end_b = len(before)
    end_a = len(after)
    while end_b > start and end_a > start and before[end_b - 1] == after[end_a - 1]:
        end_b -= 1
        end_a -= 1
    sub_b = before[start:end_b]
    sub_a = after[start:end_a]
    if not sub_b and not sub_a:
        return None
    if len(sub_b) <= 3 and len(sub_a) <= 3:
        if not sub_a:
            return f"extra '{sub_b}'"
        if not sub_b:
            return f"missing '{sub_a}'"
        return f"'{sub_b}' -> '{sub_a}'"
    return None


def load_events(log_path: Path, include_rotated: bool) -> tuple[list[dict[str, Any]], list[str], int]:
    files: list[Path] = []
    if include_rotated:
        rotated = Path(f"{log_path}.1")
        if rotated.is_file():
            files.append(rotated)
    if log_path.is_file():
        files.append(log_path)

    events: list[dict[str, Any]] = []
    malformed = 0
    read_files: list[str] = []
    for path in files:
        read_files.append(str(path))
        with path.open("r", encoding="utf-8", errors="replace") as fh:
            for line in fh:
                line = line.strip()
                if not line:
                    continue
                try:
                    obj = json.loads(line)
                except json.JSONDecodeError:
                    malformed += 1
                    continue
                if isinstance(obj, dict) and "ev" in obj:
                    events.append(obj)
                else:
                    malformed += 1
    return events, read_files, malformed


def covers_recent_commits(
    bs_count: int, ctrl_bs_count: int, recent_commits: list[dict[str, Any]]
) -> tuple[bool, int]:
    total_len = sum(int(rc.get("len", 0)) for rc in recent_commits)
    if ctrl_bs_count > 0:
        return True, total_len
    if bs_count <= 0 or not recent_commits:
        return False, total_len
    suffix_sum = 0
    for rc in reversed(recent_commits):
        suffix_sum += int(rc.get("len", 0))
        if abs(bs_count - suffix_sum) <= 1:
            return True, total_len
    return False, total_len


def pct(num: int, denom: int) -> float:
    return (100.0 * num / denom) if denom > 0 else 0.0


def fmt_pct(num: int, denom: int) -> str:
    return f"{pct(num, denom):.1f}% ({num}/{denom})"


def analyze(events: list[dict[str, Any]], top_n: int) -> dict[str, Any]:
    latest_config: dict[str, Any] | None = None
    commits: list[dict[str, Any]] = []
    commits_by_id: dict[int, dict[str, Any]] = {}
    retype_by_target: dict[int, dict[str, Any]] = {}
    post_bs_events: list[dict[str, Any]] = []
    abort_events: list[dict[str, Any]] = []
    forget_events: list[dict[str, Any]] = []

    for ev in events:
        kind = ev.get("ev")
        if kind == "config":
            latest_config = ev
        elif kind == "commit":
            commits.append(ev)
            cid = ev.get("id")
            if isinstance(cid, int):
                commits_by_id[cid] = ev
            retype_of = ev.get("retype_of")
            if isinstance(retype_of, int) and retype_of not in retype_by_target:
                retype_by_target[retype_of] = ev
        elif kind == "post_bs":
            post_bs_events.append(ev)
        elif kind == "abort":
            abort_events.append(ev)
        elif kind == "forget":
            forget_events.append(ev)

    total_commits = len(commits)
    cand_commits = [c for c in commits if isinstance(c.get("rank"), int) and c["rank"] >= 0]
    total_cand_commits = len(cand_commits)

    top1_hits = sum(
        1 for c in cand_commits if c.get("rank") == 0 and int(c.get("segments", 1)) == 1
    )
    page1_hits = sum(1 for c in cand_commits if c.get("page") == 0)
    digit_selects = sum(
        1 for c in cand_commits if int(c.get("rank", -1)) >= 1 and c.get("page") == 0
    )
    paged_commits = sum(1 for c in cand_commits if int(c.get("page", -1)) >= 1)
    multi_seg_commits = sum(1 for c in commits if int(c.get("segments", 1)) > 1)
    preedit_bs_commits = sum(
        1
        for c in commits
        if int(c.get("preedit_bs", 0)) > 0 or int(c.get("preedit_unselect", 0)) > 0
    )

    type_counts: Counter[str] = Counter(str(c.get("type", "other")) for c in commits)
    trigger_counts: Counter[str] = Counter(str(c.get("trigger", "other")) for c in commits)

    # Per-app breakdown
    app_stats: dict[str, dict[str, int]] = defaultdict(
        lambda: {
            "commits": 0,
            "cand_commits": 0,
            "top1": 0,
            "paged": 0,
            "preedit_bs": 0,
            "post_bs": 0,
            "aborts": 0,
        }
    )
    for c in commits:
        app = str(c.get("app") or "(unknown)")
        st = app_stats[app]
        st["commits"] += 1
        if isinstance(c.get("rank"), int) and c["rank"] >= 0:
            st["cand_commits"] += 1
            if c["rank"] == 0 and int(c.get("segments", 1)) == 1:
                st["top1"] += 1
            if int(c.get("page", -1)) >= 1:
                st["paged"] += 1
        if int(c.get("preedit_bs", 0)) > 0 or int(c.get("preedit_unselect", 0)) > 0:
            st["preedit_bs"] += 1
    for p in post_bs_events:
        app = str(p.get("app") or "(unknown)")
        app_stats[app]["post_bs"] += 1
    for a in abort_events:
        app = str(a.get("app") or "(unknown)")
        app_stats[app]["aborts"] += 1

    # High-frequency words suffering non-top-1 / paging
    word_agg: dict[str, dict[str, Any]] = {}
    for c in cand_commits:
        text = str(c.get("text", ""))
        if not text:
            continue
        rank = int(c.get("rank", 0))
        page = int(c.get("page", 0))
        segs = int(c.get("segments", 1))
        entry = word_agg.get(text)
        if entry is None:
            entry = {
                "text": text,
                "raws": Counter(),
                "total": 0,
                "friction": 0,
                "paged": 0,
                "rank_sum": 0,
                "max_rank": 0,
                "spoilers": Counter(),
            }
            word_agg[text] = entry
        entry["total"] += 1
        entry["raws"][str(c.get("raw", ""))] += 1
        entry["rank_sum"] += rank
        entry["max_rank"] = max(entry["max_rank"], rank)
        if rank > 0 or page >= 1 or segs > 1:
            entry["friction"] += 1
            if page >= 1:
                entry["paged"] += 1
            top_k = c.get("top_k") or []
            if top_k and isinstance(top_k[0], dict):
                spoiler_t = str(top_k[0].get("t", ""))
                spoiler_ty = str(top_k[0].get("ty", ""))
                if spoiler_t and spoiler_t != text:
                    entry["spoilers"][f"{spoiler_t} ({spoiler_ty})"] += 1

    friction_words = []
    for entry in word_agg.values():
        if entry["friction"] == 0:
            continue
        top_raw = entry["raws"].most_common(1)[0][0] if entry["raws"] else ""
        top_spoiler = entry["spoilers"].most_common(1)[0][0] if entry["spoilers"] else "-"
        friction_words.append(
            {
                "text": entry["text"],
                "raw": top_raw,
                "total": entry["total"],
                "friction": entry["friction"],
                "paged": entry["paged"],
                "avg_rank": round(entry["rank_sum"] / entry["total"], 2),
                "max_rank": entry["max_rank"],
                "top_spoiler": top_spoiler,
            }
        )
    friction_words.sort(
        key=lambda x: (x["friction"], x["paged"], x["max_rank"], x["total"]),
        reverse=True,
    )

    # Post-commit backspace & retype attribution
    ime_error_subtypes: Counter[str] = Counter()
    ime_errors: list[dict[str, Any]] = []
    typo_events: list[dict[str, Any]] = []
    typo_pairs: Counter[str] = Counter()
    semantic_rewrites: list[dict[str, Any]] = []
    other_post_bs: list[dict[str, Any]] = []

    for pb in post_bs_events:
        cid = pb.get("commit_id")
        recent = pb.get("recent_commits") or []
        bs_count = int(pb.get("bs_count", 0))
        ctrl_bs_count = int(pb.get("ctrl_bs_count", 0))
        first_bs_ms = int(pb.get("first_bs_ms", 0))
        closed_by = str(pb.get("closed_by", ""))

        old_commit = commits_by_id.get(cid) if isinstance(cid, int) else None
        old_raw = (
            str(old_commit.get("raw", ""))
            if old_commit
            else (str(recent[-1].get("raw", "")) if recent else "")
        )
        old_text = (
            str(old_commit.get("text", ""))
            if old_commit
            else (str(recent[-1].get("text", "")) if recent else "")
        )
        old_type = str(old_commit.get("type", "")) if old_commit else ""
        old_top_k = (old_commit.get("top_k") or []) if old_commit else []

        retype_commit = (
            retype_by_target.get(cid)
            if closed_by == "retype" and isinstance(cid, int)
            else None
        )
        new_raw = str(retype_commit.get("raw", "")) if retype_commit else ""
        new_text = str(retype_commit.get("text", "")) if retype_commit else ""
        new_type = str(retype_commit.get("type", "")) if retype_commit else ""

        covers, total_recent_len = covers_recent_commits(bs_count, ctrl_bs_count, recent)
        large_bs = ctrl_bs_count == 0 and total_recent_len > 0 and bs_count > total_recent_len + 1

        if old_raw and new_raw and not (is_redacted_token(old_raw) or is_redacted_token(new_raw)):
            raw_dist: int | None = osa_distance(old_raw, new_raw)
            norm_dist = raw_dist / max(len(old_raw), len(new_raw), 1)
        elif old_raw and new_raw and old_raw == new_raw:
            raw_dist = 0
            norm_dist = 0.0
        else:
            raw_dist = None
            norm_dist = 0.0

        # Check semantic rewrite exclusion first
        if large_bs or first_bs_ms > 5000 or (raw_dist is not None and norm_dist > 0.5):
            semantic_rewrites.append(
                {
                    "commit_id": cid,
                    "old_raw": old_raw,
                    "old_text": old_text,
                    "new_raw": new_raw,
                    "new_text": new_text,
                    "bs_count": bs_count,
                    "ctrl_bs_count": ctrl_bs_count,
                    "first_bs_ms": first_bs_ms,
                    "closed_by": closed_by,
                }
            )
            continue

        new_in_old_topk = bool(
            new_text
            and any(isinstance(c, dict) and c.get("t") == new_text for c in old_top_k)
        )
        apostrophe_only_diff = (
            raw_dist == 1
            and old_raw.replace("'", "") == new_raw.replace("'", "")
        )

        # Confirmed IME Error vs User Pinyin Typo
        is_confirmed_ime = (
            first_bs_ms <= 3000
            and covers
            and retype_commit is not None
            and bool(new_text)
            and new_text != old_text
            and raw_dist is not None
            and raw_dist <= 1
            and (
                raw_dist == 0
                or apostrophe_only_diff
                or new_in_old_topk
                or old_type == "spell"
            )
        )

        if is_confirmed_ime:
            if old_type == "spell" and new_type != "spell":
                subtype = "False English Promotion"
            elif old_type == "cloud" or new_type == "cloud":
                subtype = "CloudPinyin"
            elif new_in_old_topk:
                subtype = "LM/History Mis-ranking"
            else:
                subtype = "OOV/Segmentation"
            ime_error_subtypes[subtype] += 1
            ime_errors.append(
                {
                    "commit_id": cid,
                    "subtype": subtype,
                    "old_raw": old_raw,
                    "old_text": old_text,
                    "old_type": old_type,
                    "new_raw": new_raw,
                    "new_text": new_text,
                    "new_type": new_type,
                    "bs_count": bs_count,
                    "ctrl_bs_count": ctrl_bs_count,
                    "first_bs_ms": first_bs_ms,
                    "app": pb.get("app", ""),
                }
            )
            continue

        if (
            retype_commit is not None
            and raw_dist is not None
            and 1 <= raw_dist <= 2
            and old_raw != new_raw
        ):
            pair = extract_typo_pair(old_raw, new_raw)
            if pair:
                typo_pairs[pair] += 1
            typo_events.append(
                {
                    "source": "post_bs_retype",
                    "old_raw": old_raw,
                    "new_raw": new_raw,
                    "old_text": old_text,
                    "new_text": new_text,
                    "dist": raw_dist,
                    "pair": pair or "",
                }
            )
            continue

        other_post_bs.append(
            {
                "commit_id": cid,
                "old_raw": old_raw,
                "old_text": old_text,
                "new_raw": new_raw,
                "new_text": new_text,
                "bs_count": bs_count,
                "ctrl_bs_count": ctrl_bs_count,
                "first_bs_ms": first_bs_ms,
                "closed_by": closed_by,
            }
        )

    # Also harvest in-preedit 1-2 char typo deltas from preedit_edits -> final raw
    preedit_hotspots: list[dict[str, Any]] = []
    for c in commits:
        bs = int(c.get("preedit_bs", 0))
        unsel = int(c.get("preedit_unselect", 0))
        edits = c.get("preedit_edits") or []
        final_raw = str(c.get("raw", ""))
        if edits and final_raw:
            first_before = str(edits[0].get("before", ""))
            pair = extract_typo_pair(first_before, final_raw)
            if pair:
                typo_pairs[pair] += 1
                typo_events.append(
                    {
                        "source": "preedit_edit",
                        "old_raw": first_before,
                        "new_raw": final_raw,
                        "old_text": "",
                        "new_text": str(c.get("text", "")),
                        "dist": osa_distance(first_before, final_raw),
                        "pair": pair,
                    }
                )
        if bs > 0 or unsel > 0:
            preedit_hotspots.append(
                {
                    "id": c.get("id"),
                    "app": c.get("app", ""),
                    "raw": final_raw,
                    "seg": c.get("seg", ""),
                    "text": c.get("text", ""),
                    "segments": int(c.get("segments", 1)),
                    "preedit_bs": bs,
                    "preedit_unselect": unsel,
                    "edits": [
                        f"{e.get('before', '')}->{e.get('after', '')}"
                        for e in edits[:4]
                        if isinstance(e, dict)
                    ],
                }
            )
    preedit_hotspots.sort(
        key=lambda x: (x["preedit_unselect"] * 2 + x["preedit_bs"], x["segments"]),
        reverse=True,
    )

    # Concrete failure cases table
    failure_cases: list[dict[str, Any]] = []
    for err in ime_errors:
        failure_cases.append(
            {
                "severity": 100,
                "category": f"IME Error: {err['subtype']}",
                "raw": err["old_raw"],
                "got": err["old_text"],
                "wanted": err["new_text"],
                "detail": f"retype raw='{err['new_raw']}', bs={err['bs_count']}, {err['first_bs_ms']}ms",
                "app": err["app"],
            }
        )
    for c in cand_commits:
        page = int(c.get("page", 0))
        rank = int(c.get("rank", 0))
        if page >= 1:
            top_k = c.get("top_k") or []
            top0 = str(top_k[0].get("t", "")) if top_k and isinstance(top_k[0], dict) else ""
            failure_cases.append(
                {
                    "severity": 50 + min(rank, 40),
                    "category": f"Paged (p{page + 1}, r{rank + 1})",
                    "raw": str(c.get("raw", "")),
                    "got": top0,
                    "wanted": str(c.get("text", "")),
                    "detail": f"page_turns={c.get('page_turns', 0)}, type={c.get('type', '')}",
                    "app": str(c.get("app", "")),
                }
            )
    for a in abort_events:
        if int(a.get("page_turns", 0)) > 0 or int(a.get("preedit_bs", 0)) > 0:
            top_k = a.get("top_k") or []
            top0 = str(top_k[0].get("t", "")) if top_k and isinstance(top_k[0], dict) else ""
            failure_cases.append(
                {
                    "severity": 40 + int(a.get("page_turns", 0)) * 5,
                    "category": "Abort after friction",
                    "raw": str(a.get("raw", "")),
                    "got": top0,
                    "wanted": "(aborted)",
                    "detail": f"page_turns={a.get('page_turns', 0)}, preedit_bs={a.get('preedit_bs', 0)}",
                    "app": str(a.get("app", "")),
                }
            )
    failure_cases.sort(key=lambda x: x["severity"], reverse=True)

    # Data-backed tuning hints
    hints: list[str] = []
    if total_commits < 50:
        hints.append(
            f"Sample size is small ({total_commits} commits); collect at least 200-500 real commits before making permanent config changes."
        )
    if ime_error_subtypes.get("False English Promotion", 0) > 0:
        cnt = ime_error_subtypes["False English Promotion"]
        hints.append(
            f"Observed {cnt} False English Promotion error(s): consider raising `FuzzyEnglishMinLength`, increasing `AdaptiveEnglishThreshold`, or disabling `FuzzyEnglishPromote`."
        )
    if ime_error_subtypes.get("LM/History Mis-ranking", 0) > 0:
        cnt = ime_error_subtypes["LM/History Mis-ranking"]
        hints.append(
            f"Observed {cnt} LM/History Mis-ranking error(s) where the intended word was already in Top-5: use `ForgetWord` (Ctrl+7) on persistent wrong top-1 spoilers or pin frequent domain words in `customphrase`."
        )
    if ime_error_subtypes.get("OOV/Segmentation", 0) > 0:
        cnt = ime_error_subtypes["OOV/Segmentation"]
        hints.append(
            f"Observed {cnt} OOV/Segmentation error(s) where the intended word was missing from Top-5: check whether an extra domain dictionary or `customphrase` entry is needed."
        )
    if total_cand_commits >= 10 and pct(paged_commits, total_cand_commits) >= 10.0:
        hints.append(
            f"Paged selection rate is {pct(paged_commits, total_cand_commits):.1f}%: check whether `PageSize` is too small or extra dictionaries are diluting page-1 candidates."
        )
    if len(typo_events) >= 3 and latest_config and latest_config.get("correction") == "None":
        hints.append(
            f"Observed {len(typo_events)} pinyin typo correction(s) with `Correction=None`: consider testing `Correction=Qwerty` if adjacent-key typos dominate."
        )
    if not hints:
        hints.append("No major systemic friction pattern detected in this log window.")

    return {
        "latest_config": latest_config,
        "summary": {
            "total_events": len(events),
            "total_commits": total_commits,
            "candidate_commits": total_cand_commits,
            "top1_hits": top1_hits,
            "top1_rate_pct": round(pct(top1_hits, total_cand_commits), 2),
            "page1_hits": page1_hits,
            "page1_rate_pct": round(pct(page1_hits, total_cand_commits), 2),
            "digit_selects": digit_selects,
            "digit_select_rate_pct": round(pct(digit_selects, total_cand_commits), 2),
            "paged_commits": paged_commits,
            "paged_rate_pct": round(pct(paged_commits, total_cand_commits), 2),
            "multi_seg_commits": multi_seg_commits,
            "multi_seg_rate_pct": round(pct(multi_seg_commits, total_commits), 2),
            "preedit_bs_commits": preedit_bs_commits,
            "preedit_bs_rate_pct": round(pct(preedit_bs_commits, total_commits), 2),
            "post_bs_events": len(post_bs_events),
            "confirmed_ime_errors": len(ime_errors),
            "confirmed_ime_error_rate_pct": round(pct(len(ime_errors), total_commits), 2),
            "post_bs_non_semantic_rate_pct": round(
                pct(len(post_bs_events) - len(semantic_rewrites), total_commits), 2
            ),
            "aborts": len(abort_events),
            "abort_rate_pct": round(pct(len(abort_events), total_commits + len(abort_events)), 2),
            "forgets": len(forget_events),
            "by_type": dict(type_counts.most_common()),
            "by_trigger": dict(trigger_counts.most_common()),
        },
        "per_app": [
            {"app": app, **stats}
            for app, stats in sorted(
                app_stats.items(), key=lambda kv: kv[1]["commits"], reverse=True
            )
        ],
        "friction_words": friction_words[:top_n],
        "post_bs_attribution": {
            "confirmed_ime_errors": len(ime_errors),
            "ime_error_subtypes": dict(ime_error_subtypes.most_common()),
            "user_pinyin_typos": len(typo_events),
            "top_typo_pairs": typo_pairs.most_common(top_n),
            "semantic_rewrites_excluded": len(semantic_rewrites),
            "other_post_bs": len(other_post_bs),
            "ime_error_samples": ime_errors[:top_n],
        },
        "preedit_hotspots": preedit_hotspots[:top_n],
        "failure_cases": failure_cases[:top_n],
        "tuning_hints": hints,
    }


def md_escape(text: Any) -> str:
    return str(text).replace("|", "\\|").replace("\n", " ")


def render_markdown(
    report: dict[str, Any], read_files: list[str], malformed: int
) -> str:
    lines: list[str] = []
    s = report["summary"]
    lines.append("# Fcitx5 Pinyin Accuracy Diagnostic Report")
    lines.append("")
    lines.append(f"- **Log files**: {', '.join(f'`{f}`' for f in read_files) or '(none)'}")
    lines.append(
        f"- **Parsed events**: {s['total_events']} (malformed lines skipped: {malformed})"
    )
    lines.append("")

    # 1. Config snapshot
    lines.append("## 1. Active Config & Dictionaries")
    cfg = report["latest_config"]
    if not cfg:
        lines.append("_No `config` snapshot event found in log._")
    else:
        fuzzy_flags = ", ".join(cfg.get("fuzzy_flags") or []) or "(none)"
        extra_dicts = ", ".join(cfg.get("extra_dicts") or []) or "(none)"
        lines.append(f"- **Shuangpin profile**: `{cfg.get('shuangpin', '')}` | **PageSize**: `{cfg.get('page_size')}` | **NBest**: `{cfg.get('nbest')}`")
        lines.append(
            f"- **Fuzzy**: `partial_final={cfg.get('partial_final')}`, `correction={cfg.get('correction')}`, flags=`[{fuzzy_flags}]`"
        )
        lines.append(
            f"- **English**: `fuzzy_en={cfg.get('fuzzy_en')}` (promote=`{cfg.get('fuzzy_en_promote')}`, min_len=`{cfg.get('fuzzy_en_min_len')}`), "
            f"`adaptive_en={cfg.get('adaptive_en')}` (threshold=`{cfg.get('adaptive_en_threshold')}`)"
        )
        lines.append(
            f"- **CloudPinyin**: `enabled={cfg.get('cloud_en')}` (order=`{cfg.get('cloud_idx')}`) | **Redact**: `{cfg.get('redact', False)}`"
        )
        lines.append(f"- **Extra dicts**: {extra_dicts}")
        lines.append(
            f"- **User data sizes**: `user.dict`={cfg.get('user_dict_bytes', 0)} B, "
            f"`user.history`={cfg.get('user_history_bytes', 0)} B, "
            f"`english-preference.history`={cfg.get('en_pref_bytes', 0)} B"
        )
    lines.append("")

    # 2. Headline KPIs
    lines.append("## 2. Headline KPIs")
    lines.append("")
    lines.append("| Metric | Value |")
    lines.append("| --- | --- |")
    lines.append(f"| Total commits | {s['total_commits']} (candidate commits: {s['candidate_commits']}) |")
    lines.append(f"| Top-1 hit rate (single-seg, rank 0) | {fmt_pct(s['top1_hits'], s['candidate_commits'])} |")
    lines.append(f"| Page-1 hit rate | {fmt_pct(s['page1_hits'], s['candidate_commits'])} |")
    lines.append(f"| Digit-select rate (page 1, rank >= 1) | {fmt_pct(s['digit_selects'], s['candidate_commits'])} |")
    lines.append(f"| Paged selection rate (page >= 2) | {fmt_pct(s['paged_commits'], s['candidate_commits'])} |")
    lines.append(f"| Multi-segment rate | {fmt_pct(s['multi_seg_commits'], s['total_commits'])} |")
    lines.append(f"| Preedit-BS / unselect rate | {fmt_pct(s['preedit_bs_commits'], s['total_commits'])} |")
    lines.append(
        f"| Post-commit correction rate (non-semantic) | {fmt_pct(s['post_bs_events'] - report['post_bs_attribution']['semantic_rewrites_excluded'], s['total_commits'])} "
        f"(Confirmed IME error: {fmt_pct(s['confirmed_ime_errors'], s['total_commits'])}) |"
    )
    lines.append(f"| Abort rate | {fmt_pct(s['aborts'], s['total_commits'] + s['aborts'])} |")
    lines.append(f"| Forget events | {s['forgets']} |")
    lines.append("")

    if s["by_type"]:
        types_str = ", ".join(f"`{k}`: {v}" for k, v in s["by_type"].items())
        lines.append(f"- **Commits by type**: {types_str}")
    if s["by_trigger"]:
        trig_str = ", ".join(f"`{k}`: {v}" for k, v in s["by_trigger"].items())
        lines.append(f"- **Commits by trigger**: {trig_str}")
    lines.append("")

    if report["per_app"]:
        lines.append("### Per-App Breakdown")
        lines.append("")
        lines.append("| App | Commits | Top-1 | Paged | Preedit-BS | Post-BS | Aborts |")
        lines.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: |")
        for row in report["per_app"]:
            lines.append(
                f"| `{md_escape(row['app'])}` | {row['commits']} | "
                f"{pct(row['top1'], row['cand_commits']):.1f}% | "
                f"{pct(row['paged'], row['cand_commits']):.1f}% | "
                f"{pct(row['preedit_bs'], row['commits']):.1f}% | "
                f"{row['post_bs']} | {row['aborts']} |"
            )
        lines.append("")

    # 3. High-frequency non-top-1 / paging words
    lines.append("## 3. High-Frequency Words Suffering Non-Top-1 / Paging")
    lines.append("")
    if not report["friction_words"]:
        lines.append("_No non-top-1 or paged candidate commits recorded._")
    else:
        lines.append("| Word | Raw | Total | Non-Top-1 | Paged | Avg Rank | Max Rank | Top Rank-0 Spoiler |")
        lines.append("| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |")
        for w in report["friction_words"]:
            lines.append(
                f"| {md_escape(w['text'])} | `{md_escape(w['raw'])}` | {w['total']} | "
                f"{w['friction']} | {w['paged']} | {w['avg_rank']:.2f} | {w['max_rank']} | "
                f"{md_escape(w['top_spoiler'])} |"
            )
    lines.append("")

    # 4. Post-commit backspace & retype attribution
    pb = report["post_bs_attribution"]
    lines.append("## 4. Post-Commit Backspace & Retype Attribution")
    lines.append("")
    lines.append(f"- **Confirmed IME Errors**: {pb['confirmed_ime_errors']}")
    if pb["ime_error_subtypes"]:
        for sub, cnt in pb["ime_error_subtypes"].items():
            lines.append(f"  - {sub}: {cnt}")
    lines.append(f"- **User Pinyin Typos** (post-BS retype + preedit edits): {pb['user_pinyin_typos']}")
    if pb["top_typo_pairs"]:
        pairs_str = ", ".join(f"{pair} ({cnt})" for pair, cnt in pb["top_typo_pairs"][:10])
        lines.append(f"  - Top confused pairs: {pairs_str}")
    lines.append(f"- **Semantic Rewrites** (excluded from IME error rate): {pb['semantic_rewrites_excluded']}")
    lines.append(f"- **Other / Unclassified Post-BS**: {pb['other_post_bs']}")
    lines.append("")

    # 5. Preedit backspace & unselect hotspots
    lines.append("## 5. Preedit Backspace & Unselect Hotspots")
    lines.append("")
    if not report["preedit_hotspots"]:
        lines.append("_No preedit backspace or unselect events recorded._")
    else:
        lines.append("| Raw | Seg | Committed | Segs | Preedit BS | Unselect | Edits |")
        lines.append("| --- | --- | --- | ---: | ---: | ---: | --- |")
        for h in report["preedit_hotspots"]:
            edits_str = "; ".join(h["edits"]) if h["edits"] else "-"
            lines.append(
                f"| `{md_escape(h['raw'])}` | `{md_escape(h['seg'])}` | {md_escape(h['text'])} | "
                f"{h['segments']} | {h['preedit_bs']} | {h['preedit_unselect']} | `{md_escape(edits_str)}` |"
            )
    lines.append("")

    # 6. Top concrete failure cases + tuning hints
    lines.append("## 6. Top Concrete Failure Cases")
    lines.append("")
    if not report["failure_cases"]:
        lines.append("_No high-friction failure cases recorded._")
    else:
        lines.append("| Category | Raw | Top-1 / Got | Intended | Detail | App |")
        lines.append("| --- | --- | --- | --- | --- | --- |")
        for fc in report["failure_cases"]:
            lines.append(
                f"| {md_escape(fc['category'])} | `{md_escape(fc['raw'])}` | "
                f"{md_escape(fc['got'])} | {md_escape(fc['wanted'])} | "
                f"{md_escape(fc['detail'])} | `{md_escape(fc['app'])}` |"
            )
    lines.append("")

    lines.append("## 7. Data-Backed Tuning Hints")
    lines.append("")
    for hint in report["tuning_hints"]:
        lines.append(f"- {hint}")
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Analyze local fcitx5-chinese-addons Pinyin accuracy diagnostic JSONL logs."
    )
    parser.add_argument(
        "--log",
        type=Path,
        default=default_log_path(),
        help="Path to diagnostic.jsonl (default: ~/.local/share/fcitx5/pinyin/diagnostic.jsonl)",
    )
    parser.add_argument(
        "--no-rotated",
        action="store_true",
        help="Do not read rotated diagnostic.jsonl.1 before diagnostic.jsonl",
    )
    parser.add_argument(
        "--top",
        type=int,
        default=20,
        help="Maximum rows per top-N table (default: 20)",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="json_output",
        help="Emit machine-readable JSON instead of Markdown",
    )
    args = parser.parse_args(argv)

    events, read_files, malformed = load_events(args.log, include_rotated=not args.no_rotated)
    if not read_files:
        print(f"Error: log file not found: {args.log}", file=sys.stderr)
        return 1

    report = analyze(events, top_n=max(1, args.top))
    if args.json_output:
        payload = {
            "files": read_files,
            "malformed_lines": malformed,
            **report,
        }
        print(json.dumps(payload, ensure_ascii=False, indent=2))
    else:
        print(render_markdown(report, read_files, malformed))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
