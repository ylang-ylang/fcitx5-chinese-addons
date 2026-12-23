/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#ifndef _PINYIN_PINYIN_H_
#define _PINYIN_PINYIN_H_

#include "accuracylogger.h"
#include "chineseenglish.h"
#include "customphrase.h"
#include "englishexpansion.h"
#include "englishpreference.h"
#include "englishtranslation.h"
#include "symboldictionary.h"
#include "workerthread.h"
#include <cstddef>
#include <cstdint>
#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/option.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/inputbuffer.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/misc.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx-utils/trackableobject.h>
#include <fcitx-utils/unixfd.h>
#include <fcitx/action.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>
#include <fcitx/text.h>
#include <filesystem>
#include <future>
#include <libime/core/historybigram.h>
#include <libime/pinyin/pinyincontext.h>
#include <libime/pinyin/pinyinime.h>
#include <libime/pinyin/pinyinprediction.h>
#include <list>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fcitx {

template <typename Base = NoAnnotation>
struct OptionalHideInDescriptionBase : public Base {
    void setHidden(bool hidden) { hidden_ = hidden; }

    bool skipDescription() { return hidden_; }
    using Base::dumpDescription;
    using Base::skipSave;

private:
    bool hidden_ = false;
};

using OptionalHideInDescription = OptionalHideInDescriptionBase<>;

class OptionalHiddenSubConfigOption : public SubConfigOption {
public:
    using SubConfigOption::SubConfigOption;

    void setHidden(bool hidden) { hidden_ = hidden; }

    bool skipDescription() const override { return hidden_; }

private:
    bool hidden_ = false;
};

enum class SwitchInputMethodBehavior { Clear, CommitPreedit, CommitDefault };

FCITX_CONFIG_ENUM_NAME_WITH_I18N(SwitchInputMethodBehavior, N_("Clear"),
                                 N_("Commit current preedit"),
                                 N_("Commit default selection"))

enum class ShuangpinProfileEnum {
    Ziranma,
    MS,
    Ziguang,
    ABC,
    Zhongwenzhixing,
    PinyinJiajia,
    Xiaohe,
    GB,
    Custom
};

FCITX_CONFIG_ENUM_NAME_WITH_I18N(ShuangpinProfileEnum, N_("Ziranma"), N_("MS"),
                                 N_("Ziguang"), N_("ABC"),
                                 N_("Zhongwenzhixing"), N_("PinyinJiajia"),
                                 N_("Xiaohe"), N_("GB Standard"), N_("Custom"))

enum class PreeditMode { No, ComposingPinyin, CommitPreview };

FCITX_CONFIG_ENUM_NAME_WITH_I18N(PreeditMode, N_("Do not show"),
                                 N_("Composing pinyin"), N_("Commit preview"))

enum class BackspaceBehaviorOnPrediction {
    OnlyClearCandidates,
    ClearCandidatesAndBackspace,
    BackspaceWhenNotUsingOnScreenKeyboard
};

FCITX_CONFIG_ENUM_NAME_WITH_I18N(
    BackspaceBehaviorOnPrediction, N_("Only Clear candidates"),
    N_("Clear candidates & backspace"),
    N_("Backspace when not using on-screen keyboard"))

enum class CorrectionLayout {
    None,
    Qwerty,
};

FCITX_CONFIG_ENUM_NAME_WITH_I18N(CorrectionLayout, N_("None"), N_("QWERTY"))

