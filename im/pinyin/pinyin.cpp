/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */

#include "pinyin.h"

// Use relative path so we don't need import export target.
// We want to keep cloudpinyin logic but don't call it.
#include "../../modules/cloudpinyin/cloudpinyin_public.h"
#include "config.h"
#include "customphrase.h"
#include "notifications_public.h"
#include "pinyincandidate.h"
#include "pinyinhelper_public.h"
#include "punctuation_public.h"
#include "shuangpintypo.h"
#include "spell_public.h"
#include "workerthread.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/charutils.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/fdstreambuf.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/macros.h>
#include <fcitx-utils/misc.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx-utils/textformatflags.h>
#include <fcitx-utils/unixfd.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/action.h>
#include <fcitx/addoninstance.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/statusarea.h>
#include <fcitx/text.h>
#include <fcitx/userinterface.h>
#include <fcitx/userinterfacemanager.h>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <ios>
#include <istream>
#include <iterator>
#include <libime/core/historybigram.h>
#include <libime/core/languagemodel.h>
#include <libime/core/lattice.h>
#include <libime/core/triedictionary.h>
#include <libime/core/userlanguagemodel.h>
#include <libime/pinyin/pinyincontext.h>
#include <libime/pinyin/pinyincorrectionprofile.h>
#include <libime/pinyin/pinyindecoder.h>
#include <libime/pinyin/pinyindictionary.h>
#include <libime/pinyin/pinyinencoder.h>
#include <libime/pinyin/pinyinime.h>
#include <libime/pinyin/pinyinprediction.h>
#include <libime/pinyin/shuangpinprofile.h>
#include <list>
#include <memory>
#include <optional>
#include <ostream>
#include <quickphrase_public.h>
#include <ranges>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef FCITX_HAS_LUA
#include <luaaddon_public.h>
#endif

namespace fcitx {

namespace {

FCITX_DEFINE_LOG_CATEGORY(pinyin, "pinyin");

#define PINYIN_DEBUG() FCITX_LOGC(pinyin, Debug)
#define PINYIN_ERROR() FCITX_LOGC(pinyin, Error)

template <typename T>
std::unique_ptr<CandidateList>
predictCandidateList(PinyinEngine *engine, const std::vector<T> &words) {
    if (words.empty()) {
        return nullptr;
    }
    auto candidateList = std::make_unique<CommonCandidateList>();
    for (const auto &word : words) {
        if constexpr (std::is_same_v<T, std::string>) {
            candidateList->append<PinyinPredictCandidateWord>(engine, word);
        } else if constexpr (std::is_same_v<
                                 T,
                                 std::pair<std::string,
                                           libime::PinyinPredictionSource>>) {

            if (word.second == libime::PinyinPredictionSource::Model) {
                candidateList->append<PinyinPredictCandidateWord>(engine,
                                                                  word.first);
            } else if (word.second ==
                       libime::PinyinPredictionSource::Dictionary) {
                candidateList->append<PinyinPredictDictCandidateWord>(
                    engine, word.first);
            }
        }
    }
    candidateList->setSelectionKey(engine->selectionKeys());
    candidateList->setPageSize(*engine->config().pageSize);
    if (!candidateList->empty()) {
        candidateList->setGlobalCursorIndex(0);
    }
    return candidateList;
}

std::tuple<bool, int> englishNess(const std::string &input, bool sp) {
    const auto pys = stringutils::split(input, " ");
    constexpr int fullWeight = -2;
    constexpr int shortWeight = 3;
    constexpr int invalidWeight = 6;
    constexpr int defaultWeight = shortWeight;
    int weight = 0;
    if (std::ranges::any_of(input, charutils::isupper)) {
        return {true,
                std::max<size_t>(1, ((invalidWeight * pys.size()) + 7) / 10)};
    }

    for (const auto &py : pys) {
        if (sp) {
            if (py.size() == 2) {
                weight += fullWeight / 2;
            } else {
                weight += invalidWeight;
            }
        } else {
            if (py == "ng") {
                weight += fullWeight;
            } else {
                auto firstChr = py[0];
                if (firstChr == '\'') {
                    return {false, 0};
                }
                if (firstChr == 'i' || firstChr == 'u' || firstChr == 'v') {
                    weight += invalidWeight;
                } else if (py.size() <= 2) {
                    weight += shortWeight;
                } else if (py.find_first_of("aeiou") != std::string::npos) {
                    weight += fullWeight;
                } else {
                    weight += defaultWeight;
                }
            }
        }
    }

    if (weight < 0) {
        return {false, 0};
    }
    return {false, (weight + 7) / 10};
}

bool isAsciiEnglishWord(std::string_view input) {
    return !input.empty() && std::ranges::all_of(input, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
    });
}

std::string lowercaseAscii(std::string_view input) {
    std::string result;
    result.reserve(input.size());
    for (const auto character : input) {
        const auto byte = static_cast<unsigned char>(character);
        result.push_back(byte >= 'A' && byte <= 'Z'
                             ? static_cast<char>(byte - 'A' + 'a')
                             : character);
    }
    return result;
}

bool isAsciiEnglishPhraseCharacter(char character) {
    const auto byte = static_cast<unsigned char>(character);
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
           character == '\'' || character == '-';
}

// This bounded optimal-string-alignment distance is only used to reject
// implausible dictionary hints when fuzzy English is explicitly enabled.
// Adjacent transpositions count as one edit. The spell addon remains
// responsible for producing and ordering the native hints.
size_t boundedEditDistance(std::string_view lhs, std::string_view rhs,
                           size_t limit) {
    if (lhs.size() > rhs.size() + limit || rhs.size() > lhs.size() + limit) {
        return limit + 1;
    }

    std::vector<size_t> previousPrevious(rhs.size() + 1);
    std::vector<size_t> previous(rhs.size() + 1);
    std::vector<size_t> current(rhs.size() + 1);
    for (size_t i = 0; i <= rhs.size(); i++) {
        previous[i] = i;
    }

    for (size_t i = 1; i <= lhs.size(); i++) {
        current[0] = i;
        size_t rowMinimum = current[0];
        for (size_t j = 1; j <= rhs.size(); j++) {
            current[j] =
                std::min({previous[j] + 1, current[j - 1] + 1,
                          previous[j - 1] + (lhs[i - 1] != rhs[j - 1])});
            if (i > 1 && j > 1 && lhs[i - 1] == rhs[j - 2] &&
                lhs[i - 2] == rhs[j - 1]) {
                current[j] = std::min(current[j], previousPrevious[j - 2] + 1);
            }
            rowMinimum = std::min(rowMinimum, current[j]);
        }
        if (rowMinimum > limit) {
            return limit + 1;
        }
        previousPrevious.swap(previous);
        previous.swap(current);
    }
    return previous[rhs.size()];
}

bool isCompleteFullPinyinCode(std::string_view input) {
    if (input.empty()) {
        return false;
    }
    const size_t n = input.size();
    std::vector<bool> dp(n + 1, false);
    dp[0] = true;
    for (size_t i = 0; i < n; ++i) {
        if (!dp[i]) {
            continue;
        }
        const size_t maxLen = std::min<size_t>(6, n - i);
        for (size_t len = 1; len <= maxLen; ++len) {
            if (dp[i + len]) {
                continue;
            }
            const auto syls = libime::PinyinEncoder::stringToSyllables(
                input.substr(i, len), libime::PinyinFuzzyFlag::None);
            const bool validComplete =
                std::ranges::any_of(syls, [](const auto &entry) {
                    return std::ranges::any_of(
                        entry.second, [&](const auto &finalEntry) {
                            const auto final = finalEntry.first;
                            return final != libime::PinyinFinal::Invalid &&
                                   !libime::PinyinEncoder::isFinalLetter(
                                       final) &&
                                   libime::PinyinEncoder::isValidInitialFinal(
                                       entry.first, final);
                        });
                });
            if (validComplete) {
                dp[i + len] = true;
            }
        }
    }
    return dp[n];
}

int64_t monotonicNowMs() {
    return static_cast<int64_t>(now(CLOCK_MONOTONIC) / 1000);
}

std::unique_ptr<libime::PinyinContext> makePinyinContext(libime::PinyinIME *ime,
                                                         bool useShuangpin) {
    auto ctx = std::make_unique<libime::PinyinContext>(ime);
    ctx->setMaxSentenceLength(35);
    ctx->setUseShuangpin(useShuangpin);
    return ctx;
}

bool hasUniqueNearEnglish(std::string_view input,
                          const std::vector<std::string> &results) {
    const auto normalizedInput = lowercaseAscii(input);
    const size_t limit = input.size() >= 8 ? 2 : 1;
    size_t bestDistance = limit + 1;
    size_t bestCount = 0;
    for (const auto &result : results) {
        const auto normalizedResult = lowercaseAscii(result);
        const auto distance =
            boundedEditDistance(normalizedInput, normalizedResult, limit);
        if (distance > limit) {
            continue;
        }
        if (distance < bestDistance) {
            bestDistance = distance;
            bestCount = 1;
        } else if (distance == bestDistance) {
            bestCount++;
        }
    }
    return bestDistance <= limit && bestCount == 1;
}

bool isStroke(const std::string &input) {
    static const std::unordered_set<char> py{'h', 'p', 's', 'z', 'n'};
    return std::all_of(input.begin(), input.end(),
                       [](char c) { return py.count(c); });
}

std::string getEncodedPinyin(const libime::SentenceResult &result) {
    std::string encodedPinyin;
    bool validPinyin = std::all_of(
        result.sentence().begin(), result.sentence().end(),
        [](const libime::LatticeNode *node) {
            if (node->word().empty()) {
                return true;
            }
            const auto *pinyinNode =
                static_cast<const libime::PinyinLatticeNode *>(node);
            return !pinyinNode->encodedPinyin().empty() &&
                   pinyinNode->encodedPinyin().size() % 2 == 0;
        });
    if (validPinyin) {
        for (const auto *node : result.sentence()) {
            const auto *pinyinNode =
                static_cast<const libime::PinyinLatticeNode *>(node);
            encodedPinyin.insert(encodedPinyin.end(),
                                 pinyinNode->encodedPinyin().begin(),
                                 pinyinNode->encodedPinyin().end());
        }
    }
    return encodedPinyin;
}

std::optional<int> selectCharFromCandidateIndex(const Key &key,
                                                PinyinEngineConfig &config) {
    if (key.check(*config.selectLastCharFromPhrase)) {
        return -1;
    }
    if (int idx = key.keyListIndex(*config.selectCharFromPhrase); idx >= 0) {
        return idx;
    }
    return std::nullopt;
}

std::string shuangpinProfileName(ShuangpinProfileEnum profile) {
    switch (profile) {
    case ShuangpinProfileEnum::Ziranma:
        return "Ziranma";
    case ShuangpinProfileEnum::MS:
        return "MS";
    case ShuangpinProfileEnum::Ziguang:
        return "Ziguang";
    case ShuangpinProfileEnum::ABC:
        return "ABC";
    case ShuangpinProfileEnum::Zhongwenzhixing:
        return "Zhongwenzhixing";
    case ShuangpinProfileEnum::PinyinJiajia:
        return "PinyinJiajia";
    case ShuangpinProfileEnum::Xiaohe:
        return "Xiaohe";
    case ShuangpinProfileEnum::GB:
        return "GB";
    case ShuangpinProfileEnum::Custom:
        return "Custom";
    }
    return "Unknown";
}

std::string correctionLayoutName(CorrectionLayout layout) {
    switch (layout) {
    case CorrectionLayout::None:
        return "None";
    case CorrectionLayout::Qwerty:
        return "Qwerty";
    }
    return "None";
}

std::vector<std::string> fuzzyFlagNames(libime::PinyinFuzzyFlags flags) {
    std::vector<std::string> result;
    const std::pair<libime::PinyinFuzzyFlag, const char *> table[] = {
        {libime::PinyinFuzzyFlag::VE_UE, "VE_UE"},
        {libime::PinyinFuzzyFlag::CommonTypo, "CommonTypo"},
        {libime::PinyinFuzzyFlag::AdvancedTypo, "AdvancedTypo"},
        {libime::PinyinFuzzyFlag::Letter, "Letter"},
        {libime::PinyinFuzzyFlag::Inner, "Inner"},
        {libime::PinyinFuzzyFlag::InnerShort, "InnerShort"},
        {libime::PinyinFuzzyFlag::PartialFinal, "PartialFinal"},
        {libime::PinyinFuzzyFlag::PartialSp, "PartialSp"},
        {libime::PinyinFuzzyFlag::V_U, "V_U"},
        {libime::PinyinFuzzyFlag::AN_ANG, "AN_ANG"},
        {libime::PinyinFuzzyFlag::EN_ENG, "EN_ENG"},
        {libime::PinyinFuzzyFlag::IAN_IANG, "IAN_IANG"},
        {libime::PinyinFuzzyFlag::IN_ING, "IN_ING"},
        {libime::PinyinFuzzyFlag::U_OU, "U_OU"},
        {libime::PinyinFuzzyFlag::UAN_UANG, "UAN_UANG"},
        {libime::PinyinFuzzyFlag::C_CH, "C_CH"},
        {libime::PinyinFuzzyFlag::F_H, "F_H"},
        {libime::PinyinFuzzyFlag::L_N, "L_N"},
        {libime::PinyinFuzzyFlag::L_R, "L_R"},
        {libime::PinyinFuzzyFlag::S_SH, "S_SH"},
        {libime::PinyinFuzzyFlag::Z_ZH, "Z_ZH"},
        {libime::PinyinFuzzyFlag::Correction, "Correction"},
    };
    for (const auto &[flag, name] : table) {
        if (flags.test(flag)) {
            result.emplace_back(name);
        }
    }
    return result;
}

int64_t fileSizeOrZero(const std::filesystem::path &path) {
    if (path.empty()) {
        return 0;
    }
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        return 0;
    }
    return static_cast<int64_t>(sz);
}

struct ClassifiedCandidate {
    std::string type;
    bool forceFirst = false;
    bool isCustom = false;
};

ClassifiedCandidate classifyCandidate(const CandidateWord &candidate) {
    if (const auto *py =
            dynamic_cast<const PinyinCandidateWord *>(&candidate)) {
        return {"pinyin", py->forceFirst(), py->isCustomPhrase()};
    }
    if (const auto *cp =
            dynamic_cast<const CustomPhraseCandidateWord *>(&candidate)) {
        return {"custom_phrase", cp->forceFirst(), true};
    }
    if (const auto *cloud =
            dynamic_cast<const CustomCloudPinyinCandidateWord *>(&candidate)) {
        return {"cloud", cloud->forceFirst(), false};
    }
    if (dynamic_cast<const CloudPinyinCandidateWord *>(&candidate)) {
        return {"cloud", false, false};
    }
    if (const auto *sp = dynamic_cast<const SpellCandidateWord *>(&candidate)) {
        return {"spell", sp->forceFirst(), false};
    }
    if (const auto *spTypo =
            dynamic_cast<const ShuangpinCorrectionCandidateWord *>(
                &candidate)) {
        return {"shuangpin_typo", spTypo->forceFirst(), false};
    }
    if (const auto *st =
            dynamic_cast<const StrokeCandidateWord *>(&candidate)) {
        return {"stroke", st->forceFirst(), false};
    }
    if (dynamic_cast<const SymbolCandidateWord *>(&candidate)) {
        return {"symbol", false, false};
    }
    if (dynamic_cast<const LuaCandidateWord *>(&candidate)) {
        return {"lua", false, false};
    }
    if (dynamic_cast<const EnglishExpansionCandidateWord *>(&candidate)) {
        return {"en_expand", false, false};
    }
    if (dynamic_cast<const ChineseEnglishCandidateWord *>(&candidate)) {
        return {"zh_en", false, false};
    }
    if (dynamic_cast<const EnglishPhraseWordCandidateWord *>(&candidate) ||
        dynamic_cast<const EnglishPhraseCompletionCandidateWord *>(
            &candidate)) {
        return {"en_phrase", false, false};
    }
    if (dynamic_cast<const PinyinPredictCandidateWord *>(&candidate) ||
        dynamic_cast<const PinyinPredictDictCandidateWord *>(&candidate)) {
        return {"predict", false, false};
    }
    return {"other", false, false};
}

} // namespace

PinyinState::PinyinState(PinyinEngine *engine)
    : context_(makePinyinContext(engine->ime(), false)) {}

void PinyinEngine::flushPendingLearn(InputContext *inputContext) const {
    if (!inputContext) {
        return;
    }
    flushPendingLearn(inputContext->propertyFor(&factory_));
}

void PinyinEngine::flushPendingLearn(PinyinState *state) const {
    if (!state) {
        return;
    }
    if (state->pendingLearnContext_) {
        if (state->pendingLearnContext_->selected()) {
            state->pendingLearnContext_->learn();
        }
        state->pendingLearnContext_.reset();
    }
    if (state->pendingCloudLearn_) {
        try {
            if (!state->pendingCloudLearn_->dictPinyin.empty() &&
                !state->pendingCloudLearn_->dictWord.empty()) {
                ime_->dict()->addWord(libime::PinyinDictionary::UserDict,
                                      state->pendingCloudLearn_->dictPinyin,
                                      state->pendingCloudLearn_->dictWord);
            }
            if (!state->pendingCloudLearn_->historyWords.empty()) {
                ime_->model()->history().addWithCode(
                    state->pendingCloudLearn_->historyWords);
            }
        } catch (const std::exception &e) {
            PINYIN_DEBUG() << "Failed to flush cloudpinyin learn: " << e.what();
        }
        state->pendingCloudLearn_.reset();
    }
    state->pendingLearnTimestampMs_ = 0;
    state->pendingLearnPrevContextWords_.clear();
}

void PinyinEngine::discardPendingLearn(PinyinState *state,
                                       bool restoreContextWords) const {
    if (!state) {
        return;
    }
    state->pendingLearnContext_.reset();
    state->pendingCloudLearn_.reset();
    state->pendingLearnTimestampMs_ = 0;
    if (restoreContextWords) {
        if (*config_.keepCurrentContext &&
            !state->pendingLearnPrevContextWords_.empty()) {
            state->context().setContextWordsWithPinyin(
                state->pendingLearnPrevContextWords_);
        } else {
            state->context().clearContextWords();
        }
    }
    state->pendingLearnPrevContextWords_.clear();
}

