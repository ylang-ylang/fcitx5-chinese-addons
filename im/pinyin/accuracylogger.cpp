/*
 * SPDX-FileCopyrightText: 2026-2026 ylang-ylang
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#include "accuracylogger.h"
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fcitx-utils/standardpaths.h>
#include <fcitx-utils/utf8.h>
#include <fcntl.h>
#include <format>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace fcitx {

namespace {

size_t validUtf8SequenceLength(std::string_view input, size_t offset) {
    const auto b0 = static_cast<unsigned char>(input[offset]);
    if (b0 < 0x80) {
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (offset + 1 < input.size()) {
            const auto b1 = static_cast<unsigned char>(input[offset + 1]);
            if ((b1 & 0xC0) == 0x80) {
                return 2;
            }
        }
        return 0;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (offset + 2 < input.size()) {
            const auto b1 = static_cast<unsigned char>(input[offset + 1]);
            const auto b2 = static_cast<unsigned char>(input[offset + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
                return 0;
            }
            if (b0 == 0xE0 && b1 < 0xA0) {
                return 0;
            }
            if (b0 == 0xED && b1 >= 0xA0) {
                return 0;
            }
            return 3;
        }
        return 0;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (offset + 3 < input.size()) {
            const auto b1 = static_cast<unsigned char>(input[offset + 1]);
            const auto b2 = static_cast<unsigned char>(input[offset + 2]);
            const auto b3 = static_cast<unsigned char>(input[offset + 3]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 ||
                (b3 & 0xC0) != 0x80) {
                return 0;
            }
            if (b0 == 0xF0 && b1 < 0x90) {
                return 0;
            }
            if (b0 == 0xF4 && b1 > 0x8F) {
                return 0;
            }
            return 4;
        }
        return 0;
    }
    return 0;
}

} // namespace

AccuracyLogger::AccuracyLogger(std::filesystem::path logPath)
    : logPath_(std::move(logPath)), customPath_(true) {}

AccuracyLogger::~AccuracyLogger() { close(); }

void AccuracyLogger::setLogPath(std::filesystem::path logPath) {
    close();
    logPath_ = std::move(logPath);
    customPath_ = true;
}

std::filesystem::path AccuracyLogger::defaultLogPath() {
    auto dir =
        StandardPaths::global().userDirectory(StandardPathsType::PkgData);
    if (dir.empty()) {
        if (const char *xdg = std::getenv("XDG_DATA_HOME");
            xdg && *xdg != '\0') {
            dir = std::filesystem::path(xdg) / "fcitx5";
        }
    }
    if (dir.empty()) {
        return {};
    }
    return dir / "pinyin" / "diagnostic.jsonl";
}

void AccuracyLogger::configure(bool enabled, size_t maxBytes, bool redactText) {
    enabled_ = enabled;
    maxBytes_ = maxBytes > 0 ? maxBytes : DefaultMaxBytes;
    redactText_ = redactText;
    if (!enabled_) {
        close();
    }
}

void AccuracyLogger::flush() {
    // Each event is written atomically via write(2) without per-keystroke
    // fsync; nothing buffered in userspace.
}

void AccuracyLogger::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    currentSize_ = 0;
}

int64_t AccuracyLogger::nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

size_t AccuracyLogger::utf8Length(std::string_view text) {
    const auto len = utf8::lengthValidated(text);
    if (len == utf8::INVALID_LENGTH) {
        return 0;
    }
    return len;
}

std::string AccuracyLogger::escapeJsonString(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    size_t i = 0;
    while (i < input.size()) {
        const auto ch = static_cast<unsigned char>(input[i]);
        if (ch < 0x80) {
            switch (ch) {
            case '"':
                out.append("\\\"");
                break;
            case '\\':
                out.append("\\\\");
                break;
            case '\b':
                out.append("\\b");
                break;
            case '\f':
                out.append("\\f");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            default:
                if (ch < 0x20) {
                    out.append(std::format("\\u{:04x}", ch));
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
            }
            ++i;
        } else {
            const size_t seqLen = validUtf8SequenceLength(input, i);
            if (seqLen > 0) {
                out.append(input.data() + i, seqLen);
                i += seqLen;
            } else {
                out.append("\\ufffd");
                ++i;
            }
        }
    }
    return out;
}

std::string AccuracyLogger::redactString(std::string_view input) {
    if (input.empty()) {
        return {};
    }
    uint64_t hash = 14695981039346656037ULL;
    for (const auto byte : input) {
        hash ^= static_cast<unsigned char>(byte);
        hash *= 1099511628211ULL;
    }
    size_t len = utf8::lengthValidated(input);
    if (len == utf8::INVALID_LENGTH) {
        len = input.size();
    }
    return std::format("#{:016x}:{}", hash, len);
}

std::string AccuracyLogger::redactKeyString(std::string_view key) {
    if (key.empty()) {
        return {};
    }
    std::string_view remaining = key;
    std::string nonShiftMods;
    while (true) {
        if (remaining.starts_with("Control+")) {
            nonShiftMods.append("Control+");
            remaining.remove_prefix(8);
        } else if (remaining.starts_with("Alt+")) {
            nonShiftMods.append("Alt+");
            remaining.remove_prefix(4);
        } else if (remaining.starts_with("Super+")) {
            nonShiftMods.append("Super+");
            remaining.remove_prefix(6);
        } else if (remaining.starts_with("Hyper+")) {
            nonShiftMods.append("Hyper+");
            remaining.remove_prefix(6);
        } else if (remaining.starts_with("Meta+")) {
            nonShiftMods.append("Meta+");
            remaining.remove_prefix(5);
        } else if (remaining.starts_with("Shift+")) {
            remaining.remove_prefix(6);
        } else {
            break;
        }
    }

    auto isPreservedBase = [](std::string_view base) {
        if (base.size() == 1 && base[0] >= '0' && base[0] <= '9') {
            return true;
        }
        if (base.size() == 4 && base.starts_with("KP_") && base[3] >= '0' &&
            base[3] <= '9') {
            return true;
        }
        if (base.size() >= 2 && base.size() <= 3 && base[0] == 'F' &&
            base[1] >= '1' && base[1] <= '9' &&
            (base.size() == 2 || (base[2] >= '0' && base[2] <= '9'))) {
            return true;
        }
        static constexpr std::string_view kPreserved[] = {
            "BackSpace",    "Delete",    "KP_Delete", "Return",
            "KP_Enter",     "Escape",    "space",     "Tab",
            "ISO_Left_Tab", "Left",      "Right",     "Up",
            "Down",         "Home",      "End",       "Page_Up",
            "Page_Down",    "KP_Left",   "KP_Right",  "KP_Up",
            "KP_Down",      "KP_Home",   "KP_End",    "KP_Page_Up",
            "KP_Page_Down", "minus",     "equal",     "KP_Subtract",
            "KP_Add",       "comma",     "period",    "bracketleft",
            "bracketright", "semicolon", "grave",
        };
        for (const auto item : kPreserved) {
            if (base == item) {
                return true;
            }
        }
        return false;
    };

    if (isPreservedBase(remaining)) {
        return std::string(key);
    }
    if (!nonShiftMods.empty()) {
        nonShiftMods.append("<ch>");
        return nonShiftMods;
    }
    return "<ch>";
}

std::string AccuracyLogger::maybeRedact(std::string_view input) const {
    if (redactText_) {
        return redactString(input);
    }
    return std::string(input);
}

std::string AccuracyLogger::maybeRedactKey(std::string_view key) const {
    if (redactText_) {
        return redactKeyString(key);
    }
    return std::string(key);
}

void AccuracyLogger::appendJsonString(std::string &out,
                                      std::string_view value) const {
    out.push_back('"');
    out.append(escapeJsonString(value));
    out.push_back('"');
}

void AccuracyLogger::appendTopK(
    std::string &out, const std::vector<DiagnosticCandidateSnapshot> &topK,
    size_t maxItems) const {
    out.push_back('[');
    const size_t count = std::min(topK.size(), maxItems);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &item = topK[i];
        out.append("{\"t\":");
        appendJsonString(out, maybeRedact(item.text));
        out.append(",\"ty\":");
        appendJsonString(out, item.type);
        out.append(",\"sc\":");
        if (item.score.has_value() && std::isfinite(*item.score)) {
            out.append(std::format("{:.2f}", static_cast<double>(*item.score)));
        } else {
            out.append("null");
        }
        out.append(",\"ff\":");
        out.append(item.forceFirst ? "true" : "false");
        out.push_back('}');
    }
    out.push_back(']');
}

void AccuracyLogger::appendSegments(
    std::string &out, const std::vector<DiagnosticSegmentRecord> &segs) const {
    out.push_back('[');
    for (size_t i = 0; i < segs.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &seg = segs[i];
        out.append("{\"py\":");
        appendJsonString(out, maybeRedact(seg.py));
        out.append(",\"text\":");
        appendJsonString(out, maybeRedact(seg.text));
        out.append(std::format(",\"rank\":{},\"page\":{},\"type\":", seg.rank,
                               seg.page));
        appendJsonString(out, seg.type);
        out.append(",\"top_k\":");
        appendTopK(out, seg.topK);
        out.push_back('}');
    }
    out.push_back(']');
}

void AccuracyLogger::appendPreeditEdits(
    std::string &out, const std::vector<DiagnosticPreeditEdit> &edits) const {
    out.push_back('[');
    const size_t count = std::min(edits.size(), MaxPreeditEdits);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        out.append("{\"before\":");
        appendJsonString(out, maybeRedact(edits[i].before));
        out.append(",\"after\":");
        appendJsonString(out, maybeRedact(edits[i].after));
        out.push_back('}');
    }
    out.push_back(']');
}

void AccuracyLogger::appendKeys(
    std::string &out, const std::vector<DiagnosticKeyEvent> &keys) const {
    out.push_back('[');
    const size_t count = std::min(keys.size(), MaxKeys);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &item = keys[i];
        out.append(std::format("{{\"dt\":{},\"k\":", item.dtMs));
        appendJsonString(out, maybeRedactKey(item.key));
        if (item.py.has_value()) {
            out.append(",\"py\":");
            appendJsonString(out, maybeRedact(*item.py));
        }
        if (item.cur.has_value()) {
            out.append(std::format(",\"cur\":{}", *item.cur));
        }
        if (item.pg.has_value()) {
            out.append(std::format(",\"pg\":{}", *item.pg));
        }
        if (!item.act.empty()) {
            out.append(",\"act\":");
            appendJsonString(out, item.act);
        }
        out.push_back('}');
    }
    out.push_back(']');
}

void AccuracyLogger::appendSnapshots(
    std::string &out,
    const std::vector<DiagnosticIntermediateSnapshot> &snapshots) const {
    out.push_back('[');
    const size_t count = std::min(snapshots.size(), MaxSnapshots);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &snap = snapshots[i];
        out.append(std::format("{{\"dt\":{},\"reason\":", snap.dtMs));
        appendJsonString(out, snap.reason);
        out.append(",\"py\":");
        appendJsonString(out, maybeRedact(snap.py));
        out.append(std::format(",\"pg\":{},\"top_k\":", snap.pg));
        appendTopK(out, snap.topK, MaxSnapshotTopK);
        out.push_back('}');
    }
    out.push_back(']');
}

void AccuracyLogger::appendPostKeys(
    std::string &out, const std::vector<DiagnosticPostKeyEvent> &keys) const {
    out.push_back('[');
    const size_t count = std::min(keys.size(), MaxPostKeys);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &item = keys[i];
        out.append(std::format("{{\"dt\":{},\"k\":", item.dtMs));
        appendJsonString(out, maybeRedactKey(item.key));
        out.push_back('}');
    }
    out.push_back(']');
}

bool AccuracyLogger::ensureOpen() {
    if (!enabled_) {
        return false;
    }
    if (fd_ >= 0) {
        return true;
    }
    if (!customPath_) {
        logPath_ = defaultLogPath();
    }
    if (logPath_.empty()) {
        return false;
    }
    std::error_code ec;
    if (logPath_.has_parent_path()) {
        std::filesystem::create_directories(logPath_.parent_path(), ec);
        if (ec) {
            return false;
        }
    }
    fd_ = ::open(logPath_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC,
                 0600);
    if (fd_ < 0) {
        return false;
    }
    (void)::fchmod(fd_, 0600);
    struct stat st{};
    if (::fstat(fd_, &st) == 0 && st.st_size > 0) {
        currentSize_ = static_cast<size_t>(st.st_size);
    } else {
        currentSize_ = 0;
    }
    return true;
}

void AccuracyLogger::rotateIfNeeded(size_t incomingBytes) {
    if (fd_ < 0 || currentSize_ == 0) {
        return;
    }
    if (currentSize_ < maxBytes_ && currentSize_ + incomingBytes <= maxBytes_) {
        return;
    }
    ::close(fd_);
    fd_ = -1;
    currentSize_ = 0;

    auto rotatedPath = logPath_;
    rotatedPath += ".1";
    std::error_code ec;
    std::filesystem::rename(logPath_, rotatedPath, ec);
    if (ec) {
        // Fallback: remove old rotated file and retry rename.
        std::error_code removeEc;
        std::filesystem::remove(rotatedPath, removeEc);
        ec.clear();
        std::filesystem::rename(logPath_, rotatedPath, ec);
    }

    fd_ = ::open(logPath_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                 0600);
    if (fd_ >= 0) {
        (void)::fchmod(fd_, 0600);
        currentSize_ = 0;
    }
}

bool AccuracyLogger::writeLine(std::string_view line) {
    if (!ensureOpen()) {
        return false;
    }
    rotateIfNeeded(line.size());
    if (fd_ < 0) {
        return false;
    }
    const char *ptr = line.data();
    size_t remaining = line.size();
    while (remaining > 0) {
        const ssize_t written = ::write(fd_, ptr, remaining);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            close();
            return false;
        }
        ptr += written;
        remaining -= static_cast<size_t>(written);
        currentSize_ += static_cast<size_t>(written);
    }
    return true;
}

uint64_t AccuracyLogger::logConfig(const DiagnosticConfigEvent &event) {
    if (!enabled_) {
        return 0;
    }
    std::string out;
    out.reserve(512);
    out.append(std::format("{{\"ts_ms\":{},\"ev\":\"config\",\"build_commit\":",
                           nowMs()));
    appendJsonString(out,
                     event.buildCommit.empty() ? "unknown" : event.buildCommit);
    out.append(",\"shuangpin\":");
    appendJsonString(out, event.shuangpin);
    out.append(
        std::format(",\"page_size\":{},\"partial_final\":{},\"correction\":",
                    event.pageSize, event.partialFinal ? "true" : "false"));
    appendJsonString(out, event.correction);
    out.append(",\"fuzzy_flags\":[");
    for (size_t i = 0; i < event.fuzzyFlags.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        appendJsonString(out, event.fuzzyFlags[i]);
    }
    out.append(std::format(
        "],\"fuzzy_en\":{},\"fuzzy_en_promote\":{},\"fuzzy_en_min_len\":{},"
        "\"adaptive_en\":{},\"adaptive_en_threshold\":{},\"symbols_enabled\":{}"
        ",\"shuangpin_typo_correction\":{},\"cloud_en\":{},"
        "\"cloud_idx\":{},\"nbest\":{},\"extra_dicts\":[",
        event.fuzzyEn ? "true" : "false",
        event.fuzzyEnPromote ? "true" : "false", event.fuzzyEnMinLen,
        event.adaptiveEn ? "true" : "false", event.adaptiveEnThreshold,
        event.symbolsEnabled ? "true" : "false",
        event.shuangpinTypoCorrection ? "true" : "false",
        event.cloudEn ? "true" : "false", event.cloudIdx, event.nbest));
    for (size_t i = 0; i < event.extraDicts.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        appendJsonString(out, event.extraDicts[i]);
    }
    out.append(std::format("],\"user_dict_bytes\":{},\"user_history_bytes\":{},"
                           "\"en_pref_bytes\":{},\"redact\":{}}}\n",
                           event.userDictBytes, event.userHistoryBytes,
                           event.enPrefBytes, redactText_ ? "true" : "false"));
    writeLine(out);
    return 0;
}

uint64_t AccuracyLogger::logCommit(const DiagnosticCommitEvent &event) {
    if (!enabled_) {
        return 0;
    }
    const uint64_t id = nextCommitId_++;
    std::string out;
    out.reserve(512);
    out.append(std::format(
        "{{\"ts_ms\":{},\"ev\":\"commit\",\"id\":{},\"app\":", nowMs(), id));
    appendJsonString(out, event.app);
    out.append(std::format(",\"shuangpin\":{},\"trigger\":",
                           event.shuangpin ? "true" : "false"));
    appendJsonString(out, event.trigger);
    out.append(",\"raw\":");
    appendJsonString(out, maybeRedact(event.raw));
    out.append(",\"seg\":");
    appendJsonString(out, maybeRedact(event.seg));
    out.append(",\"text\":");
    appendJsonString(out, maybeRedact(event.text));
    out.append(std::format(
        ",\"len\":{},\"rank\":{},\"page\":{},\"page_idx\":{},\"page_size\":{},"
        "\"type\":",
        event.len, event.rank, event.page, event.pageIdx, event.pageSize));
    appendJsonString(out, event.type);
    out.append(
        std::format(",\"force_first\":{},\"is_custom\":{},\"segments\":{}",
                    event.forceFirst ? "true" : "false",
                    event.isCustom ? "true" : "false", event.segments));
    if (event.segments > 1 && !event.segs.empty()) {
        out.append(",\"segs\":");
        appendSegments(out, event.segs);
    }
    out.append(
        std::format(",\"page_turns\":{},\"cursor_moves\":{},\"preedit_bs\":{},"
                    "\"preedit_unselect\":{}",
                    event.pageTurns, event.cursorMoves, event.preeditBs,
                    event.preeditUnselect));
    if (!event.preeditEdits.empty()) {
        out.append(",\"preedit_edits\":");
        appendPreeditEdits(out, event.preeditEdits);
    }
    out.append(std::format(",\"learned\":{},\"top_k\":",
                           event.learned ? "true" : "false"));
    appendTopK(out, event.topK);
    if (!event.keys.empty()) {
        out.append(",\"keys\":");
        appendKeys(out, event.keys);
    }
    if (event.keysTruncated) {
        out.append(",\"keys_truncated\":true");
    }
    if (!event.snapshots.empty()) {
        out.append(",\"snapshots\":");
        appendSnapshots(out, event.snapshots);
    }
    if (event.retypeOf.has_value()) {
        out.append(std::format(",\"retype_of\":{}", *event.retypeOf));
    }
    out.append("}\n");
    writeLine(out);
    return id;
}

void AccuracyLogger::logPostBs(const DiagnosticPostBsEvent &event) {
    if (!enabled_) {
        return;
    }
    std::string out;
    out.reserve(512);
    out.append(std::format("{{\"ts_ms\":{},\"ev\":\"post_bs\",\"commit_id\":{},"
                           "\"recent_commits\":[",
                           nowMs(), event.commitId));
    for (size_t i = 0; i < event.recentCommits.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &rc = event.recentCommits[i];
        out.append(std::format("{{\"id\":{},\"raw\":", rc.id));
        appendJsonString(out, maybeRedact(rc.raw));
        out.append(",\"text\":");
        appendJsonString(out, maybeRedact(rc.text));
        out.append(std::format(",\"len\":{}}}", rc.len));
    }
    out.append(std::format(
        "],\"bs_count\":{},\"ctrl_bs_count\":{},\"del_count\":{},"
        "\"arrow_moves\":{},\"first_bs_ms\":{},\"span_ms\":{},\"closed_by\":",
        event.bsCount, event.ctrlBsCount, event.delCount, event.arrowMoves,
        event.firstBsMs, event.spanMs));
    appendJsonString(out, event.closedBy);
    out.append(",\"app\":");
    appendJsonString(out, event.app);
    if (!event.postKeys.empty()) {
        out.append(",\"post_keys\":");
        appendPostKeys(out, event.postKeys);
    }
    if (event.postKeysTruncated) {
        out.append(",\"post_keys_truncated\":true");
    }
    out.append("}\n");
    writeLine(out);
}

void AccuracyLogger::logAbort(const DiagnosticAbortEvent &event) {
    if (!enabled_) {
        return;
    }
    std::string out;
    out.reserve(512);
    out.append(
        std::format("{{\"ts_ms\":{},\"ev\":\"abort\",\"app\":", nowMs()));
    appendJsonString(out, event.app);
    out.append(std::format(",\"shuangpin\":{},\"raw\":",
                           event.shuangpin ? "true" : "false"));
    appendJsonString(out, maybeRedact(event.raw));
    out.append(",\"seg\":");
    appendJsonString(out, maybeRedact(event.seg));
    out.append(std::format(
        ",\"page_turns\":{},\"preedit_bs\":{},\"preedit_unselect\":{}",
        event.pageTurns, event.preeditBs, event.preeditUnselect));
    if (!event.preeditEdits.empty()) {
        out.append(",\"preedit_edits\":");
        appendPreeditEdits(out, event.preeditEdits);
    }
    if (!event.segs.empty()) {
        out.append(",\"segs\":");
        appendSegments(out, event.segs);
    }
    out.append(",\"top_k\":");
    appendTopK(out, event.topK);
    if (!event.keys.empty()) {
        out.append(",\"keys\":");
        appendKeys(out, event.keys);
    }
    if (event.keysTruncated) {
        out.append(",\"keys_truncated\":true");
    }
    if (!event.snapshots.empty()) {
        out.append(",\"snapshots\":");
        appendSnapshots(out, event.snapshots);
    }
    out.append("}\n");
    writeLine(out);
}

void AccuracyLogger::logForget(const DiagnosticForgetEvent &event) {
    if (!enabled_) {
        return;
    }
    std::string out;
    out.reserve(256);
    out.append(
        std::format("{{\"ts_ms\":{},\"ev\":\"forget\",\"raw\":", nowMs()));
    appendJsonString(out, maybeRedact(event.raw));
    out.append(",\"text\":");
    appendJsonString(out, maybeRedact(event.text));
    out.append(std::format(",\"rank\":{},\"app\":", event.rank));
    appendJsonString(out, event.app);
    out.append("}\n");
    writeLine(out);
}

} // namespace fcitx
