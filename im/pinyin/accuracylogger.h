/*
 * SPDX-FileCopyrightText: 2026-2026 ylang-ylang
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#ifndef _PINYIN_ACCURACYLOGGER_H_
#define _PINYIN_ACCURACYLOGGER_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fcitx {

struct DiagnosticCandidateSnapshot {
    std::string text;
    std::string type;
    std::optional<float> score;
    bool forceFirst = false;
};

struct DiagnosticSegmentRecord {
    std::string py;
    std::string text;
    int rank = -1;
    int page = -1;
    int pageIdx = -1;
    std::string type;
    bool forceFirst = false;
    bool isCustom = false;
    std::vector<DiagnosticCandidateSnapshot> topK;
};

struct DiagnosticPreeditEdit {
    std::string before;
    std::string after;
};

struct DiagnosticRecentCommit {
    uint64_t id = 0;
    std::string raw;
    std::string text;
    size_t len = 0;
    int64_t tsMs = 0;
};

struct DiagnosticConfigEvent {
    std::string shuangpin;
    int pageSize = 7;
    bool partialFinal = true;
    std::string correction;
    std::vector<std::string> fuzzyFlags;
    bool fuzzyEn = false;
    bool fuzzyEnPromote = false;
    int fuzzyEnMinLen = 4;
    bool adaptiveEn = false;
    int adaptiveEnThreshold = 3;
    bool cloudEn = false;
    int cloudIdx = 2;
    int nbest = 2;
    std::vector<std::string> extraDicts;
    int64_t userDictBytes = 0;
    int64_t userHistoryBytes = 0;
    int64_t enPrefBytes = 0;
};

struct DiagnosticCommitEvent {
    std::string app;
    bool shuangpin = false;
    std::string trigger;
    std::string raw;
    std::string seg;
    std::string text;
    size_t len = 0;
    int rank = -1;
    int page = -1;
    int pageIdx = -1;
    int pageSize = 7;
    std::string type;
    bool forceFirst = false;
    bool isCustom = false;
    int segments = 1;
    std::vector<DiagnosticSegmentRecord> segs;
    int pageTurns = 0;
    int cursorMoves = 0;
    int preeditBs = 0;
    int preeditUnselect = 0;
    std::vector<DiagnosticPreeditEdit> preeditEdits;
    bool learned = false;
    std::vector<DiagnosticCandidateSnapshot> topK;
    std::optional<uint64_t> retypeOf;
};

struct DiagnosticPostBsEvent {
    uint64_t commitId = 0;
    std::vector<DiagnosticRecentCommit> recentCommits;
    int bsCount = 0;
    int ctrlBsCount = 0;
    int64_t firstBsMs = 0;
    int64_t spanMs = 0;
    std::string closedBy;
    std::string app;
};

struct DiagnosticAbortEvent {
    std::string app;
    bool shuangpin = false;
    std::string raw;
    std::string seg;
    int pageTurns = 0;
    int preeditBs = 0;
    int preeditUnselect = 0;
    std::vector<DiagnosticPreeditEdit> preeditEdits;
    std::vector<DiagnosticSegmentRecord> segs;
    std::vector<DiagnosticCandidateSnapshot> topK;
};

struct DiagnosticForgetEvent {
    std::string raw;
    std::string text;
    int rank = -1;
    std::string app;
};

struct PinyinDiagnosticState {
    std::string initialSeg;
    int pageTurns = 0;
    int cursorMoves = 0;
    int preeditBs = 0;
    int preeditUnselect = 0;
    std::vector<DiagnosticPreeditEdit> preeditEdits;
    std::vector<DiagnosticSegmentRecord> segments;
    std::string pendingTrigger;
    std::optional<uint64_t> pendingRetypeOf;

    std::vector<DiagnosticRecentCommit> recentCommits;

    bool postBsActive = false;
    uint64_t postBsCommitId = 0;
    std::vector<DiagnosticRecentCommit> postBsRecentCommits;
    int postBsCount = 0;
    int postCtrlBsCount = 0;
    int64_t postBsFirstMs = 0;
    int64_t postBsStartTsMs = 0;
    int64_t postBsLastTsMs = 0;
    std::string postBsApp;

    void resetComposition() {
        initialSeg.clear();
        pageTurns = 0;
        cursorMoves = 0;
        preeditBs = 0;
        preeditUnselect = 0;
        preeditEdits.clear();
        segments.clear();
        pendingTrigger.clear();
        pendingRetypeOf.reset();
    }

    void clearPostBsWindow() {
        postBsActive = false;
        postBsCommitId = 0;
        postBsRecentCommits.clear();
        postBsCount = 0;
        postCtrlBsCount = 0;
        postBsFirstMs = 0;
        postBsStartTsMs = 0;
        postBsLastTsMs = 0;
        postBsApp.clear();
    }

    void clearAll() {
        resetComposition();
        clearPostBsWindow();
        recentCommits.clear();
    }
};

class AccuracyLogger {
public:
    static constexpr size_t DefaultMaxBytes = 10485760;
    static constexpr size_t MaxPreeditEdits = 8;
    static constexpr size_t MaxTopK = 5;
    static constexpr size_t MaxRecentCommits = 3;
    static constexpr int64_t RecentCommitWindowMs = 15000;
    static constexpr int64_t PostBsWindowMs = 10000;

    AccuracyLogger() = default;
    explicit AccuracyLogger(std::filesystem::path logPath);
    ~AccuracyLogger();

    AccuracyLogger(const AccuracyLogger &) = delete;
    AccuracyLogger &operator=(const AccuracyLogger &) = delete;

    void setLogPath(std::filesystem::path logPath);
    const std::filesystem::path &logPath() const { return logPath_; }
    static std::filesystem::path defaultLogPath();

    void configure(bool enabled, size_t maxBytes, bool redactText);
    bool enabled() const { return enabled_; }
    bool redactText() const { return redactText_; }
    size_t maxBytes() const { return maxBytes_; }

    void flush();
    void close();

    uint64_t logConfig(const DiagnosticConfigEvent &event);
    uint64_t logCommit(const DiagnosticCommitEvent &event);
    void logPostBs(const DiagnosticPostBsEvent &event);
    void logAbort(const DiagnosticAbortEvent &event);
    void logForget(const DiagnosticForgetEvent &event);

    static int64_t nowMs();
    static size_t utf8Length(std::string_view text);
    static std::string escapeJsonString(std::string_view input);
    static std::string redactString(std::string_view input);

private:
    bool ensureOpen();
    void rotateIfNeeded(size_t incomingBytes);
    bool writeLine(std::string_view line);
    std::string maybeRedact(std::string_view input) const;

    void appendJsonString(std::string &out, std::string_view value) const;
    void appendTopK(std::string &out,
                    const std::vector<DiagnosticCandidateSnapshot> &topK) const;
    void appendSegments(std::string &out,
                        const std::vector<DiagnosticSegmentRecord> &segs) const;
    void
    appendPreeditEdits(std::string &out,
                       const std::vector<DiagnosticPreeditEdit> &edits) const;

    std::filesystem::path logPath_;
    bool customPath_ = false;
    bool enabled_ = false;
    bool redactText_ = false;
    size_t maxBytes_ = DefaultMaxBytes;
    int fd_ = -1;
    size_t currentSize_ = 0;
    uint64_t nextCommitId_ = 1;
};

} // namespace fcitx

#endif // _PINYIN_ACCURACYLOGGER_H_
