/*
 * SPDX-FileCopyrightText: 2026-2026 ylang-ylang
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#include "../im/pinyin/shuangpintypo.h"
#include "config.h"
#include <algorithm>
#include <fcitx-utils/fdstreambuf.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/standardpaths.h>
#include <libime/core/userlanguagemodel.h>
#include <libime/pinyin/pinyincontext.h>
#include <libime/pinyin/pinyindictionary.h>
#include <libime/pinyin/pinyinime.h>
#include <libime/pinyin/shuangpinprofile.h>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>

using namespace fcitx;

namespace {

bool hasVariant(const std::vector<ShuangpinTypoVariant> &variants,
                std::string_view code) {
    return std::ranges::any_of(variants,
                               [&](const auto &v) { return v.code == code; });
}

void testVariantGeneration() {
    libime::ShuangpinProfile xiaohe(libime::ShuangpinBuiltinProfile::Xiaohe);

    FCITX_ASSERT(isCompleteShuangpinCode("xmzd", xiaohe));
    FCITX_ASSERT(!isCompleteShuangpinCode("xzmd", xiaohe));
    FCITX_ASSERT(!isCompleteShuangpinCode("ruog", xiaohe));
    FCITX_ASSERT(!isCompleteShuangpinCode("soyhi", xiaohe));

    FCITX_ASSERT(isQwertyAdjacent('m', 'n'));
    FCITX_ASSERT(isQwertyAdjacent('d', 'e'));
    FCITX_ASSERT(!isQwertyAdjacent('a', 'p'));
    FCITX_ASSERT(qwertyKeyDistance('m', 'n') == 1.0F);
    FCITX_ASSERT(qwertyKeyDistance('n', 'm') == 1.0F);
    FCITX_ASSERT(qwertyKeyDistance('e', 'd') < 1.05F);
    FCITX_ASSERT(qwertyKeyDistance('a', 'z') < 1.15F);
    FCITX_ASSERT(qwertyKeyDistance('a', 'p') > 2.0F);

    // Length and character bounds.
    FCITX_ASSERT(generateShuangpinTypoVariants("ab", xiaohe).empty());
    FCITX_ASSERT(generateShuangpinTypoVariants("abc", xiaohe).empty());
    FCITX_ASSERT(generateShuangpinTypoVariants("Xmzd", xiaohe).empty());
    FCITX_ASSERT(
        generateShuangpinTypoVariants("abcdefghijklm", xiaohe).empty());

    // Adjacent transpositions.
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("xzmd", xiaohe), "xmzd"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("ruog", xiaohe), "rugo"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("wofm", xiaohe), "womf"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("veeg", xiaohe), "vege"));

    // Odd-length neighbor / double-tap deletions.
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("soyhi", xiaohe), "soyi"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("kksdu", xiaohe), "kksu"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("vedpo", xiaohe), "vedp"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("mwwffti", xiaohe), "mwwfti"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("vijjp", xiaohe), "vijp"));

    // Standard QWERTY adjacent substitutions.
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("qtll", xiaohe), "qrll"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("cijp", xiaohe), "vijp"));
    FCITX_ASSERT(
        hasVariant(generateShuangpinTypoVariants("ueui", xiaohe), "yeui"));

    // Variant cap <= 16 and every variant is a valid complete Xiaohe code.
    auto capped = generateShuangpinTypoVariants("nihaoa", xiaohe, 16);
    FCITX_ASSERT(capped.size() <= 16);
    for (const auto &v : capped) {
        FCITX_ASSERT(isCompleteShuangpinCode(v.code, xiaohe));
    }
}

void testLibimeCorrections() {
    auto ime = std::make_unique<libime::PinyinIME>(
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
        ime->dict()->load(libime::PinyinDictionary::SystemDict, in,
                          libime::PinyinDictFormat::Binary);
    } else {
        ime->dict()->load(libime::PinyinDictionary::SystemDict,
                          LIBIME_INSTALL_PKGDATADIR "/sc.dict",
                          libime::PinyinDictFormat::Binary);
    }

    ime->setNBest(1);
    ime->setWordCandidateLimit(15);
    ime->setPartialLongWordLimit(4);
    ime->setScoreFilter(1);
    libime::PinyinFuzzyFlags flags;
    flags |= libime::PinyinFuzzyFlag::VE_UE;
    flags |= libime::PinyinFuzzyFlag::CommonTypo;
    flags |= libime::PinyinFuzzyFlag::AdvancedTypo;
    flags |= libime::PinyinFuzzyFlag::Inner;
    flags |= libime::PinyinFuzzyFlag::InnerShort;
    flags |= libime::PinyinFuzzyFlag::PartialFinal;
    flags |= libime::PinyinFuzzyFlag::EN_ENG;
    flags |= libime::PinyinFuzzyFlag::IN_ING;
    ime->setFuzzyFlags(flags);
    ime->setShuangpinProfile(std::make_shared<libime::ShuangpinProfile>(
        libime::ShuangpinBuiltinProfile::Xiaohe));

    libime::PinyinContext ctx(ime.get());
    ctx.setUseShuangpin(true);
    ctx.setMaxSentenceLength(35);

    auto runCase = [&](std::string_view raw) {
        ctx.clear();
        FCITX_ASSERT(ctx.type(raw));
        FCITX_ASSERT(!ctx.candidatesToCursor().empty());
        const auto &origBest = ctx.candidatesToCursor().front();
        const bool completeSp =
            isCompleteShuangpinCode(raw, *ime->shuangpinProfile());
        std::unordered_set<std::string> fullLengthWords;
        for (const auto &cand : ctx.candidatesToCursor()) {
            if (!cand.sentence().empty() &&
                cand.sentence().back()->to()->index() == raw.size()) {
                fullLengthWords.insert(cand.toString());
            }
        }
        return findShuangpinTypoCorrections(ime.get(), raw, &origBest,
                                            completeSp, {}, &fullLengthWords);
    };

    // Tier-1 Top-1 promotions on high-confidence typos.
    for (const auto &[raw, expected] :
         std::vector<std::pair<std::string_view, std::string_view>>{
             {"xzmd", "现在"},
             {"ruog", "如果"},
             {"soyhi", "所以"},
             {"wofm", "我们"},
             {"veeg", "这个"},
             {"kksdu", "快速"},
             {"vedpo", "折叠"},
             {"bbqpo", "并且"},
             {"vijjp", "直接"},
             {"cijp", "直接"},
             {"ifgd", "成功"},
             {"yixo", "一些"},
             {"rugp", "如果"},
         }) {
        const auto res = runCase(raw);
        FCITX_ASSERT(!res.empty()) << "Expected correction for " << raw;
        FCITX_ASSERT(res.front().word == expected)
            << "For " << raw << ", expected " << expected << ", got "
            << res.front().word;
        FCITX_ASSERT(res.front().promoteTop1)
            << "Expected Top-1 promotion for " << raw;
        FCITX_ASSERT(!res.front().encodedPinyin.empty());
    }

    // Tier-2 Rank-2 safe suggestions (must NOT promote to Top-1).
    for (const auto &[raw, expected] :
         std::vector<std::pair<std::string_view, std::string_view>>{
             {"qtll", "全量"},
             {"ueui", "设计"},
             {"uaji", "手机"},
             {"gfzd", "跟踪"},
             {"iule", "出来"},
         }) {
        const auto res = runCase(raw);
        FCITX_ASSERT(!res.empty()) << "Expected Rank-2 suggestion for " << raw;
        FCITX_ASSERT(res.front().word == expected)
            << "For " << raw << ", expected " << expected << ", got "
            << res.front().word;
        FCITX_ASSERT(!res.front().promoteTop1)
            << "Must not steal Top-1 for valid word " << raw;
    }

    // Normal common Xiaohe words must NOT be displaced from Top-1.
    for (const auto raw : {"hcde", "doge", "ceui", "womf", "vege", "rugo"}) {
        const auto res = runCase(raw);
        FCITX_ASSERT(res.empty() || !res.front().promoteTop1)
            << "Unexpected Top-1 displacement for normal word " << raw;
    }
}

} // namespace

int main() {
    testVariantGeneration();
    testLibimeCorrections();
    return 0;
}
