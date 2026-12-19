/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Per-context input backends: the native Lotus KeyProcessor and the vendored Unikey engine.
 */
#include "lotus-input-backend.hpp"

#include "case_map.h"
#include "charset.h"
#include "dictionary.h"
#include "encoder.h"
#include "input_method.h"
#include "inputproc.h"
#include "key_processor.h"
#include "keycons.h"
#include "lotus-config.h"
#include "lotus-engine.h"
#include "macro_table.h"
#include "types.h"
#include "ukengine.h"
#include "unikeyinputcontext.h"
#include "utf8.h"
#include "utils.h"
#include "vnconv.h"
#include "vnlexi.h"

#include <fcitx-utils/keysym.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace fcitx {
    namespace {
        /**
         * @brief Native Lotus engine wrapper.
         */
        class LotusKeyProcessorBackend final : public LotusInputBackend {
          public:
            LotusKeyProcessorBackend(lotus::InputMethod inputMethod, bool spellCheckWithDictsDefault) : processor_(std::move(inputMethod), spellCheckWithDictsDefault) {}

            void setOptions(const lotus::Options& options) override {
                processor_.setOptions(options);
            }
            void setMacroTable(std::shared_ptr<const lotus::MacroTable> table) override {
                processor_.setMacroTable(std::move(table));
            }
            void setDictionary(std::shared_ptr<const lotus::Dictionary> dictionary) override {
                processor_.setDictionary(std::move(dictionary));
            }
            bool processKey(uint32_t keyVal, lotus::KeyStates states) override {
                return processor_.processKey(keyVal, states);
            }
            [[nodiscard]] const std::u32string& preedit() const override {
                return processor_.preedit();
            }
            std::u32string takeCommit() override {
                return processor_.takeCommit();
            }
            void commitPreedit() override {
                processor_.commitPreedit();
            }
            void reset() override {
                processor_.reset();
            }
            void rebuildFromText(std::u32string_view text) override {
                processor_.rebuildFromText(text);
            }
            void setMacroEnabled(bool enabled) override {
                processor_.setMacroEnabled(enabled);
            }

          private:
            lotus::KeyProcessor processor_;
        };

        std::u32string replaceAll(std::u32string_view text, std::u32string_view needle, std::u32string_view replacement) {
            if (needle.empty()) {
                return std::u32string(text);
            }
            std::u32string out;
            out.reserve(text.size());
            std::size_t index = 0;
            while (index < text.size()) {
                if (text.compare(index, needle.size(), needle) == 0) {
                    out.append(replacement);
                    index += needle.size();
                    continue;
                }
                out.push_back(text[index]);
                ++index;
            }
            return out;
        }

        std::u32string expandMacroText(std::u32string_view trigger, std::u32string_view macroText, const lotus::Options& options) {
            constexpr std::u32string_view kTimeMacro = U"$TIME";
            constexpr std::u32string_view kDateMacro = U"$DATE";
            std::u32string                text(macroText);
            if (!options.timeFormat.empty() && text.find(kTimeMacro) != std::u32string::npos) {
                text = replaceAll(text, kTimeMacro, lotus::utf8::decode(lotus::KeyProcessor::formatTime(options.timeFormat)));
            }
            if (!options.dateFormat.empty() && text.find(kDateMacro) != std::u32string::npos) {
                text = replaceAll(text, kDateMacro, lotus::utf8::decode(lotus::KeyProcessor::formatTime(options.dateFormat)));
            }
            if (options.autoCapitalizeMacro) {
                switch (lotus::determineMacroCase(trigger)) {
                    case lotus::MacroCase::AllSmall: return lotus::case_map::toLower(text);
                    case lotus::MacroCase::AllCapital: return lotus::case_map::toUpper(text);
                    case lotus::MacroCase::NoChange: break;
                }
            }
            return text;
        }

        void initKeyMap(int keyMap[256]) {
            std::fill(keyMap, keyMap + 256, static_cast<int>(vneNormal));
        }

        int customActionFor(const std::string& action) {
            static const std::unordered_map<std::string, int> kActions = {
                {"XoaDauThanh", vneTone0}, {"DauSac", vneTone1},        {"DauHuyen", vneTone2}, {"DauHoi", vneTone3},    {"DauNga", vneTone4}, {"DauNang", vneTone5},
                {"A_Â", vneRoof_a},        {"E_Ê", vneRoof_e},          {"O_Ô", vneRoof_o},     {"AEO_ÂÊÔ", vneRoofAll}, {"A_Ă", vneBowl},     {"UO_ƯƠ", vneHook_uo},
                {"UOA_ƯƠĂ", vne_telex_w},  {"UOA_ƯƠĂ__Ư", vne_telex_w}, {"D_Đ", vneDd},         {"__ă", lexi(vnl_ab)},   {"_Ă", lexi(vnl_Ab)}, {"__â", lexi(vnl_ar)},
                {"_Â", lexi(vnl_Ar)},      {"__ê", lexi(vnl_er)},       {"_Ê", lexi(vnl_Er)},   {"__ô", lexi(vnl_or)},   {"_Ô", lexi(vnl_Or)}, {"__ư", lexi(vnl_uh)},
                {"_Ư", lexi(vnl_Uh)},      {"__ơ", lexi(vnl_oh)},       {"_Ơ", lexi(vnl_Oh)},   {"__đ", lexi(vnl_dd)},   {"_Đ", lexi(vnl_DD)},
            };
            const auto it = kActions.find(action);
            return it != kActions.end() ? it->second : static_cast<int>(vneNormal);
        }

        void applyActionToMap(int keyMap[256], char32_t keyRune, const std::string& action, bool includeW) {
            if (keyRune > 0xFFU) {
                return;
            }
            const int unikeyAction = customActionFor(action);
            if (unikeyAction == static_cast<int>(vneNormal)) {
                return;
            }
            if (unikeyAction == static_cast<int>(vne_telex_w) && !includeW) {
                return;
            }
            const auto key = static_cast<unsigned char>(keyRune);
            keyMap[key]    = unikeyAction;
            if (unikeyAction < static_cast<int>(vneCount)) {
                if (std::islower(key) != 0) {
                    keyMap[std::toupper(key)] = unikeyAction;
                } else if (std::isupper(key) != 0) {
                    keyMap[std::tolower(key)] = unikeyAction;
                }
            }
        }

        VnLexiName charToVnLexi(uint32_t codePoint) {
            static const std::unordered_map<uint32_t, VnLexiName> kMap = [] {
                std::unordered_map<uint32_t, VnLexiName> map;
                map.reserve(TOTAL_VNCHARS);
                for (int i = 0; i < static_cast<int>(vnl_lastChar) && i < TOTAL_VNCHARS; ++i) {
                    map.insert({UnicodeTable[i], static_cast<VnLexiName>(i)});
                }
                return map;
            }();
            const auto it = kMap.find(codePoint);
            return it != kMap.end() ? it->second : vnl_nonVnChar;
        }

        /**
         * @brief Per-context backend driving the vendored Unikey engine.
         *
         * Unikey is a byte/UTF-8 engine keyed by US-ASCII keys. This wrapper keeps the same UTF-32
         * preedit/commit contract as lotus::KeyProcessor, makes macro expansion follow the Lotus
         * macro table (including $TIME/$DATE and capitalization), and applies the configured
         * output charset at the boundary.
         */
        class LotusUnikeyBackend final : public LotusInputBackend {
          public:
            explicit LotusUnikeyBackend(const LotusEngine& engine) : engine_(engine) {
                method_  = std::make_unique<UnikeyInputMethod>();
                context_ = std::make_unique<UnikeyInputContext>(method_.get());
            }

            void setOptions(const lotus::Options& options) override {
                options_ = options;
                applyInputMap();
                applyUnikeyOptions();
                updateEncodedPreedit();
            }

            void setMacroTable(std::shared_ptr<const lotus::MacroTable> table) override {
                macroTable_ = std::move(table);
            }

            void setDictionary(std::shared_ptr<const lotus::Dictionary> dictionary) override {
                dictionary_ = std::move(dictionary);
            }

            bool processKey(uint32_t keyVal, lotus::KeyStates states) override {
                if (!context_ || !method_) {
                    return false;
                }

                if (keyVal == static_cast<uint32_t>(lotus::kFcitxBackSpace)) {
                    if (rawPreedit_.empty()) {
                        return false;
                    }
                    if (rawPreedit_.size() == 1U) {
                        rawPreedit_.clear();
                        context_->resetBuf();
                        updateEncodedPreedit();
                        return true;
                    }
                    context_->backspacePress();
                    syncFromEngine(std::nullopt);
                    return true;
                }

                if (keyVal == static_cast<uint32_t>(lotus::kFcitxTab)) {
                    if (options_.macroEnabled && macroTable_ != nullptr && !rawPreedit_.empty()) {
                        if (const auto macro = macroTable_->get(rawPreedit_)) {
                            commit_ = expandMacroText(rawPreedit_, *macro, options_);
                            rawPreedit_.clear();
                            context_->resetBuf();
                            updateEncodedPreedit();
                            return true;
                        }
                    }
                    if (!rawPreedit_.empty()) {
                        commit_ = rawPreedit_;
                        rawPreedit_.clear();
                        context_->resetBuf();
                        updateEncodedPreedit();
                    }
                    return false;
                }

                const char32_t keyRune   = static_cast<char32_t>(keyVal);
                const bool     isValid   = !states.intersects(lotus::kInvalidStates);
                const bool     printable = keyVal >= 0x20U && keyVal != 0x7FU && !(keyVal >= 0x80U && keyVal < 0xA0U) && keyVal < 0xFF00U;
                if (!isValid || !printable) {
                    if (!rawPreedit_.empty()) {
                        commit_ = rawPreedit_;
                        rawPreedit_.clear();
                        context_->resetBuf();
                        updateEncodedPreedit();
                    }
                    return false;
                }

                const bool keyIsWordBreak = lotus::utils::isWordBreakSymbol(keyRune);
                const bool isEngineAction = isActionKey(keyVal);
                const bool isDigit        = keyRune >= U'0' && keyRune <= U'9';

                // With macros enabled, digits are kept in the composition so numeric macro keys
                // (e.g. "123") can be typed before Tab or a word break, like the native processor.
                if (isDigit && !isEngineAction && options_.macroEnabled) {
                    context_->putCharRaw(static_cast<unsigned int>(keyVal));
                    rawPreedit_.push_back(keyRune);
                    updateEncodedPreedit();
                    return true;
                }

                // Macros are expanded before the word-break key is handed to Unikey, like the
                // native processor does.
                if (keyIsWordBreak && !isEngineAction && options_.macroEnabled && macroTable_ != nullptr && !rawPreedit_.empty()) {
                    if (const auto macro = macroTable_->get(rawPreedit_)) {
                        commit_ = expandMacroText(rawPreedit_, *macro, options_);
                        commit_.push_back(keyRune);
                        rawPreedit_.clear();
                        context_->resetBuf();
                        updateEncodedPreedit();
                        return true;
                    }
                }

                // A word present in the custom dictionary must not be restored by Unikey's
                // spell checker at the word break.
                if (keyIsWordBreak && !isEngineAction && !rawPreedit_.empty() && options_.spellCheckWithDicts && dictionary_ != nullptr &&
                    dictionary_->hasWord(lotus::case_map::toLower(rawPreedit_))) {
                    commit_ = rawPreedit_;
                    commit_.push_back(keyRune);
                    rawPreedit_.clear();
                    context_->resetBuf();
                    updateEncodedPreedit();
                    return true;
                }

                const auto w2uMode      = options_.w2u.value_or(lotus::W2uMode::NonStart);
                const auto bracketMode  = options_.bracketTransform.value_or(lotus::BracketTransformMode::Disabled);
                const bool atWordStart  = context_->isAtWordBeginning();
                const bool isWKey       = keyRune == U'w' || keyRune == U'W';
                const bool isBracketKey = keyRune == U'[' || keyRune == U']' || keyRune == U'{' || keyRune == U'}';

                if (isWKey && w2uMode == lotus::W2uMode::NonStart && atWordStart) {
                    context_->putCharRaw(static_cast<unsigned int>(keyVal));
                    rawPreedit_.push_back(keyRune);
                    updateEncodedPreedit();
                    return true;
                }

                if (isBracketKey && bracketMode == lotus::BracketTransformMode::NonStart && atWordStart) {
                    commit_ = rawPreedit_;
                    commit_.push_back(keyRune);
                    rawPreedit_.clear();
                    context_->resetBuf();
                    updateEncodedPreedit();
                    return true;
                }

                context_->setCapsState(states.has(lotus::KeyState::Shift) ? 1 : 0, states.has(lotus::KeyState::Lock) ? 1 : 0);
                context_->filter(static_cast<unsigned int>(keyVal));
                syncFromEngine(keyVal);

                if (keyIsWordBreak && !rawPreedit_.empty() && rawPreedit_.back() == keyRune) {
                    commit_ = rawPreedit_;
                    rawPreedit_.clear();
                    context_->resetBuf();
                    updateEncodedPreedit();
                }
                return true;
            }

            [[nodiscard]] const std::u32string& preedit() const override {
                return encodedPreedit_;
            }

            std::u32string takeCommit() override {
                std::u32string out = encodeText(commit_);
                commit_.clear();
                return out;
            }

            void commitPreedit() override {
                if (!rawPreedit_.empty()) {
                    commit_ = rawPreedit_;
                    rawPreedit_.clear();
                }
                if (context_) {
                    context_->resetBuf();
                }
                updateEncodedPreedit();
            }

            void reset() override {
                rawPreedit_.clear();
                commit_.clear();
                if (context_) {
                    context_->resetBuf();
                }
                updateEncodedPreedit();
            }

            void rebuildFromText(std::u32string_view text) override {
                if (!context_) {
                    return;
                }
                rawPreedit_.clear();
                commit_.clear();
                context_->resetBuf();
                for (const char32_t codePoint : text) {
                    const VnLexiName lexi = charToVnLexi(static_cast<uint32_t>(codePoint));
                    if (lexi != vnl_nonVnChar) {
                        context_->rebuildChar(lexi);
                        syncFromEngine(std::nullopt);
                    } else {
                        context_->putChar(static_cast<unsigned int>(codePoint));
                        rawPreedit_.push_back(codePoint);
                        updateEncodedPreedit();
                    }
                }
                updateEncodedPreedit();
            }

            void setMacroEnabled(bool enabled) override {
                options_.macroEnabled = enabled;
            }

          private:
            [[nodiscard]] bool isActionKey(uint32_t keyVal) const {
                if (keyVal >= 256U || !method_) {
                    return false;
                }
                int keyMap[256];
                method_->sharedMem()->input.getKeyMap(keyMap);
                return keyMap[keyVal] != static_cast<int>(vneNormal);
            }

            void applyInputMap() {
                if (!method_) {
                    return;
                }
                int keyMap[256];
                initKeyMap(keyMap);

                const bool includeW        = options_.w2u.value_or(lotus::W2uMode::NonStart) != lotus::W2uMode::Disabled;
                const bool includeBrackets = options_.bracketTransform.value_or(lotus::BracketTransformMode::Disabled) != lotus::BracketTransformMode::Disabled;
                const auto inputMethod     = engine_.config().inputMethod.value();

                auto       applyEntries = [&keyMap, includeW](const auto& entries) {
                    for (const auto& entry : entries) {
                        const auto keyText = entry.first;
                        if (keyText.empty()) {
                            continue;
                        }
                        const char32_t keyRune = lotus::utf8::decode(keyText).front();
                        applyActionToMap(keyMap, keyRune, entry.second, includeW);
                    }
                };

                if (inputMethod == lotus::InputMethodId::Custom) {
                    std::unordered_map<std::string, std::string> definition;
                    for (const auto& keymap : *engine_.customKeymap().customKeymap) {
                        definition.emplace(*keymap.key, *keymap.value);
                    }
                    if (definition.empty()) {
                        applyEntries(lotus::data::kInputMethodDefinitions.at(static_cast<std::size_t>(lotus::InputMethodId::Telex)));
                    } else {
                        applyEntries(definition);
                    }
                } else {
                    applyEntries(lotus::data::kInputMethodDefinitions.at(static_cast<std::size_t>(inputMethod)));
                }

                if (includeBrackets) {
                    keyMap[static_cast<unsigned char>('[')] = static_cast<int>(lexi(vnl_oh));
                    keyMap[static_cast<unsigned char>(']')] = static_cast<int>(lexi(vnl_uh));
                    keyMap[static_cast<unsigned char>('{')] = static_cast<int>(lexi(vnl_Oh));
                    keyMap[static_cast<unsigned char>('}')] = static_cast<int>(lexi(vnl_Uh));
                }

                int current[256];
                method_->sharedMem()->input.getKeyMap(current);
                if (std::memcmp(keyMap, current, sizeof(keyMap)) != 0) {
                    method_->sharedMem()->input.setIM(keyMap);
                    if (context_) {
                        context_->resetBuf();
                    }
                    rawPreedit_.clear();
                    updateEncodedPreedit();
                }
            }

            void applyUnikeyOptions() {
                if (!method_) {
                    return;
                }
                // Unikey's native macro store is left empty: expansion is driven by the shared
                // Lotus macro table so $TIME/$DATE and capitalization keep working. The engine
                // already outputs UTF-8; conversion to the configured Lotus charset happens in
                // encodeText().
                UnikeyOptions opt{};
                opt.freeMarking         = options_.freeMarking ? 1 : 0;
                opt.modernStyle         = options_.modernStyle ? 1 : 0;
                opt.macroEnabled        = 0;
                opt.useUnicodeClipboard = 0;
                opt.alwaysMacro         = 0;
                opt.strictSpellCheck    = 0;
                opt.useIME              = 0;
                opt.spellCheckEnabled   = options_.spellCheckWithDicts ? 1 : 0;
                opt.autoNonVnRestore    = options_.autoNonVnRestore ? 1 : 0;
                method_->setOptions(&opt);
            }

            void updateEncodedPreedit() {
                encodedPreedit_ = encodeText(rawPreedit_);
            }

            [[nodiscard]] std::u32string encodeText(std::u32string_view text) const {
                if (options_.outputCharset == lotus::Charset::Unicode) {
                    return lotus::utf8::sanitize(text);
                }
                return lotus::utf8::decode(lotus::encode(options_.outputCharset, text));
            }

            void syncFromEngine(std::optional<uint32_t> keyCode) {
                const int backs = context_->backspaces();
                if (backs > 0) {
                    const auto count = static_cast<std::size_t>(backs);
                    if (count >= rawPreedit_.size()) {
                        rawPreedit_.clear();
                    } else {
                        rawPreedit_.erase(rawPreedit_.size() - count);
                    }
                }

                const int bufChars = context_->bufChars();
                if (bufChars > 0) {
                    const std::string bytes(reinterpret_cast<const char*>(context_->buf()), static_cast<std::size_t>(bufChars));
                    rawPreedit_.append(lotus::utf8::decode(bytes));
                } else if (keyCode.has_value()) {
                    const uint32_t codePoint = *keyCode;
                    if (codePoint > 0U && codePoint <= 0x10FFFFU && !(codePoint >= 0xD800U && codePoint <= 0xDFFFU)) {
                        rawPreedit_.push_back(static_cast<char32_t>(codePoint));
                    } else {
                        rawPreedit_.push_back(lotus::utf8::kReplacement);
                    }
                }
                updateEncodedPreedit();
            }

            const LotusEngine&                       engine_;
            std::unique_ptr<UnikeyInputMethod>       method_;
            std::unique_ptr<UnikeyInputContext>      context_;
            lotus::Options                           options_;
            std::shared_ptr<const lotus::MacroTable> macroTable_;
            std::shared_ptr<const lotus::Dictionary> dictionary_;
            std::u32string                           rawPreedit_;
            std::u32string                           encodedPreedit_;
            std::u32string                           commit_;
        };
    } // namespace

    std::unique_ptr<LotusInputBackend> makeLotusInputBackend(const LotusEngine& engine, lotus::InputMethod inputMethod, bool spellCheckWithDictsDefault) {
        if (engine.config().inputEngine.value() == InputEngine::Unikey) {
            return std::make_unique<LotusUnikeyBackend>(engine);
        }
        return std::make_unique<LotusKeyProcessorBackend>(std::move(inputMethod), spellCheckWithDictsDefault);
    }

} // namespace fcitx