void PinyinEngine::initPredict(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    // clear state no matter what.
    state->predictWords_.reset();
    auto &context = state->context();
    auto lmState = context.state();
    auto selected = context.selectedWordsWithPinyin();
    if (*config_.keepCurrentContext) {
        context.appendContextWordsWithPinyin(context.selectedWordsWithPinyin());
    }
    if (selected.empty()) {
        return;
    }
    if (!*config_.predictionEnabled) {
        return;
    }

    const auto selectPinyin = context.selectedWordsWithPinyin();

    auto words =
        prediction_.predict(lmState, selected, *config_.predictionSize);
    if (auto candidateList = predictCandidateList(this, words)) {
        auto &inputPanel = inputContext->inputPanel();
        state->predictWords_ = std::move(selected);
        inputPanel.setCandidateList(std::move(candidateList));
    } else {
        return;
    }
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

void PinyinEngine::updatePredict(InputContext *inputContext) {
    inputContext->inputPanel().reset();

    auto *state = inputContext->propertyFor(&factory_);
    assert(state->predictWords_.has_value());
    if (*config_.keepCurrentContext) {
        state->context().setContextWordsWithPinyin(*state->predictWords_);
    }
    auto words =
        prediction_.predict(ime_->model()->nullState(), *state->predictWords_,
                            *config_.predictionSize);
    if (auto candidateList = predictCandidateList(this, words)) {
        auto &inputPanel = inputContext->inputPanel();
        inputPanel.setCandidateList(std::move(candidateList));
    } else {
        // Clear if we can't do predict.
        // This help other code to detect whether we are in predict.
        state->predictWords_.reset();
    }
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

#ifdef FCITX_HAS_LUA
std::vector<std::string>
PinyinEngine::luaCandidateTrigger(InputContext *ic,
                                  const std::string &candidateString) {
    std::vector<std::string> result;
    RawConfig arg;
    arg.setValue(candidateString);
    auto ret = imeapi()->call<ILuaAddon::invokeLuaFunction>(
        ic, "candidateTrigger", arg);
    const auto *length = ret.valueByPath("Length");
    try {
        if (length) {
            auto n = std::stoi(*length);
            for (int i = 0; i < n; i++) {
                const auto *candidate = ret.valueByPath(std::to_string(i));
                if (candidate && !candidate->empty()) {
                    result.push_back(*candidate);
                }
            }
        }
    } catch (...) {
    }
    return result;
}
#endif

std::pair<Text, Text> PinyinEngine::preedit(InputContext *inputContext) const {
    auto *state = inputContext->propertyFor(&factory_);
    PreeditMode mode =
        inputContext->capabilityFlags().test(CapabilityFlag::Preedit)
            ? *config_.preeditMode
            : PreeditMode::No;
    // Use const ref to avoid accidentally change anything.
    const auto &context = state->context();
    auto preeditWithCursor = context.preeditWithCursor();
    // client preedit can be empty/pinyin/preview depends on config
    Text clientPreedit;
    Text preedit;
    switch (mode) {
    case PreeditMode::ComposingPinyin:
        if (*config_.preeditCursorPositionAtBeginning) {
            clientPreedit.append(
                preeditWithCursor.first.substr(0, preeditWithCursor.second),
                {TextFormatFlag::HighLight, TextFormatFlag::Underline});
            clientPreedit.append(
                preeditWithCursor.first.substr(preeditWithCursor.second),
                TextFormatFlag::Underline);
            clientPreedit.setCursor(0);
        } else {
            clientPreedit.append(preeditWithCursor.first,
                                 TextFormatFlag::Underline);
            clientPreedit.setCursor(preeditWithCursor.second);
        }
        break;
    case PreeditMode::CommitPreview:
        clientPreedit.append(context.sentence(), TextFormatFlag::Underline);
        if (*config_.preeditCursorPositionAtBeginning) {
            clientPreedit.setCursor(0);
        } else {
            clientPreedit.setCursor(context.selectedSentence().size());
        }
        [[fallthrough]];
    case PreeditMode::No:
        preedit.append(preeditWithCursor.first);
        preedit.setCursor(preeditWithCursor.second);
        break;
    }
    return {std::move(clientPreedit), std::move(preedit)};
}

std::string
PinyinEngine::preeditCommitString(InputContext *inputContext) const {
    auto *state = inputContext->propertyFor(&factory_);
    // Use const ref to avoid accidentally change anything.
    const auto &context = state->context();

    const auto &userInput = context.userInput();
    const auto selectedLength = context.selectedLength();

    return context.selectedSentence() +
           userInput.substr(selectedLength,
                            userInput.length() - selectedLength);
}

void PinyinEngine::updatePreedit(InputContext *inputContext) const {
    auto &inputPanel = inputContext->inputPanel();
    auto [clientPreedit, preedit] = this->preedit(inputContext);
    inputPanel.setClientPreedit(clientPreedit);
    inputPanel.setPreedit(preedit);
}

void PinyinEngine::updatePuncPreedit(InputContext *inputContext) const {
    auto candidateList = inputContext->inputPanel().candidateList();

    if (inputContext->capabilityFlags().test(CapabilityFlag::Preedit)) {
        if (candidateList->cursorIndex() >= 0) {
            Text preedit;

            const auto &candidate =
                candidateList->candidate(candidateList->cursorIndex());
            if (const auto *puncCandidate =
                    dynamic_cast<const PinyinPunctuationCandidateWord *>(
                        &candidate)) {
                preedit.append(puncCandidate->word());
            }

            preedit.setCursor(preedit.textLength());
            inputContext->inputPanel().setClientPreedit(preedit);
        }
        inputContext->updatePreedit();
    }
}

void PinyinEngine::updatePuncCandidate(
    InputContext *inputContext, const std::string &original,
    const std::vector<std::string> &candidates) const {
    inputContext->inputPanel().reset();
    auto *state = inputContext->propertyFor(&factory_);
    auto puncCandidateList = std::make_unique<CommonCandidateList>();
    puncCandidateList->setPageSize(*config_.pageSize);
    puncCandidateList->setCursorPositionAfterPaging(
        CursorPositionAfterPaging::ResetToFirst);
    for (const auto &result : candidates) {
        puncCandidateList->append<PinyinPunctuationCandidateWord>(
            this, result, original == result);
    }
    puncCandidateList->setCursorIncludeUnselected(false);
    puncCandidateList->setCursorKeepInSamePage(false);
    puncCandidateList->setGlobalCursorIndex(0);
    puncCandidateList->setSelectionKey(selectionKeys_);
    state->mode_ = PinyinMode::Punctuation;
    inputContext->inputPanel().setCandidateList(std::move(puncCandidateList));
    updatePuncPreedit(inputContext);
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

void PinyinEngine::updateUI(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    if (state->chineseEnglishMode_ || state->englishExpansionMode_) {
        return;
    }
    if (state->mode_ == PinyinMode::EnglishPhrase) {
        updateEnglishPhraseUI(inputContext);
        return;
    }
    if (state->mode_ == PinyinMode::StrokeFilter) {
        resetStroke(inputContext);
    }
    inputContext->inputPanel().reset();
    // Use const ref to avoid accidentally change anything.
    const auto &context = state->context();
    if (context.selected()) {
        flushPendingLearn(state);
        auto sentence = context.sentence();
        const bool sensitive = inputContext->capabilityFlags().testAny(
            CapabilityFlag::PasswordOrSensitive);
        const auto prevContextWords = context.contextWordsWithPinyin();
        if (accuracyLogger_.enabled()) {
            if (sensitive) {
                state->diag_.clearAll();
            } else {
                DiagnosticCommitEvent ev;
                ev.app = inputContext->program();
                ev.shuangpin = context.useShuangpin();
                ev.raw = context.userInput();
                ev.seg =
                    !state->diag_.initialSeg.empty()
                        ? state->diag_.initialSeg
                        : context.preedit(libime::PinyinPreeditMode::RawText);
                ev.text = sentence;
                ev.len = AccuracyLogger::utf8Length(sentence);
                ev.pageSize = *config_.pageSize;
                ev.pageTurns = state->diag_.pageTurns;
                ev.cursorMoves = state->diag_.cursorMoves;
                ev.preeditBs = state->diag_.preeditBs;
                ev.preeditUnselect = state->diag_.preeditUnselect;
                ev.preeditEdits = state->diag_.preeditEdits;
                ev.learned = !sensitive;
                ev.retypeOf = state->diag_.pendingRetypeOf;
                ev.trigger = state->diag_.pendingTrigger.empty()
                                 ? "click"
                                 : state->diag_.pendingTrigger;

                const auto &segs = state->diag_.segments;
                ev.segments = std::max<int>(1, static_cast<int>(segs.size()));
                if (!segs.empty()) {
                    const DiagnosticSegmentRecord *primary = &segs.front();
                    for (const auto &seg : segs) {
                        if (seg.rank > primary->rank) {
                            primary = &seg;
                        }
                    }
                    ev.rank = primary->rank;
                    ev.page = primary->page;
                    ev.pageIdx = primary->pageIdx;
                    ev.type = primary->type;
                    ev.forceFirst = primary->forceFirst;
                    ev.isCustom = primary->isCustom;
                    ev.topK = primary->topK;
                    if (segs.size() > 1) {
                        ev.segs = segs;
                    }
                } else {
                    ev.type = "other";
                }
                emitDiagnosticCommit(inputContext, std::move(ev));
            }
        }
        inputContext->commitString(sentence);
        inputContext->updatePreedit();
        inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
        initPredict(inputContext);
        if (!sensitive) {
            const bool useSp = state->context().useShuangpin();
            auto nextContextWords = state->context().contextWordsWithPinyin();
            state->pendingLearnContext_ = std::move(state->context_);
            state->pendingLearnTimestampMs_ = monotonicNowMs();
            state->pendingLearnPrevContextWords_ = prevContextWords;
            state->context_ = makePinyinContext(ime_.get(), useSp);
            if (*config_.keepCurrentContext && !nextContextWords.empty()) {
                state->context_->setContextWordsWithPinyin(nextContextWords);
            }
        } else {
            state->context().clear();
        }
        state->diag_.resetComposition();
        return;
    }
    state->diag_.pendingTrigger.clear();

    do {
        if (context.userInput().empty()) {
            break;
        }
        // Update Preedit.
        updatePreedit(inputContext);
        auto &inputPanel = inputContext->inputPanel();
        // Update candidate
        const auto &pinyinCandidates = context.candidatesToCursor();
        if (pinyinCandidates.empty()) {
            break;
        }

        // Setup candidate list.
        auto candidateList = std::make_unique<CommonCandidateList>();
        candidateList->setPageSize(*config_.pageSize);
        candidateList->setCursorPositionAfterPaging(
            CursorPositionAfterPaging::ResetToFirst);

        // Precompute some values.
        const auto selectedLength = context.selectedLength();
        const auto selectedSentence = context.selectedSentence();

        const bool fullResult = (context.cursor() == context.size() ||
                                 context.cursor() == context.selectedLength());

        const auto pyLength = context.cursor() > selectedLength
                                  ? context.cursor() - selectedLength
                                  : std::string::npos;
        const auto pyBeforeCursor =
            context.userInput().substr(selectedLength, pyLength);

        std::unordered_map<std::string,
                           std::unique_ptr<PinyinAbstractCandidateWord>>
            customCandidateMap;

        /// Create custom phrase candidate {{{
        do {
            const auto *results = customPhrase_.lookup(pyBeforeCursor);
            if (!results) {
                break;
            }
            for (const auto &result : *results) {
                if (result.order() <= 0) {
                    continue;
                }
                auto phrase =
                    result.evaluate([this, inputContext](std::string_view key) {
                        return evaluateCustomPhrase(inputContext, key);
                    });
                if (customCandidateMap.contains(phrase)) {
                    continue;
                }
                std::string customPhrase =
                    result.isDynamic() ? result.value() : phrase;
                const auto order = CandidateOrder{result.order() - 1,
                                                  customCandidateMap.size()};
                customCandidateMap.emplace(
                    phrase, std::make_unique<CustomPhraseCandidateWord>(
                                this, pyBeforeCursor.size(), order, phrase,
                                std::move(customPhrase),
                                englishTranslationComment(phrase)));
            }
        } while (false);
        /// }}}

        /// Create cloud candidate. {{{
        if (*config_.cloudPinyinEnabled && cloudpinyin() &&
            !inputContext->capabilityFlags().testAny(
                CapabilityFlag::PasswordOrSensitive) &&
            fullResult) {
            using namespace std::placeholders;
            auto fullPinyin = context.useShuangpin()
                                  ? context.candidateFullPinyin(0)
                                  : context.userInput().substr(selectedLength);
            auto cand = std::make_unique<CustomCloudPinyinCandidateWord>(
                this, fullPinyin, selectedSentence, inputContext,
                [this](InputContext *ic, const std::string &selected,
                       const std::string &word) {
                    cloudPinyinSelected(ic, selected, word);
                },
                CandidateOrder{*config_.cloudPinyinIndex - 1,
                               customCandidateMap.size()});
            if (!cand->filled() ||
                (!cand->word().empty() &&
                 !customCandidateMap.contains(cand->word()) &&
                 !context.candidatesToCursorSet().contains(cand->word()))) {
                customCandidateMap.emplace(cand->word(), std::move(cand));
            }
        }
        /// }}}

        /// Create spell and shuangpin typo candidates {{{
        auto [parsedPy, parsedPyCursor] = state->context().preeditWithCursor(
            libime::PinyinPreeditMode::RawText);
        const auto [hasUpper, engNess] =
            englishNess(parsedPy, context.useShuangpin());
        const auto shuangpinProfile = ime_->shuangpinProfile();
        const bool completeShuangpinCode =
            context.useShuangpin() && shuangpinProfile &&
            isCompleteShuangpinCode(pyBeforeCursor, *shuangpinProfile);
        const bool completeFullPinyinCode =
            !context.useShuangpin() && !pinyinCandidates.empty() &&
            pinyinCandidates.front().sentence().back()->to()->index() ==
                pyBeforeCursor.size() &&
            isCompleteFullPinyinCode(pyBeforeCursor);
        const bool eligibleEnglishInput =
            fullResult && !hasUpper &&
            !customCandidateMap.contains(pyBeforeCursor) &&
            isAsciiEnglishWord(pyBeforeCursor);
        const bool adaptiveEnglish =
            eligibleEnglishInput && learnedEnglishPreference(pyBeforeCursor);
        const bool canUseFuzzyEnglish =
            eligibleEnglishInput && *config_.fuzzyEnglishEnabled &&
            pyBeforeCursor.size() >=
                static_cast<size_t>(*config_.fuzzyEnglishMinLength);
        const bool useEnglishPolicy = canUseFuzzyEnglish || adaptiveEnglish;
        const bool requestEnglish = useEnglishPolicy && !engNess;

        std::vector<std::string> spellResults;
        const auto normalizedInput = lowercaseAscii(pyBeforeCursor);
        bool hasExactEnglish = false;
        size_t spellCandidateLimit = 0;

        if (*config_.spellEnabled && spell() &&
            parsedPyCursor >= selectedSentence.size() &&
            selectedLength <= context.cursor() && (engNess || requestEnglish)) {
            spellCandidateLimit =
                useEnglishPolicy
                    ? static_cast<size_t>(*config_.fuzzyEnglishMaxCandidates)
                    : static_cast<size_t>(engNess);
            // Fetch a few extra hints so confidence is not inferred from a
            // result list truncated to one configured candidate.
            const auto spellLimit =
                useEnglishPolicy ? std::max<size_t>(spellCandidateLimit + 1, 5)
                                 : spellCandidateLimit;
            spellResults = spell()->call<ISpell::hintWithProvider>(
                "en", SpellProvider::Custom, pyBeforeCursor, spellLimit);

            if (useEnglishPolicy) {
                const size_t maxDistance = pyBeforeCursor.size() >= 8 ? 2 : 1;
                std::erase_if(spellResults, [&](const auto &result) {
                    return boundedEditDistance(normalizedInput,
                                               lowercaseAscii(result),
                                               maxDistance) > maxDistance;
                });
            }

            hasExactEnglish =
                std::ranges::any_of(spellResults, [&](const auto &result) {
                    return lowercaseAscii(result) == normalizedInput;
                });

            // Our hint doesn't work well with mixed case, so, always put a
            // word as is.
            if (hasUpper && !pyBeforeCursor.empty()) {
                if (std::find(spellResults.begin(), spellResults.end(),
                              pyBeforeCursor) == spellResults.end()) {
                    if (!charutils::isupper(pyBeforeCursor[0])) {
                        spellResults.insert(spellResults.begin(),
                                            pyBeforeCursor);
                    } else {
                        spellResults.push_back(pyBeforeCursor);
                    }
                }
            }
        }

        const bool upperPromotion = hasUpper && hasExactEnglish;
        const bool adaptivePromotion =
            adaptiveEnglish && hasExactEnglish && !completeShuangpinCode;

        const bool isLowerAsciiInput =
            !pyBeforeCursor.empty() &&
            std::ranges::all_of(pyBeforeCursor,
                                [](char c) { return c >= 'a' && c <= 'z'; });
        std::vector<ShuangpinTypoCandidate> shuangpinCorrections;
        if (*config_.shuangpinTypoCorrectionEnabled && context.useShuangpin() &&
            *config_.shuangpinProfile == ShuangpinProfileEnum::Xiaohe &&
            shuangpinProfile && fullResult && pyBeforeCursor.size() >= 4 &&
            pyBeforeCursor.size() <= 12 && isLowerAsciiInput && !hasUpper &&
            !adaptivePromotion) {
            std::unordered_set<std::string> fullLengthWords;
            for (const auto &cand : pinyinCandidates) {
                if (!cand.sentence().empty() &&
                    cand.sentence().back()->to()->index() ==
                        pyBeforeCursor.size()) {
                    fullLengthWords.insert(cand.toString());
                }
            }
            const libime::SentenceResult *origBest =
                selectedLength == 0 && !pinyinCandidates.empty()
                    ? &pinyinCandidates.front()
                    : nullptr;
            shuangpinCorrections = findShuangpinTypoCorrections(
                ime_.get(), pyBeforeCursor, origBest, completeShuangpinCode,
                context.contextWordsWithPinyin(), &fullLengthWords);
        }
        const bool hasTop1ShuangpinCorrection =
            !shuangpinCorrections.empty() &&
            shuangpinCorrections.front().promoteTop1;

        const bool fuzzyPromotion =
            !spellResults.empty() && canUseFuzzyEnglish &&
            *config_.fuzzyEnglishPromote && !completeShuangpinCode &&
            !completeFullPinyinCode &&
            !(hasTop1ShuangpinCorrection && !hasExactEnglish) &&
            hasUniqueNearEnglish(pyBeforeCursor, spellResults);

        if (!shuangpinCorrections.empty() && !upperPromotion &&
            !adaptivePromotion && !(fuzzyPromotion && hasExactEnglish)) {
            for (const auto &corr : shuangpinCorrections) {
                if (customCandidateMap.contains(corr.word)) {
                    continue;
                }
                const size_t targetPos = corr.promoteTop1 ? 0 : 1;
                if (targetPos == 0 && fuzzyPromotion) {
                    continue;
                }
                const auto order =
                    CandidateOrder{targetPos, customCandidateMap.size()};
                customCandidateMap.emplace(
                    corr.word,
                    std::make_unique<ShuangpinCorrectionCandidateWord>(
                        this, corr.word, corr.encodedPinyin,
                        pyBeforeCursor.size(), order));
            }
        }

        if (!spellResults.empty()) {
            int position =
                (upperPromotion || adaptivePromotion || fuzzyPromotion)
                    ? 0
                    : (hasExactEnglish ? 1 : 3);
            if (useEnglishPolicy && spellResults.size() > spellCandidateLimit) {
                spellResults.resize(spellCandidateLimit);
            }
            bool firstSpellResult = true;
            bool forcedFirstAssigned = false;
            for (const auto &result : spellResults) {
                if (customCandidateMap.contains(result)) {
                    continue;
                }
                const bool exactMatch =
                    lowercaseAscii(result) == normalizedInput;
                const bool forceFirst =
                    (((adaptivePromotion || upperPromotion) && exactMatch &&
                      !forcedFirstAssigned) ||
                     (fuzzyPromotion && firstSpellResult));
                if (forceFirst) {
                    forcedFirstAssigned = true;
                }
                const auto order = CandidateOrder{
                    static_cast<size_t>(position++), customCandidateMap.size()};
                customCandidateMap.emplace(
                    result, std::make_unique<SpellCandidateWord>(
                                this, result, pyBeforeCursor.size(), order,
                                englishTranslationComment(result), forceFirst));
                firstSpellResult = false;
            }
        }
        /// }}}

        /// Create stroke candidate {{{
        if (*config_.strokeCandidateEnabled && pinyinhelper() &&
            context.selectedLength() == 0 && fullResult &&
            isStroke(context.userInput())) {
            int limit = (context.userInput().size() + 4) / 5;
            limit = std::min(limit, 3);
            auto results = pinyinhelper()->call<IPinyinHelper::lookupStroke>(
                context.userInput(), limit);

            int strokeCandsPos =
                *config_.pageSize - static_cast<int>(results.size());
            if (strokeCandsPos < 0) {
                strokeCandsPos = *config_.pageSize - 1;
            }
            for (auto &result : results) {
                utf8::getChar(result.first);
                auto py = pinyinhelper()->call<IPinyinHelper::lookup>(
                    utf8::getChar(result.first));
                auto pystr = stringutils::join(py, " ");
                customCandidateMap.try_emplace(
                    result.first,
                    std::make_unique<StrokeCandidateWord>(
                        this, result.first, pystr, context.userInput().size(),
                        CandidateOrder{strokeCandsPos++,
                                       customCandidateMap.size()}));
            }
        }
        /// }}}

        const auto candidateCompare = [](const auto &lhs, const auto &rhs) {
            if (lhs->forceFirst() != rhs->forceFirst()) {
                return lhs->forceFirst();
            }
            return lhs->sortOrder() < rhs->sortOrder();
        };

        // Save the middle point for inplace_merge.
        std::vector<std::unique_ptr<PinyinAbstractCandidateWord>> candidates;
        std::unordered_map<std::string, std::vector<PinyinCandidateWord *>>
            candidateSet;

        for (size_t idx = 0; idx < pinyinCandidates.size(); ++idx) {
            const auto &candidate = pinyinCandidates[idx];
            auto candidateString = candidate.toString();
            auto iter = customCandidateMap.find(candidateString);
            CandidateOrder order{idx, customCandidateMap.size()};
            if (iter != customCandidateMap.end()) {
                if (iter->second->selectLength() !=
                    candidate.sentence().back()->to()->index()) {
                    continue;
                }
                order = iter->second->sortOrder();
            }
            auto pinyinCandidate = std::make_unique<PinyinCandidateWord>(
                this, inputContext, Text(std::move(candidateString)),
                candidate.sentence().back()->to()->index(), idx, order);
            candidateSet[pinyinCandidate->text().toString()].push_back(
                pinyinCandidate.get());
            if (iter != customCandidateMap.end()) {
                if (dynamic_cast<CustomPhraseCandidateWord *>(
                        iter->second.get())) {
                    pinyinCandidate->setCustomPhrase();
                }
                iter->second = std::move(pinyinCandidate);
            } else {
                candidates.push_back(std::move(pinyinCandidate));
            }
        }
        for (const auto &[_, candidates] : candidateSet) {
            for (auto *candidate : candidates | std::views::drop(1)) {
                candidate->setPinyinInComment();
            }
        }
        size_t middle = candidates.size();
        for (auto &[_, candidate] : customCandidateMap) {
            candidates.push_back(std::move(candidate));
        }
        // We expect stable sort here.
        // Real pinyin candidate is always in order, so we have small N here.
        std::stable_sort(std::ranges::next(candidates.begin(), middle),
                         candidates.end(), candidateCompare);
        std::ranges::inplace_merge(
            candidates, std::ranges::next(candidates.begin(), middle),
            candidateCompare);

        // Apply the candidate to candidate generation.
        for (auto &candidatePtr : candidates) {
            // Candidate pointer shall still valid here.
            auto *candidate = candidatePtr.get();
            auto candidateString = candidate->text().toString();

            std::vector<std::string> luaExtraCandidates;
#ifdef FCITX_HAS_LUA
            // Only trigger lua for top N candidates to avoid too much overhead.
            if (candidate->order() <
                    std::max<size_t>(*config_.nbest, *config_.pageSize) &&
                imeapi()) {
                luaExtraCandidates =
                    luaCandidateTrigger(inputContext, candidateString);
            }
#endif

            // use candidateString before it is moved.
            const std::vector<std::string> *symbols = nullptr;
            if (*config_.symbolsEnabled) {
                symbols = symbols_.lookup(candidateString);
            }

            candidateList->append(std::move(candidatePtr));
            for (auto &extraCandidate : luaExtraCandidates) {
                candidateList->append<LuaCandidateWord>(
                    this, candidate->selectLength(), std::move(extraCandidate));
            }

            if (symbols) {
                std::string encodedPinyin;
                int pinyinCandidateIndex = -1;
                if (candidate->isPinyinCandidate()) {
                    auto *pinyinCandidate =
                        static_cast<PinyinCandidateWord *>(candidate);
                    pinyinCandidateIndex = pinyinCandidate->candidateIndex();
                    encodedPinyin = getEncodedPinyin(
                        pinyinCandidates[pinyinCandidateIndex]);
                }
                for (const auto &symbol : *symbols) {
                    const bool isFull =
                        candidate->selectLength() == pyBeforeCursor.size();
                    candidateList->append<SymbolCandidateWord>(
                        this, symbol, encodedPinyin, candidate->selectLength(),
                        isFull, pinyinCandidateIndex);
                }
            }
        }

        candidateList->setSelectionKey(selectionKeys_);
        if (!candidateList->empty()) {
            candidateList->setGlobalCursorIndex(0);
        }
        candidateList->setActionableImpl(
            std::make_unique<PinyinActionableCandidateList>(this,
                                                            inputContext));
        candidateList->setTabbedImpl(
            std::make_unique<PinyinTabbedCandidateList>(this, inputContext,
                                                        candidateList.get()));
        inputPanel.setCandidateList(std::move(candidateList));
    } while (0);
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

std::string PinyinEngine::evaluateCustomPhrase(InputContext *inputContext,
                                               std::string_view key) {
    FCITX_UNUSED(inputContext);
    auto result = CustomPhrase::builtinEvaluator(key);
    if (!result.empty()) {
        return result;
    }

#ifdef FCITX_HAS_LUA
    if (key.starts_with("lua:")) {
        RawConfig config;
        auto ret = imeapi()->call<ILuaAddon::invokeLuaFunction>(
            inputContext, std::string(key.substr(4)), config);
        if (!ret.value().empty()) {
            return ret.value();
        }
    }
#endif
    return "";
}

PinyinEngine::PinyinEngine(Instance *instance)
    : instance_(instance),
      factory_([this](InputContext &) { return new PinyinState(this); }),
      worker_(instance->eventDispatcher()) {
    ime_ = std::make_unique<libime::PinyinIME>(
        std::make_unique<libime::PinyinDictionary>(),
        std::make_unique<libime::UserLanguageModel>(
            libime::DefaultLanguageModelResolver::instance()
                .languageModelFileForLanguage("zh_CN")));

    const auto &standardPath = StandardPaths::global();
    auto systemDictFile =
        standardPath.open(StandardPathsType::Data, "libime/sc.dict");
    if (systemDictFile.isValid()) {
        IFDStreamBuf buffer(systemDictFile.fd());
        std::istream in(&buffer);
        ime_->dict()->load(libime::PinyinDictionary::SystemDict, in,
                           libime::PinyinDictFormat::Binary);
    } else {
        ime_->dict()->load(libime::PinyinDictionary::SystemDict,
                           LIBIME_INSTALL_PKGDATADIR "/sc.dict",
                           libime::PinyinDictFormat::Binary);
    }
    prediction_.setUserLanguageModel(ime_->model());
    prediction_.setPinyinDictionary(ime_->dict());

    do {
        auto file =
            standardPath.open(StandardPathsType::PkgData, "pinyin/user.dict");

        if (!file.isValid()) {
            break;
        }

        try {
            IFDStreamBuf buffer(file.fd());
            std::istream in(&buffer);
            ime_->dict()->load(libime::PinyinDictionary::UserDict, in,
                               libime::PinyinDictFormat::Binary);
        } catch (const std::exception &e) {
            PINYIN_ERROR() << "Failed to load pinyin dict: " << e.what();
        }
    } while (0);
    do {
        auto file =
            standardPath.open(StandardPathsType::PkgData, "pinyin/user.history",
                              StandardPathsMode::User);

        try {
            IFDStreamBuf buffer(file.fd());
            std::istream in(&buffer);
            ime_->model()->load(in);
        } catch (const std::exception &e) {
            PINYIN_ERROR() << "Failed to load pinyin history: " << e.what();
        }
    } while (0);

    ime_->setScoreFilter(1);
    loadBuiltInDict();
    reloadConfig();
    loadExtraDict();
    loadCustomPhrase();
    loadEnglishPreferences();
    instance_->inputContextManager().registerProperty("pinyinState", &factory_);
    KeySym syms[] = {
        FcitxKey_1, FcitxKey_2, FcitxKey_3, FcitxKey_4, FcitxKey_5,
        FcitxKey_6, FcitxKey_7, FcitxKey_8, FcitxKey_9, FcitxKey_0,
    };

    KeyStates states;
    for (auto sym : syms) {
        selectionKeys_.emplace_back(sym, states);
    }

    KeySym numpadsyms[] = {
        FcitxKey_KP_1, FcitxKey_KP_2, FcitxKey_KP_3, FcitxKey_KP_4,
        FcitxKey_KP_5, FcitxKey_KP_6, FcitxKey_KP_7, FcitxKey_KP_8,
        FcitxKey_KP_9, FcitxKey_KP_0,
    };

    KeyStates numpadStates;
    for (auto sym : numpadsyms) {
        numpadSelectionKeys_.emplace_back(sym, numpadStates);
    }

    predictionAction_.setShortText(*config_.predictionEnabled
                                       ? _("Prediction Enabled")
                                       : _("Prediction Disabled"));
    predictionAction_.setLongText(_("Show prediction words"));
    predictionAction_.setIcon(*config_.predictionEnabled
                                  ? "fcitx-remind-active"
                                  : "fcitx-remind-inactive");
    predictionAction_.connect<SimpleAction::Activated>(
        [this](InputContext *ic) {
            config_.predictionEnabled.setValue(!(*config_.predictionEnabled));
            predictionAction_.setShortText(*config_.predictionEnabled
                                               ? _("Prediction Enabled")
                                               : _("Prediction Disabled"));
            predictionAction_.setIcon(*config_.predictionEnabled
                                          ? "fcitx-remind-active"
                                          : "fcitx-remind-inactive");
            predictionAction_.update(ic);
        });
    instance_->userInterfaceManager().registerAction("pinyin-prediction",
                                                     &predictionAction_);
    event_ = instance_->watchEvent(
        EventType::InputContextKeyEvent, EventWatcherPhase::PreInputMethod,
        [this](Event &event) {
            auto &keyEvent = static_cast<KeyEvent &>(event);
            auto *inputContext = keyEvent.inputContext();
            const auto *entry = instance_->inputMethodEntry(inputContext);
            if (!entry || entry->addon() != "pinyin") {
                return;
            }
            handle2nd3rdSelection(keyEvent);
        });

    pyConfig_.shuangpinProfile.annotation().setHidden(true);
    pyConfig_.showShuangpinMode.annotation().setHidden(true);
    pyConfig_.fuzzyConfig->partialSp.annotation().setHidden(true);

    deferredPreload_ = instance_->eventLoop().addDeferEvent([this](
                                                                EventSource *) {
        bool hasCloudPinyin = cloudpinyin() != nullptr;
        for (auto *configPtr : {&config_, &pyConfig_}) {
            configPtr->cloudPinyinEnabled.annotation().setHidden(
                !hasCloudPinyin);
            configPtr->cloudPinyinIndex.annotation().setHidden(!hasCloudPinyin);
            configPtr->cloudPinyinAnimation.annotation().setHidden(
                !hasCloudPinyin);
            configPtr->keepCloudPinyinPlaceHolder.annotation().setHidden(
                !hasCloudPinyin);
            configPtr->cloudpinyin.setHidden(!hasCloudPinyin);
        }
        deferredPreload_.reset();
        return true;
    });
}

PinyinEngine::~PinyinEngine() {}

void PinyinEngine::loadSymbols(const UnixFD &file) {
    if (!file.isValid()) {
        return;
    }
    IFDStreamBuf buffer(file.fd());
    std::istream in(&buffer);
    try {
        PINYIN_DEBUG() << "Loading symbol dict.";
        symbols_.load(in);
    } catch (const std::exception &e) {
        PINYIN_ERROR() << "Failed to load symbol dict: " << e.what();
    }
}

void PinyinEngine::loadDict(const std::string &fullPath,
                            std::list<std::unique_ptr<TaskToken>> &taskTokens) {
    if (fullPath.empty()) {
        return;
    }
    ime_->dict()->addEmptyDict();
    PINYIN_DEBUG() << "Loading pinyin dict " << fullPath;
    std::packaged_task<libime::PinyinDictionary::TrieType()> task([fullPath]() {
        std::ifstream in(fullPath, std::ios::in | std::ios::binary);
        auto trie = libime::PinyinDictionary::load(
            in, libime::PinyinDictFormat::Binary);
        return trie;
    });
    taskTokens.push_back(worker_.addTask(
        std::move(task),
        [this, index = ime_->dict()->dictSize() - 1, fullPath](
            std::shared_future<libime::PinyinDictionary::TrieType> &future) {
            try {
                PINYIN_DEBUG()
                    << "Load pinyin dict " << fullPath << " finished.";
                ime_->dict()->setTrie(index, future.get());
            } catch (const std::exception &e) {
                PINYIN_ERROR() << "Failed to load pinyin dict " << fullPath
                               << ": " << e.what();
            }
        }));
}

void PinyinEngine::loadBuiltInDict() {
    const auto &standardPath = StandardPaths::global();
    {
        auto file =
            standardPath.open(StandardPathsType::PkgData, "pinyin/symbols");
        loadSymbols(file);
    }
    {
        auto file = standardPath.locate(StandardPathsType::PkgData,
                                        "pinyin/chaizi.dict");
        loadDict(file, persistentTask_);
    }
    {
        auto file =
            standardPath.locate(StandardPathsType::Data, "libime/extb.dict");
        // Try again with absolute libime path.
        if (file.empty()) {
            file = standardPath.locate(StandardPathsType::Data,
                                       LIBIME_INSTALL_PKGDATADIR "/extb.dict");
        }
        loadDict(file, persistentTask_);
    }
    if (ime_->dict()->dictSize() !=
        libime::TrieDictionary::UserDict + 1 + NumBuiltInDict) {
        throw std::runtime_error("Failed to load built-in dictionary");
    }
}

void PinyinEngine::loadExtraDict() {
    const auto &standardPath = StandardPaths::global();
    auto files =
        standardPath.locate(StandardPathsType::PkgData, "pinyin/dictionaries",
                            pathfilter::extension(".dict"));
    std::unordered_set<std::filesystem::path> disableFilesSet;
    for (const auto &item :
         standardPath.locate(StandardPathsType::PkgData, "pinyin/dictionaries",
                             pathfilter::extension(".disable")) |
             std::views::transform(
                 [](const auto &item) { return item.first.stem(); })) {
        disableFilesSet.insert(item);
    }
    FCITX_ASSERT(ime_->dict()->dictSize() >=
                 libime::TrieDictionary::UserDict + NumBuiltInDict + 1)
        << "Dict size: " << ime_->dict()->dictSize();
    tasks_.clear();
    ime_->dict()->removeFrom(libime::TrieDictionary::UserDict + NumBuiltInDict +
                             1);
    for (auto &file : files) {
        if (disableFilesSet.contains(file.first)) {
            PINYIN_DEBUG() << "Dictionary: " << file.first << " is disabled.";
            continue;
        }
        PINYIN_DEBUG() << "Loading extra dictionary: " << file.first;
        loadDict(file.second, tasks_);
    }
}

void PinyinEngine::loadCustomPhrase() {
    const auto &standardPath = StandardPaths::global();
    auto file =
        standardPath.open(StandardPathsType::PkgData, "pinyin/customphrase");
    if (!file.isValid()) {
        customPhrase_.clear();
        return;
    }

    try {
        IFDStreamBuf buffer(file.fd());
        std::istream in(&buffer);
        customPhrase_.load(in, true);
    } catch (const std::exception &e) {
        PINYIN_ERROR() << e.what();
    }
}

void PinyinEngine::loadEnglishTranslations() {
    englishTranslations_.clear();
    if (!*config_.englishTranslationEnabled &&
        !*config_.englishPhoneticEnabled) {
        return;
    }

    const auto &standardPath = StandardPaths::global();
    auto file = standardPath.open(StandardPathsType::PkgData,
                                  "pinyin/english-translation.dict");
    if (!file.isValid()) {
        return;
    }

    try {
        IFDStreamBuf buffer(file.fd());
        std::istream in(&buffer);
        if (!englishTranslations_.load(in)) {
            PINYIN_ERROR() << "Failed to read English translation dictionary.";
            englishTranslations_.clear();
        } else {
            PINYIN_DEBUG() << "Loaded " << englishTranslations_.size()
                           << " English translations.";
        }
    } catch (const std::exception &e) {
        englishTranslations_.clear();
        PINYIN_ERROR() << "Failed to load English translation dictionary: "
                       << e.what();
    }
}

void PinyinEngine::loadEnglishExpansions() {
    englishExpansions_.clear();
    if (!*config_.englishExpansionEnabled) {
        return;
    }

    const auto &standardPath = StandardPaths::global();
    auto file = standardPath.open(StandardPathsType::PkgData,
                                  "pinyin/english-expansion.dict");
    if (!file.isValid()) {
        return;
    }

    try {
        IFDStreamBuf buffer(file.fd());
        std::istream in(&buffer);
        if (!englishExpansions_.load(in)) {
            PINYIN_ERROR() << "Failed to read English expansion dictionary.";
            englishExpansions_.clear();
        } else {
            PINYIN_DEBUG() << "Loaded " << englishExpansions_.size()
                           << " English expansion entries.";
        }
    } catch (const std::exception &e) {
        englishExpansions_.clear();
        PINYIN_ERROR() << "Failed to load English expansion dictionary: "
                       << e.what();
    }
}

void PinyinEngine::loadChineseEnglishTranslations() {
    chineseEnglishTranslations_.clear();
    if (!*config_.chineseEnglishEnabled) {
        return;
    }

    const auto &standardPath = StandardPaths::global();
    auto file = standardPath.open(StandardPathsType::PkgData,
                                  "pinyin/chinese-english.dict");
    if (!file.isValid()) {
        return;
    }

    try {
        IFDStreamBuf buffer(file.fd());
        std::istream in(&buffer);
        if (!chineseEnglishTranslations_.load(in)) {
            PINYIN_ERROR()
                << "Failed to read Chinese-to-English candidate dictionary.";
            chineseEnglishTranslations_.clear();
        } else {
            PINYIN_DEBUG() << "Loaded " << chineseEnglishTranslations_.size()
                           << " Chinese-to-English candidate entries.";
        }
    } catch (const std::exception &e) {
        chineseEnglishTranslations_.clear();
        PINYIN_ERROR()
            << "Failed to load Chinese-to-English candidate dictionary: "
            << e.what();
    }
}

void PinyinEngine::loadEnglishPreferences() {
    englishPreferences_.clear();
    const auto &standardPath = StandardPaths::global();
    auto file = standardPath.open(StandardPathsType::PkgData,
                                  "pinyin/english-preference.history",
                                  StandardPathsMode::User);
    if (!file.isValid()) {
        return;
    }
    try {
        IFDStreamBuf buffer(file.fd());
        std::istream in(&buffer);
        if (!englishPreferences_.load(in)) {
            PINYIN_ERROR() << "Failed to read English preference history.";
            englishPreferences_.clear();
        }
    } catch (const std::exception &e) {
        englishPreferences_.clear();
        PINYIN_ERROR() << "Failed to load English preference history: "
                       << e.what();
    }
}

void PinyinEngine::saveEnglishPreferences() {
    if (deferredEnglishPreferenceSave_) {
        return;
    }
    deferredEnglishPreferenceSave_ =
        instance_->eventLoop().addDeferEvent([this](EventSource *) {
            deferredEnglishPreferenceSave_.reset();
            StandardPaths::global().safeSave(
                StandardPathsType::PkgData, "pinyin/english-preference.history",
                [this](int fd) {
                    OFDStreamBuf buffer(fd);
                    std::ostream output(&buffer);
                    return englishPreferences_.save(output);
                });
            return true;
        });
}

bool PinyinEngine::learnedEnglishPreference(std::string_view input) const {
    return *config_.adaptiveEnglishEnabled &&
           englishPreferences_.promoted(input,
                                        *config_.adaptiveEnglishThreshold);
}

void PinyinEngine::rewardEnglishPreference(InputContext *inputContext) {
    if (!*config_.adaptiveEnglishEnabled) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    const auto &context = state->context();
    if (context.selectedLength() != 0 ||
        !isAsciiEnglishWord(context.userInput())) {
        return;
    }
    if (englishPreferences_.reward(context.userInput())) {
        saveEnglishPreferences();
    }
}

void PinyinEngine::penalizeEnglishPreference(InputContext *inputContext,
                                             size_t selectLength) {
    if (!*config_.adaptiveEnglishEnabled) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    const auto &context = state->context();
    if (context.selectedLength() != 0 || selectLength < context.size()) {
        return;
    }
    if (englishPreferences_.penalize(context.userInput())) {
        saveEnglishPreferences();
    }
}

void PinyinEngine::populateConfig() {
    if (*config_.firstRun) {
        config_.firstRun.setValue(false);
        safeSaveAsIni(config_, "conf/pinyin.conf");
        deferEvent_ = instance_->eventLoop().addDeferEvent([this](
                                                               EventSource *) {
            if (cloudpinyin() && !*config_.cloudPinyinEnabled &&
                notifications()) {
                const auto &key =
                    cloudpinyin()->call<ICloudPinyin::toggleKey>();

                std::string msg;
                if (key.empty()) {
                    msg = _("Do you want to enable cloudpinyin now for better "
                            "prediction? You can always toggle it later in "
                            "configuration.");
                } else {
                    msg = _(
                        "Do you want to enable cloudpinyin now for better "
                        "prediction? You can always toggle it later in "
                        "configuration or by pressing {}.",
                        Key::keyListToString(key, KeyStringFormat::Localized));
                }
                std::vector<std::string> actions = {"yes", _("Yes"), "no",
                                                    _("No")};

                notifications()->call<INotifications::sendNotification>(
                    _("Pinyin"), 0, "fcitx-pinyin", _("Enable Cloudpinyin"),
                    msg, actions, -1,
                    [this](const std::string &action) {
                        if (action == "yes") {
                            for (auto *configPtr : {&config_, &pyConfig_}) {
                                configPtr->cloudPinyinEnabled.setValue(true);
                            }
                            save();
                        }
                    },
                    nullptr);
            }
            deferEvent_.reset();
            return true;
        });
    }
    ime_->setNBest(*config_.nbest);
    ime_->setWordCandidateLimit(*config_.wordCandidateLimit);
    ime_->setPartialLongWordLimit(*config_.longWordLimit);
    ime_->setPreeditMode(*config_.showActualPinyinInPreedit
                             ? libime::PinyinPreeditMode::Pinyin
                             : libime::PinyinPreeditMode::RawText);

    // Setup fuzzy flags.
    libime::PinyinFuzzyFlags flags;
    const auto &fuzzyConfig = *config_.fuzzyConfig;
#define SET_FUZZY_FLAG(VAR, ENUM)                                              \
    if (*fuzzyConfig.VAR) {                                                    \
        flags |= libime::PinyinFuzzyFlag::ENUM;                                \
    }
    SET_FUZZY_FLAG(ue, VE_UE)
    SET_FUZZY_FLAG(commonTypo, CommonTypo)
    SET_FUZZY_FLAG(commonTypo, AdvancedTypo)
    SET_FUZZY_FLAG(lowerCaseMatchLetter, Letter)
    SET_FUZZY_FLAG(inner, Inner)
    SET_FUZZY_FLAG(innerShort, InnerShort)
    SET_FUZZY_FLAG(partialFinal, PartialFinal)
    SET_FUZZY_FLAG(partialSp, PartialSp)
    SET_FUZZY_FLAG(v, V_U)
    SET_FUZZY_FLAG(an, AN_ANG)
    SET_FUZZY_FLAG(en, EN_ENG)
    SET_FUZZY_FLAG(ian, IAN_IANG)
    SET_FUZZY_FLAG(in, IN_ING)
    SET_FUZZY_FLAG(ou, U_OU)
    SET_FUZZY_FLAG(uan, UAN_UANG)
    SET_FUZZY_FLAG(c, C_CH)
    SET_FUZZY_FLAG(f, F_H)
    SET_FUZZY_FLAG(l, L_N)
    SET_FUZZY_FLAG(r, L_R)
    SET_FUZZY_FLAG(s, S_SH)
    SET_FUZZY_FLAG(z, Z_ZH)

    {
        std::shared_ptr<libime::PinyinCorrectionProfile> correctionProfile;
        switch (*fuzzyConfig.correction) {
        case CorrectionLayout::None:
            break;
        case CorrectionLayout::Qwerty:
            correctionProfile =
                std::make_shared<libime::PinyinCorrectionProfile>(
                    libime::BuiltinPinyinCorrectionProfile::Qwerty);
            break;
        }
        ime_->setCorrectionProfile(std::move(correctionProfile));
    }

    if (ime_->correctionProfile()) {
        flags |= libime::PinyinFuzzyFlag::Correction;
    }
    ime_->setFuzzyFlags(flags);

    if (*config_.shuangpinProfile == ShuangpinProfileEnum::Custom) {
        auto file = StandardPaths::global().open(StandardPathsType::PkgConfig,
                                                 "pinyin/sp.dat");
        if (file.isValid()) {
            try {
                IFDStreamBuf buffer(file.fd());
                std::istream in(&buffer);
                ime_->setShuangpinProfile(
                    std::make_shared<libime::ShuangpinProfile>(
                        in, ime_->correctionProfile().get()));
            } catch (const std::exception &e) {
                PINYIN_ERROR() << e.what();
            }
        } else {
            PINYIN_ERROR() << "Failed to open shuangpin profile.";
        }
    } else {
        libime::ShuangpinBuiltinProfile profile;
#define TRANS_SP_PROFILE(PROFILE)                                              \
    case ShuangpinProfileEnum::PROFILE:                                        \
        profile = libime::ShuangpinBuiltinProfile::PROFILE;                    \
        break;
        switch (*config_.shuangpinProfile) {
            TRANS_SP_PROFILE(Ziranma)
            TRANS_SP_PROFILE(MS)
            TRANS_SP_PROFILE(Ziguang)
            TRANS_SP_PROFILE(ABC)
            TRANS_SP_PROFILE(Zhongwenzhixing)
            TRANS_SP_PROFILE(PinyinJiajia)
            TRANS_SP_PROFILE(Xiaohe)
            TRANS_SP_PROFILE(GB)
        default:
            profile = libime::ShuangpinBuiltinProfile::Ziranma;
            break;
        }
        ime_->setShuangpinProfile(std::make_shared<libime::ShuangpinProfile>(
            profile, ime_->correctionProfile().get()));
    }

    // Always set a profile to avoid crash.
    if (!ime_->shuangpinProfile()) {
        ime_->setShuangpinProfile(std::make_shared<libime::ShuangpinProfile>(
            libime::ShuangpinBuiltinProfile::Ziranma,
            ime_->correctionProfile().get()));
    }

    quickphraseTriggerRegex_.clear();
    for (const std::string &regStr : *config_.quickphraseTriggerRegex) {
        if (regStr.empty()) {
            continue;
        }
        try {
            std::regex reg{regStr};
            quickphraseTriggerRegex_.push_back(std::move(reg));
        } catch (const std::exception &e) {
            PINYIN_DEBUG() << "Invalid regular expression: \"" << regStr
                           << "\", " << e.what();
        }
    }
    PINYIN_DEBUG() << "Quick Phrase Trigger Regex size: "
                   << quickphraseTriggerRegex_.size();

    ime_->dict()->setFlags(libime::TrieDictionary::UserDict + 1,
                           *config_.chaiziEnabled
                               ? libime::PinyinDictFlag::FullMatch
                               : libime::PinyinDictFlag::Disabled);
    ime_->dict()->setFlags(libime::TrieDictionary::UserDict + 2,
                           *config_.extBEnabled
                               ? libime::PinyinDictFlag::NoFlag
                               : libime::PinyinDictFlag::Disabled);

    pyConfig_ = config_;

    const bool wasEnabled = accuracyLogger_.enabled();
    accuracyLogger_.configure(
        *config_.diagnosticLogEnabled,
        static_cast<size_t>(*config_.diagnosticLogMaxBytes),
        *config_.diagnosticLogRedactText);
    if (accuracyLogger_.enabled()) {
        emitDiagnosticConfig();
    } else if (wasEnabled) {
        accuracyLogger_.close();
    }
}

void PinyinEngine::reloadConfig() {
    PINYIN_DEBUG() << "Reload pinyin config.";
    readAsIni(config_, "conf/pinyin.conf");
    populateConfig();
    loadEnglishTranslations();
    loadEnglishExpansions();
    loadChineseEnglishTranslations();
}
void PinyinEngine::activate(const fcitx::InputMethodEntry &entry,
                            fcitx::InputContextEvent &event) {
    auto *inputContext = event.inputContext();
    // Request addons that gonna be used but not listed in optional
    // dependencies.
    fullwidth();
    chttrans();
    if (*config_.spellEnabled) {
        spell();
    }
    if (pinyinhelper()) {
        // Preload stroke data, since we gonna use it anyway.
        pinyinhelper()->call<IPinyinHelper::loadStroke>();
    }
    for (const auto *actionName : {"chttrans", "punctuation", "fullwidth"}) {
        if (auto *action =
                instance_->userInterfaceManager().lookupAction(actionName)) {
            inputContext->statusArea().addAction(StatusGroup::InputMethod,
                                                 action);
        }
    }
    inputContext->statusArea().addAction(StatusGroup::InputMethod,
                                         &predictionAction_);
    auto *state = inputContext->propertyFor(&factory_);
    flushPendingLearn(state);
    state->context().setUseShuangpin(entry.uniqueName() == "shuangpin");
    // TODO: use surrouding to re-build context.
    state->context().clearContextWords();
}

void PinyinEngine::deactivate(const fcitx::InputMethodEntry &entry,
                              fcitx::InputContextEvent &event) {
    auto *inputContext = event.inputContext();
    flushPendingLearn(inputContext);
    do {
        if (event.type() != EventType::InputContextSwitchInputMethod) {
            break;
        }
        auto *state = inputContext->propertyFor(&factory_);
        if (state->mode_ == PinyinMode::EnglishPhrase) {
            auto phrase = englishPhraseText(*state);
            if (!phrase.empty() && accuracyLogger_.enabled()) {
                DiagnosticCommitEvent ev;
                ev.app = inputContext->program();
                ev.shuangpin = state->context().useShuangpin();
                ev.trigger = "deactivate";
                ev.raw = phrase;
                ev.seg = phrase;
                ev.text = phrase;
                ev.len = AccuracyLogger::utf8Length(phrase);
                ev.pageSize = *config_.pageSize;
                ev.type = "en_phrase";
                ev.topK = snapshotDiagnosticTopK(inputContext);
                emitDiagnosticCommit(inputContext, std::move(ev));
            }
            inputContext->commitString(phrase);
            break;
        }
        if (state->mode_ == PinyinMode::Punctuation) {
            auto candidateList = inputContext->inputPanel().candidateList();
            if (!candidateList) {
                break;
            }
            auto index = candidateList->cursorIndex();
            if (index >= 0) {
                candidateList->candidate(index).select(inputContext);
            }
            break;
        }

        if (state->context().empty()) {
            break;
        }

        switch (*config_.switchInputMethodBehavior) {
        case SwitchInputMethodBehavior::CommitPreedit: {
            auto text = preeditCommitString(inputContext);
            if (accuracyLogger_.enabled()) {
                DiagnosticCommitEvent ev;
                ev.app = inputContext->program();
                ev.shuangpin = state->context().useShuangpin();
                ev.trigger = "deactivate";
                ev.raw = state->context().userInput();
                ev.seg = !state->diag_.initialSeg.empty()
                             ? state->diag_.initialSeg
                             : state->context().preedit(
                                   libime::PinyinPreeditMode::RawText);
                ev.text = text;
                ev.len = AccuracyLogger::utf8Length(text);
                ev.pageSize = *config_.pageSize;
                ev.type = "raw";
                ev.pageTurns = state->diag_.pageTurns;
                ev.cursorMoves = state->diag_.cursorMoves;
                ev.preeditBs = state->diag_.preeditBs;
                ev.preeditUnselect = state->diag_.preeditUnselect;
                ev.preeditEdits = state->diag_.preeditEdits;
                ev.topK = snapshotDiagnosticTopK(inputContext);
                ev.retypeOf = state->diag_.pendingRetypeOf;
                emitDiagnosticCommit(inputContext, std::move(ev));
            }
            inputContext->commitString(text);
            break;
        }
        case SwitchInputMethodBehavior::CommitDefault: {
            auto text = state->context().sentence();
            if (accuracyLogger_.enabled()) {
                DiagnosticCommitEvent ev;
                ev.app = inputContext->program();
                ev.shuangpin = state->context().useShuangpin();
                ev.trigger = "deactivate";
                ev.raw = state->context().userInput();
                ev.seg = !state->diag_.initialSeg.empty()
                             ? state->diag_.initialSeg
                             : state->context().preedit(
                                   libime::PinyinPreeditMode::RawText);
                ev.text = text;
                ev.len = AccuracyLogger::utf8Length(text);
                ev.rank = 0;
                ev.page = 0;
                ev.pageIdx = 0;
                ev.pageSize = *config_.pageSize;
                ev.type = "pinyin";
                ev.pageTurns = state->diag_.pageTurns;
                ev.cursorMoves = state->diag_.cursorMoves;
                ev.preeditBs = state->diag_.preeditBs;
                ev.preeditUnselect = state->diag_.preeditUnselect;
                ev.preeditEdits = state->diag_.preeditEdits;
                ev.topK = snapshotDiagnosticTopK(inputContext);
                ev.retypeOf = state->diag_.pendingRetypeOf;
                emitDiagnosticCommit(inputContext, std::move(ev));
            }
            inputContext->commitString(text);
            break;
        }
        case SwitchInputMethodBehavior::Clear:
            emitDiagnosticAbort(inputContext);
            break;
        }
    } while (0);
    closeDiagnosticPostBs(inputContext, "deactivate", true);
    reset(entry, event);
}

bool PinyinEngine::handlePuncCandidate(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ != PinyinMode::Punctuation) {
        return false;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList) {
        doReset(inputContext);
        return false;
    }
    if (event.key().check(FcitxKey_BackSpace)) {
        event.filterAndAccept();
        doReset(inputContext);
        return true;
    }
    if (!event.isVirtual()) {
        int idx = event.key().keyListIndex(selectionKeys_);
        if (idx == -1 && *config_.useKeypadAsSelectionKey) {
            idx = event.key().keyListIndex(numpadSelectionKeys_);
        }
        if (idx >= 0) {
            event.filterAndAccept();
            if (idx < candidateList->size()) {
                candidateList->candidate(idx).select(inputContext);
            }
            return true;
        }

        if (auto *movable = candidateList->toCursorMovable()) {
            if (event.key().checkKeyList(*config_.nextCandidate)) {
                movable->nextCandidate();
                updatePuncPreedit(inputContext);
                inputContext->updateUserInterface(
                    UserInterfaceComponent::InputPanel);
                event.filterAndAccept();
                return true;
            }
            if (event.key().checkKeyList(*config_.prevCandidate)) {
                movable->prevCandidate();
                updatePuncPreedit(inputContext);
                inputContext->updateUserInterface(
                    UserInterfaceComponent::InputPanel);
                event.filterAndAccept();
                return true;
            }
        }
    }

    auto index = candidateList->cursorIndex();
    if (index >= 0) {
        candidateList->candidate(index).select(inputContext);
    }

    doReset(inputContext);
    return false;
}

bool PinyinEngine::handleCloudpinyinTrigger(KeyEvent &event) {
    if (cloudpinyin() && event.key().checkKeyList(
                             cloudpinyin()->call<ICloudPinyin::toggleKey>())) {
        config_.cloudPinyinEnabled.setValue(!*config_.cloudPinyinEnabled);
        safeSaveAsIni(config_, "conf/pinyin.conf");

        if (notifications()) {
            notifications()->call<INotifications::showTip>(
                "fcitx-cloudpinyin-toggle", _("Pinyin"), "",
                _("Cloud Pinyin Status"),
                *config_.cloudPinyinEnabled ? _("Cloud Pinyin is enabled.")
                                            : _("Cloud Pinyin is disabled."),
                1000);
        }
        if (*config_.cloudPinyinEnabled) {
            cloudpinyin()->call<ICloudPinyin::resetError>();
        }
        event.filterAndAccept();
        return true;
    }
    return false;
}

std::string PinyinEngine::englishPhraseText(const PinyinState &state) const {
    if (state.englishPhraseAccepted_.empty()) {
        return state.englishPhraseCurrent_;
    }
    if (state.englishPhraseCurrent_.empty()) {
        return state.englishPhraseAccepted_;
    }
    return state.englishPhraseAccepted_ + " " + state.englishPhraseCurrent_;
}

void PinyinEngine::updateEnglishPhraseUI(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ != PinyinMode::EnglishPhrase ||
        state->englishExpansionMode_) {
        return;
    }

    auto &inputPanel = inputContext->inputPanel();
    inputPanel.reset();
    const auto phrase = englishPhraseText(*state);

    Text preeditText;
    preeditText.append(phrase, TextFormatFlag::Underline);
    preeditText.setCursor(phrase.size());
    if (inputContext->capabilityFlags().test(CapabilityFlag::Preedit) &&
        *config_.preeditMode != PreeditMode::No) {
        inputPanel.setClientPreedit(preeditText);
    } else {
        inputPanel.setPreedit(preeditText);
    }

    auto candidates = std::make_unique<CommonCandidateList>();
    candidates->setPageSize(*config_.pageSize);
    candidates->setCursorPositionAfterPaging(
        CursorPositionAfterPaging::ResetToFirst);

    if (!state->englishPhraseCurrent_.empty()) {
        const auto current = state->englishPhraseCurrent_;
        candidates->append<EnglishPhraseWordCandidateWord>(
            this, current, englishTranslationComment(current));
        if (*config_.spellEnabled && spell()) {
            auto hints = spell()->call<ISpell::hintWithProvider>(
                "en", SpellProvider::Custom, current, 4);
            for (const auto &hint : hints) {
                if (lowercaseAscii(hint) == lowercaseAscii(current)) {
                    continue;
                }
                candidates->append<EnglishPhraseWordCandidateWord>(
                    this, hint, englishTranslationComment(hint));
            }
        }
    }

    const auto completions = englishExpansions_.completePhrase(
        phrase, static_cast<size_t>(*config_.englishExpansionMaxCandidates));
    for (const auto &completion : completions) {
        candidates->append<EnglishPhraseCompletionCandidateWord>(
            this, completion.phrase, completion.hint);
    }
    candidates->setSelectionKey(selectionKeys_);
    if (!candidates->empty()) {
        candidates->setGlobalCursorIndex(0);
        inputPanel.setCandidateList(std::move(candidates));
    }
    inputPanel.setAuxDown(Text(std::format("[英文短语] {}", phrase)));
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

void PinyinEngine::commitEnglishPhrase(InputContext *inputContext,
                                       std::string_view suffix) {
    auto *state = inputContext->propertyFor(&factory_);
    const auto rawPhrase = englishPhraseText(*state);
    auto phrase = rawPhrase;
    phrase.append(suffix);
    if (!phrase.empty()) {
        if (accuracyLogger_.enabled()) {
            if (state->diag_.inFlightAct.empty()) {
                state->diag_.inFlightAct = "phrase";
            }
            DiagnosticCommitEvent ev;
            ev.app = inputContext->program();
            ev.shuangpin = state->context().useShuangpin();
            ev.trigger = "en_phrase";
            ev.raw = rawPhrase;
            ev.seg = rawPhrase;
            ev.text = phrase;
            ev.len = AccuracyLogger::utf8Length(phrase);
            ev.pageSize = *config_.pageSize;
            ev.type = "en_phrase";
            ev.pageTurns = state->diag_.pageTurns;
            ev.cursorMoves = state->diag_.cursorMoves;
            ev.preeditBs = state->diag_.preeditBs;
            ev.topK = snapshotDiagnosticTopK(inputContext);
            ev.retypeOf = state->diag_.pendingRetypeOf;
            emitDiagnosticCommit(inputContext, std::move(ev));
        }
        inputContext->commitString(phrase);
    }
    doReset(inputContext);
}

void PinyinEngine::acceptEnglishPhraseWord(InputContext *inputContext,
                                           const std::string &word) {
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ != PinyinMode::EnglishPhrase || word.empty()) {
        return;
    }
    std::string phrase = state->englishPhraseAccepted_;
    if (!phrase.empty()) {
        phrase.push_back(' ');
    }
    phrase += word;
    state->englishPhraseCurrent_.clear();
    if (!englishExpansions_.isPhrasePrefix(phrase)) {
        state->englishPhraseAccepted_ = std::move(phrase);
        commitEnglishPhrase(inputContext, " ");
        return;
    }
    state->englishPhraseAccepted_ = std::move(phrase);
    updateEnglishPhraseUI(inputContext);
}

void PinyinEngine::setEnglishPhrase(InputContext *inputContext,
                                    const std::string &phrase) {
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ != PinyinMode::EnglishPhrase) {
        return;
    }
    state->englishPhraseAccepted_ =
        EnglishExpansionDictionary::normalize(phrase);
    state->englishPhraseCurrent_.clear();
    updateEnglishPhraseUI(inputContext);
}

bool PinyinEngine::startEnglishPhrase(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    if (!*config_.englishExpansionEnabled || !*config_.englishPhraseEnabled ||
        englishExpansions_.empty() || state->mode_ != PinyinMode::Normal ||
        state->context().empty() ||
        !event.key().checkKeyList(*config_.currentCandidate)) {
        return false;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList || candidateList->empty()) {
        return false;
    }
    const int index = std::max(candidateList->cursorIndex(), 0);
    const auto &candidate = candidateList->candidate(index);
    const auto *englishCandidate =
        dynamic_cast<const PinyinAbstractCandidateWord *>(&candidate);
    const auto word = candidate.text().toStringForCommit();
    if (!englishCandidate || !isAsciiEnglishWord(word) ||
        !englishExpansions_.hasPhraseContinuation(word)) {
        return false;
    }

    rewardEnglishPreference(inputContext);
    state->context().clear();
    state->mode_ = PinyinMode::EnglishPhrase;
    state->englishPhraseAccepted_ = word;
    state->englishPhraseCurrent_.clear();
    if (accuracyLogger_.enabled()) {
        state->diag_.inFlightAct = "phrase";
    }
    event.filterAndAccept();
    updateEnglishPhraseUI(inputContext);
    return true;
}

bool PinyinEngine::handleEnglishPhrase(
    KeyEvent &event, const std::shared_future<uint32_t> &keyChr,
    const std::shared_future<std::string> &keyStr) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ != PinyinMode::EnglishPhrase) {
        return false;
    }

    if (event.key().states().testAny(
            KeyStates{KeyState::Ctrl, KeyState::Super})) {
        commitEnglishPhrase(inputContext);
        return false;
    }
    if (handleCandidateList(event, keyChr)) {
        return true;
    }
    if (event.key().check(FcitxKey_Return) ||
        event.key().check(FcitxKey_KP_Enter)) {
        commitEnglishPhrase(inputContext);
        event.filterAndAccept();
        return true;
    }
    if (event.key().check(FcitxKey_Escape)) {
        if (accuracyLogger_.enabled()) {
            state->diag_.inFlightAct = "abort";
        }
        const auto phrase = englishPhraseText(*state);
        emitDiagnosticAbort(inputContext, phrase, phrase);
        doReset(inputContext);
        event.filterAndAccept();
        return true;
    }
    if (event.key().check(FcitxKey_BackSpace)) {
        if (accuracyLogger_.enabled()) {
            state->diag_.inFlightAct = "bs";
            state->diag_.preeditBs++;
            recordDiagnosticSnapshot(inputContext, "before_bs");
        }
        if (!state->englishPhraseCurrent_.empty()) {
            state->englishPhraseCurrent_.pop_back();
        } else if (!state->englishPhraseAccepted_.empty()) {
            const auto separator = state->englishPhraseAccepted_.rfind(' ');
            if (separator == std::string::npos) {
                state->englishPhraseCurrent_ =
                    std::move(state->englishPhraseAccepted_);
                state->englishPhraseAccepted_.clear();
            } else {
                state->englishPhraseCurrent_ =
                    state->englishPhraseAccepted_.substr(separator + 1);
                state->englishPhraseAccepted_.erase(separator);
            }
        }
        if (state->englishPhraseAccepted_.empty() &&
            state->englishPhraseCurrent_.empty()) {
            doReset(inputContext);
        } else {
            updateEnglishPhraseUI(inputContext);
        }
        event.filterAndAccept();
        return true;
    }

    const auto character = keyStr.get();
    if (character.size() == 1 &&
        isAsciiEnglishPhraseCharacter(character.front())) {
        state->englishPhraseCurrent_ += character;
        updateEnglishPhraseUI(inputContext);
        event.filterAndAccept();
        return true;
    }

    if (event.key().check(FcitxKey_semicolon)) {
        commitEnglishPhrase(inputContext, ";");
        event.filterAndAccept();
        return true;
    }
    if (character.size() == 1 &&
        std::string_view(".,!?:").find(character.front()) !=
            std::string_view::npos) {
        commitEnglishPhrase(inputContext, character);
        event.filterAndAccept();
        return true;
    }

    commitEnglishPhrase(inputContext);
    return false;
}

