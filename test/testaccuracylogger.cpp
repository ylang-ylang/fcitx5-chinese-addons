/*
 * SPDX-FileCopyrightText: 2026-2026 ylang-ylang
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#include "../im/pinyin/accuracylogger.h"
#include "testdir.h"
#include <fcitx-utils/log.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

using namespace fcitx;

namespace {

std::vector<std::string> readLines(const std::filesystem::path &path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
    }
    return lines;
}

mode_t fileMode(const std::filesystem::path &path) {
    struct stat st{};
    FCITX_ASSERT(::stat(path.c_str(), &st) == 0);
    return st.st_mode & 0777;
}

void testJsonEscaping() {
    FCITX_ASSERT(AccuracyLogger::escapeJsonString("plain") == "plain");
    FCITX_ASSERT(AccuracyLogger::escapeJsonString("a\"b\\c") == "a\\\"b\\\\c");
    FCITX_ASSERT(AccuracyLogger::escapeJsonString("\b\f\n\r\t") ==
                 "\\b\\f\\n\\r\\t");
    std::string ctrl;
    ctrl.push_back('\x01');
    ctrl.push_back('\x1f');
    FCITX_ASSERT(AccuracyLogger::escapeJsonString(ctrl) == "\\u0001\\u001f");
    FCITX_ASSERT(AccuracyLogger::escapeJsonString("你好世界") == "你好世界");
    std::string badUtf8 = "ok";
    badUtf8.push_back(static_cast<char>(0xFF));
    badUtf8.append("end");
    FCITX_ASSERT(AccuracyLogger::escapeJsonString(badUtf8) == "ok\\ufffdend");
}

void testDisabledWritesNothing(const std::filesystem::path &baseDir) {
    const auto logPath = baseDir / "disabled" / "diagnostic.jsonl";
    AccuracyLogger logger(logPath);
    logger.configure(false, 65536, false);

    DiagnosticConfigEvent cfg;
    cfg.shuangpin = "Xiaohe";
    logger.logConfig(cfg);

    DiagnosticCommitEvent commit;
    commit.app = "testapp";
    commit.raw = "nihao";
    commit.text = "你好";
    commit.len = 2;
    FCITX_ASSERT(logger.logCommit(commit) == 0);

    DiagnosticPostBsEvent postBs;
    postBs.commitId = 1;
    postBs.bsCount = 2;
    postBs.closedBy = "retype";
    logger.logPostBs(postBs);

    DiagnosticAbortEvent abortEv;
    abortEv.raw = "shijie";
    logger.logAbort(abortEv);

    DiagnosticForgetEvent forgetEv;
    forgetEv.raw = "nihao";
    forgetEv.text = "拟好";
    logger.logForget(forgetEv);

    FCITX_ASSERT(!std::filesystem::exists(logPath));
    FCITX_ASSERT(!std::filesystem::exists(logPath.parent_path()));
}

void testPermissionsAndRotation(const std::filesystem::path &baseDir) {
    const auto logPath = baseDir / "rotate" / "diagnostic.jsonl";
    auto rotatedPath = logPath;
    rotatedPath += ".1";

    AccuracyLogger logger(logPath);
    logger.configure(true, 300, false);

    DiagnosticCommitEvent commit;
    commit.app = "editor";
    commit.shuangpin = true;
    commit.trigger = "space";
    commit.raw = "nihao";
    commit.seg = "ni hao";
    commit.text = "你好";
    commit.len = 2;
    commit.rank = 0;
    commit.page = 0;
    commit.pageIdx = 0;
    commit.pageSize = 7;
    commit.type = "pinyin";
    commit.learned = true;
    commit.topK.push_back({"你好", "pinyin", -5.25F, false});

    const auto id1 = logger.logCommit(commit);
    FCITX_ASSERT(id1 == 1);
    FCITX_ASSERT(std::filesystem::exists(logPath));
    FCITX_ASSERT(fileMode(logPath) == 0600);
    FCITX_ASSERT(!std::filesystem::exists(rotatedPath));

    for (int i = 0; i < 4; ++i) {
        logger.logCommit(commit);
    }
    logger.flush();

    FCITX_ASSERT(std::filesystem::exists(logPath));
    FCITX_ASSERT(std::filesystem::exists(rotatedPath));
    FCITX_ASSERT(fileMode(logPath) == 0600);
    FCITX_ASSERT(fileMode(rotatedPath) == 0600);

    const auto oldLines = readLines(rotatedPath);
    const auto newLines = readLines(logPath);
    FCITX_ASSERT(!oldLines.empty());
    FCITX_ASSERT(!newLines.empty());
    FCITX_ASSERT(oldLines.front().find("\"ev\":\"commit\"") !=
                 std::string::npos);
    FCITX_ASSERT(newLines.back().find("\"id\":5") != std::string::npos);
}

void testRedactionMode(const std::filesystem::path &baseDir) {
    const auto logPath = baseDir / "redact" / "diagnostic.jsonl";
    AccuracyLogger logger(logPath);
    logger.configure(true, 65536, true);

    const auto expectedHash = AccuracyLogger::redactString("秘密词");
    FCITX_ASSERT(expectedHash.size() == 1 + 16 + 1 + 1);
    FCITX_ASSERT(expectedHash.starts_with('#'));
    FCITX_ASSERT(expectedHash.ends_with(":3"));
    FCITX_ASSERT(AccuracyLogger::redactString("秘密词") == expectedHash);
    FCITX_ASSERT(AccuracyLogger::redactString("秘密词") !=
                 AccuracyLogger::redactString("其他词"));

    DiagnosticCommitEvent commit;
    commit.app = "firefox";
    commit.trigger = "digit";
    commit.raw = "mimici";
    commit.seg = "mi mi ci";
    commit.text = "秘密词";
    commit.len = 3;
    commit.rank = 2;
    commit.page = 0;
    commit.pageIdx = 2;
    commit.pageSize = 7;
    commit.type = "pinyin";
    commit.pageTurns = 1;
    commit.preeditBs = 1;
    commit.preeditEdits.push_back({"mimicx", "mimici"});
    commit.topK.push_back({"秘密词", "pinyin", -8.5F, false});
    commit.keys.push_back(
        {0, "m", std::string("m"), std::nullopt, std::nullopt, ""});
    commit.keys.push_back(
        {45, "A", std::string("mA"), std::nullopt, std::nullopt, ""});
    commit.keys.push_back(
        {90, "BackSpace", std::string("m"), std::nullopt, std::nullopt, "bs"});
    commit.keys.push_back({130, "Control+BackSpace", std::nullopt, std::nullopt,
                           std::nullopt, "bs"});
    commit.keys.push_back(
        {170, "Page_Down", std::nullopt, std::nullopt, 1, "page"});
    commit.keys.push_back({210, "Left", std::nullopt, size_t{1}, 1, ""});
    commit.keys.push_back({260, "2", std::nullopt, std::nullopt, 1, "select"});
    commit.snapshots.push_back(
        {90, "before_bs", "mimicx", 0, {{"秘密词", "pinyin", -8.5F, false}}});
    const auto id = logger.logCommit(commit);
    FCITX_ASSERT(id == 1);

    DiagnosticPostBsEvent postBs;
    postBs.commitId = id;
    postBs.recentCommits.push_back({id, "mimici", "秘密词", 3, 1000});
    postBs.bsCount = 2;
    postBs.delCount = 1;
    postBs.arrowMoves = 1;
    postBs.firstBsMs = 450;
    postBs.spanMs = 200;
    postBs.closedBy = "retype";
    postBs.app = "firefox";
    postBs.postKeys.push_back({300, "Left"});
    postBs.postKeys.push_back({450, "BackSpace"});
    postBs.postKeys.push_back({500, "Delete"});
    logger.logPostBs(postBs);

    const auto lines = readLines(logPath);
    FCITX_ASSERT(lines.size() == 2);
    for (const auto &line : lines) {
        FCITX_ASSERT(line.find("秘密词") == std::string::npos);
        FCITX_ASSERT(line.find("mimici") == std::string::npos);
        FCITX_ASSERT(line.find("mimicx") == std::string::npos);
    }
    FCITX_ASSERT(lines[0].find(expectedHash) != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"rank\":2") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"page_turns\":1") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"app\":\"firefox\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"<ch>\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"m\"") == std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"A\"") == std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"BackSpace\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"Control+BackSpace\"") !=
                 std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"Page_Down\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"Left\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"cur\":1") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"k\":\"2\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"reason\":\"before_bs\"") !=
                 std::string::npos);
    FCITX_ASSERT(lines[1].find("\"bs_count\":2") != std::string::npos);
    FCITX_ASSERT(lines[1].find("\"del_count\":1") != std::string::npos);
    FCITX_ASSERT(lines[1].find("\"arrow_moves\":1") != std::string::npos);
    FCITX_ASSERT(lines[1].find("\"post_keys\":[") != std::string::npos);
    FCITX_ASSERT(lines[1].find("\"k\":\"Left\"") != std::string::npos);
    FCITX_ASSERT(lines[1].find("\"k\":\"Delete\"") != std::string::npos);
    FCITX_ASSERT(lines[1].find(expectedHash) != std::string::npos);

    // Direct redactKeyString unit checks.
    FCITX_ASSERT(AccuracyLogger::redactKeyString("w") == "<ch>");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Shift+A") == "<ch>");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("apostrophe") == "<ch>");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Control+a") ==
                 "Control+<ch>");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Control+BackSpace") ==
                 "Control+BackSpace");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Control+Left") ==
                 "Control+Left");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Control+Delete") ==
                 "Control+Delete");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Page_Down") == "Page_Down");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("semicolon") == "semicolon");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("space") == "space");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Return") == "Return");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("Escape") == "Escape");
    FCITX_ASSERT(AccuracyLogger::redactKeyString("2") == "2");
}

void testKeyTraceAndSnapshots(const std::filesystem::path &baseDir) {
    const auto logPath = baseDir / "trace" / "diagnostic.jsonl";
    AccuracyLogger logger(logPath);
    logger.configure(true, 65536, false);

    DiagnosticCommitEvent commit;
    commit.app = "editor";
    commit.trigger = "digit";
    commit.raw = "nihao";
    commit.seg = "ni hao";
    commit.text = "你好";
    commit.len = 2;
    commit.rank = 6;
    commit.page = 1;
    commit.pageIdx = 1;
    commit.pageSize = 5;
    commit.type = "pinyin";
    commit.keys.push_back(
        {0, "n", std::string("n"), std::nullopt, std::nullopt, ""});
    commit.keys.push_back(
        {50, "i", std::string("ni"), std::nullopt, std::nullopt, ""});
    commit.keys.push_back(
        {120, "Page_Down", std::nullopt, std::nullopt, 1, "page"});
    commit.keys.push_back({200, "2", std::nullopt, std::nullopt, 1, "select"});
    commit.keysTruncated = true;
    commit.snapshots.push_back(
        {120,
         "after_page",
         "ni",
         1,
         {{"拟", "pinyin", -4.1F, false}, {"泥", "pinyin", -4.8F, false}}});
    logger.logCommit(commit);

    const auto lines = readLines(logPath);
    FCITX_ASSERT(lines.size() == 1);
    FCITX_ASSERT(
        lines[0].find("\"keys\":[{\"dt\":0,\"k\":\"n\",\"py\":\"n\"}") !=
        std::string::npos);
    FCITX_ASSERT(lines[0].find("\"pg\":1,\"act\":\"page\"") !=
                 std::string::npos);
    FCITX_ASSERT(lines[0].find("\"keys_truncated\":true") != std::string::npos);
    FCITX_ASSERT(
        lines[0].find("\"snapshots\":[{\"dt\":120,\"reason\":\"after_page\"") !=
        std::string::npos);
    FCITX_ASSERT(lines[0].find("\"t\":\"拟\"") != std::string::npos);
}

void testConfigEventFields(const std::filesystem::path &baseDir) {
    const auto logPath = baseDir / "config" / "diagnostic.jsonl";
    AccuracyLogger logger(logPath);
    logger.configure(true, 65536, false);

    DiagnosticConfigEvent cfg;
    cfg.buildCommit = "195f4e6";
    cfg.shuangpin = "Xiaohe";
    cfg.pageSize = 7;
    cfg.partialFinal = true;
    cfg.correction = "None";
    cfg.fuzzyFlags = {"VE_UE", "PartialFinal"};
    cfg.fuzzyEn = true;
    cfg.fuzzyEnPromote = true;
    cfg.fuzzyEnMinLen = 4;
    cfg.adaptiveEn = true;
    cfg.adaptiveEnThreshold = 3;
    cfg.symbolsEnabled = false;
    cfg.shuangpinTypoCorrection = true;
    cfg.cloudEn = true;
    cfg.cloudIdx = 2;
    cfg.nbest = 1;
    logger.logConfig(cfg);

    DiagnosticConfigEvent fallbackCfg;
    fallbackCfg.shuangpin = "Ziranma";
    fallbackCfg.symbolsEnabled = true;
    fallbackCfg.shuangpinTypoCorrection = false;
    logger.logConfig(fallbackCfg);

    const auto lines = readLines(logPath);
    FCITX_ASSERT(lines.size() == 2);
    FCITX_ASSERT(lines[0].find("\"ev\":\"config\"") != std::string::npos);
    FCITX_ASSERT(lines[0].find("\"build_commit\":\"195f4e6\"") !=
                 std::string::npos);
    FCITX_ASSERT(lines[0].find("\"symbols_enabled\":false") !=
                 std::string::npos);
    FCITX_ASSERT(lines[0].find("\"shuangpin_typo_correction\":true") !=
                 std::string::npos);
    FCITX_ASSERT(lines[1].find("\"build_commit\":\"unknown\"") !=
                 std::string::npos);
    FCITX_ASSERT(lines[1].find("\"symbols_enabled\":true") !=
                 std::string::npos);
    FCITX_ASSERT(lines[1].find("\"shuangpin_typo_correction\":false") !=
                 std::string::npos);
}

} // namespace

int main() {
    const std::filesystem::path baseDir =
        std::filesystem::path(TESTING_BINARY_DIR) / "accuracylogger_test";
    std::error_code ec;
    std::filesystem::remove_all(baseDir, ec);

    testJsonEscaping();
    testDisabledWritesNothing(baseDir);
    testPermissionsAndRotation(baseDir);
    testRedactionMode(baseDir);
    testKeyTraceAndSnapshots(baseDir);
    testConfigEventFields(baseDir);

    std::filesystem::remove_all(baseDir, ec);
    return 0;
}