FCITX_CONFIGURATION(
    FuzzyConfig, Option<bool> ue{this, "VE_UE", _("ue -> ve"), true};
    Option<bool> commonTypo{this, "NG_GN", _("Common Typo"), true};
    Option<bool> lowerCaseMatchLetter{this, "LowerCaseMatchLetter",
                                      _("Match Letter in lower case"), true};
    Option<bool> inner{this, "Inner", _("Inner Segment (xian -> xi'an)"), true};
    Option<bool> innerShort{this, "InnerShort",
                            _("Inner Segment for Short Pinyin (qie -> qi'e)"),
                            true};
    Option<bool> partialFinal{this, "PartialFinal",
                              _("Match partial finals (e -> en, eng, ei)"),
                              true};
    OptionWithAnnotation<bool, OptionalHideInDescription> partialSp{
        this, "PartialSp",
        _("Match partial shuangpin if input length is longer than 4"), false};
    Option<bool> v{this, "V_U", _("u <-> v"), false};
    Option<bool> an{this, "AN_ANG", _("an <-> ang"), false};
    Option<bool> en{this, "EN_ENG", _("en <-> eng"), false};
    Option<bool> ian{this, "IAN_IANG", _("ian <-> iang"), false};
    Option<bool> in{this, "IN_ING", _("in <-> ing"), false};
    Option<bool> ou{this, "U_OU", _("u <-> ou"), false};
    Option<bool> uan{this, "UAN_UANG", _("uan <-> uang"), false};
    Option<bool> c{this, "C_CH", _("c <-> ch"), false};
    Option<bool> f{this, "F_H", _("f <-> h"), false};
    Option<bool> l{this, "L_N", _("l <-> n"), false};
    Option<bool> r{this, "L_R", _("l <-> r"), false};
    Option<bool> s{this, "S_SH", _("s <-> sh"), false};
    Option<bool> z{this, "Z_ZH", _("z <-> zh"), false};
    OptionWithAnnotation<CorrectionLayout, CorrectionLayoutI18NAnnotation>
        correction{this, "Correction", _("Correction Layout"),
                   (isAndroid() || isIOS()) ? CorrectionLayout::Qwerty
                                            : CorrectionLayout::None};)