bool PinyinEngine::showEnglishExpansionCandidates(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    if (!*config_.englishExpansionEnabled || state->predictWords_) {
        return false;
    }

    const bool fromPhrase = state->mode_ == PinyinMode::EnglishPhrase;
    std::string source;
    size_t selectLength = 0;
    int sourceIndex = -1;
    if (fromPhrase) {
        source = englishPhraseText(*state);
    } else {
        if (state->mode_ != PinyinMode::Normal || state->context().empty()) {
            return false;
        }
        auto candidateList = inputContext->inputPanel().candidateList();
        if (!candidateList || candidateList->empty()) {
            return false;
        }
        sourceIndex = std::max(candidateList->cursorIndex(), 0);
        const auto &candidate = candidateList->candidate(sourceIndex);
        const auto *englishCandidate =
            dynamic_cast<const PinyinAbstractCandidateWord *>(&candidate);
        source = candidate.text().toStringForCommit();
        if (!englishCandidate || !isAsciiEnglishWord(source)) {
            return false;
        }
        selectLength = englishCandidate->selectLength();
        if (const auto *bulk = candidateList->toBulk()) {
            for (int index = 0; index < bulk->totalSize(); index++) {
                if (&bulk->candidateFromAll(index) == &candidate) {
                    sourceIndex = index;
                    break;
                }
            }
        }
    }

    const auto *expansions = englishExpansions_.lookup(source);
    const auto sourcePhonetic = englishPhonetic(source);
    if ((!expansions || expansions->empty()) && sourcePhonetic.empty()) {
        return false;
    }

    auto candidates = std::make_unique<CommonCandidateList>();
    candidates->setPageSize(*config_.pageSize);
    candidates->setCursorPositionAfterPaging(
        CursorPositionAfterPaging::ResetToFirst);
    if (expansions && !expansions->empty()) {
        const auto maximum = std::min(
            expansions->size(),
            static_cast<size_t>(*config_.englishExpansionMaxCandidates));
        for (size_t index = 0; index < maximum; index++) {
            candidates->append<EnglishExpansionCandidateWord>(
                this, (*expansions)[index].value, (*expansions)[index].label,
                selectLength, fromPhrase);
        }
    } else {
        candidates->append<EnglishExpansionCandidateWord>(
            this, source, "原词", selectLength, fromPhrase);
    }
    candidates->setSelectionKey(selectionKeys_);
    candidates->setGlobalCursorIndex(0);

    state->englishExpansionMode_ = true;
    state->englishExpansionFromPhrase_ = fromPhrase;
    state->englishExpansionSource_ = source;
    state->englishExpansionSourceIndex_ = sourceIndex;
    inputContext->inputPanel().setAuxDown(
        Text(sourcePhonetic.empty()
                 ? source
                 : std::format("{}　/{}/", source, sourcePhonetic)));
    inputContext->inputPanel().setCandidateList(std::move(candidates));
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
    return true;
}

