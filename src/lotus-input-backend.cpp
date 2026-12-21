/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Per-context input backends: the incremental DFA engine and the vendored Unikey core.
 */
#include "lotus-input-backend.hpp"

#include "case_map.h"
#include "dfa_engine.h"
#include "dictionary.h"
#include "input_method.h"
#include "inputproc.h"
#include "key_processor.h"
#include "keycons.h"
#include "lotus-config.h"
#include "lotus-engine.h"
#include "data/input_method_data.h"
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
#include <array>
#include <cctype>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace fcitx {
    namespace {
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

        char32_t sanitizeCodePoint(char32_t codePoint) noexcept {
            if (codePoint > 0x10FFFFU || (codePoint >= 0xD800U && codePoint <= 0xDFFFU)) {
                return lotus::utf8::kReplacement;
            }
            return codePoint;
        }

        void appendDecodedUtf8(std::u32string& out, std::string_view bytes) {
            std::size_t i = 0;
            while (i < bytes.size()) {
                const auto first = static_cast<unsigned char>(bytes[i]);
                if (first < 0x80U) {
                    out.push_back(static_cast<char32_t>(first));
                    ++i;
                    continue;
                }
                std::size_t need = 0;
                char32_t value = 0;
                if ((first & 0xE0U) == 0xC0U) {
                    need  = 2;
                    value = first & 0x1FU;
                } else if ((first & 0xF0U) == 0xE0U) {
                    need  = 3;
                    value = first & 0x0FU;
                } else if ((first & 0xF8U) == 0xF0U) {
                    need  = 4;
                    value = first & 0x07U;
                } else {
                    out.push_back(lotus::utf8::kReplacement);
                    ++i;
                    continue;
                }
                if (i + need > bytes.size()) {
                    out.push_back(lotus::utf8::kReplacement);
                    break;
                }
                bool valid = true;
                for (std::size_t k = 1; k < need; ++k) {
                    const auto next = static_cast<unsigned char>(bytes[i + k]);
                    if ((next & 0xC0U) != 0x80U) {
                        valid = false;
                        break;
                    }
                    value = (value << 6U) | (next & 0x3FU);
                }
                if (!valid) {
                    out.push_back(lotus::utf8::kReplacement);
                    ++i;
                    continue;
                }
                out.push_back(value);
                i += need;
            }
        }

        void encodeCodepoints(std::u32string& destination, const char32_t* text, std::size_t count, lotus::Charset charset) {
            destination.clear();
            if (text == nullptr || count == 0U) {
                return;
            }
            if (charset == lotus::Charset::Unicode) {
                for (std::size_t i = 0; i < count; ++i) {
                    destination.push_back(sanitizeCodePoint(text[i]));
                }
                return;
            }
            const auto& table = lotus::data::kCharsetTables.at(static_cast<std::size_t>(charset));
            for (std::size_t i = 0; i < count; ++i) {
                const auto found = table.find(text[i]);
                if (found == table.end()) {
                    destination.push_back(sanitizeCodePoint(text[i]));
                } else {
                    appendDecodedUtf8(destination, found->second);
                }
            }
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

        /**
         * @brief Per-context backend for the incremental DFA engine.
         *
         * The core engine owns a fixed raw buffer, cached state history and static tables. This
         * adapter only bridges UTF-32 output to the configured charset, handles word boundaries,
         * macros and dictionary fallback, and keeps all working buffers pre-reserved outside the
         * key path.
         */
        class LotusDfaBackend final : public LotusInputBackend {
          public:
            explicit LotusDfaBackend(const LotusEngine& engine) : owner_(engine) {
                preedit_.reserve(kReserveCodepoints);
                commit_.reserve(kReserveCodepoints);
            }

            void setOptions(const lotus::Options& options) override {
                options_ = options;
                lotus::dfa::Options dfaOptions{};
                dfaOptions.method           = owner_.config().inputMethod.value();
                dfaOptions.modernStyle      = options_.modernStyle;
                dfaOptions.freeMarking      = options_.freeMarking;
                dfaOptions.ddFreeStyle      = options_.ddFreeStyle;
                dfaOptions.autoNonVnRestore = options_.autoNonVnRestore;
                dfaOptions.w2u              = options_.w2u.value_or(lotus::W2uMode::NonStart);
                dfaOptions.bracket          = options_.bracketTransform.value_or(lotus::BracketTransformMode::Disabled);
                for (const auto& keymap : *owner_.customKeymap().customKeymap) {
                    const auto keyText = *keymap.key;
                    if (keyText.empty()) {
                        continue;
                    }
                    const std::u32string decoded = lotus::utf8::decode(keyText);
                    if (decoded.empty() || decoded.front() >= 128U) {
                        continue;
                    }
                    lotus::dfa::KeyAction action;
                    if (lotus::dfa::parseKeyActionName(*keymap.value, action)) {
                        dfaOptions.custom[static_cast<std::size_t>(decoded.front())] = action;
                    }
                }
                dfa_.setOptions(dfaOptions);
                if (!dfa_.isEmpty()) {
                    refreshPreedit();
                }
            }

            void setMacroTable(std::shared_ptr<const lotus::MacroTable> table) override {
                macroTable_ = std::move(table);
            }

            void setDictionary(std::shared_ptr<const lotus::Dictionary> dictionary) override {
                dictionary_ = std::move(dictionary);
            }

            bool processKey(uint32_t keyVal, lotus::KeyStates states) override {
                if (states.intersects(lotus::kInvalidStates)) {
                    if (!dfa_.isEmpty()) {
                        commitCurrentDisplay();
                    }
                    return false;
                }

                if (keyVal == static_cast<uint32_t>(lotus::kFcitxBackSpace)) {
                    if (dfa_.isEmpty()) {
                        return false;
                    }
                    (void)dfa_.backspace();
                    refreshPreedit();
                    return true;
                }

                if (keyVal == static_cast<uint32_t>(lotus::kFcitxTab)) {
                    if (options_.macroEnabled && macroTable_ != nullptr && !macroTable_->empty() && !dfa_.isEmpty()) {
                        if (const auto macro = macroTable_->get(dfa_.rawView())) {
                            const std::u32string expanded = expandMacroText(dfa_.rawView(), *macro, options_);
                            encodeTo(commit_, expanded.data(), expanded.size());
                            dfa_.reset();
                            preedit_.clear();
                            return true;
                        }
                    }
                    commitCurrentDisplay();
                    return false;
                }

                char32_t keyRune = static_cast<char32_t>(keyVal);
                if (states.has(lotus::KeyState::Lock)) {
                    keyRune = lotus::dfa::toUpperAscii(keyRune);
                }
                const bool validState = !states.intersects(lotus::kInvalidStates);
                const bool printable  = validState && keyRune >= 0x20U && keyRune != 0x7FU && !(keyRune >= 0x80U && keyRune < 0xA0U) && keyRune < 0xFF00U;
                if (!printable) {
                    if (!dfa_.isEmpty()) {
                        commitCurrentDisplay();
                    }
                    return false;
                }

                const bool wordBreak = lotus::utils::isWordBreakSymbol(keyRune);
                if (wordBreak) {
                    if (dfa_.isActionKey(keyRune)) {
                        const lotus::dfa::KeyResult result = dfa_.processKey(keyRune);
                        if (result == lotus::dfa::KeyResult::Handled) {
                            refreshPreedit();
                            return true;
                        }
                        // AppendedLiteral: the action did not apply, so the key is the word-break
                        // character itself and is already part of the output/raw buffer.
                        commitCurrentDisplay();
                        return true;
                    }
                    handleWordBreak(keyRune);
                    return true;
                }

                const lotus::dfa::KeyResult result = dfa_.processKey(keyRune);
                if (result == lotus::dfa::KeyResult::Full) {
                    commitCurrentDisplay();
                    return false;
                }
                refreshPreedit();
                return true;
            }

            [[nodiscard]] const std::u32string& preedit() const override {
                return preedit_;
            }

            std::u32string takeCommit() override {
                if (commit_.empty()) {
                    return {};
                }
                std::u32string out = commit_;
                commit_.clear();
                return out;
            }

            void commitPreedit() override {
                if (!dfa_.isEmpty()) {
                    commit_ = preedit_;
                } else {
                    commit_.clear();
                }
                preedit_.clear();
                dfa_.reset();
            }

            void reset() override {
                dfa_.reset();
                preedit_.clear();
                commit_.clear();
            }

            void rebuildFromText(std::u32string_view text) override {
                dfa_.rebuildFromText(text);
                commit_.clear();
                refreshPreedit();
            }

            void setMacroEnabled(bool enabled) override {
                options_.macroEnabled = enabled;
            }

          private:
            static constexpr std::size_t kReserveCodepoints = 512U;

            [[nodiscard]] bool shouldShowRaw() const noexcept {
                if (!options_.autoNonVnRestore || dfa_.isEmpty() || !dfa_.hasAnyVietnameseRune()) {
                    return false;
                }
                // dd is allowed even in a non-Vietnamese sequence because it is a common
                // abbreviation, but only while no vowel has been typed yet.
                if (options_.ddFreeStyle && !dfa_.hasAnyVowel()) {
                    std::array<char32_t, lotus::dfa::kMaxOutput> output{};
                    const std::size_t count = dfa_.renderOutput(output.data(), output.size());
                    if (count > 0U && (output[count - 1U] == U'd' || output[count - 1U] == U'đ' || dfa_.containsDd())) {
                        return false;
                    }
                }
                if (options_.spellCheckWithDicts && dictionary_ != nullptr) {
                    std::array<char32_t, lotus::dfa::kMaxOutput> lowered{};
                    const std::size_t count = dfa_.renderOutput(lowered.data(), lowered.size());
                    for (std::size_t i = 0; i < count; ++i) {
                        lowered[i] = lotus::case_map::toLower(lowered[i]);
                    }
                    if (dictionary_->hasWordOrPrefix(std::u32string_view(lowered.data(), count))) {
                        return false;
                    }
                }
                return !dfa_.isValidPrefix();
            }

            [[nodiscard]] bool shouldRestoreAtWordBreak() noexcept {
                if (!options_.autoNonVnRestore || !dfa_.hasAnyVietnameseRune()) {
                    return false;
                }
                if (options_.ddFreeStyle && dfa_.containsDd()) {
                    return false;
                }
                if (options_.spellCheckWithDicts) {
                    if (dictionary_ == nullptr) {
                        return true;
                    }
                    std::array<char32_t, lotus::dfa::kMaxOutput> lowered{};
                    const std::size_t count = dfa_.renderOutput(lowered.data(), lowered.size());
                    for (std::size_t i = 0; i < count; ++i) {
                        lowered[i] = lotus::case_map::toLower(lowered[i]);
                    }
                    return !dictionary_->hasWord(std::u32string_view(lowered.data(), count));
                }
                return !dfa_.isValidComplete();
            }

            void handleWordBreak(char32_t keyRune) {
                if (options_.macroEnabled && macroTable_ != nullptr && !macroTable_->empty() && !dfa_.isEmpty()) {
                    if (const auto macro = macroTable_->get(dfa_.rawView())) {
                        const std::u32string expanded = expandMacroText(dfa_.rawView(), *macro, options_);
                        std::array<char32_t, kReserveCodepoints> buffer{};
                        const std::size_t count = std::min(expanded.size(), buffer.size() - 1U);
                        std::copy_n(expanded.begin(), static_cast<std::ptrdiff_t>(count), buffer.begin());
                        buffer[count] = keyRune;
                        encodeTo(commit_, buffer.data(), count + 1U);
                        dfa_.reset();
                        preedit_.clear();
                        return;
                    }
                }
                const bool restoreRaw = shouldRestoreAtWordBreak();
                std::array<char32_t, lotus::dfa::kMaxOutput + 1U> buffer{};
                const std::size_t count = restoreRaw ? dfa_.renderRaw(buffer.data(), lotus::dfa::kMaxOutput) : dfa_.renderOutput(buffer.data(), lotus::dfa::kMaxOutput);
                buffer[count] = keyRune;
                encodeTo(commit_, buffer.data(), count + 1U);
                dfa_.reset();
                preedit_.clear();
            }

            void refreshPreedit() {
                if (dfa_.isEmpty()) {
                    preedit_.clear();
                    return;
                }
                std::array<char32_t, lotus::dfa::kMaxOutput> buffer{};
                const std::size_t count = shouldShowRaw() ? dfa_.renderRaw(buffer.data(), buffer.size()) : dfa_.renderOutput(buffer.data(), buffer.size());
                encodeTo(preedit_, buffer.data(), count);
            }

            void commitCurrentDisplay() {
                if (dfa_.isEmpty()) {
                    commit_.clear();
                    preedit_.clear();
                    return;
                }
                std::array<char32_t, lotus::dfa::kMaxOutput> buffer{};
                const std::size_t count = shouldShowRaw() ? dfa_.renderRaw(buffer.data(), buffer.size()) : dfa_.renderOutput(buffer.data(), buffer.size());
                encodeTo(commit_, buffer.data(), count);
                preedit_.clear();
                dfa_.reset();
            }

            void encodeTo(std::u32string& destination, const char32_t* text, std::size_t count) const {
                encodeCodepoints(destination, text, count, options_.outputCharset);
            }

            const LotusEngine&                       owner_;
            lotus::dfa::Engine                       dfa_;
            lotus::Options                           options_;
            std::shared_ptr<const lotus::MacroTable> macroTable_;
            std::shared_ptr<const lotus::Dictionary> dictionary_;
            std::u32string                           preedit_;
            std::u32string                           commit_;
        };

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

        void applyActionToMap(int keyMap[256], char32_t keyRune, const std::string& action) {
            if (keyRune > 0xFFU) {
                return;
            }
            const int unikeyAction = customActionFor(action);
            if (unikeyAction == static_cast<int>(vneNormal)) {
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
         * Unikey is a byte/UTF-8 engine keyed by US-ASCII keys. This wrapper keeps the same
         * UTF-32 preedit/commit contract as lotus::KeyProcessor, makes macro expansion follow the
         * Lotus macro table (including $TIME/$DATE and capitalization), and applies the configured
         * output charset at the boundary.
         */
        class LotusUnikeyBackend final : public LotusInputBackend {
          public:
            explicit LotusUnikeyBackend(const LotusEngine& engine) : engine_(engine) {
                method_  = std::make_unique<UnikeyInputMethod>();
                context_ = std::make_unique<UnikeyInputContext>(method_.get());
                rawPreedit_.reserve(kReserveCodepoints);
                encodedPreedit_.reserve(kReserveCodepoints);
                lowerBuffer_.reserve(kReserveCodepoints);
                commit_.reserve(kReserveCodepoints);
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

                const char32_t keyRune = static_cast<char32_t>(keyVal);
                const bool     isValid = !states.intersects(lotus::kInvalidStates);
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
                if (keyIsWordBreak && !isEngineAction && !rawPreedit_.empty() && options_.autoNonVnRestore && options_.spellCheckWithDicts &&
                    dictionary_ != nullptr && !dictionary_->words().empty()) {
                    lowerBuffer_.resize(rawPreedit_.size());
                    for (std::size_t i = 0; i < rawPreedit_.size(); ++i) {
                        lowerBuffer_[i] = lotus::case_map::toLower(rawPreedit_[i]);
                    }
                    if (dictionary_->hasWord(lowerBuffer_)) {
                        commit_ = rawPreedit_;
                        commit_.push_back(keyRune);
                        rawPreedit_.clear();
                        context_->resetBuf();
                        updateEncodedPreedit();
                        return true;
                    }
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
                return options_.outputCharset == lotus::Charset::Unicode ? rawPreedit_ : encodedPreedit_;
            }

            std::u32string takeCommit() override {
                if (commit_.empty()) {
                    return {};
                }
                std::u32string out;
                encodeTextInto(commit_, out);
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
            static constexpr std::size_t kReserveCodepoints = 512U;

            [[nodiscard]] bool isActionKey(uint32_t keyVal) const {
                if (keyVal >= 256U || !method_) {
                    return false;
                }
                return method_->sharedMem()->input.getKeyMapEntry(keyVal) != static_cast<int>(vneNormal);
            }

            void applyInputMap() {
                if (!method_) {
                    return;
                }
                int keyMap[256];
                initKeyMap(keyMap);

                const bool includeBrackets = options_.bracketTransform.value_or(lotus::BracketTransformMode::Disabled) != lotus::BracketTransformMode::Disabled;
                const auto inputMethod     = engine_.config().inputMethod.value();

                auto       applyEntries = [&keyMap](const auto& entries) {
                    for (const auto& entry : entries) {
                        const auto keyText = entry.first;
                        if (keyText.empty()) {
                            continue;
                        }
                        const char32_t keyRune = lotus::utf8::decode(keyText).front();
                        applyActionToMap(keyMap, keyRune, entry.second);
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
                // encodeTextInto().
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
                const auto w2uMode      = options_.w2u.value_or(lotus::W2uMode::NonStart);
                opt.w2uDisabled         = w2uMode == lotus::W2uMode::Disabled ? 1 : 0;
                opt.w2uNonStart         = w2uMode == lotus::W2uMode::NonStart ? 1 : 0;
                method_->setOptions(&opt);
            }

            void updateEncodedPreedit() {
                if (options_.outputCharset == lotus::Charset::Unicode) {
                    return;
                }
                if (rawPreedit_.empty()) {
                    encodedPreedit_.clear();
                    return;
                }
                encodeTextInto(rawPreedit_, encodedPreedit_);
            }

            void encodeTextInto(std::u32string_view text, std::u32string& out) const {
                encodeCodepoints(out, text.data(), text.size(), options_.outputCharset);
            }

            [[nodiscard]] static bool isValidCodePoint(char32_t codePoint) noexcept {
                return codePoint <= 0x10FFFFU && !(codePoint >= 0xD800U && codePoint <= 0xDFFFU);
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
                    const std::string_view bytes(reinterpret_cast<const char*>(context_->buf()), static_cast<std::size_t>(bufChars));
                    std::size_t            offset = 0;
                    while (offset < bytes.size()) {
                        rawPreedit_.push_back(lotus::utf8::decodeOne(bytes, offset));
                    }
                } else if (keyCode.has_value()) {
                    const uint32_t codePoint = *keyCode;
                    rawPreedit_.push_back(isValidCodePoint(codePoint) ? static_cast<char32_t>(codePoint) : lotus::utf8::kReplacement);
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
            std::u32string                           lowerBuffer_;
            std::u32string                           commit_;
        };
    } // namespace

    std::unique_ptr<LotusInputBackend> makeLotusInputBackend(const LotusEngine& engine) {
        if (!engine.config().useDFA.value()) {
            return std::make_unique<LotusUnikeyBackend>(engine);
        }
        // Both InputEngine::Lotus and InputEngine::Unikey labels use the incremental DFA core
        // while UseDFA is enabled.
        return std::make_unique<LotusDfaBackend>(engine);
    }

} // namespace fcitx
