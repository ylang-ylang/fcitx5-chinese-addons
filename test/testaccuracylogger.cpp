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
    const auto id = logger.logCommit(commit);
    FCITX_ASSERT(id == 1);

    DiagnosticPostBsEvent postBs;
    postBs.commitId = id;
    postBs.recentCommits.push_back({id, "mimici", "秘密词", 3, 1000});
    postBs.bsCount = 3;
    postBs.firstBsMs = 450;
    postBs.spanMs = 200;
    postBs.closedBy = "retype";
    postBs.app = "firefox";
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
    FCITX_ASSERT(lines[1].find("\"bs_count\":3") != std::string::npos);
    FCITX_ASSERT(lines[1].find(expectedHash) != std::string::npos);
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

    std::filesystem::remove_all(baseDir, ec);
    return 0;
}