void PinyinEngine::leaveEnglishExpansionMode(InputContext *inputContext,
                                             bool restoreCandidate) {
    auto *state = inputContext->propertyFor(&factory_);
    if (!state->englishExpansionMode_) {
        return;
    }
    const bool fromPhrase = state->englishExpansionFromPhrase_;
    auto source = std::move(state->englishExpansionSource_);
    const int oldIndex = state->englishExpansionSourceIndex_;
    state->englishExpansionMode_ = false;
    state->englishExpansionFromPhrase_ = false;
    state->englishExpansionSource_.clear();
    state->englishExpansionSourceIndex_ = -1;
    inputContext->inputPanel().setAuxDown(Text());
    if (!restoreCandidate) {
        return;
    }
    if (fromPhrase) {
        updateEnglishPhraseUI(inputContext);
        return;
    }

    updateUI(inputContext);
    auto candidateList = inputContext->inputPanel().candidateList();
    auto *bulk = candidateList ? candidateList->toBulk() : nullptr;
    auto *bulkCursor = candidateList ? candidateList->toBulkCursor() : nullptr;
    if (bulk && bulkCursor && bulk->totalSize() > 0) {
        int restoreIndex = oldIndex;
        if (restoreIndex < 0 || restoreIndex >= bulk->totalSize() ||
            bulk->candidateFromAll(restoreIndex).text().toStringForCommit() !=
                source) {
            restoreIndex = 0;
            for (int index = 0; index < bulk->totalSize(); index++) {
                if (bulk->candidateFromAll(index).text().toStringForCommit() ==
                    source) {
                    restoreIndex = index;
                    break;
                }
            }
        }
        bulkCursor->setGlobalCursorIndex(restoreIndex);
        inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
    }
}

bool PinyinEngine::handleEnglishExpansionTrigger(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    const bool trigger = event.key().check(*config_.englishExpansionTrigger) &&
                         !event.isVirtual();
    if (state->englishExpansionMode_) {
        if (trigger || event.key().check(FcitxKey_Escape)) {
            if (accuracyLogger_.enabled()) {
                state->diag_.inFlightAct = "expand";
            }
            leaveEnglishExpansionMode(inputContext, true);
            event.filterAndAccept();
            return true;
        }
        return false;
    }
    if (trigger && showEnglishExpansionCandidates(inputContext)) {
        if (accuracyLogger_.enabled()) {
            state->diag_.inFlightAct = "expand";
        }
        event.filterAndAccept();
        return true;
    }
    return false;
}

void PinyinEngine::selectEnglishExpansionCandidate(InputContext *inputContext,
                                                   size_t selectLength,
                                                   const std::string &word,
                                                   bool fromPhrase) {
    auto *state = inputContext->propertyFor(&factory_);
    if (accuracyLogger_.enabled()) {
        state->diag_.inFlightAct = "expand";
    }
    const auto phraseRaw =
        fromPhrase ? englishPhraseText(*state) : std::string();
    leaveEnglishExpansionMode(inputContext, false);
    if (fromPhrase) {
        if (accuracyLogger_.enabled()) {
            DiagnosticCommitEvent ev;
            ev.app = inputContext->program();
            ev.shuangpin = state->context().useShuangpin();
            ev.trigger = "en_expand";
            ev.raw = phraseRaw;
            ev.seg = phraseRaw;
            ev.text = word;
            ev.len = AccuracyLogger::utf8Length(word);
            ev.pageSize = *config_.pageSize;
            ev.type = "en_expand";
            ev.pageTurns = state->diag_.pageTurns;
            ev.cursorMoves = state->diag_.cursorMoves;
            ev.preeditBs = state->diag_.preeditBs;
            ev.retypeOf = state->diag_.pendingRetypeOf;
            if (!state->diag_.segments.empty()) {
                const auto &seg = state->diag_.segments.back();
                ev.rank = seg.rank;
                ev.page = seg.page;
                ev.pageIdx = seg.pageIdx;
                ev.topK = seg.topK;
            }
            emitDiagnosticCommit(inputContext, std::move(ev));
        }
        inputContext->commitString(word);
        doReset(inputContext);
        return;
    }
    auto &context = state->context();
    auto segmentLength = context.size() - context.selectedLength();
    segmentLength = std::min(segmentLength, selectLength);
    if (segmentLength == 0) {
        updateUI(inputContext);
        return;
    }
    rewardEnglishPreference(inputContext);
    state->diag_.pendingTrigger = "en_expand";
    context.selectCustom(segmentLength, word);
    updateUI(inputContext);
}

