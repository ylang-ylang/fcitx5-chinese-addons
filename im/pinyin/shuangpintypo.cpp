/*
 * SPDX-FileCopyrightText: 2026-2026 ylang-ylang
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */

#include "shuangpintypo.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <fcitx-utils/utf8.h>
#include <libime/pinyin/pinyincontext.h>
#include <libime/pinyin/pinyindecoder.h>
#include <libime/pinyin/pinyinencoder.h>
#include <unordered_map>
#include <utility>

namespace fcitx {

namespace {

// Standard ANSI US-QWERTY physical key coordinates (row, column + stagger).
// Pure keyboard geometry — no user-specific or word-specific overrides.
struct QwertyKeyPos {
    int row = 0;
    float x = 0.0F;
};

constexpr std::array<QwertyKeyPos, 26> buildQwertyPositions() {
    std::array<QwertyKeyPos, 26> positions{};
    constexpr std::array<std::string_view, 3> rows = {
        "qwertyuiop",
        "asdfghjkl",
        "zxcvbnm",
    };
    constexpr std::array<float, 3> rowOffsets = {0.0F, 0.25F, 0.75F};
    for (int r = 0; r < 3; ++r) {
        for (size_t c = 0; c < rows[static_cast<size_t>(r)].size(); ++c) {
            const char ch = rows[static_cast<size_t>(r)][c];
            positions[static_cast<size_t>(ch - 'a')] = QwertyKeyPos{
                .row = r,
                .x = static_cast<float>(c) + rowOffsets[static_cast<size_t>(r)],
            };
        }
    }
    return positions;
}

constexpr auto kQwertyPositions = buildQwertyPositions();

// Maximum squared Euclidean distance for 6-connected physical QWERTY neighbors
// (same-row = 1.00, top-home vertical = 1.0625, home-bottom = 1.25,
// top-home diagonal = 1.5625).
constexpr float kQwertyNeighborMaxDistSq = 1.6F;
// Tighter squared distance for immediate same-row (1.00) and direct-vertical
// (1.0625) neighbors.
constexpr float kQwertyNearestMaxDistSq = 1.10F;
constexpr float kQwertyCloseRowMaxDistSq = 1.30F;

float qwertyDistanceSq(char lhs, char rhs) {
    if (lhs < 'a' || lhs > 'z' || rhs < 'a' || rhs > 'z' || lhs == rhs) {
        return 100.0F;
    }
    const auto &p1 = kQwertyPositions[static_cast<size_t>(lhs - 'a')];
    const auto &p2 = kQwertyPositions[static_cast<size_t>(rhs - 'a')];
    const float dr = static_cast<float>(p1.row - p2.row);
    const float dx = p1.x - p2.x;
    return dr * dr + dx * dx;
}

bool isLowerAsciiAlpha(std::string_view input) {
    return !input.empty() && std::ranges::all_of(input, [](char c) {
        return c >= 'a' && c <= 'z';
    });
}

std::string extractEncodedPinyin(const libime::SentenceResult &result) {
    std::string encodedPinyin;
    for (const auto *node : result.sentence()) {
        if (node->word().empty()) {
            continue;
        }
        const auto *pinyinNode =
            static_cast<const libime::PinyinLatticeNode *>(node);
        if (pinyinNode->encodedPinyin().empty() ||
            pinyinNode->encodedPinyin().size() % 2 != 0) {
            return {};
        }
        encodedPinyin.insert(encodedPinyin.end(),
                             pinyinNode->encodedPinyin().begin(),
                             pinyinNode->encodedPinyin().end());
    }
    return encodedPinyin;
}

float editScoreAdjustment(const ShuangpinTypoVariant &variant,
                          const ShuangpinTypoParams &params) {
    switch (variant.kind) {
    case ShuangpinTypoEditKind::Transposition:
        return params.transpositionBonus;
    case ShuangpinTypoEditKind::OddNeighborDelete:
        return params.oddDeleteBonus;
    case ShuangpinTypoEditKind::QwertyNeighborSub:
        return -params.qwertyDistancePenalty *
               std::max(0.0F, variant.keyDistance - 1.0F);
    }
    return 0.0F;
}

} // namespace

bool isCompleteShuangpinCode(std::string_view input,
                             const libime::ShuangpinProfile &profile) {
    if (input.empty() || input.size() % 2 != 0) {
        return false;
    }
    for (size_t offset = 0; offset < input.size(); offset += 2) {
        if (libime::PinyinEncoder::shuangpinToPinyin(input.substr(offset, 2),
                                                     profile)
                .empty()) {
            return false;
        }
    }
    return true;
}

float qwertyKeyDistance(char lhs, char rhs) {
    if (lhs < 'a' || lhs > 'z' || rhs < 'a' || rhs > 'z') {
        return 10.0F;
    }
    if (lhs == rhs) {
        return 0.0F;
    }
    return std::sqrt(qwertyDistanceSq(lhs, rhs));
}

bool isQwertyAdjacent(char lhs, char rhs) {
    return qwertyDistanceSq(lhs, rhs) <= kQwertyNeighborMaxDistSq;
}

std::vector<ShuangpinTypoVariant>
generateShuangpinTypoVariants(std::string_view input,
                              const libime::ShuangpinProfile &profile,
                              size_t maxVariants) {
    std::vector<ShuangpinTypoVariant> variants;
    if (maxVariants == 0 || input.size() < 4 || input.size() > 12 ||
        !isLowerAsciiAlpha(input)) {
        return variants;
    }

    std::unordered_set<std::string> seen;
    seen.emplace(input);

    auto tryAdd = [&](std::string candidate, ShuangpinTypoEditKind kind,
                      int priority, float keyDistance) {
        if (seen.contains(candidate)) {
            return;
        }
        if (!isCompleteShuangpinCode(candidate, profile)) {
            return;
        }
        seen.insert(candidate);
        variants.push_back(ShuangpinTypoVariant{
            .code = std::move(candidate),
            .kind = kind,
            .priority = priority,
            .keyDistance = keyDistance,
        });
    };

    if (input.size() % 2 == 1) {
        // Odd length >= 5: delete 1 character that repeats or neighbors its
        // adjacent keystroke to restore even shuangpin cadence.
        for (size_t i = 0; i < input.size(); ++i) {
            const bool isDup =
                (i > 0 && input[i] == input[i - 1]) ||
                (i + 1 < input.size() && input[i] == input[i + 1]);
            const bool isAdj =
                (i > 0 && isQwertyAdjacent(input[i], input[i - 1])) ||
                (i + 1 < input.size() &&
                 isQwertyAdjacent(input[i], input[i + 1]));
            if (!isDup && !isAdj) {
                continue;
            }
            // Deleting a non-duplicate leading character shifts every syllable
            // boundary in the input (e.g. "kjkjk" -> "jkjk"); skip when the
            // leading prefix already forms a valid shuangpin sequence.
            if (i == 0 && !isDup &&
                isCompleteShuangpinCode(input.substr(0, input.size() - 1),
                                        profile)) {
                continue;
            }
            std::string candidate;
            candidate.reserve(input.size() - 1);
            candidate.append(input.substr(0, i));
            candidate.append(input.substr(i + 1));
            tryAdd(std::move(candidate),
                   ShuangpinTypoEditKind::OddNeighborDelete, isDup ? 0 : 1,
                   1.0F);
        }
    } else {
        // Even length >= 4:
        // 1. Adjacent letter transpositions.
        for (size_t i = 0; i + 1 < input.size(); ++i) {
            if (input[i] == input[i + 1]) {
                continue;
            }
            std::string candidate(input);
            std::swap(candidate[i], candidate[i + 1]);
            tryAdd(std::move(candidate), ShuangpinTypoEditKind::Transposition,
                   0, 1.0F);
        }

        // 2. Standard physical US-QWERTY adjacent-key substitutions, ordered
        // by Euclidean key distance (same-row / direct-vertical first, then
        // close-row, then far-diagonal).
        for (size_t i = 0; i < input.size(); ++i) {
            for (char replacement = 'a'; replacement <= 'z'; ++replacement) {
                const float distSq = qwertyDistanceSq(input[i], replacement);
                if (distSq > kQwertyNeighborMaxDistSq) {
                    continue;
                }
                const int priority =
                    (distSq <= kQwertyNearestMaxDistSq)
                        ? 1
                        : (distSq <= kQwertyCloseRowMaxDistSq ? 2 : 3);
                std::string candidate(input);
                candidate[i] = replacement;
                tryAdd(std::move(candidate),
                       ShuangpinTypoEditKind::QwertyNeighborSub, priority,
                       std::sqrt(distSq));
            }
        }
    }

    std::stable_sort(
        variants.begin(), variants.end(),
        [](const ShuangpinTypoVariant &lhs, const ShuangpinTypoVariant &rhs) {
            return lhs.priority < rhs.priority;
        });
    if (variants.size() > maxVariants) {
        variants.resize(maxVariants);
    }
    return variants;
}

std::vector<ShuangpinTypoCandidate> findShuangpinTypoCorrections(
    libime::PinyinIME *ime, std::string_view input,
    const libime::SentenceResult *origBest, bool origCompleteShuangpin,
    const std::vector<libime::HistoryBigram::WordWithCode> &contextWords,
    const std::unordered_set<std::string> *existingWords,
    const ShuangpinTypoParams &params) {
    std::vector<ShuangpinTypoCandidate> results;
    if (!ime || !ime->shuangpinProfile() || params.maxResults == 0) {
        return results;
    }

    std::string origWord;
    float origScore = -100.0F;
    size_t origSegments = 100;
    if (origBest) {
        origWord = origBest->toString();
        origScore = origBest->score();
        origSegments = origBest->size();
    }

    const bool strongCompleteSingle =
        origCompleteShuangpin && origSegments == 1 && origScore >= -13.0F;
    const size_t variantLimit =
        (origCompleteShuangpin && origSegments == 1)
            ? std::min(params.maxVariants, params.maxVariantsCompleteSingle)
            : params.maxVariants;

    auto variants = generateShuangpinTypoVariants(
        input, *ime->shuangpinProfile(), params.maxVariants);
    if (strongCompleteSingle) {
        // For high-frequency single-word complete shuangpin codes, only probe
        // transpositions and immediate physical QWERTY neighbors (same-row or
        // direct-vertical) to keep latency low while preserving Rank-2 rescue.
        std::erase_if(variants, [](const ShuangpinTypoVariant &v) {
            return v.priority >= 2;
        });
    }
    if (variants.size() > variantLimit) {
        variants.resize(variantLimit);
    }
    if (variants.empty()) {
        return results;
    }

    libime::PinyinContext probe(ime);
    probe.setUseShuangpin(true);
    probe.setMaxSentenceLength(35);
    if (!contextWords.empty()) {
        probe.setContextWordsWithPinyin(contextWords);
    }

    if (!origBest) {
        if (probe.type(input) && !probe.candidates().empty()) {
            const auto &baseTop = probe.candidates().front();
            origWord = baseTop.toString();
            origScore = baseTop.score();
            origSegments = baseTop.size();
        }
    }

    std::unordered_map<std::string, ShuangpinTypoCandidate> bestByWord;
    for (const auto &variant : variants) {
        probe.clear();
        if (!probe.type(variant.code)) {
            continue;
        }
        const auto &candidates = probe.candidates();
        if (candidates.empty()) {
            continue;
        }
        const auto &top = candidates.front();
        const std::string word = top.toString();
        if (word.empty() || word == origWord) {
            continue;
        }
        if (existingWords && existingWords->contains(word)) {
            continue;
        }
        const auto expectedChars = variant.code.size() / 2;
        if (utf8::lengthValidated(word) != expectedChars) {
            continue;
        }
        std::string encodedPinyin = extractEncodedPinyin(top);
        if (encodedPinyin.size() != expectedChars * 2) {
            continue;
        }

        const float rawScore = top.score();
        const float effScore = rawScore + editScoreAdjustment(variant, params);
        const size_t segCount = top.size();

        auto it = bestByWord.find(word);
        if (it == bestByWord.end() || effScore > it->second.effectiveScore) {
            bestByWord.insert_or_assign(
                word, ShuangpinTypoCandidate{
                          .word = word,
                          .encodedPinyin = std::move(encodedPinyin),
                          .correctedCode = variant.code,
                          .score = rawScore,
                          .effectiveScore = effScore,
                          .segmentCount = segCount,
                          .kind = variant.kind,
                          .promoteTop1 = false,
                      });
        }
    }

    if (bestByWord.empty()) {
        return results;
    }

    std::vector<ShuangpinTypoCandidate> scored;
    scored.reserve(bestByWord.size());
    for (auto &[_, item] : bestByWord) {
        scored.push_back(std::move(item));
    }
    std::ranges::sort(scored, [&](const ShuangpinTypoCandidate &lhs,
                                  const ShuangpinTypoCandidate &rhs) {
        if (origCompleteShuangpin && origSegments == 1) {
            const bool lhsSingle = lhs.segmentCount == 1;
            const bool rhsSingle = rhs.segmentCount == 1;
            if (lhsSingle != rhsSingle) {
                return lhsSingle;
            }
        }
        if (lhs.effectiveScore != rhs.effectiveScore) {
            return lhs.effectiveScore > rhs.effectiveScore;
        }
        return lhs.score > rhs.score;
    });

    bool promotedAny = false;
    for (auto &cand : scored) {
        const float margin = cand.effectiveScore - origScore;
        const bool fewerSegments = cand.segmentCount < origSegments;
        const size_t candChars = cand.correctedCode.size() / 2;
        const bool compactWord = cand.segmentCount == 1 ||
                                 (candChars >= 3 && cand.segmentCount <= 2 &&
                                  cand.segmentCount <= origSegments);

        bool canPromoteTop1 = false;
        if (!promotedAny && compactWord) {
            if (!origCompleteShuangpin) {
                canPromoteTop1 = cand.score >= params.incompleteMinScore &&
                                 margin >= params.promoteTop1IncompleteMargin;
            } else if (fewerSegments) {
                canPromoteTop1 = margin >= params.promoteTop1FragmentedMargin;
            } else {
                canPromoteTop1 = margin >= params.promoteTop1Margin;
            }
        }

        bool canSuggestRank2 = false;
        if (!canPromoteTop1) {
            if (!origCompleteShuangpin) {
                canSuggestRank2 =
                    cand.score >= params.incompleteMinScore &&
                    (fewerSegments || margin >= params.suggestRank2Margin);
            } else {
                const bool allowedRank2Segs =
                    cand.segmentCount == 1 ||
                    (cand.segmentCount <= 2 && cand.score > origScore);
                canSuggestRank2 = allowedRank2Segs && cand.score > origScore &&
                                  margin >= params.suggestRank2Margin;
            }
        }

        if (!canPromoteTop1 && !canSuggestRank2) {
            continue;
        }

        cand.promoteTop1 = canPromoteTop1;
        if (canPromoteTop1) {
            promotedAny = true;
        }
        results.push_back(std::move(cand));
        if (results.size() >= params.maxResults) {
            break;
        }
    }

    return results;
}

} // namespace fcitx
