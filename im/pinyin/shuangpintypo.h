/*
 * SPDX-FileCopyrightText: 2026-2026 ylang-ylang
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#ifndef _PINYIN_SHUANGPINTYPO_H_
#define _PINYIN_SHUANGPINTYPO_H_

#include <cstddef>
#include <libime/core/historybigram.h>
#include <libime/core/lattice.h>
#include <libime/pinyin/pinyinime.h>
#include <libime/pinyin/shuangpinprofile.h>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace fcitx {

enum class ShuangpinTypoEditKind {
    Transposition,
    OddNeighborDelete,
    QwertyNeighborSub,
};

struct ShuangpinTypoVariant {
    std::string code;
    ShuangpinTypoEditKind kind = ShuangpinTypoEditKind::QwertyNeighborSub;
    int priority = 0;
    float keyDistance = 1.0F;
};

struct ShuangpinTypoCandidate {
    std::string word;
    std::string encodedPinyin;
    std::string correctedCode;
    float score = 0.0F;
    float effectiveScore = 0.0F;
    size_t segmentCount = 0;
    ShuangpinTypoEditKind kind = ShuangpinTypoEditKind::QwertyNeighborSub;
    bool promoteTop1 = false;
};

struct ShuangpinTypoParams {
    size_t maxVariants = 16;
    size_t maxVariantsCompleteSingle = 10;
    size_t maxResults = 1;
    // Margin required to promote a correction to Top-1 when the original input
    // is itself a complete Xiaohe code with a single-segment word.
    float promoteTop1Margin = 6.0F;
    // Margin required to promote a correction to Top-1 when the original input
    // is a complete Xiaohe code but decodes into more segments than the
    // correction (e.g. "cijp" -> "此+节" vs "vijp" -> "直接").
    float promoteTop1FragmentedMargin = 2.6F;
    // Margin required to promote a correction to Top-1 when the original input
    // is NOT a complete Xiaohe code (e.g. "ruog", "soyhi", "xzmd", "wofm").
    float promoteTop1IncompleteMargin = 2.0F;
    // Minimum raw LM score for a correction when original is incomplete
    // (guards against accidental garbage coincidences).
    float incompleteMinScore = -14.2F;
    // Margin required to safely suggest a correction at Rank-2 (never steals
    // Space Top-1).
    float suggestRank2Margin = 0.1F;
    // Prior bonuses/penalties added to effectiveScore based purely on edit type
    // and physical US-QWERTY Euclidean key distance.
    float transpositionBonus = 1.0F;
    float oddDeleteBonus = 1.0F;
    float qwertyDistancePenalty = 2.5F;
};

bool isCompleteShuangpinCode(std::string_view input,
                             const libime::ShuangpinProfile &profile);

bool isQwertyAdjacent(char lhs, char rhs);
float qwertyKeyDistance(char lhs, char rhs);

std::vector<ShuangpinTypoVariant>
generateShuangpinTypoVariants(std::string_view input,
                              const libime::ShuangpinProfile &profile,
                              size_t maxVariants = 16);

std::vector<ShuangpinTypoCandidate> findShuangpinTypoCorrections(
    libime::PinyinIME *ime, std::string_view input,
    const libime::SentenceResult *origBest, bool origCompleteShuangpin,
    const std::vector<libime::HistoryBigram::WordWithCode> &contextWords = {},
    const std::unordered_set<std::string> *existingWords = nullptr,
    const ShuangpinTypoParams &params = {});

} // namespace fcitx

#endif // _PINYIN_SHUANGPINTYPO_H_