bool PinyinEngine::showChineseEnglishCandidates(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    if (!*config_.chineseEnglishEnabled ||
        chineseEnglishTranslations_.empty() ||
        state->mode_ != PinyinMode::Normal || state->predictWords_ ||
        state->context().empty()) {
        return false;
    }

    auto &inputPanel = inputContext->inputPanel();
    auto candidateList = inputPanel.candidateList();
    if (!candidateList || candidateList->empty()) {
        return false;
    }
    const int cursorIndex = std::max(candidateList->cursorIndex(), 0);
    if (cursorIndex >= candidateList->size()) {
        return false;
    }

    const CandidateWord *sourceCandidate =
        &candidateList->candidate(cursorIndex);
    auto *pinyinCandidate =
        dynamic_cast<const PinyinAbstractCandidateWord *>(sourceCandidate);
    auto source = sourceCandidate->text().toStringForCommit();
    auto translationMatch = chineseEnglishTranslations_.lookupBest(source);

    // A position-1 Cloud Pinyin loading placeholder is not a meaningful
    // highlighted candidate. Fall back only in this specific case to the first
    // native Pinyin candidate; an ordinary dictionary miss must retain the
    // trigger key's original punctuation behavior.
    const auto *cloudCandidate =
        dynamic_cast<const CustomCloudPinyinCandidateWord *>(sourceCandidate);
    if (!translationMatch && cloudCandidate && !cloudCandidate->filled()) {
        for (int index = 0; index < candidateList->size(); index++) {
            const auto &candidate = candidateList->candidate(index);
            const auto *nativeCandidate =
                dynamic_cast<const PinyinCandidateWord *>(&candidate);
            if (!nativeCandidate) {
                continue;
            }
            auto nativeSource = candidate.text().toStringForCommit();
            auto nativeMatch =
                chineseEnglishTranslations_.lookupBest(nativeSource);
            if (nativeMatch) {
                sourceCandidate = &candidate;
                pinyinCandidate = nativeCandidate;
                source = std::move(nativeSource);
                translationMatch = std::move(nativeMatch);
                break;
            }
        }
    }
    if (!pinyinCandidate || pinyinCandidate->selectLength() == 0 ||
        !translationMatch) {
        return false;
    }

    auto englishCandidates = std::make_unique<CommonCandidateList>();
    englishCandidates->setPageSize(*config_.pageSize);
    englishCandidates->setCursorPositionAfterPaging(
        CursorPositionAfterPaging::ResetToFirst);
    const auto maximum =
        std::min(translationMatch.candidates->size(),
                 static_cast<size_t>(*config_.chineseEnglishMaxCandidates));
    for (size_t index = 0; index < maximum; index++) {
        englishCandidates->append<ChineseEnglishCandidateWord>(
            this, (*translationMatch.candidates)[index],
            translationMatch.matchedChinese, pinyinCandidate->selectLength());
    }
    englishCandidates->setSelectionKey(selectionKeys_);
    englishCandidates->setGlobalCursorIndex(0);

    state->chineseEnglishMode_ = true;
    state->chineseEnglishSource_ = source;
    state->chineseEnglishSourceIndex_ = cursorIndex;
    if (const auto *bulk = candidateList->toBulk()) {
        for (int index = 0; index < bulk->totalSize(); index++) {
            if (&bulk->candidateFromAll(index) == sourceCandidate) {
                state->chineseEnglishSourceIndex_ = index;
                break;
            }
        }
    }
    inputPanel.setAuxDown(
        Text(source == translationMatch.matchedChinese
                 ? std::format("[英译] {}", source)
                 : std::format("[英译] {} → {}", source,
                               translationMatch.matchedChinese)));
    inputPanel.setCandidateList(std::move(englishCandidates));
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
    return true;
}

void PinyinEngine::leaveChineseEnglishMode(InputContext *inputContext,
                                           bool restoreCandidate) {
    auto *state = inputContext->propertyFor(&factory_);
    if (!state->chineseEnglishMode_) {
        return;
    }

    auto source = std::move(state->chineseEnglishSource_);
    const int oldIndex = state->chineseEnglishSourceIndex_;
    state->chineseEnglishMode_ = false;
    state->chineseEnglishSource_.clear();
    state->chineseEnglishSourceIndex_ = -1;
    inputContext->inputPanel().setAuxDown(Text());
    if (!restoreCandidate) {
        return;
    }

    updateUI(inputContext);
    auto candidateList = inputContext->inputPanel().candidateList();
    auto *bulk = candidateList ? candidateList->toBulk() : nullptr;
    auto *bulkCursor = candidateList ? candidateList->toBulkCursor() : nullptr;
    if (bulk && bulkCursor && bulk->totalSize() > 0) {
        int restoreIndex = oldIndex;
        if (restoreIndex < 0 || restoreIndex >= bulk->totalSize() ||
            bulk->candidateFromAll(restoreIndex).text().toStringForCommit() !=
                source) {
            restoreIndex = 0;
            for (int index = 0; index < bulk->totalSize(); index++) {
                if (bulk->candidateFromAll(index).text().toStringForCommit() ==
                    source) {
                    restoreIndex = index;
                    break;
                }
            }
        }
        bulkCursor->setGlobalCursorIndex(restoreIndex);
        inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
    }
}

bool PinyinEngine::handleChineseEnglishTrigger(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    const bool trigger =
        event.key().check(*config_.chineseEnglishTrigger) && !event.isVirtual();
    if (state->chineseEnglishMode_) {
        if (trigger || event.key().check(FcitxKey_Escape)) {
            if (accuracyLogger_.enabled()) {
                state->diag_.inFlightAct = "zh_en";
            }
            leaveChineseEnglishMode(inputContext, true);
            event.filterAndAccept();
            return true;
        }
        return false;
    }

    if (trigger && showChineseEnglishCandidates(inputContext)) {
        if (accuracyLogger_.enabled()) {
            state->diag_.inFlightAct = "zh_en";
        }
        event.filterAndAccept();
        return true;
    }
    return false;
}

void PinyinEngine::selectChineseEnglishCandidate(InputContext *inputContext,
                                                 size_t selectLength,
                                                 const std::string &word) {
    leaveChineseEnglishMode(inputContext, false);
    auto *state = inputContext->propertyFor(&factory_);
    if (accuracyLogger_.enabled()) {
        state->diag_.inFlightAct = "zh_en";
    }
    auto &context = state->context();
    auto segmentLength = context.size() - context.selectedLength();
    segmentLength = std::min(segmentLength, selectLength);
    if (segmentLength == 0) {
        updateUI(inputContext);
        return;
    }
    state->diag_.pendingTrigger = "zh_en";
    context.selectCustom(segmentLength, word);
    updateUI(inputContext);
}

bool PinyinEngine::handle2nd3rdSelection(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList) {
        return false;
    }

    struct {
        const KeyList &list;
        int selection;
    } keyHandlers[] = {
        // Index starts with 0
        {.list = *config_.secondCandidate, .selection = 1},
        {.list = *config_.thirdCandidate, .selection = 2},
    };

    auto *state = inputContext->propertyFor(&factory_);
    int keyReleased = state->keyReleased_;
    int keyReleasedIndex = state->keyReleasedIndex_;
    // Keep these two values, and reset them in the state
    state->keyReleased_ = -1;
    state->keyReleasedIndex_ = -2;
    const bool isModifier = event.key().isModifier();
    if (event.isRelease()) {
        int idx = 0;
        for (auto &keyHandler : keyHandlers) {
            if (keyReleased == idx &&
                keyReleasedIndex == event.key().keyListIndex(keyHandler.list)) {
                if (isModifier) {
                    if (instance_->globalConfig().checkModifierOnlyKeyTimeout(
                            state->lastKeyPressedTime_) &&
                        keyHandler.selection < candidateList->size()) {
                        state->diag_.pendingTrigger = "2nd3rd";
                        candidateList->candidate(keyHandler.selection)
                            .select(inputContext);
                        state->diag_.pendingTrigger.clear();
                    }
                    state->lastKeyPressedTime_ = 0;
                    event.filterAndAccept();
                    return true;
                }
                event.filter();
                return true;
            }
            idx++;
        }
    }

    if (!event.filtered() && !event.isRelease()) {
        int idx = 0;
        for (auto &keyHandler : keyHandlers) {
            auto keyIdx = event.key().keyListIndex(keyHandler.list);
            if (keyIdx >= 0) {
                state->keyReleased_ = idx;
                state->keyReleasedIndex_ = keyIdx;
                if (isModifier) {
                    state->lastKeyPressedTime_ = now(CLOCK_MONOTONIC);
                    // don't forward to input method, but make it pass
                    // through to client.
                    event.filter();
                    return true;
                }
                if (keyHandler.selection < candidateList->size()) {
                    state->diag_.pendingTrigger = "2nd3rd";
                    candidateList->candidate(keyHandler.selection)
                        .select(inputContext);
                    state->diag_.pendingTrigger.clear();
                }
                event.filterAndAccept();
                return true;
            }
            idx++;
        }
    }
    return false;
}

bool PinyinEngine::handleCandidateList(
    KeyEvent &event, const std::shared_future<uint32_t> &keyChr) {
    auto *inputContext = event.inputContext();
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList) {
        return false;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (event.key().checkKeyList(*config_.currentCandidate) &&
        !state->predictWords_) {
        if (!candidateList->empty()) {
            event.filterAndAccept();
            int idx = std::max(candidateList->cursorIndex(), 0);
            state->diag_.pendingTrigger = "space";
            candidateList->candidate(idx).select(inputContext);
            state->diag_.pendingTrigger.clear();
            return true;
        }
    }

    if (event.isVirtual()) {
        return false;
    }

    int idx = event.key().keyListIndex(selectionKeys_);
    if (idx == -1 && *config_.useKeypadAsSelectionKey) {
        idx = event.key().keyListIndex(numpadSelectionKeys_);
    }
    if (idx >= 0) {
        event.filterAndAccept();
        if (idx < candidateList->size()) {
            state->diag_.pendingTrigger = "digit";
            candidateList->candidate(idx).select(inputContext);
            state->diag_.pendingTrigger.clear();
        }
        return true;
    }

    if (event.key().checkKeyList(*config_.prevPage)) {
        auto *pageable = candidateList->toPageable();
        if (!pageable->hasPrev()) {
            if (pageable->usedNextBefore()) {
                event.filterAndAccept();
                return true;
            }
            // Only let key go through if it can reach handlePunc.
            auto c = keyChr.get();
            if (event.key().hasModifier() || !c) {
                event.filterAndAccept();
                return true;
            }
        } else {
            event.filterAndAccept();
            pageable->prev();
            state->diag_.pageTurns++;
            if (accuracyLogger_.enabled()) {
                state->diag_.inFlightAct = "page";
                recordDiagnosticSnapshot(inputContext, "after_page");
            }
            inputContext->updateUserInterface(
                UserInterfaceComponent::InputPanel);
            return true;
        }
    }

    if (handleNextPage(event)) {
        return true;
    }

    if (auto *movable = candidateList->toCursorMovable()) {
        if (event.key().checkKeyList(*config_.nextCandidate)) {
            movable->nextCandidate();
            state->diag_.cursorMoves++;
            inputContext->updateUserInterface(
                UserInterfaceComponent::InputPanel);
            event.filterAndAccept();
            return true;
        }
        if (event.key().checkKeyList(*config_.prevCandidate)) {
            movable->prevCandidate();
            state->diag_.cursorMoves++;
            inputContext->updateUserInterface(
                UserInterfaceComponent::InputPanel);
            event.filterAndAccept();
            return true;
        }
    }
    return false;
}

bool PinyinEngine::handleNextPage(KeyEvent &event) const {
    auto *inputContext = event.inputContext();
    auto candidateList = inputContext->inputPanel().candidateList();
    if (event.key().checkKeyList(*config_.nextPage)) {
        event.filterAndAccept();
        auto *pageable = candidateList->toPageable();
        const bool hadNext = pageable && pageable->hasNext();
        if (hadNext) {
            auto *state = inputContext->propertyFor(&factory_);
            state->diag_.pageTurns++;
        }
        pageable->next();
        if (hadNext && accuracyLogger_.enabled()) {
            auto *state = inputContext->propertyFor(&factory_);
            state->diag_.inFlightAct = "page";
            recordDiagnosticSnapshot(inputContext, "after_page");
        }
        inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
        return true;
    }
    return false;
}