FCITX_CONFIGURATION(
    PinyinEngineConfig,
    OptionWithAnnotation<
        ShuangpinProfileEnum,
        OptionalHideInDescriptionBase<ShuangpinProfileEnumI18NAnnotation>>
        shuangpinProfile{this, "ShuangpinProfile", _("Shuangpin Profile"),
                         ShuangpinProfileEnum::Ziranma};
    OptionWithAnnotation<bool, OptionalHideInDescription> showShuangpinMode{
        this, "ShowShuangpinMode", _("Show current shuangpin mode"), true};
    Option<bool> shuangpinTypoCorrectionEnabled{
        this, "ShuangpinTypoCorrectionEnabled", _("Shuangpin typo correction"),
        true};
    ConditionalHidden<isIOS(), Option<int, IntConstrain>> pageSize{
        this, "PageSize", _("Candidates Per Page"), 7, IntConstrain(3, 10)};
    Option<bool> spellEnabled{this, "SpellEnabled",
                              _("Show English Candidates"), true};
    Option<bool> fuzzyEnglishEnabled{this, "FuzzyEnglishEnabled",
                                     _("Enable fuzzy English candidates"),
                                     false};
    Option<int, IntConstrain> fuzzyEnglishMinLength{
        this, "FuzzyEnglishMinLength", _("Minimum fuzzy English length"), 4,
        IntConstrain(4, 32)};
    Option<int, IntConstrain> fuzzyEnglishMaxCandidates{
        this, "FuzzyEnglishMaxCandidates",
        _("Maximum fuzzy English candidates"), 3, IntConstrain(1, 10)};
    Option<bool> fuzzyEnglishPromote{this, "FuzzyEnglishPromote",
                                     _("Promote confident fuzzy English"),
                                     false};
    Option<bool> adaptiveEnglishEnabled{this, "AdaptiveEnglishEnabled",
                                        _("Learn explicit English commits"),
                                        false};
    Option<int, IntConstrain> adaptiveEnglishThreshold{
        this, "AdaptiveEnglishThreshold", _("English promotion threshold"), 3,
        IntConstrain(2, 10)};
    Option<bool> englishTranslationEnabled{this, "EnglishTranslationEnabled",
                                           _("Show concise English meanings"),
                                           false};
    Option<int, IntConstrain> englishTranslationMaxMeanings{
        this, "EnglishTranslationMaxMeanings",
        _("Maximum English meaning groups"), 3, IntConstrain(1, 3)};
    Option<bool> englishPhoneticEnabled{
        this, "EnglishPhoneticEnabled",
        _("Show the selected English word's phonetic on its expansion page"),
        true};
    Option<bool> englishExpansionEnabled{
        this, "EnglishExpansionEnabled",
        _("Enable on-demand English word and phrase expansions"), false};
    Option<int, IntConstrain> englishExpansionMaxCandidates{
        this, "EnglishExpansionMaxCandidates",
        _("Maximum on-demand English expansion candidates"), 10,
        IntConstrain(1, 50)};
    Option<Key, KeyConstrain> englishExpansionTrigger{
        this, "EnglishExpansionTrigger",
        _("Key to show expansions of the current English word or phrase"),
        Key(";"), KeyConstrain{KeyConstrainFlag::AllowModifierLess}};
    Option<bool> englishPhraseEnabled{
        this, "EnglishPhraseEnabled",
        _("Continue known English abbreviation phrases with Space"), true};
    Option<bool> chineseEnglishEnabled{
        this, "ChineseEnglishEnabled",
        _("Enable on-demand Chinese-to-English candidates"), false};
    Option<int, IntConstrain> chineseEnglishMaxCandidates{
        this, "ChineseEnglishMaxCandidates",
        _("Maximum on-demand English candidates"), 5, IntConstrain(1, 10)};
    Option<Key, KeyConstrain> chineseEnglishTrigger{
        this, "ChineseEnglishTrigger",
        _("Key to show English translations of the current Chinese candidate"),
        Key(";"), KeyConstrain{KeyConstrainFlag::AllowModifierLess}};
    Option<bool> symbolsEnabled{this, "SymbolsEnabled",
                                _("Show symbol candidates"), true};
    Option<bool> chaiziEnabled{this, "ChaiziEnabled",
                               _("Show Chaizi candidates"), true};
    Option<bool> extBEnabled{
        this, "ExtBEnabled",
        _("Enable more Characters after Unicode CJK Extension B"),
        !(isAndroid() || isIOS())};
    Option<bool> strokeCandidateEnabled{
        this, "StrokeCandidateEnabled",
        _("Show stroke candidates when typing with h(一), s(丨), p(丿), n(㇏), "
          "z(𠃍)"),
        true};
    OptionWithAnnotation<bool, OptionalHideInDescription> cloudPinyinEnabled{
        this, "CloudPinyinEnabled", _("Enable Cloud Pinyin"), false};
    OptionalHiddenSubConfigOption cloudpinyin{
        this, "CloudPinyin", _("Configure Cloud Pinyin"),
        "fcitx://config/addon/cloudpinyin"};
    Option<int, IntConstrain, DefaultMarshaller<int>, OptionalHideInDescription>
        cloudPinyinIndex{this, "CloudPinyinIndex",
                         _("Cloud Pinyin Candidate Order"), 2,
                         IntConstrain(1, 10)};
    OptionWithAnnotation<bool, OptionalHideInDescription> cloudPinyinAnimation{
        this, "CloudPinyinAnimation",
        _("Show animation when Cloud Pinyin is loading"), true};
    OptionWithAnnotation<bool, OptionalHideInDescription>
        keepCloudPinyinPlaceHolder{this, "KeepCloudPinyinPlaceHolder",
                                   _("Always show Cloud Pinyin place holder"),
                                   false};
    OptionWithAnnotation<PreeditMode, PreeditModeI18NAnnotation> preeditMode{
        this, "PreeditMode", _("Preedit Mode"),
        isAndroid() ? PreeditMode::No : PreeditMode::ComposingPinyin};
    Option<bool> preeditCursorPositionAtBeginning{
        this, "PreeditCursorPositionAtBeginning",
        _("Fix embedded preedit cursor at the beginning of the preedit"),
        !isAndroid() && !isApple() && !isEmscripten()};
    Option<bool> showActualPinyinInPreedit{
        this, "PinyinInPreedit", _("Show complete pinyin in preedit"), false};
    Option<bool> predictionEnabled{this, "Prediction", _("Enable Prediction"),
                                   isAndroid() || isIOS()};
    OptionWithAnnotation<bool, ToolTipAnnotation> keepCurrentContext{
        this,
        "KeepCurrentContext",
        _("Keep the current typed text for next input prediction"),
        true,
        {},
        {},
        {_("Keep the current typed text for future prediction.")}};
    Option<int, IntConstrain> predictionSize{this, "PredictionSize",
                                             _("Number of Predictions"), 49,
                                             IntConstrain(3, 100)};
    OptionWithAnnotation<BackspaceBehaviorOnPrediction,
                         BackspaceBehaviorOnPredictionI18NAnnotation>
        backspaceBehaviorOnPrediction{
            this, "BackspaceBehaviorOnPrediction",
            _("Backspace behavior on prediction"),
            BackspaceBehaviorOnPrediction::
                BackspaceWhenNotUsingOnScreenKeyboard};
    OptionWithAnnotation<SwitchInputMethodBehavior,
                         SwitchInputMethodBehaviorI18NAnnotation>
        switchInputMethodBehavior{this, "SwitchInputMethodBehavior",
                                  _("Action when switching input method"),
                                  SwitchInputMethodBehavior::CommitPreedit};
    KeyListOption forgetWord{this,
                             "ForgetWord",
                             _("Forget word"),
                             {Key("Control+7")},
                             KeyListConstrain()};
    KeyListOption prevPage{
        this,
        "PrevPage",
        _("Previous Page"),
        {Key(FcitxKey_minus), Key(FcitxKey_Up), Key(FcitxKey_KP_Up),
         Key(FcitxKey_Page_Up)},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption nextPage{
        this,
        "NextPage",
        _("Next Page"),
        {Key(FcitxKey_equal), Key(FcitxKey_Down), Key(FcitxKey_KP_Down),
         Key(FcitxKey_Page_Down)},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption prevCandidate{
        this,
        "PrevCandidate",
        _("Previous Candidate"),
        {Key("Shift+Tab")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption nextCandidate{
        this,
        "NextCandidate",
        _("Next Candidate"),
        {Key("Tab")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption currentCandidate{
        this,
        "CurrentCandidate",
        _("Select Current Candidate"),
        {Key(FcitxKey_space), Key(FcitxKey_KP_Space)},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption commitRawInput{
        this,
        "CommitRawInput",
        _("Commit Raw Input"),
        {Key("Return"), Key("KP_Enter"), Key("Control+Return"),
         Key("Control+KP_Enter"), Key("Shift+Return"), Key("Shift+KP_Enter"),
         Key("Control+Shift+Return"), Key("Control+Shift+KP_Enter")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption secondCandidate{
        this,
        "SecondCandidate",
        _("Select Second Candidate"),
        {},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess,
                          KeyConstrainFlag::AllowModifierOnly})};
    KeyListOption thirdCandidate{
        this,
        "ThirdCandidate",
        _("Select Third Candidate"),
        {},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess,
                          KeyConstrainFlag::AllowModifierOnly})};
    Option<bool> useKeypadAsSelectionKey{
        this, "UseKeypadAsSelection", _("Use Keypad as Selection key"), false};
    KeyListOptionWithAnnotation<ToolTipAnnotation> selectCharFromPhrase{
        this,
        "ChooseCharFromPhrase",
        _("Choose Character from Phrase"),
        {Key("[")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess}),
        {},
        {_("N-th key in the option will select the N-th character in the "
           "current candidate.")}};
    Option<Key, KeyConstrain> selectLastCharFromPhrase{
        this, "ChooseLastCharFromPhrase",
        _("Choose Last Character from Phrase"), Key("]"),
        KeyConstrain{KeyConstrainFlag::AllowModifierLess}};
    Option<bool> useBackSpaceToUnselect{
        this, "BackSpaceToUnselect", _("Use BackSpace to cancel the selection"),
        true};
    KeyListOption selectByStroke{
        this,
        "FilterByStroke",
        _("Filter by stroke"),
        {Key("grave")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    Option<int, IntConstrain> nbest{this, "Number of sentence",
                                    _("Number of Sentences"), 2,
                                    IntConstrain(1, 3)};
    Option<int, IntConstrain, DefaultMarshaller<int>, ToolTipAnnotation>
        wordCandidateLimit{this,
                           "WordCandidateLimit",
                           _("Number of Phrase Candidates"),
                           15,
                           IntConstrain(0),
                           {},
                           {_("Set to 0 will show all candidates.")}};
    Option<int, IntConstrain> longWordLimit{
        this, "LongWordLengthLimit",
        _("Prompt long word length when input length over (0 for disable)"), 4,
        IntConstrain(0, 10)};
    ExternalOption dictmanager{this, "DictManager", _("Manage Dictionaries"),
                               "fcitx://config/addon/pinyin/dictmanager"};
    ExternalOption customphrase{this, "CustomPhrase", _("Manage Custom Phrase"),
                                "fcitx://config/addon/pinyin/customphrase"};
    SubConfigOption punctuationMap{
        this, "Punctuation", _("Punctuation"),
        "fcitx://config/addon/punctuation/punctuationmap/zh_CN"};
    SubConfigOption chttrans{
        this, "Chttrans",
        _("Configure Simplified/Traditional Chinese Conversion"),
        "fcitx://config/addon/chttrans"};
    Option<Key, KeyConstrain> quickphraseKey{
        this,
        "QuickPhraseKey",
        _("Key to trigger quickphrase"),
        Key{FcitxKey_semicolon},
        {KeyConstrainFlag::AllowModifierLess}};
    Option<bool> useVAsQuickphrase{this, "VAsQuickphrase",
                                   _("Use V to trigger quickphrase"), true};
    ExternalOption quickphrase{this, "QuickPhrase", _("Quick Phrase"),
                               "fcitx://config/addon/quickphrase/editor"};
    Option<std::vector<std::string>, ListConstrain<RegexConstrain>,
           DefaultMarshaller<std::vector<std::string>>, ToolTipAnnotation>
        quickphraseTriggerRegex{
            {.parent = this,
             .path = "QuickPhraseTriggerRegex",
             .description = _("Regular expression to trigger quick phrase"),
             .defaultValue = {".(/|@)$", "^(www|bbs|forum|mail|bbs)\\.",
                              "^(http|https|ftp|telnet|mailto):"},
             .annotation = {_("Enter quickphrase mode when current input "
                              "matches any regular "
                              "expression from the list.")}}};
    Option<FuzzyConfig> fuzzyConfig{this, "Fuzzy", _("Fuzzy Pinyin")};
    Option<bool> diagnosticLogEnabled{
        this, "DiagnosticLogEnabled",
        _("Enable local accuracy diagnostic logging"), false};
    Option<int, IntConstrain> diagnosticLogMaxBytes{
        this, "DiagnosticLogMaxBytes", _("Maximum diagnostic log size (bytes)"),
        10485760, IntConstrain(65536, 104857600)};
    Option<bool> diagnosticLogRedactText{
        this, "DiagnosticLogRedactText",
        _("Redact typed text and candidates in diagnostic log"), false};
    HiddenOption<bool> firstRun{this, "FirstRun", "FirstRun", true};)

struct EventSourceTime;
class CandidateList;
class CandidateWord;
class PinyinEngine;

enum class PinyinMode {
    Normal,
    EnglishPhrase,
    StrokeFilter,
    ForgetCandidate,
    Punctuation
};

struct PendingCloudLearn {
    std::string dictPinyin;
    std::string dictWord;
    std::vector<libime::HistoryBigram::WordWithCode> historyWords;
};

class PinyinState : public InputContextProperty {
public:
    PinyinState(PinyinEngine *engine);

    libime::PinyinContext &context() { return *context_; }
    const libime::PinyinContext &context() const { return *context_; }
    bool hasPendingLearn() const {
        return pendingLearnContext_ != nullptr ||
               pendingCloudLearn_.has_value();
    }

    std::unique_ptr<libime::PinyinContext> context_;
    std::unique_ptr<libime::PinyinContext> pendingLearnContext_;
    std::optional<PendingCloudLearn> pendingCloudLearn_;
    int64_t pendingLearnTimestampMs_ = 0;
    std::vector<libime::HistoryBigram::WordWithCode>
        pendingLearnPrevContextWords_;
    bool lastIsPunc_ = false;

    PinyinMode mode_ = PinyinMode::Normal;

    // Stroke filter
    InputBuffer strokeBuffer_;

    // Forget candidate
    std::shared_ptr<CandidateList> forgetCandidateList_;

    std::unique_ptr<EventSourceTime> cancelLastEvent_;

    std::optional<std::vector<libime::HistoryBigram::WordWithCode>>
        predictWords_;

    int keyReleased_ = -1;
    int keyReleasedIndex_ = -2;
    uint64_t lastKeyPressedTime_ = 0;

    bool chineseEnglishMode_ = false;
    std::string chineseEnglishSource_;
    int chineseEnglishSourceIndex_ = -1;

    bool englishExpansionMode_ = false;
    bool englishExpansionFromPhrase_ = false;
    std::string englishExpansionSource_;
    int englishExpansionSourceIndex_ = -1;

    std::string englishPhraseAccepted_;
    std::string englishPhraseCurrent_;

    PinyinDiagnosticState diag_;
    Key inFlightDiagKey_;
};

class PinyinEngine final : public InputMethodEngineV3,
                           public TrackableObject<PinyinEngine> {
public:
    PinyinEngine(Instance *instance);
    ~PinyinEngine() override;
    Instance *instance() { return instance_; }
    void activate(const InputMethodEntry &entry,
                  InputContextEvent &event) override;
    void deactivate(const InputMethodEntry &entry,
                    InputContextEvent &event) override;
    void keyEvent(const InputMethodEntry &entry, KeyEvent &keyEvent) override;
    void reloadConfig() override;
    void reset(const InputMethodEntry &entry,
               InputContextEvent &event) override;
    void doReset(InputContext *inputContext) const;
    void save() override;
    auto &factory() { return factory_; }
    std::string subMode(const InputMethodEntry &entry,
                        InputContext &inputContext) override;
    void invokeActionImpl(const InputMethodEntry &entry,
                          InvokeActionEvent &event) override;

    const Configuration *getConfig() const override;
    const Configuration *
    getConfigForInputMethod(const InputMethodEntry &entry) const override;

    void setConfig(const RawConfig &config) override {
        config_.load(config, true);
        safeSaveAsIni(config_, "conf/pinyin.conf");
        populateConfig();
        loadEnglishTranslations();
        loadEnglishExpansions();
        loadChineseEnglishTranslations();
    }

    void setSubConfig(const std::string &path,
                      const fcitx::RawConfig &config) override;

    libime::PinyinIME *ime() { return ime_.get(); }
    const auto &config() const { return config_; }

    void initPredict(InputContext *inputContext);
    void updatePredict(InputContext *inputContext);

    void updateUI(InputContext *inputContext);
    void updateFilter(InputContext *inputContext);

    void resetStroke(InputContext *inputContext) const;
    void resetForgetCandidate(InputContext *inputContext) const;
    void flushPendingLearn(InputContext *inputContext) const;
    void forgetCandidate(InputContext *inputContext, size_t index);
    void pinCustomPhrase(InputContext *inputContext,
                         const std::string &customPhrase);
    void deleteCustomPhrase(InputContext *inputContext,
                            const std::string &customPhrase);

    void rewardEnglishPreference(InputContext *inputContext);
    void penalizeEnglishPreference(InputContext *inputContext,
                                   size_t selectLength);
    void selectEnglishExpansionCandidate(InputContext *inputContext,
                                         size_t selectLength,
                                         const std::string &word,
                                         bool fromPhrase);
    void acceptEnglishPhraseWord(InputContext *inputContext,
                                 const std::string &word);
    void setEnglishPhrase(InputContext *inputContext,
                          const std::string &phrase);
    void selectChineseEnglishCandidate(InputContext *inputContext,
                                       size_t selectLength,
                                       const std::string &word);

    void recordDiagnosticCandidateSelect(InputContext *inputContext,
                                         const CandidateWord &candidate);
    void recordDiagnosticStrokeCommit(InputContext *inputContext,
                                      const CandidateWord &candidate,
                                      const std::string &word);
    void recordDiagnosticPredictCommit(InputContext *inputContext,
                                       const CandidateWord &candidate,
                                       const std::string &word);

    FCITX_ADDON_DEPENDENCY_LOADER(cloudpinyin, instance_->addonManager());

    const auto &selectionKeys() const { return selectionKeys_; }

private:
    void cloudPinyinSelected(InputContext *inputContext,
                             const std::string &selected,
                             const std::string &word);

    bool handleCloudpinyinTrigger(KeyEvent &event);
    bool handleEnglishExpansionTrigger(KeyEvent &event);
    bool showEnglishExpansionCandidates(InputContext *inputContext);
    void leaveEnglishExpansionMode(InputContext *inputContext,
                                   bool restoreCandidate);
    bool startEnglishPhrase(KeyEvent &event);
    bool handleEnglishPhrase(KeyEvent &event,
                             const std::shared_future<uint32_t> &keyChr,
                             const std::shared_future<std::string> &keyStr);
    void updateEnglishPhraseUI(InputContext *inputContext);
    std::string englishPhraseText(const PinyinState &state) const;
    void commitEnglishPhrase(InputContext *inputContext,
                             std::string_view suffix = {});
    bool handleChineseEnglishTrigger(KeyEvent &event);
    bool showChineseEnglishCandidates(InputContext *inputContext);
    void leaveChineseEnglishMode(InputContext *inputContext,
                                 bool restoreCandidate);
    bool handle2nd3rdSelection(KeyEvent &event);
    bool handleCandidateList(KeyEvent &event,
                             const std::shared_future<uint32_t> &keyChr);
    bool handleNextPage(KeyEvent &event) const;
    bool handleStrokeFilter(KeyEvent &event,
                            const std::shared_future<uint32_t> &keyChr);
    bool handleForgetCandidate(KeyEvent &event);
    bool handlePunc(KeyEvent &event,
                    const std::shared_future<uint32_t> &keyChr);
    bool handlePuncCandidate(KeyEvent &event);
    bool handleCompose(KeyEvent &event);
    void resetPredict(InputContext *inputContext);
    void flushPendingLearn(PinyinState *state) const;
    void discardPendingLearn(PinyinState *state,
                             bool restoreContextWords) const;

    static constexpr int64_t PendingLearnWindowMs = 5000;

    std::string evaluateCustomPhrase(InputContext *inputContext,
                                     std::string_view key);

    std::string englishTranslationComment(std::string_view word) const {
        if (!*config_.englishTranslationEnabled) {
            return {};
        }
        const auto *entry = englishTranslations_.lookup(word);
        return entry ? entry->comment(*config_.englishTranslationMaxMeanings)
                     : std::string();
    }

    std::string englishPhonetic(std::string_view word) const {
        if (!*config_.englishPhoneticEnabled) {
            return {};
        }
        const auto *entry = englishTranslations_.lookup(word);
        return entry ? entry->phonetic : std::string();
    }

    void populateConfig();
    void loadEnglishTranslations();
    void loadEnglishExpansions();
    void loadChineseEnglishTranslations();
    void loadEnglishPreferences();
    void saveEnglishPreferences();
    bool learnedEnglishPreference(std::string_view input) const;

    void updateForgetCandidate(InputContext *inputContext);

    void updatePreedit(InputContext *inputContext) const;
    void updatePuncCandidate(InputContext *inputContext,
                             const std::string &original,
                             const std::vector<std::string> &candidates) const;
    void updatePuncPreedit(InputContext *inputContext) const;

    std::pair<Text, Text> preedit(InputContext *inputContext) const;
    std::string preeditCommitString(InputContext *inputContext) const;

#ifdef FCITX_HAS_LUA
    std::vector<std::string>
    luaCandidateTrigger(InputContext *ic, const std::string &candidateString);
#endif
    void loadBuiltInDict();
    void loadExtraDict();
    void loadCustomPhrase();
    void loadSymbols(const UnixFD &file);
    void loadDict(const std::string &fullPath,
                  std::list<std::unique_ptr<TaskToken>> &taskTokens);
    void saveCustomPhrase();

    enum class DiagnosticPostEditKind {
        BackSpace,
        CtrlBackSpace,
        Delete,
        CtrlDelete,
        Arrow,
    };
    class DiagnosticKeyGuard;
    friend class DiagnosticKeyGuard;

    bool isDiagnosticSensitive(InputContext *inputContext) const;
    bool isDiagnosticCompositionActive(const PinyinState *state) const;
    std::string currentDiagnosticPy(const PinyinState *state) const;
    int currentDiagnosticPage(InputContext *inputContext) const;
    std::vector<DiagnosticCandidateSnapshot>
    snapshotDiagnosticTopK(InputContext *inputContext) const;
    std::vector<DiagnosticCandidateSnapshot>
    snapshotDiagnosticCurrentPage(InputContext *inputContext) const;
    void recordDiagnosticSnapshot(InputContext *inputContext,
                                  std::string_view reason) const;
    void finalizeInFlightDiagnosticKey(InputContext *inputContext) const;
    DiagnosticSegmentRecord
    buildDiagnosticSegment(InputContext *inputContext,
                           const CandidateWord &candidate) const;
    void emitDiagnosticConfig();
    void emitDiagnosticCommit(InputContext *inputContext,
                              DiagnosticCommitEvent event);
    void emitDiagnosticAbort(InputContext *inputContext,
                             std::string_view rawOverride = {},
                             std::string_view segOverride = {});
    void closeDiagnosticPostBs(InputContext *inputContext,
                               std::string_view closedBy,
                               bool clearRecentCommits);
    void handleDiagnosticPostEditKey(InputContext *inputContext, const Key &key,
                                     DiagnosticPostEditKind kind);

    Instance *instance_;
    PinyinEngineConfig config_;
    PinyinEngineConfig pyConfig_;
    std::unique_ptr<libime::PinyinIME> ime_;
    std::vector<std::regex> quickphraseTriggerRegex_;
    KeyList selectionKeys_;
    KeyList numpadSelectionKeys_;
    FactoryFor<PinyinState> factory_;
    SimpleAction predictionAction_;
    libime::PinyinPrediction prediction_;
    std::unique_ptr<EventSource> deferEvent_;
    std::unique_ptr<EventSource> deferredPreload_;
    std::unique_ptr<EventSource> deferredEnglishPreferenceSave_;
    std::unique_ptr<HandlerTableEntry<EventHandler>> event_;
    CustomPhraseDict customPhrase_;
    ChineseEnglishDictionary chineseEnglishTranslations_;
    EnglishExpansionDictionary englishExpansions_;
    EnglishPreferenceHistory englishPreferences_;
    EnglishTranslationDictionary englishTranslations_;
    SymbolDict symbols_;
    WorkerThread worker_;
    std::list<std::unique_ptr<TaskToken>> persistentTask_;
    std::list<std::unique_ptr<TaskToken>> tasks_;
    AccuracyLogger accuracyLogger_;

    FCITX_ADDON_DEPENDENCY_LOADER(quickphrase, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(fullwidth, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(chttrans, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(punctuation, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(notifications, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(pinyinhelper, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(spell, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(imeapi, instance_->addonManager());

    static constexpr size_t NumBuiltInDict = 2;
};

} // namespace fcitx

#endif // _PINYIN_PINYIN_H_