void PinyinEngine::updateFilter(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    auto &inputPanel = inputContext->inputPanel();

    updatePreedit(inputContext);
    Text aux;
    if (state->mode_ == PinyinMode::StrokeFilter) {
        aux.append(_("[Stroke Filtering]"));
        aux.append(pinyinhelper()->call<IPinyinHelper::prettyStrokeString>(
            state->strokeBuffer_.userInput()));
    }
    inputPanel.setAuxUp(aux);
    inputPanel.setAuxDown(Text());

    auto *candidateList =
        dynamic_cast<CommonCandidateList *>(inputPanel.candidateList().get());
    if (candidateList) {
        auto *pinyinTabbed = dynamic_cast<PinyinTabbedCandidateList *>(
            candidateList->toTabbed());
        if (state->strokeBuffer_.empty() &&
            (!pinyinTabbed || !pinyinTabbed->checked())) {
            candidateList->clearFilter();
        } else {
            candidateList->setFilter([this, pinyinTabbed,
                                      state](const CandidateWord &candidate)
                                         -> bool {
                if (pinyinTabbed && !pinyinTabbed->filter(candidate)) {
                    return false;
                }
                if (!state->strokeBuffer_.empty()) {
                    // For stroke candidate, skip if we are doing stroke filter.
                    if (dynamic_cast<const StrokeCandidateWord *>(&candidate)) {
                        return false;
                    }
                    auto str = candidate.text().toStringForCommit();
                    if (auto length = utf8::lengthValidated(str);
                        length != utf8::INVALID_LENGTH && length >= 1) {
                        auto charRange = utf8::MakeUTF8CharRange(str);
                        for (auto iter = std::begin(charRange),
                                  end = std::end(charRange);
                             iter != end; ++iter) {
                            std::string chr(iter.charRange().first,
                                            iter.charRange().second);
                            auto stroke =
                                pinyinhelper()
                                    ->call<IPinyinHelper::reverseLookupStroke>(
                                        chr);
                            if (stroke.starts_with(
                                    state->strokeBuffer_.userInput())) {
                                return true;
                            }
                        }
                    }
                    return false;
                }
                return true;
            });
        }

        if (candidateList->totalPages() > 0) {
            candidateList->setPage(0);
        }
    }
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

void PinyinEngine::updateForgetCandidate(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    auto &inputPanel = inputContext->inputPanel();
    inputPanel.reset();

    updatePreedit(inputContext);
    Text aux(_("[Select the word to remove from history]"));
    inputPanel.setAuxUp(aux);

    auto candidateList = std::make_unique<CommonCandidateList>();
    candidateList->setPageSize(*config_.pageSize);
    candidateList->setCursorPositionAfterPaging(
        CursorPositionAfterPaging::ResetToFirst);

    auto *origCandidateList = state->forgetCandidateList_->toBulk();
    for (int i = 0; i < origCandidateList->totalSize(); i++) {
        const auto &candidate = origCandidateList->candidateFromAll(i);
        if (const auto *pyCandidate =
                dynamic_cast<const PinyinCandidateWord *>(&candidate)) {
            if (static_cast<size_t>(pyCandidate->candidateIndex()) >=
                    state->context().candidatesToCursor().size() ||
                state->context()
                    .candidateFullPinyin(state->context().candidatesToCursor()
                                             [pyCandidate->candidateIndex()])
                    .empty()) {
                continue;
            }

            candidateList->append<ForgetCandidateWord>(
                this, pyCandidate->text(), pyCandidate->candidateIndex());
        }
    }
    candidateList->setSelectionKey(selectionKeys_);
    if (!candidateList->empty()) {
        candidateList->setGlobalCursorIndex(0);
    }
    inputContext->inputPanel().setCandidateList(std::move(candidateList));
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

void PinyinEngine::resetStroke(InputContext *inputContext) const {
    auto *state = inputContext->propertyFor(&factory_);
    state->strokeBuffer_.clear();
    if (state->mode_ == PinyinMode::StrokeFilter) {
        state->mode_ = PinyinMode::Normal;
    }
}

void PinyinEngine::resetForgetCandidate(InputContext *inputContext) const {
    auto *state = inputContext->propertyFor(&factory_);
    state->forgetCandidateList_.reset();
    if (state->mode_ == PinyinMode::ForgetCandidate) {
        state->mode_ = PinyinMode::Normal;
    }
}

void PinyinEngine::forgetCandidate(InputContext *inputContext, size_t index) {
    auto *state = inputContext->propertyFor(&factory_);

    const std::string currentInput = state->context().userInput();

    if (index < state->context().candidatesToCursor().size()) {
        const auto &sentence = state->context().candidatesToCursor()[index];
        if (accuracyLogger_.enabled() && !isDiagnosticSensitive(inputContext)) {
            int rank = static_cast<int>(index);
            auto candList = state->forgetCandidateList_
                                ? state->forgetCandidateList_
                                : inputContext->inputPanel().candidateList();
            if (candList && candList->toBulk()) {
                const auto *bulk = candList->toBulk();
                for (int i = 0; i < bulk->totalSize(); ++i) {
                    const auto *pyCand =
                        dynamic_cast<const PinyinCandidateWord *>(
                            &bulk->candidateFromAll(i));
                    if (pyCand && static_cast<size_t>(
                                      pyCand->candidateIndex()) == index) {
                        rank = i;
                        break;
                    }
                }
            }
            DiagnosticForgetEvent ev;
            ev.raw = currentInput;
            ev.text = sentence.toString();
            ev.rank = rank;
            ev.app = inputContext->program();
            accuracyLogger_.logForget(ev);
        }
        // If this is a word, remove it from user dict.
        if (sentence.size() == 1) {
            auto py = state->context().candidateFullPinyin(index);
            state->context().ime()->dict()->removeWord(
                libime::PinyinDictionary::UserDict, py, sentence.toString());
        }
        for (const auto &word : sentence.sentence()) {
            state->context().ime()->model()->history().forget(word->word());
        }
    }
    resetForgetCandidate(inputContext);
    doReset(inputContext);

    state->context().type(currentInput);
    updateUI(inputContext);
}

void PinyinEngine::saveCustomPhrase() {
    instance_->eventDispatcher().scheduleWithContext(watch(), [this]() {
        StandardPaths::global().safeSave(
            StandardPathsType::PkgData, "pinyin/customphrase", [this](int fd) {
                OFDStreamBuf buffer(fd);
                std::ostream out(&buffer);
                try {
                    customPhrase_.save(out);
                    return static_cast<bool>(out);
                } catch (const std::exception &e) {
                    PINYIN_ERROR()
                        << "Failed to save custom phrase: " << e.what();
                    return false;
                }
            });
    });
}

void PinyinEngine::pinCustomPhrase(InputContext *inputContext,
                                   const std::string &customPhrase) {
    auto *state = inputContext->propertyFor(&factory_);
    auto &context = state->context();
    // Precompute some values.
    const auto selectedLength = context.selectedLength();
    const auto pyLength = context.cursor() > selectedLength
                              ? context.cursor() - selectedLength
                              : std::string::npos;
    const auto py = context.userInput().substr(selectedLength, pyLength);
    customPhrase_.pinPhrase(py, customPhrase);

    resetStroke(inputContext);
    updateUI(inputContext);
    saveCustomPhrase();
}

void PinyinEngine::deleteCustomPhrase(InputContext *inputContext,
                                      const std::string &customPhrase) {
    auto *state = inputContext->propertyFor(&factory_);
    auto &context = state->context();
    // Precompute some values.
    const auto selectedLength = context.selectedLength();
    const auto pyLength = context.cursor() > selectedLength
                              ? context.cursor() - selectedLength
                              : std::string::npos;
    const auto py = context.userInput().substr(selectedLength, pyLength);
    customPhrase_.removePhrase(py, customPhrase);

    resetStroke(inputContext);
    updateUI(inputContext);
    saveCustomPhrase();
}

bool PinyinEngine::handleStrokeFilter(
    KeyEvent &event, const std::shared_future<uint32_t> &keyChr) {
    auto *inputContext = event.inputContext();
    auto candidateList = inputContext->inputPanel().candidateList();
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ == PinyinMode::Normal) {
        if (candidateList && !candidateList->empty() &&
            candidateList->toBulk() &&
            event.key().checkKeyList(*config_.selectByStroke) &&
            pinyinhelper()) {
            resetStroke(inputContext);
            state->mode_ = PinyinMode::StrokeFilter;
            updateFilter(inputContext);
            handleNextPage(event);

            event.filterAndAccept();
            return true;
        }
        return false;
    }

    if (state->mode_ != PinyinMode::StrokeFilter) {
        return false;
    }

    event.filterAndAccept();
    // A special case that allow prev page to quit stroke filtering.
    if ((state->strokeBuffer_.empty() &&
         event.key().checkKeyList(*config_.prevPage))) {
        auto candidateList = inputContext->inputPanel().candidateList();
        if (candidateList && candidateList->toPageable() &&
            candidateList->toPageable()->currentPage() <= 1) {
            resetStroke(inputContext);
            updateUI(inputContext);
            return true;
        }
    }

    if (handleCandidateList(event, keyChr)) {
        return true;
    }
    // Skip all key combination.
    if (event.key().states().testAny(KeyState::SimpleMask)) {
        return true;
    }

    if (event.key().check(FcitxKey_Escape)) {
        resetStroke(inputContext);
        updateUI(inputContext);
        return true;
    }
    if (event.key().check(FcitxKey_BackSpace)) {
        // Do backspace is stroke is not empty.
        if (!state->strokeBuffer_.empty()) {
            state->strokeBuffer_.backspace();
            updateFilter(inputContext);
        } else {
            // Exit stroke mode when stroke buffer is empty.
            resetStroke(inputContext);
            updateUI(inputContext);
        }
        return true;
    }
    // if it gonna commit something
    auto c = keyChr.get();
    if (!c) {
        return true;
    }

    if (event.key().check(FcitxKey_h) || event.key().check(FcitxKey_p) ||
        event.key().check(FcitxKey_s) || event.key().check(FcitxKey_n) ||
        event.key().check(FcitxKey_z)) {
        static const std::unordered_map<FcitxKeySym, char> strokeMap{
            {FcitxKey_h, '1'},
            {FcitxKey_s, '2'},
            {FcitxKey_p, '3'},
            {FcitxKey_n, '4'},
            {FcitxKey_z, '5'}};
        if (auto iter = strokeMap.find(event.key().sym());
            iter != strokeMap.end()) {
            state->strokeBuffer_.type(iter->second);
            updateFilter(inputContext);
        }
    }

    return true;
}

bool PinyinEngine::handleForgetCandidate(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto candidateList = inputContext->inputPanel().candidateList();
    auto *state = inputContext->propertyFor(&factory_);
    if (state->mode_ == PinyinMode::Normal) {
        if (!state->predictWords_ && candidateList && !candidateList->empty() &&
            candidateList->toBulk() &&
            event.key().checkKeyList(*config_.forgetWord)) {
            resetForgetCandidate(inputContext);
            state->forgetCandidateList_ = std::move(candidateList);
            state->mode_ = PinyinMode::ForgetCandidate;
            updateForgetCandidate(inputContext);
            event.filterAndAccept();
            return true;
        }
        return false;
    }

    if (state->mode_ != PinyinMode::ForgetCandidate) {
        return false;
    }

    event.filterAndAccept();
    // Skip all key combination.
    if (event.key().states().testAny(KeyState::SimpleMask)) {
        return true;
    }

    if (event.key().check(FcitxKey_Escape)) {
        resetForgetCandidate(inputContext);
        updateUI(inputContext);
        return true;
    }
    return true;
}

bool PinyinEngine::handlePunc(KeyEvent &event,
                              const std::shared_future<uint32_t> &keyChr) {
    auto *inputContext = event.inputContext();
    auto candidateList = inputContext->inputPanel().candidateList();
    auto *state = inputContext->propertyFor(&factory_);
    if (event.filtered()) {
        return false;
    }
    // if it gonna commit something
    auto c = keyChr.get();
    if (event.key().hasModifier() || !c) {
        // Handle quick phrase with modifier
        if (event.key().check(*config_.quickphraseKey) && quickphrase()) {
            quickphrase()->call<IQuickPhrase::trigger>(inputContext, "", "", "",
                                                       "", Key());
            event.filterAndAccept();
            return true;
        }
        return false;
    }
    if (candidateList && !candidateList->empty()) {
        int idx = std::max(candidateList->cursorIndex(), 0);
        state->diag_.pendingTrigger = "punc";
        candidateList->candidate(idx).select(inputContext);
        state->diag_.pendingTrigger.clear();
    }

    // We can't emit punctuation right now, since it's not yet fully selected.
    // There is an option to split the current input, however, it may not be
    // sane to do so based on the partial input and cursor location. E.g.
    // current input is n|i hao, and you press ",". Candidate will be filtered
    // until "ni", instead of "n". which means you are not inserting "," between
    // n & i. Thus, let's just make it select the default candidate.
    // Also, it can not work with punctuation candidate, or type punc in pair.
    if (!state->context().empty()) {
        event.filterAndAccept();
        return true;
    }
    // It's a key not handled by engine, just clear the word context.
    // Need to do after candidate selection, so the context is properly reset.
    state->context().clearContextWords();

    std::string punc;
    std::string puncAfter;
    // skip key pad
    if (c && !event.key().isKeyPad()) {
        auto candidates =
            punctuation()->call<IPunctuation::getPunctuationCandidates>("zh_CN",
                                                                        c);
        auto pushResult = punctuation()->call<IPunctuation::pushPunctuationV2>(
            "zh_CN", inputContext, c);
        if (candidates.size() == 1) {
            std::tie(punc, puncAfter) = pushResult;
        } else if (candidates.size() > 1) {
            updatePuncCandidate(inputContext, utf8::UCS4ToUTF8(c), candidates);
            event.filterAndAccept();
            return true;
        }
    }
    if (!event.isVirtual() && event.key().check(*config_.quickphraseKey) &&
        quickphrase()) {
        auto keyString = utf8::UCS4ToUTF8(c);
        // s is punc or key
        auto output = !punc.empty() ? (punc + puncAfter) : keyString;
        // alt is key or empty
        auto altOutput = !punc.empty() ? keyString : "";
        // if no punc: key -> key (s = key, alt = empty)
        // if there's punc: key -> punc, return -> key (s = punc, alt =
        // key)
        std::string text;
        if (!output.empty()) {
            if (!altOutput.empty()) {
                text = _("Press {} for {} and Return for {}", keyString, output,
                         altOutput);
            } else {
                text = _("Press {} for {}", keyString, output);
            }
        }
        quickphrase()->call<IQuickPhrase::trigger>(
            inputContext, text, "", output, altOutput, *config_.quickphraseKey);
        event.filterAndAccept();
        return true;
    }
    if (!punc.empty()) {
        event.filterAndAccept();
        auto paired = punc + puncAfter;
        if (inputContext->capabilityFlags().test(
                CapabilityFlag::CommitStringWithCursor)) {
            if (size_t length = utf8::lengthValidated(punc);
                length != 0 && length != utf8::INVALID_LENGTH) {
                inputContext->commitStringWithCursor(paired, length);
            } else {
                inputContext->commitString(paired);
            }
        } else {
            inputContext->commitString(paired);
            if (size_t length = utf8::lengthValidated(puncAfter);
                length != 0 && length != utf8::INVALID_LENGTH) {
                for (size_t i = 0; i < length; i++) {
                    inputContext->forwardKey(Key(FcitxKey_Left));
                }
            }
        }
    }
    state->lastIsPunc_ = true;
    return false;
}

bool PinyinEngine::handleCompose(KeyEvent &event) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    if (event.key().states().testAny(
            KeyStates{KeyState::Ctrl, KeyState::Super}) ||
        state->mode_ != PinyinMode::Normal) {
        return false;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (event.filtered()) {
        return false;
    }
    auto compose =
        instance_->processComposeString(inputContext, event.key().sym());
    if (!compose) {
        // invalid compose or in the middle of compose.
        event.filterAndAccept();
        return true;
    }
    // Handle the key just like punc select.
    if (!compose->empty()) {
        // Reset predict in case we are in predict.
        resetPredict(inputContext);
        // punc like auto selection.
        auto candidateList = inputContext->inputPanel().candidateList();
        if (candidateList && !candidateList->empty()) {
            state->diag_.pendingTrigger = "compose";
            candidateList->candidate(0).select(inputContext);
            state->diag_.pendingTrigger.clear();
        }
        inputContext->commitString(*compose);
        event.filterAndAccept();
        return true;
    }
    return false;
}

void PinyinEngine::resetPredict(InputContext *inputContext) {
    auto *state = inputContext->propertyFor(&factory_);
    if (!state->predictWords_) {
        return;
    }
    state->predictWords_.reset();
    inputContext->inputPanel().reset();
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

class PinyinEngine::DiagnosticKeyGuard {
public:
    DiagnosticKeyGuard(PinyinEngine *engine, InputContext *ic,
                       PinyinState *state, const Key &key, bool armed)
        : engine_(engine), ic_(ic), state_(state), armed_(armed) {
        if (armed_) {
            auto &d = state_->diag_;
            d.keyInFlight = true;
            d.keyFinalized = false;
            d.inFlightTsMs = AccuracyLogger::nowMs();
            d.inFlightAct.clear();
            d.inFlightWasActive =
                engine_->isDiagnosticCompositionActive(state_);
            state_->inFlightDiagKey_ = key;
        }
    }

    ~DiagnosticKeyGuard() {
        if (!armed_) {
            return;
        }
        auto &d = state_->diag_;
        if (d.keyInFlight && !d.keyFinalized) {
            const bool isActiveNow =
                engine_->isDiagnosticCompositionActive(state_);
            if (d.inFlightWasActive || isActiveNow) {
                engine_->finalizeInFlightDiagnosticKey(ic_);
            }
        }
        d.keyInFlight = false;
        d.keyFinalized = false;
        d.inFlightAct.clear();
    }

    DiagnosticKeyGuard(const DiagnosticKeyGuard &) = delete;
    DiagnosticKeyGuard &operator=(const DiagnosticKeyGuard &) = delete;

private:
    PinyinEngine *engine_;
    InputContext *ic_;
    PinyinState *state_;
    bool armed_;
};

namespace {

std::optional<int> classifyEmptyPostEditKey(const Key &key) {
    if (key.check(FcitxKey_BackSpace)) {
        return 0;
    }
    if (key.check(FcitxKey_BackSpace, KeyState::Ctrl)) {
        return 1;
    }
    if (key.check(FcitxKey_Delete) || key.check(FcitxKey_KP_Delete)) {
        return 2;
    }
    if (key.check(FcitxKey_Delete, KeyState::Ctrl) ||
        key.check(FcitxKey_KP_Delete, KeyState::Ctrl)) {
        return 3;
    }
    if (key.check(FcitxKey_Left) || key.check(FcitxKey_KP_Left) ||
        key.check(FcitxKey_Right) || key.check(FcitxKey_KP_Right) ||
        key.check(FcitxKey_Left, KeyState::Ctrl) ||
        key.check(FcitxKey_KP_Left, KeyState::Ctrl) ||
        key.check(FcitxKey_Right, KeyState::Ctrl) ||
        key.check(FcitxKey_KP_Right, KeyState::Ctrl) ||
        key.check(FcitxKey_Home) || key.check(FcitxKey_KP_Home) ||
        key.check(FcitxKey_End) || key.check(FcitxKey_KP_End)) {
        return 4;
    }
    return std::nullopt;
}

bool isDeletionPostEditKind(int kind) { return kind >= 0 && kind <= 3; }

} // namespace

void PinyinEngine::keyEvent(const InputMethodEntry &entry, KeyEvent &event) {
    FCITX_UNUSED(entry);
    PINYIN_DEBUG() << "Pinyin receive key: " << event.key() << " "
                   << event.isRelease();
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);

    bool diagArmKey = false;
    if (accuracyLogger_.enabled()) {
        if (isDiagnosticSensitive(inputContext)) {
            state->diag_.clearAll();
        } else {
            diagArmKey = (!event.isRelease() && !event.key().isModifier()) ||
                         (event.isRelease() && state->keyReleased_ >= 0 &&
                          event.key().isModifier());
        }
    }
    DiagnosticKeyGuard diagKeyGuard(this, inputContext, state, event.key(),
                                    diagArmKey);

    std::shared_future<uint32_t> keyChr =
        std::async(std::launch::deferred, [sym = event.key().sym()] {
            return Key::keySymToUnicode(sym);
        }).share();
    std::shared_future<std::string> keyStr =
        std::async(std::launch::deferred, [&keyChr] {
            return utf8::UCS4ToUTF8(keyChr.get());
        }).share();

    // 2nd/3rd selection is allowed to be modifier only, handle them before we
    // skip the release.
    if (handle2nd3rdSelection(event)) {
        return;
    }

    // by pass all key release
    if (event.isRelease()) {
        return;
    }

    // Small hack to debug tabbed candidate on desktop.
#if 0
    KeyList list;
    list.push_back(Key(FcitxKey_1, KeyState::Alt));
    list.push_back(Key(FcitxKey_2, KeyState::Alt));
    list.push_back(Key(FcitxKey_3, KeyState::Alt));
    list.push_back(Key(FcitxKey_4, KeyState::Alt));
    list.push_back(Key(FcitxKey_5, KeyState::Alt));
    list.push_back(Key(FcitxKey_6, KeyState::Alt));
    if (auto candidateList = inputContext->inputPanel().candidateList()) {
        if (auto *tabbed = candidateList->toTabbed()) {
            auto actions = tabbed->tabActions();
            if (auto idx = event.key().keyListIndex(list); idx >= 0 && idx < actions.size()) {
                tabbed->triggerTabAction(actions[idx].id());
                event.filterAndAccept();
                return;
            }
        }
    }
#endif

    if (handlePuncCandidate(event)) {
        return;
    }

    // and by pass all modifier
    if (event.key().isModifier()) {
        return;
    }

    if (handleCloudpinyinTrigger(event)) {
        return;
    }

    auto candidateList = inputContext->inputPanel().candidateList();
    bool lastIsPunc = state->lastIsPunc_;
    state->lastIsPunc_ = false;

    if (handleEnglishExpansionTrigger(event)) {
        return;
    }
    if (state->englishExpansionMode_) {
        // The temporary page owns selection and navigation. Other input first
        // restores its underlying word or phrase and is then processed below.
        if (handleCandidateList(event, keyChr)) {
            return;
        }
        leaveEnglishExpansionMode(inputContext, true);
        candidateList = inputContext->inputPanel().candidateList();
    }

    if (handleChineseEnglishTrigger(event)) {
        return;
    }
    if (state->chineseEnglishMode_) {
        // Candidate selection and navigation operate on the temporary English
        // list. Any other key first returns to the unchanged Pinyin context and
        // is then handled normally below.
        if (handleCandidateList(event, keyChr)) {
            return;
        }
        leaveChineseEnglishMode(inputContext, true);
        candidateList = inputContext->inputPanel().candidateList();
    }

    if (state->mode_ == PinyinMode::EnglishPhrase &&
        handleEnglishPhrase(event, keyChr, keyStr)) {
        return;
    }

    if (handleStrokeFilter(event, keyChr)) {
        return;
    }

    if (handleCompose(event)) {
        return;
    }

    if (startEnglishPhrase(event)) {
        return;
    }

    // handle number key selection and prev/next page/candidate.
    if (handleCandidateList(event, keyChr)) {
        return;
    }

    if (handleForgetCandidate(event)) {
        return;
    }

    // In prediction, as long as it's not candidate selection, clear, then
    // fallback
    // to remaining operation.
    if (state->predictWords_) {
        resetPredict(inputContext);
        if (event.key().check(FcitxKey_Escape) ||
            (event.key().check(FcitxKey_BackSpace) &&
             (*config_.backspaceBehaviorOnPrediction ==
                  BackspaceBehaviorOnPrediction::OnlyClearCandidates ||
              (*config_.backspaceBehaviorOnPrediction ==
                   BackspaceBehaviorOnPrediction::
                       BackspaceWhenNotUsingOnScreenKeyboard &&
               event.isVirtual()))) ||
            event.key().check(FcitxKey_Delete)) {
            event.filterAndAccept();
            return;
        }
    }

    auto checkSp = [this, &keyChr](const KeyEvent &event, PinyinState *state) {
        auto shuangpinProfile = ime_->shuangpinProfile();
        if (!state->context().useShuangpin() || !shuangpinProfile ||
            !event.key().isSimple()) {
            return false;
        }
        // event.key().isSimple() make sure the return value is within range of
        // char.
        char chr = keyChr.get();
        return (!state->context().empty() &&
                shuangpinProfile->validInput().contains(chr)) ||
               (state->context().empty() &&
                shuangpinProfile->validInitial().contains(chr));
    };

    if (!event.key().hasModifier() && quickphrase() &&
        !quickphraseTriggerRegex_.empty() && !keyStr.get().empty() &&
        state->context().selectedLength() == 0 &&
        state->context().cursor() == state->context().size()) {
        std::string text =
            stringutils::concat(state->context().userInput(), keyStr.get());
        for (const auto &reg : quickphraseTriggerRegex_) {
            if (std::regex_search(text, reg,
                                  std::regex_constants::match_default)) {
                // Keep the current state before reset.
                const std::string origin = state->context().userInput();
                doReset(inputContext);
                quickphrase()->call<IQuickPhrase::trigger>(inputContext, "", "",
                                                           "", "", Key());
                quickphrase()->call<IQuickPhrase::setBufferWithRestoreCallback>(
                    inputContext, text, origin,
                    [this](InputContext *ic, const std::string &origin) {
                        if (this->instance()->inputMethodEngine(ic) == this) {
                            auto *state = ic->propertyFor(&factory_);
                            doReset(ic);
                            state->context().type(origin);
                            updateUI(ic);
                        }
                    });
                event.filterAndAccept();
                return;
            }
        }
    }

    const bool wasEmpty = state->context().empty();
    if (wasEmpty && state->hasPendingLearn()) {
        const int64_t elapsedMs =
            monotonicNowMs() - state->pendingLearnTimestampMs_;
        const auto postKind = classifyEmptyPostEditKey(event.key());
        if (elapsedMs < 0 || elapsedMs > PendingLearnWindowMs) {
            flushPendingLearn(state);
        } else if (postKind.has_value() && isDeletionPostEditKind(*postKind)) {
            if (!(lastIsPunc && event.key().check(FcitxKey_BackSpace))) {
                discardPendingLearn(state, true);
            }
        } else if (!postKind.has_value()) {
            flushPendingLearn(state);
        }
    }
    bool handledEmptyBs = false;
    if (event.key().isLAZ() || event.key().isUAZ() ||
        (event.key().check(FcitxKey_apostrophe) && !state->context().empty()) ||
        checkSp(event, state)) {
        // first v, use it to trigger quickphrase
        if (*config_.useVAsQuickphrase && quickphrase() &&
            state->context().empty()) {
            const bool isSp = state->context().useShuangpin();
            if ((event.key().check(FcitxKey_v) && !isSp) ||
                (event.key().check(FcitxKey_V) && isSp)) {
                closeDiagnosticPostBs(inputContext, "other_key", true);
                const std::string leadingString =
                    Key::keySymToUTF8(event.key().sym());

                quickphrase()->call<IQuickPhrase::trigger>(
                    inputContext, "", leadingString, "", "",
                    Key(FcitxKey_None));
                event.filterAndAccept();
                return;
            }
        }
        event.filterAndAccept();
        if (!state->context().type(keyStr.get())) {
            return;
        }
        if (wasEmpty && state->diag_.postBsActive) {
            const int64_t nowMs = AccuracyLogger::nowMs();
            const bool hadDeletion =
                (state->diag_.postBsCount + state->diag_.postCtrlBsCount +
                 state->diag_.postDelCount) > 0;
            if (nowMs - state->diag_.postBsLastTsMs >
                AccuracyLogger::PostBsWindowMs) {
                closeDiagnosticPostBs(inputContext, "timeout", true);
            } else if (hadDeletion) {
                const uint64_t retypeCommitId = state->diag_.postBsCommitId;
                closeDiagnosticPostBs(inputContext, "retype", true);
                state->diag_.pendingRetypeOf = retypeCommitId;
            } else {
                closeDiagnosticPostBs(inputContext, "other_key", true);
            }
        }
    } else if (!state->context().empty()) {
        // key to handle when it is not empty.
        if (event.key().check(FcitxKey_BackSpace)) {
            const std::string beforeInput = state->context().userInput();
            const size_t beforeSelected = state->context().selectedLength();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext)) {
                if (*config_.useBackSpaceToUnselect && beforeSelected > 0) {
                    state->diag_.inFlightAct = "unselect";
                    recordDiagnosticSnapshot(inputContext, "before_unselect");
                } else {
                    state->diag_.inFlightAct = "bs";
                    recordDiagnosticSnapshot(inputContext, "before_bs");
                }
            }
            if (*config_.useBackSpaceToUnselect &&
                state->context().selectedLength()) {
                state->context().cancel();
            } else {
                state->context().backspace();
            }
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext)) {
                if (state->context().selectedLength() < beforeSelected) {
                    state->diag_.preeditUnselect++;
                    if (!state->diag_.segments.empty()) {
                        state->diag_.segments.pop_back();
                    }
                } else if (state->context().userInput() != beforeInput) {
                    state->diag_.preeditBs++;
                    if (state->diag_.preeditEdits.size() <
                        AccuracyLogger::MaxPreeditEdits) {
                        state->diag_.preeditEdits.push_back(
                            {beforeInput, state->context().userInput()});
                    }
                }
            }
            if (state->context().empty()) {
                state->diag_.resetComposition();
            }
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Delete) ||
                   event.key().check(FcitxKey_KP_Delete)) {
            const std::string beforeInput = state->context().userInput();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext) &&
                state->context().cursor() < state->context().size()) {
                state->diag_.inFlightAct = "bs";
                recordDiagnosticSnapshot(inputContext, "before_bs");
            }
            state->context().del();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext) &&
                state->context().userInput() != beforeInput) {
                state->diag_.preeditBs++;
                if (state->diag_.preeditEdits.size() <
                    AccuracyLogger::MaxPreeditEdits) {
                    state->diag_.preeditEdits.push_back(
                        {beforeInput, state->context().userInput()});
                }
            }
            if (state->context().empty()) {
                state->diag_.resetComposition();
            }
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_BackSpace, KeyState::Ctrl)) {
            const std::string beforeInput = state->context().userInput();
            const size_t beforeSelected = state->context().selectedLength();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext)) {
                if (state->context().cursor() == beforeSelected &&
                    beforeSelected > 0) {
                    state->diag_.inFlightAct = "unselect";
                    recordDiagnosticSnapshot(inputContext, "before_unselect");
                } else {
                    state->diag_.inFlightAct = "bs";
                    recordDiagnosticSnapshot(inputContext, "before_bs");
                }
            }
            if (state->context().cursor() ==
                state->context().selectedLength()) {
                state->context().cancel();
            }
            auto cursor = state->context().pinyinBeforeCursor();
            if (cursor >= 0) {
                state->context().erase(cursor, state->context().cursor());
            }
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext)) {
                if (state->context().selectedLength() < beforeSelected) {
                    state->diag_.preeditUnselect++;
                    if (!state->diag_.segments.empty()) {
                        state->diag_.segments.pop_back();
                    }
                }
                if (state->context().userInput() != beforeInput) {
                    state->diag_.preeditBs++;
                    if (state->diag_.preeditEdits.size() <
                        AccuracyLogger::MaxPreeditEdits) {
                        state->diag_.preeditEdits.push_back(
                            {beforeInput, state->context().userInput()});
                    }
                }
            }
            if (state->context().empty()) {
                state->diag_.resetComposition();
            }
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Delete, KeyState::Ctrl) ||
                   event.key().check(FcitxKey_KP_Delete, KeyState::Ctrl)) {
            const std::string beforeInput = state->context().userInput();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext) &&
                state->context().cursor() < state->context().size()) {
                state->diag_.inFlightAct = "bs";
                recordDiagnosticSnapshot(inputContext, "before_bs");
            }
            auto cursor = state->context().pinyinAfterCursor();
            if (cursor >= 0 &&
                static_cast<size_t>(cursor) <= state->context().size()) {
                state->context().erase(state->context().cursor(), cursor);
            }
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext) &&
                state->context().userInput() != beforeInput) {
                state->diag_.preeditBs++;
                if (state->diag_.preeditEdits.size() <
                    AccuracyLogger::MaxPreeditEdits) {
                    state->diag_.preeditEdits.push_back(
                        {beforeInput, state->context().userInput()});
                }
            }
            if (state->context().empty()) {
                state->diag_.resetComposition();
            }
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Home) ||
                   event.key().check(FcitxKey_KP_Home)) {
            state->context().setCursor(state->context().selectedLength());
            state->diag_.cursorMoves++;
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_End) ||
                   event.key().check(FcitxKey_KP_End)) {
            state->context().setCursor(state->context().size());
            state->diag_.cursorMoves++;
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Left) ||
                   event.key().check(FcitxKey_KP_Left)) {
            const size_t beforeSelected = state->context().selectedLength();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext) &&
                state->context().cursor() == beforeSelected &&
                beforeSelected > 0) {
                state->diag_.inFlightAct = "unselect";
                recordDiagnosticSnapshot(inputContext, "before_unselect");
            }
            if (state->context().cursor() ==
                state->context().selectedLength()) {
                state->context().cancel();
            }
            if (state->context().selectedLength() < beforeSelected) {
                state->diag_.preeditUnselect++;
                if (!state->diag_.segments.empty()) {
                    state->diag_.segments.pop_back();
                }
            }
            auto cursor = state->context().cursor();
            if (cursor > 0) {
                state->context().setCursor(cursor - 1);
            }
            state->diag_.cursorMoves++;
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Right) ||
                   event.key().check(FcitxKey_KP_Right)) {
            auto cursor = state->context().cursor();
            if (cursor < state->context().size()) {
                state->context().setCursor(cursor + 1);
            }
            state->diag_.cursorMoves++;
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Left, KeyState::Ctrl) ||
                   event.key().check(FcitxKey_KP_Left, KeyState::Ctrl)) {
            const size_t beforeSelected = state->context().selectedLength();
            if (accuracyLogger_.enabled() &&
                !isDiagnosticSensitive(inputContext) &&
                state->context().cursor() == beforeSelected &&
                beforeSelected > 0) {
                state->diag_.inFlightAct = "unselect";
                recordDiagnosticSnapshot(inputContext, "before_unselect");
            }
            if (state->context().cursor() ==
                state->context().selectedLength()) {
                state->context().cancel();
            }
            if (state->context().selectedLength() < beforeSelected) {
                state->diag_.preeditUnselect++;
                if (!state->diag_.segments.empty()) {
                    state->diag_.segments.pop_back();
                }
            }
            auto cursor = state->context().pinyinBeforeCursor();
            if (cursor >= 0) {
                state->context().setCursor(cursor);
            }
            state->diag_.cursorMoves++;
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Right, KeyState::Ctrl) ||
                   event.key().check(FcitxKey_KP_Right, KeyState::Ctrl)) {
            auto cursor = state->context().pinyinAfterCursor();
            if (cursor >= 0 &&
                static_cast<size_t>(cursor) <= state->context().size()) {
                state->context().setCursor(cursor);
            }
            state->diag_.cursorMoves++;
            event.filterAndAccept();
        } else if (event.key().check(FcitxKey_Escape)) {
            if (accuracyLogger_.enabled()) {
                state->diag_.inFlightAct = "abort";
            }
            emitDiagnosticAbort(inputContext);
            state->context().clear();
            state->diag_.resetComposition();
            event.filterAndAccept();
        } else if (event.key().checkKeyList(*config_.commitRawInput)) {
            auto text = preeditCommitString(inputContext);
            if (accuracyLogger_.enabled()) {
                state->diag_.inFlightAct = "commit_raw";
                DiagnosticCommitEvent ev;
                ev.app = inputContext->program();
                ev.shuangpin = state->context().useShuangpin();
                ev.trigger = "raw_enter";
                ev.raw = state->context().userInput();
                ev.seg = !state->diag_.initialSeg.empty()
                             ? state->diag_.initialSeg
                             : state->context().preedit(
                                   libime::PinyinPreeditMode::RawText);
                ev.text = text;
                ev.len = AccuracyLogger::utf8Length(text);
                ev.pageSize = *config_.pageSize;
                ev.type = "raw";
                ev.pageTurns = state->diag_.pageTurns;
                ev.cursorMoves = state->diag_.cursorMoves;
                ev.preeditBs = state->diag_.preeditBs;
                ev.preeditUnselect = state->diag_.preeditUnselect;
                ev.preeditEdits = state->diag_.preeditEdits;
                ev.topK = snapshotDiagnosticTopK(inputContext);
                ev.retypeOf = state->diag_.pendingRetypeOf;
                emitDiagnosticCommit(inputContext, std::move(ev));
            }
            rewardEnglishPreference(inputContext);
            inputContext->commitString(text);
            state->context().clear();
            state->context().clearContextWords();
            state->diag_.resetComposition();
            event.filterAndAccept();
        } else if (auto maybeIdx =
                       selectCharFromCandidateIndex(event.key(), config_)) {
            do {
                if (!candidateList || candidateList->empty() ||
                    candidateList->cursorIndex() < 0) {
                    break;
                }
                auto idx = maybeIdx.value();
                const int cursorIndex = candidateList->cursorIndex();
                const CandidateWord *targetCandidate =
                    &candidateList->candidate(cursorIndex);
                if (isUnfilledCloudOrPlaceholder(*targetCandidate)) {
                    if (cursorIndex != 0) {
                        event.filterAndAccept();
                        break;
                    }
                    targetCandidate = nullptr;
                    for (int i = 0; i < candidateList->size(); ++i) {
                        const auto &cand = candidateList->candidate(i);
                        if (!isUnfilledCloudOrPlaceholder(cand)) {
                            targetCandidate = &cand;
                            break;
                        }
                    }
                    if (!targetCandidate) {
                        event.filterAndAccept();
                        break;
                    }
                }
                const auto &candidate = *targetCandidate;
                auto str = candidate.text().toStringForCommit();
                // Validate string and length.
                auto len = utf8::lengthValidated(str);
                if (len == utf8::INVALID_LENGTH || len == 0) {
                    break;
                }
                if (idx < 0) {
                    idx = len - 1;
                }
                if (static_cast<size_t>(idx) >= len) {
                    break;
                }
                // Get idx-th char.
                const std::string_view chr =
                    std::next(utf8::MakeUTF8CharRange(str).begin(), idx).view();
                auto segmentLength =
                    state->context().size() - state->context().selectedLength();
                const auto *pyCandidate =
                    dynamic_cast<const PinyinCandidateWord *>(&candidate);
                if (pyCandidate) {
                    const auto &contextCandidates =
                        state->context().candidatesToCursor();
                    if (static_cast<size_t>(pyCandidate->candidateIndex()) <
                        contextCandidates.size()) {
                        const auto &sentence =
                            contextCandidates[pyCandidate->candidateIndex()]
                                .sentence();
                        const auto candidateSegmentLength =
                            sentence.back()->to()->index();
                        segmentLength =
                            std::min(segmentLength, candidateSegmentLength);
                    }
                }
                if (accuracyLogger_.enabled() &&
                    !isDiagnosticSensitive(inputContext)) {
                    if (state->diag_.initialSeg.empty()) {
                        state->diag_.initialSeg = state->context().preedit(
                            libime::PinyinPreeditMode::RawText);
                    }
                    auto seg = buildDiagnosticSegment(inputContext, candidate);
                    seg.text = std::string(chr);
                    state->diag_.segments.push_back(std::move(seg));
                    state->diag_.pendingTrigger = "single_char";
                    state->diag_.inFlightAct = "select";
                }
                state->context().selectCustom(segmentLength, chr);
                event.filterAndAccept();
            } while (false);
        }
    } else if (event.key().check(FcitxKey_BackSpace)) {
        if (lastIsPunc) {
            const std::string &puncStr =
                punctuation()->call<IPunctuation::cancelLast>("zh_CN",
                                                              inputContext);
            if (!puncStr.empty()) {
                // forward the original key is the best choice.
                state->cancelLastEvent_ = instance()->eventLoop().addTimeEvent(
                    CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + 3000, 1,
                    [this, ref = inputContext->watch(),
                     puncStr = puncStr](EventSourceTime *, uint64_t) {
                        if (auto *inputContext = ref.get()) {
                            inputContext->commitString(puncStr);
                            auto *state = inputContext->propertyFor(&factory_);
                            state->cancelLastEvent_.reset();
                        }
                        return true;
                    });
                event.filter();
                return;
            }
        }
        handleDiagnosticPostEditKey(inputContext, event.key(),
                                    DiagnosticPostEditKind::BackSpace);
        handledEmptyBs = true;
    } else if (accuracyLogger_.enabled()) {
        if (auto postKind = classifyEmptyPostEditKey(event.key())) {
            handleDiagnosticPostEditKey(
                inputContext, event.key(),
                static_cast<DiagnosticPostEditKind>(*postKind));
            handledEmptyBs = true;
        }
    }
    if (wasEmpty && state->context().empty() && !handledEmptyBs) {
        closeDiagnosticPostBs(inputContext, "other_key", true);
    }
    if (handlePunc(event, keyChr)) {
        return;
    }

    if (event.filtered() && event.accepted()) {
        updateUI(inputContext);
    }
}

void PinyinEngine::setSubConfig(const std::string &path,
                                const RawConfig &config) {
    FCITX_UNUSED(config);
    if (path == "dictmanager") {
        loadExtraDict();
    } else if (path == "clearuserdict") {
        instance_->inputContextManager().foreach([this](InputContext *ic) {
            discardPendingLearn(ic->propertyFor(&factory_), false);
            return true;
        });
        ime_->dict()->clear(libime::PinyinDictionary::UserDict);
    } else if (path == "clearalldict") {
        instance_->inputContextManager().foreach([this](InputContext *ic) {
            discardPendingLearn(ic->propertyFor(&factory_), false);
            return true;
        });
        ime_->dict()->clear(libime::PinyinDictionary::UserDict);
        ime_->model()->history().clear();
    } else if (path == "customphrase") {
        loadCustomPhrase();
    }
}

void PinyinEngine::reset(const InputMethodEntry & /*entry*/,
                         InputContextEvent &event) {
    auto *inputContext = event.inputContext();
    closeDiagnosticPostBs(inputContext, "reset", true);
    doReset(inputContext);
}

void PinyinEngine::doReset(InputContext *inputContext) const {
    auto *state = inputContext->propertyFor(&factory_);
    flushPendingLearn(state);
    resetStroke(inputContext);
    resetForgetCandidate(inputContext);
    state->mode_ = PinyinMode::Normal;
    state->chineseEnglishMode_ = false;
    state->chineseEnglishSource_.clear();
    state->chineseEnglishSourceIndex_ = -1;
    state->englishExpansionMode_ = false;
    state->englishExpansionFromPhrase_ = false;
    state->englishExpansionSource_.clear();
    state->englishExpansionSourceIndex_ = -1;
    state->englishPhraseAccepted_.clear();
    state->englishPhraseCurrent_.clear();
    state->context().clear();
    state->context().clearContextWords();
    state->predictWords_.reset();
    state->diag_.resetComposition();
    inputContext->inputPanel().reset();
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
    // state->lastIsPunc_ = false;

    state->keyReleased_ = -1;
    state->keyReleasedIndex_ = -2;
    instance_->resetCompose(inputContext);
}

void PinyinEngine::save() {
    instance_->inputContextManager().foreach([this](InputContext *ic) {
        flushPendingLearn(ic->propertyFor(&factory_));
        return true;
    });
    safeSaveAsIni(config_, "conf/pinyin.conf");
    const auto &standardPath = StandardPaths::global();
    deferredEnglishPreferenceSave_.reset();
    if (*config_.adaptiveEnglishEnabled || !englishPreferences_.empty()) {
        standardPath.safeSave(StandardPathsType::PkgData,
                              "pinyin/english-preference.history",
                              [this](int fd) {
                                  OFDStreamBuf buffer(fd);
                                  std::ostream output(&buffer);
                                  return englishPreferences_.save(output);
                              });
    }
    standardPath.safeSave(
        StandardPathsType::PkgData, "pinyin/user.dict", [this](int fd) {
            OFDStreamBuf buffer(fd);
            std::ostream out(&buffer);
            try {
                ime_->dict()->save(libime::PinyinDictionary::UserDict, out,
                                   libime::PinyinDictFormat::Binary);
                return static_cast<bool>(out);
            } catch (const std::exception &e) {
                PINYIN_ERROR() << "Failed to save pinyin dict: " << e.what();
                return false;
            }
        });
    standardPath.safeSave(
        StandardPathsType::PkgData, "pinyin/user.history", [this](int fd) {
            OFDStreamBuf buffer(fd);
            std::ostream out(&buffer);
            try {
                ime_->model()->save(out);
                return true;
            } catch (const std::exception &e) {
                PINYIN_ERROR() << "Failed to save pinyin history: " << e.what();
                return false;
            }
        });
    accuracyLogger_.flush();
}

std::string PinyinEngine::subMode(const InputMethodEntry &entry,
                                  InputContext &inputContext) {
    FCITX_UNUSED(inputContext);
    if (entry.uniqueName() == "shuangpin" && *config_.showShuangpinMode &&
        *config_.shuangpinProfile != ShuangpinProfileEnum::Custom) {
        return ShuangpinProfileEnumI18NAnnotation::toString(
            *config_.shuangpinProfile);
    }
    return {};
}

const Configuration *PinyinEngine::getConfig() const { return &config_; }

const Configuration *
PinyinEngine::getConfigForInputMethod(const InputMethodEntry &entry) const {
    // Hide shuangpin options.
    if (entry.uniqueName() == "pinyin") {
        return &pyConfig_;
    }
    return &config_;
}

void PinyinEngine::invokeActionImpl(const InputMethodEntry &entry,
                                    InvokeActionEvent &event) {
    auto *inputContext = event.inputContext();
    auto *state = inputContext->propertyFor(&factory_);
    auto &context = state->context();
    auto &inputPanel = inputContext->inputPanel();
    if (event.cursor() < 0 ||
        event.action() != InvokeActionEvent::Action::LeftClick ||
        !inputContext->capabilityFlags().test(CapabilityFlag::Preedit)) {
        InputMethodEngineV3::invokeActionImpl(entry, event);
        return;
    }
    auto [clientPreedit, _] = this->preedit(inputContext);

    auto preedit = clientPreedit.toString();
    size_t cursor = event.cursor();
    if (inputPanel.clientPreedit().toString() != clientPreedit.toString() ||
        inputPanel.clientPreedit().cursor() != clientPreedit.cursor() ||
        cursor > utf8::length(preedit)) {
        InputMethodEngineV3::invokeActionImpl(entry, event);
        return;
    }

    event.filter();

    const size_t beforeSelected = context.selectedLength();
    auto preeditWithCursor = context.preeditWithCursor();
    auto selectedSentence = context.selectedSentence();
    // The logic here need to match ::preedit()
    switch (*config_.preeditMode) {
    case PreeditMode::No:
        break;
    case PreeditMode::ComposingPinyin:
        if (utf8::length(selectedSentence) > cursor) {
            // If cursor is with in selected sentence range, cancel until cursor
            // is covered.
            do {
                context.cancel();
            } while (utf8::length(context.selectedSentence()) > cursor);
            context.setCursor(context.selectedLength());
        } else {
            // If cursor is with in the pinyin range, move to the left most and
            // then move it around. This is a easy way to cover Shuangpin and
            // Preedit Mode difference. setCursor should be cheap operation if
            // it does not cancel any selection.
            context.setCursor(context.selectedLength());
            while (context.cursor() < context.size()) {
                auto [preeditText, preeditCursor] = context.preeditWithCursor();
                if (utf8::length(preeditText.begin(),
                                 preeditText.begin() + preeditCursor) <
                    cursor) {
                    state->context().setCursor(context.cursor() + 1);
                } else {
                    break;
                }
            }
            auto [preeditText, preeditCursor] = context.preeditWithCursor();
            if (utf8::length(preeditText.begin(),
                             preeditText.begin() + preeditCursor) > cursor) {
                state->context().setCursor(context.cursor() - 1);
            }
        }
        break;
    case PreeditMode::CommitPreview:
        if (utf8::length(selectedSentence) > cursor) {
            do {
                context.cancel();
            } while (utf8::length(context.selectedSentence()) > cursor);
        }
        break;
    }
    state->diag_.cursorMoves++;
    if (context.selectedLength() < beforeSelected) {
        state->diag_.preeditUnselect++;
        if (!state->diag_.segments.empty()) {
            state->diag_.segments.pop_back();
        }
    }
    updateUI(inputContext);
}

void PinyinEngine::cloudPinyinSelected(InputContext *inputContext,
                                       const std::string &selected,
                                       const std::string &word) {
    auto *state = inputContext->propertyFor(&factory_);
    flushPendingLearn(state);
    const bool sensitive = inputContext->capabilityFlags().testAny(
        CapabilityFlag::PasswordOrSensitive);
    const auto prevContextWords = state->context().contextWordsWithPinyin();
    auto words = state->context().selectedWordsWithPinyin();
    // This ensure us to convert pinyin to the right one.
    auto preedit = state->context().preedit(libime::PinyinPreeditMode::RawText);
    const std::string diagRaw = state->context().userInput();
    const std::string diagSeg =
        !state->diag_.initialSeg.empty() ? state->diag_.initialSeg : preedit;
    bool learned = false;
    std::optional<PendingCloudLearn> pendingCloudLearn;
    // preedit is "selected sentence" + Pinyin.
    do {
        // Validate selected is still the same.
        if (!preedit.starts_with(selected)) {
            words.clear();
            break;
        }
        // Get segmented pinyin.
        preedit = preedit.substr(selected.size());
        auto pinyins = stringutils::split(preedit, " '");
        std::string_view wordView = word;
        // Check word length matches pinyin length.
        if (pinyins.empty() || pinyins.size() != utf8::length(word)) {
            break;
        }
        const auto &candidates = state->context().candidates();
        auto pinyinsIter = pinyins.begin();
        auto pinyinsEnd = pinyins.end();
        if (!candidates.empty()) {
            const auto &bestSentence = candidates[0].sentence();
            auto iter = bestSentence.begin();
            auto end = bestSentence.end();
            while (iter != end) {
                auto consumed = wordView;
                if (!stringutils::consumePrefix(consumed, (*iter)->word())) {
                    break;
                }
                if (!(*iter)->word().empty()) {
                    PINYIN_DEBUG()
                        << "Cloud Pinyin can reuse segment " << (*iter)->word();
                    const auto *pinyinNode =
                        static_cast<const libime::PinyinLatticeNode *>(*iter);
                    words.push_back(libime::HistoryBigram::WordWithCode{
                        (*iter)->word(), pinyinNode->encodedPinyin()});
                    auto pinyinSize = pinyinNode->encodedPinyin().size() / 2;
                    if (pinyinSize &&
                        static_cast<size_t>(std::distance(
                            pinyinsIter, pinyinsEnd)) >= pinyinSize) {
                        pinyinsIter += pinyinSize;
                    } else {
                        break;
                    }
                }
                wordView = consumed;
                iter++;
            }
        }
        // if pinyin is not valid, it may throw
        try {
            std::string learnPinyin;
            std::string learnWord;
            if (utf8::length(wordView) == 1 &&
                std::ranges::all_of(
                    words, [](const libime::HistoryBigram::WordWithCode &w) {
                        return utf8::length(w.first) == 1;
                    })) {
                words = state->context().selectedWordsWithPinyin();
                auto joined =
                    stringutils::join(pinyins.begin(), pinyins.end(), "'");
                auto encodedPinyin =
                    libime::PinyinEncoder::encodeFullPinyinWithFlags(
                        joined, libime::PinyinFuzzyFlag::VE_UE);
                words.push_back(libime::HistoryBigram::WordWithCode{
                    std::string(word),
                    std::string(encodedPinyin.data(), encodedPinyin.size())});
                learnPinyin = std::move(joined);
                learnWord = word;
            } else {
                if (state->context().useShuangpin()) {
                    bool end = false;
                    for (auto &sppinyin :
                         MakeIterRange(pinyinsIter, pinyinsEnd)) {
                        // Likely something goes wrong.
                        if (sppinyin.size() > 2) {
                            end = true;
                            break;
                        }
                        sppinyin = libime::PinyinEncoder::shuangpinToPinyin(
                            sppinyin, *ime_->shuangpinProfile());
                        if (sppinyin.empty()) {
                            end = true;
                            break;
                        }
                    }
                    if (end) {
                        break;
                    }
                }
                auto joined = stringutils::join(pinyinsIter, pinyinsEnd, "'");
                PINYIN_DEBUG()
                    << "Cloud pinyin saves word: " << wordView << " " << joined;
                auto encodedPinyin =
                    libime::PinyinEncoder::encodeFullPinyinWithFlags(
                        joined, libime::PinyinFuzzyFlag::VE_UE);
                learnPinyin = std::move(joined);
                learnWord = std::string(wordView);
                words.push_back(libime::HistoryBigram::WordWithCode{
                    std::string(wordView),
                    std::string(encodedPinyin.data(), encodedPinyin.size())});
            }
            if (!sensitive) {
                pendingCloudLearn = PendingCloudLearn{
                    .dictPinyin = std::move(learnPinyin),
                    .dictWord = std::move(learnWord),
                    .historyWords = words,
                };
                learned = true;
            }
        } catch (const std::exception &e) {
            PINYIN_DEBUG() << "Failed to save cloudpinyin: " << e.what();
        }
    } while (0);
    if (accuracyLogger_.enabled()) {
        DiagnosticCommitEvent ev;
        ev.app = inputContext->program();
        ev.shuangpin = state->context().useShuangpin();
        ev.trigger = "cloud";
        ev.raw = diagRaw;
        ev.seg = diagSeg;
        ev.text = selected + word;
        ev.len = AccuracyLogger::utf8Length(ev.text);
        ev.pageSize = *config_.pageSize;
        ev.type = "cloud";
        ev.learned = learned;
        ev.pageTurns = state->diag_.pageTurns;
        ev.cursorMoves = state->diag_.cursorMoves;
        ev.preeditBs = state->diag_.preeditBs;
        ev.preeditUnselect = state->diag_.preeditUnselect;
        ev.preeditEdits = state->diag_.preeditEdits;
        ev.retypeOf = state->diag_.pendingRetypeOf;
        const auto &segs = state->diag_.segments;
        ev.segments = std::max<int>(1, static_cast<int>(segs.size()));
        if (!segs.empty()) {
            const auto &lastSeg = segs.back();
            ev.rank = lastSeg.rank;
            ev.page = lastSeg.page;
            ev.pageIdx = lastSeg.pageIdx;
            ev.forceFirst = lastSeg.forceFirst;
            ev.topK = lastSeg.topK;
            if (segs.size() > 1) {
                ev.segs = segs;
            }
        }
        emitDiagnosticCommit(inputContext, std::move(ev));
    }
    state->context().clear();
    state->diag_.resetComposition();
    inputContext->commitString(selected + word);
    inputContext->inputPanel().reset();
    if (*config_.keepCurrentContext) {
        state->context().appendContextWordsWithPinyin(words);
    }
    if (pendingCloudLearn) {
        state->pendingCloudLearn_ = std::move(pendingCloudLearn);
        state->pendingLearnTimestampMs_ = monotonicNowMs();
        state->pendingLearnPrevContextWords_ = prevContextWords;
    }
    if (*config_.predictionEnabled) {
        state->predictWords_ = std::move(words);
        updatePredict(inputContext);
    }
    inputContext->updatePreedit();
    inputContext->updateUserInterface(UserInterfaceComponent::InputPanel);
}

bool PinyinEngine::isDiagnosticSensitive(InputContext *inputContext) const {
    return !inputContext || inputContext->capabilityFlags().testAny(
                                CapabilityFlag::PasswordOrSensitive);
}

bool PinyinEngine::isDiagnosticCompositionActive(
    const PinyinState *state) const {
    return !state->context().empty() || state->mode_ != PinyinMode::Normal ||
           state->chineseEnglishMode_ || state->englishExpansionMode_;
}

std::string PinyinEngine::currentDiagnosticPy(const PinyinState *state) const {
    if (state->mode_ == PinyinMode::EnglishPhrase) {
        return englishPhraseText(*state);
    }
    if (state->mode_ == PinyinMode::StrokeFilter &&
        !state->strokeBuffer_.empty()) {
        return stringutils::concat(state->context().userInput(), "`",
                                   state->strokeBuffer_.userInput());
    }
    return state->context().userInput();
}

int PinyinEngine::currentDiagnosticPage(InputContext *inputContext) const {
    if (!inputContext) {
        return 0;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList) {
        return 0;
    }
    if (const auto *pageable = candidateList->toPageable()) {
        return std::max(0, pageable->currentPage());
    }
    return 0;
}

std::vector<DiagnosticCandidateSnapshot>
PinyinEngine::snapshotDiagnosticTopK(InputContext *inputContext) const {
    std::vector<DiagnosticCandidateSnapshot> result;
    if (!inputContext) {
        return result;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList || candidateList->empty()) {
        return result;
    }
    auto *state = inputContext->propertyFor(&factory_);
    const auto &pinyinCandidates = state->context().candidatesToCursor();

    auto appendCandidate = [&](const CandidateWord &candidate) {
        const auto classified = classifyCandidate(candidate);
        DiagnosticCandidateSnapshot snap;
        snap.text = candidate.text().toStringForCommit();
        snap.type = classified.type;
        snap.forceFirst = classified.forceFirst;
        if (const auto *py =
                dynamic_cast<const PinyinCandidateWord *>(&candidate)) {
            if (py->candidateIndex() >= 0 &&
                static_cast<size_t>(py->candidateIndex()) <
                    pinyinCandidates.size()) {
                snap.score = pinyinCandidates[py->candidateIndex()].score();
            }
        }
        result.push_back(std::move(snap));
    };

    if (const auto *bulk = candidateList->toBulk()) {
        const int count = std::min<int>(
            bulk->totalSize(), static_cast<int>(AccuracyLogger::MaxTopK));
        result.reserve(count);
        for (int i = 0; i < count; ++i) {
            appendCandidate(bulk->candidateFromAll(i));
        }
    } else {
        const int count = std::min<int>(
            candidateList->size(), static_cast<int>(AccuracyLogger::MaxTopK));
        result.reserve(count);
        for (int i = 0; i < count; ++i) {
            appendCandidate(candidateList->candidate(i));
        }
    }
    return result;
}

std::vector<DiagnosticCandidateSnapshot>
PinyinEngine::snapshotDiagnosticCurrentPage(InputContext *inputContext) const {
    std::vector<DiagnosticCandidateSnapshot> result;
    if (!inputContext) {
        return result;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList || candidateList->empty()) {
        return result;
    }
    auto *state = inputContext->propertyFor(&factory_);
    const auto &pinyinCandidates = state->context().candidatesToCursor();

    const int maxItems =
        std::min<int>(std::max(1, *config_.pageSize),
                      static_cast<int>(AccuracyLogger::MaxSnapshotTopK));
    const int count = std::min<int>(candidateList->size(), maxItems);
    result.reserve(count);
    for (int i = 0; i < count; ++i) {
        const auto &candidate = candidateList->candidate(i);
        const auto classified = classifyCandidate(candidate);
        DiagnosticCandidateSnapshot snap;
        snap.text = candidate.text().toStringForCommit();
        snap.type = classified.type;
        snap.forceFirst = classified.forceFirst;
        if (const auto *py =
                dynamic_cast<const PinyinCandidateWord *>(&candidate)) {
            if (py->candidateIndex() >= 0 &&
                static_cast<size_t>(py->candidateIndex()) <
                    pinyinCandidates.size()) {
                snap.score = pinyinCandidates[py->candidateIndex()].score();
            }
        }
        result.push_back(std::move(snap));
    }
    return result;
}

void PinyinEngine::recordDiagnosticSnapshot(InputContext *inputContext,
                                            std::string_view reason) const {
    if (!accuracyLogger_.enabled() || isDiagnosticSensitive(inputContext)) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    auto &d = state->diag_;
    if (d.snapshots.size() >= AccuracyLogger::MaxSnapshots) {
        return;
    }
    auto topK = snapshotDiagnosticCurrentPage(inputContext);
    if (topK.empty()) {
        return;
    }
    const int64_t nowMs = AccuracyLogger::nowMs();
    const int64_t dtMs =
        d.compStartTsMs > 0 ? std::max<int64_t>(0, nowMs - d.compStartTsMs) : 0;
    std::string py = currentDiagnosticPy(state);
    const int pg = currentDiagnosticPage(inputContext);
    if (!d.snapshots.empty()) {
        const auto &prev = d.snapshots.back();
        if (prev.reason == reason && prev.py == py && prev.pg == pg &&
            prev.topK == topK) {
            return;
        }
    }
    d.snapshots.push_back(DiagnosticIntermediateSnapshot{
        .dtMs = dtMs,
        .reason = std::string(reason),
        .py = std::move(py),
        .pg = pg,
        .topK = std::move(topK),
    });
}

void PinyinEngine::finalizeInFlightDiagnosticKey(
    InputContext *inputContext) const {
    if (!accuracyLogger_.enabled() || isDiagnosticSensitive(inputContext)) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    auto &d = state->diag_;
    if (!d.keyInFlight || d.keyFinalized) {
        return;
    }
    d.keyFinalized = true;

    if (d.keys.size() >= AccuracyLogger::MaxKeys) {
        d.keysTruncated = true;
        return;
    }
    if (d.keys.empty()) {
        d.compStartTsMs = d.inFlightTsMs;
    }
    const int64_t dtMs = std::max<int64_t>(0, d.inFlightTsMs - d.compStartTsMs);
    DiagnosticKeyEvent keyEv;
    keyEv.dtMs = dtMs;
    keyEv.key = state->inFlightDiagKey_.toString();

    const std::string py = currentDiagnosticPy(state);
    if (py != d.lastRecordedPy) {
        keyEv.py = py;
        d.lastRecordedPy = py;
    }
    if (state->mode_ == PinyinMode::Normal && !state->context().empty()) {
        const size_t cur = state->context().cursor();
        if (cur != py.size()) {
            keyEv.cur = cur;
        }
    }
    const int pg = inputContext && inputContext->inputPanel().candidateList()
                       ? currentDiagnosticPage(inputContext)
                       : d.lastRecordedPg;
    if (pg > 0 || pg != d.lastRecordedPg) {
        keyEv.pg = pg;
    }
    d.lastRecordedPg = pg;
    if (!d.inFlightAct.empty()) {
        keyEv.act = d.inFlightAct;
    }
    d.keys.push_back(std::move(keyEv));
}

DiagnosticSegmentRecord
PinyinEngine::buildDiagnosticSegment(InputContext *inputContext,
                                     const CandidateWord &candidate) const {
    DiagnosticSegmentRecord record;
    auto *state = inputContext->propertyFor(&factory_);
    const auto &context = state->context();
    const auto classified = classifyCandidate(candidate);
    record.text = candidate.text().toStringForCommit();
    record.type = classified.type;
    record.forceFirst = classified.forceFirst;
    record.isCustom = classified.isCustom;
    record.topK = snapshotDiagnosticTopK(inputContext);

    if (!context.empty()) {
        const size_t selectedLen = context.selectedLength();
        const auto *abstract =
            dynamic_cast<const PinyinAbstractCandidateWord *>(&candidate);
        if (abstract && abstract->selectLength() > 0 &&
            selectedLen + abstract->selectLength() <=
                context.userInput().size()) {
            record.py = context.userInput().substr(selectedLen,
                                                   abstract->selectLength());
        } else if (selectedLen <= context.userInput().size()) {
            record.py = context.userInput().substr(selectedLen);
        }
    }

    auto candidateList = inputContext->inputPanel().candidateList();
    if (candidateList && !candidateList->empty()) {
        int rank = -1;
        if (const auto *bulk = candidateList->toBulk()) {
            for (int i = 0; i < bulk->totalSize(); ++i) {
                if (&bulk->candidateFromAll(i) == &candidate) {
                    rank = i;
                    break;
                }
            }
        } else {
            const int pageOffset =
                candidateList->toPageable()
                    ? std::max(0, candidateList->toPageable()->currentPage()) *
                          *config_.pageSize
                    : 0;
            for (int i = 0; i < candidateList->size(); ++i) {
                if (&candidateList->candidate(i) == &candidate) {
                    rank = pageOffset + i;
                    break;
                }
            }
        }
        if (rank >= 0) {
            const int pageSize = std::max(1, *config_.pageSize);
            record.rank = rank;
            record.page = rank / pageSize;
            record.pageIdx = rank % pageSize;
        }
    }
    return record;
}

void PinyinEngine::recordDiagnosticCandidateSelect(
    InputContext *inputContext, const CandidateWord &candidate) {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    if (state->diag_.inFlightAct.empty()) {
        state->diag_.inFlightAct = "select";
    }
    if (state->diag_.initialSeg.empty() && !state->context().empty()) {
        state->diag_.initialSeg =
            state->context().preedit(libime::PinyinPreeditMode::RawText);
    }
    state->diag_.segments.push_back(
        buildDiagnosticSegment(inputContext, candidate));
}

void PinyinEngine::recordDiagnosticStrokeCommit(InputContext *inputContext,
                                                const CandidateWord &candidate,
                                                const std::string &word) {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    if (state->diag_.inFlightAct.empty()) {
        state->diag_.inFlightAct = "select";
    }
    auto seg = buildDiagnosticSegment(inputContext, candidate);
    DiagnosticCommitEvent ev;
    ev.app = inputContext->program();
    ev.shuangpin = state->context().useShuangpin();
    ev.trigger = "stroke";
    ev.raw = state->context().userInput();
    ev.seg = !state->diag_.initialSeg.empty()
                 ? state->diag_.initialSeg
                 : state->context().preedit(libime::PinyinPreeditMode::RawText);
    ev.text = word;
    ev.len = AccuracyLogger::utf8Length(word);
    ev.rank = seg.rank;
    ev.page = seg.page;
    ev.pageIdx = seg.pageIdx;
    ev.pageSize = *config_.pageSize;
    ev.type = "stroke";
    ev.forceFirst = seg.forceFirst;
    ev.pageTurns = state->diag_.pageTurns;
    ev.cursorMoves = state->diag_.cursorMoves;
    ev.preeditBs = state->diag_.preeditBs;
    ev.preeditUnselect = state->diag_.preeditUnselect;
    ev.preeditEdits = state->diag_.preeditEdits;
    ev.topK = std::move(seg.topK);
    ev.retypeOf = state->diag_.pendingRetypeOf;
    emitDiagnosticCommit(inputContext, std::move(ev));
}

void PinyinEngine::recordDiagnosticPredictCommit(InputContext *inputContext,
                                                 const CandidateWord &candidate,
                                                 const std::string &word) {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    if (state->diag_.inFlightAct.empty()) {
        state->diag_.inFlightAct = "select";
    }
    auto seg = buildDiagnosticSegment(inputContext, candidate);
    DiagnosticCommitEvent ev;
    ev.app = inputContext->program();
    ev.shuangpin = state->context().useShuangpin();
    ev.trigger = state->diag_.pendingTrigger.empty()
                     ? "click"
                     : state->diag_.pendingTrigger;
    ev.text = word;
    ev.len = AccuracyLogger::utf8Length(word);
    ev.rank = seg.rank;
    ev.page = seg.page;
    ev.pageIdx = seg.pageIdx;
    ev.pageSize = *config_.pageSize;
    ev.type = "predict";
    ev.pageTurns = state->diag_.pageTurns;
    ev.cursorMoves = state->diag_.cursorMoves;
    ev.topK = std::move(seg.topK);
    emitDiagnosticCommit(inputContext, std::move(ev));
    state->diag_.resetComposition();
}

void PinyinEngine::emitDiagnosticConfig() {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    DiagnosticConfigEvent ev;
    ev.buildCommit = FCITX5_CHINESE_ADDONS_BUILD_COMMIT;
    ev.shuangpin = shuangpinProfileName(*config_.shuangpinProfile);
    ev.pageSize = *config_.pageSize;
    ev.partialFinal = *config_.fuzzyConfig->partialFinal;
    ev.correction = correctionLayoutName(*config_.fuzzyConfig->correction);
    ev.fuzzyFlags = fuzzyFlagNames(ime_->fuzzyFlags());
    ev.fuzzyEn = *config_.fuzzyEnglishEnabled;
    ev.fuzzyEnPromote = *config_.fuzzyEnglishPromote;
    ev.fuzzyEnMinLen = *config_.fuzzyEnglishMinLength;
    ev.adaptiveEn = *config_.adaptiveEnglishEnabled;
    ev.adaptiveEnThreshold = *config_.adaptiveEnglishThreshold;
    ev.symbolsEnabled = *config_.symbolsEnabled;
    ev.shuangpinTypoCorrection = *config_.shuangpinTypoCorrectionEnabled;
    ev.cloudEn = *config_.cloudPinyinEnabled;
    ev.cloudIdx = *config_.cloudPinyinIndex;
    ev.nbest = *config_.nbest;

    const auto &standardPath = StandardPaths::global();
    auto files =
        standardPath.locate(StandardPathsType::PkgData, "pinyin/dictionaries",
                            pathfilter::extension(".dict"));
    std::unordered_set<std::filesystem::path> disableFilesSet;
    for (const auto &item :
         standardPath.locate(StandardPathsType::PkgData, "pinyin/dictionaries",
                             pathfilter::extension(".disable"))) {
        disableFilesSet.insert(item.first.stem());
    }
    for (const auto &file : files) {
        if (!disableFilesSet.contains(file.first)) {
            ev.extraDicts.push_back(file.first.filename().string());
        }
    }
    std::ranges::sort(ev.extraDicts);

    auto userPkgDir = standardPath.userDirectory(StandardPathsType::PkgData);
    if (userPkgDir.empty()) {
        const auto logPath = AccuracyLogger::defaultLogPath();
        if (logPath.has_parent_path()) {
            userPkgDir = logPath.parent_path().parent_path();
        }
    }
    if (!userPkgDir.empty()) {
        const auto userDir = userPkgDir / "pinyin";
        ev.userDictBytes = fileSizeOrZero(userDir / "user.dict");
        ev.userHistoryBytes = fileSizeOrZero(userDir / "user.history");
        ev.enPrefBytes = fileSizeOrZero(userDir / "english-preference.history");
    }

    accuracyLogger_.logConfig(ev);
}

void PinyinEngine::emitDiagnosticCommit(InputContext *inputContext,
                                        DiagnosticCommitEvent event) {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    finalizeInFlightDiagnosticKey(inputContext);
    event.keys = state->diag_.keys;
    event.keysTruncated = state->diag_.keysTruncated;
    event.snapshots = state->diag_.snapshots;
    const int64_t nowMs = AccuracyLogger::nowMs();
    const uint64_t id = accuracyLogger_.logCommit(event);
    if (id == 0) {
        return;
    }
    std::erase_if(
        state->diag_.recentCommits, [nowMs](const DiagnosticRecentCommit &rc) {
            return nowMs - rc.tsMs > AccuracyLogger::RecentCommitWindowMs;
        });
    state->diag_.recentCommits.push_back(DiagnosticRecentCommit{
        .id = id,
        .raw = std::move(event.raw),
        .text = std::move(event.text),
        .len = event.len,
        .tsMs = nowMs,
    });
    if (state->diag_.recentCommits.size() > AccuracyLogger::MaxRecentCommits) {
        state->diag_.recentCommits.erase(
            state->diag_.recentCommits.begin(),
            state->diag_.recentCommits.begin() +
                static_cast<std::ptrdiff_t>(state->diag_.recentCommits.size() -
                                            AccuracyLogger::MaxRecentCommits));
    }
}

void PinyinEngine::emitDiagnosticAbort(InputContext *inputContext,
                                       std::string_view rawOverride,
                                       std::string_view segOverride) {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    const std::string raw = rawOverride.empty() ? state->context().userInput()
                                                : std::string(rawOverride);
    if (raw.empty()) {
        return;
    }
    finalizeInFlightDiagnosticKey(inputContext);
    DiagnosticAbortEvent ev;
    ev.app = inputContext->program();
    ev.shuangpin = state->context().useShuangpin();
    ev.raw = raw;
    ev.seg = !segOverride.empty()
                 ? std::string(segOverride)
                 : (!state->diag_.initialSeg.empty()
                        ? state->diag_.initialSeg
                        : state->context().preedit(
                              libime::PinyinPreeditMode::RawText));
    ev.pageTurns = state->diag_.pageTurns;
    ev.preeditBs = state->diag_.preeditBs;
    ev.preeditUnselect = state->diag_.preeditUnselect;
    ev.preeditEdits = state->diag_.preeditEdits;
    ev.segs = state->diag_.segments;
    ev.topK = snapshotDiagnosticTopK(inputContext);
    ev.keys = state->diag_.keys;
    ev.keysTruncated = state->diag_.keysTruncated;
    ev.snapshots = state->diag_.snapshots;
    accuracyLogger_.logAbort(ev);
}

void PinyinEngine::closeDiagnosticPostBs(InputContext *inputContext,
                                         std::string_view closedBy,
                                         bool clearRecentCommits) {
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    const bool hadDeletion =
        (state->diag_.postBsCount + state->diag_.postCtrlBsCount +
         state->diag_.postDelCount) > 0;
    if (accuracyLogger_.enabled() && state->diag_.postBsActive && hadDeletion) {
        const int64_t nowMs = AccuracyLogger::nowMs();
        std::string effectiveClosedBy(closedBy);
        if (effectiveClosedBy != "timeout" &&
            nowMs - state->diag_.postBsLastTsMs >
                AccuracyLogger::PostBsWindowMs) {
            effectiveClosedBy = "timeout";
        }
        DiagnosticPostBsEvent ev;
        ev.commitId = state->diag_.postBsCommitId;
        ev.recentCommits = state->diag_.postBsRecentCommits;
        ev.bsCount = state->diag_.postBsCount;
        ev.ctrlBsCount = state->diag_.postCtrlBsCount;
        ev.delCount = state->diag_.postDelCount;
        ev.arrowMoves = state->diag_.postArrowMoves;
        ev.firstBsMs = std::max<int64_t>(0, state->diag_.postBsFirstMs);
        ev.spanMs = std::max<int64_t>(0, state->diag_.postBsLastTsMs -
                                             state->diag_.postBsStartTsMs);
        ev.closedBy = std::move(effectiveClosedBy);
        ev.app = state->diag_.postBsApp;
        ev.postKeys = state->diag_.postKeys;
        ev.postKeysTruncated = state->diag_.postKeysTruncated;
        accuracyLogger_.logPostBs(ev);
    }
    state->diag_.clearPostBsWindow();
    if (clearRecentCommits) {
        state->diag_.recentCommits.clear();
    }
}

void PinyinEngine::handleDiagnosticPostEditKey(InputContext *inputContext,
                                               const Key &key,
                                               DiagnosticPostEditKind kind) {
    if (!accuracyLogger_.enabled()) {
        return;
    }
    auto *state = inputContext->propertyFor(&factory_);
    if (isDiagnosticSensitive(inputContext)) {
        state->diag_.clearAll();
        return;
    }
    const int64_t nowMs = AccuracyLogger::nowMs();
    if (state->diag_.postBsActive &&
        nowMs - state->diag_.postBsLastTsMs > AccuracyLogger::PostBsWindowMs) {
        closeDiagnosticPostBs(inputContext, "timeout", true);
    }

    if (!state->diag_.postBsActive) {
        std::erase_if(state->diag_.recentCommits,
                      [nowMs](const DiagnosticRecentCommit &rc) {
                          return nowMs - rc.tsMs >
                                 AccuracyLogger::RecentCommitWindowMs;
                      });
        if (state->diag_.recentCommits.empty()) {
            return;
        }
        const int64_t deltaMs = nowMs - state->diag_.recentCommits.back().tsMs;
        if (deltaMs < 0 || deltaMs > AccuracyLogger::PostBsWindowMs) {
            return;
        }
        state->diag_.postBsActive = true;
        state->diag_.postBsCommitId = state->diag_.recentCommits.back().id;
        state->diag_.postBsCommitTsMs = state->diag_.recentCommits.back().tsMs;
        state->diag_.postBsRecentCommits = state->diag_.recentCommits;
        state->diag_.postBsStartTsMs = nowMs;
        state->diag_.postBsApp = inputContext->program();
    }

    const int64_t relMs =
        std::max<int64_t>(0, nowMs - state->diag_.postBsCommitTsMs);
    bool isDeletion = false;
    switch (kind) {
    case DiagnosticPostEditKind::BackSpace:
        state->diag_.postBsCount++;
        isDeletion = true;
        break;
    case DiagnosticPostEditKind::CtrlBackSpace:
        state->diag_.postCtrlBsCount++;
        isDeletion = true;
        break;
    case DiagnosticPostEditKind::Delete:
    case DiagnosticPostEditKind::CtrlDelete:
        state->diag_.postDelCount++;
        isDeletion = true;
        break;
    case DiagnosticPostEditKind::Arrow:
        state->diag_.postArrowMoves++;
        break;
    }
    if (isDeletion && state->diag_.postBsFirstMs < 0) {
        state->diag_.postBsFirstMs = relMs;
    }
    state->diag_.postBsLastTsMs = nowMs;
    if (state->diag_.postKeys.size() < AccuracyLogger::MaxPostKeys) {
        state->diag_.postKeys.push_back(
            DiagnosticPostKeyEvent{.dtMs = relMs, .key = key.toString()});
    } else {
        state->diag_.postKeysTruncated = true;
    }
}

} // namespace fcitx
