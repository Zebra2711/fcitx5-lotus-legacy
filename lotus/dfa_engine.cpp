/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file dfa_engine.cpp
 * @brief Implementation of the incremental raw-buffer engine.
 */
#include "dfa_engine.h"

#include <algorithm>

namespace lotus::dfa {
    namespace {
        [[nodiscard]] bool isUpperKey(char32_t key) noexcept {
            return key >= U'A' && key <= U'Z';
        }

        [[nodiscard]] Letter literalLetter(char32_t key) noexcept {
            Letter letter{};
            if (!decodeLetter(key, letter)) {
                letter.base  = key;
                letter.upper = false;
            }
            return letter;
        }
    } // namespace

    Engine::Engine() noexcept {
        reset();
    }

    void Engine::setOptions(const Options& options) noexcept {
        options_ = options;
        if (!isEmpty()) {
            updateSyllable(history_[depth_]);
        }
    }

    const Options& Engine::options() const noexcept {
        return options_;
    }

    void Engine::reset() noexcept {
        depth_ = 0U;
        history_.fill(State{});
    }

    bool Engine::isEmpty() const noexcept {
        return depth_ == 0U;
    }

    bool Engine::rawFull() const noexcept {
        return depth_ >= kMaxRawKeys;
    }

    std::size_t Engine::rawLength() const noexcept {
        return depth_;
    }

    std::u32string_view Engine::rawView() const noexcept {
        return {raw_.data(), depth_};
    }

    const Syllable& Engine::syllable() const noexcept {
        return history_[depth_].syllable;
    }

    bool Engine::bracketAllowed(char32_t key) const noexcept {
        if (key != U'[' && key != U']' && key != U'{' && key != U'}') {
            return false;
        }
        if (options_.bracket == BracketTransformMode::Disabled) {
            return false;
        }
        if (options_.bracket == BracketTransformMode::Everywhere) {
            return true;
        }
        return depth_ > 0U;
    }

    bool Engine::isActionKey(char32_t key) const noexcept {
        if (bracketAllowed(key)) {
            return true;
        }
        const KeyAction action = lookupAction(options_.method, toLowerAscii(key), options_.custom);
        return action.kind != ActionKind::None;
    }

    void Engine::updateSyllable(State& state) noexcept {
        // Orthographic rule: uơ becomes ươ when followed by a coda or another vowel (uơ is only
        // valid as an open rhyme, e.g. thuở; uơng/uơi are spelled ương/ươi).
        for (std::size_t i = 0; i + 2U < state.letterLen; ++i) {
            if (state.letters[i].base == U'u' && state.letters[i].mark == Mark::None && state.letters[i + 1U].base == U'o' &&
                state.letters[i + 1U].mark == Mark::Horn) {
                state.letters[i].mark = Mark::Horn;
                break;
            }
        }
        const ParseResult parsed = parseSyllable(state.letters.data(), state.letterLen, false);
        state.syllable           = parsed.syllable;
        if (findTone(state.letters.data(), state.letterLen) != Tone::None) {
            normalizeTone(state.letters.data(), state.letterLen, options_.modernStyle, options_.freeMarking, state.syllable.vowelPattern);
        }
    }

    void Engine::appendLetter(State& state, const Letter& letter) noexcept {
        if (state.letterLen >= kMaxLetters) {
            return;
        }
        state.letters[state.letterLen] = letter;
        ++state.letterLen;
        updateSyllable(state);
    }

    void Engine::appendLiteral(State& state, char32_t key) noexcept {
        appendLetter(state, literalLetter(key));
    }

    bool Engine::applyTone(State& state, char32_t key, const KeyAction& action) noexcept {
        const int target = toneTarget(state.letters.data(), state.letterLen, options_.modernStyle, options_.freeMarking, state.syllable.vowelPattern);
        if (target < 0 || !isValidToneForCoda(state.letters.data(), state.letterLen, action.tone)) {
            return false;
        }
        const auto index = static_cast<std::size_t>(target);
        if (index < state.letterLen && state.letters[index].tone == action.tone) {
            clearTones(state.letters.data(), state.letterLen);
            appendLiteral(state, key);
            updateSyllable(state);
            return true;
        }
        setTone(state.letters.data(), state.letterLen, target, action.tone, options_.modernStyle, options_.freeMarking, state.syllable.vowelPattern);
        updateSyllable(state);
        return true;
    }

    bool Engine::applyMark(State& state, char32_t key, const KeyAction& action) noexcept {
        std::size_t vStart = 0U;
        std::size_t vEnd   = 0U;
        if (action.kind == ActionKind::MarkDd) {
            for (std::size_t i = state.letterLen; i > 0U; --i) {
                Letter& letter = state.letters[i - 1U];
                if (letter.base != U'd') {
                    continue;
                }
                if (letter.mark == Mark::Dash) {
                    letter.mark = Mark::None;
                    appendLiteral(state, key);
                } else if (supportsMark(U'd', Mark::Dash)) {
                    letter.mark = Mark::Dash;
                    updateSyllable(state);
                    return true;
                } else {
                    return false;
                }
                updateSyllable(state);
                return true;
            }
            return false;
        }
        if (!findVowelSpan(state.letters.data(), state.letterLen, vStart, vEnd)) {
            return false;
        }
        Mark desired = Mark::None;
        switch (action.kind) {
            case ActionKind::MarkHat: desired = Mark::Hat; break;
            case ActionKind::MarkBreve: desired = Mark::Breve; break;
            case ActionKind::MarkHorn: desired = Mark::Horn; break;
            default: return false;
        }
        for (std::size_t i = vEnd + 1U; i > vStart; --i) {
            Letter&    letter     = state.letters[i - 1U];
            const bool smartHat   = desired == Mark::Hat && action.target == 0 && (letter.base == U'a' || letter.base == U'e' || letter.base == U'o');
            const bool smartHorn  = desired == Mark::Horn && action.target == 0 && (letter.base == U'o' || letter.base == U'u');
            const bool smartBreve = desired == Mark::Breve && action.target == 0 && letter.base == U'a';
            const bool specific   = action.target != 0 && letter.base == action.target;
            if (!(smartHat || smartHorn || smartBreve || specific)) {
                continue;
            }
            if (letter.mark == desired) {
                if (desired == Mark::Horn && letter.base == U'o' && i - 1U > vStart) {
                    Letter& previous = state.letters[i - 2U];
                    if (previous.base == U'u' && previous.mark == Mark::None) {
                        previous.mark = Mark::Horn;
                        updateSyllable(state);
                        return true;
                    }
                }
                letter.mark = Mark::None;
                appendLiteral(state, key);
                updateSyllable(state);
                return true;
            }
            if (supportsMark(letter.base, desired) && (letter.mark == Mark::None || letter.base == U'a' || letter.base == U'o' || letter.base == U'u')) {
                letter.mark       = desired;
                letter.syntheticW = false;
                updateSyllable(state);
                return true;
            }
            return false;
        }
        return false;
    }

    bool Engine::applyTelexW(State& state, char32_t key, char32_t upperKey) noexcept {
        std::size_t vStart = 0U;
        std::size_t vEnd   = 0U;
        if (findVowelSpan(state.letters.data(), state.letterLen, vStart, vEnd)) {
            for (std::size_t i = vEnd + 1U; i > vStart; --i) {
                Letter& letter = state.letters[i - 1U];
                if (letter.base != U'a' && letter.base != U'o' && letter.base != U'u') {
                    continue;
                }
                if (letter.base == U'o' && letter.mark == Mark::Horn) {
                    if (i - 1U > vStart) {
                        Letter& previous = state.letters[i - 2U];
                        if (previous.base == U'u' && previous.mark == Mark::None) {
                            previous.mark = Mark::Horn;
                            updateSyllable(state);
                            return true;
                        }
                    }
                    letter.mark = Mark::None;
                    appendLiteral(state, key);
                    updateSyllable(state);
                    return true;
                }
                if (letter.base == U'u' && letter.mark == Mark::Horn) {
                    if (letter.syntheticW) {
                        letter.base       = U'w';
                        letter.mark       = Mark::None;
                        letter.tone       = Tone::None;
                        letter.upper      = isUpperKey(upperKey);
                        letter.syntheticW = false;
                        updateSyllable(state);
                        return true;
                    }
                    letter.mark = Mark::None;
                    appendLiteral(state, key);
                    updateSyllable(state);
                    return true;
                }
                if (letter.base == U'a' && letter.mark == Mark::Breve) {
                    letter.mark = Mark::None;
                    appendLiteral(state, key);
                    updateSyllable(state);
                    return true;
                }
                const Mark desired = letter.base == U'a' ? Mark::Breve : Mark::Horn;
                if (supportsMark(letter.base, desired)) {
                    letter.mark       = desired;
                    letter.syntheticW = false;
                    updateSyllable(state);
                    return true;
                }
                return false;
            }
        }
        if (options_.w2u == W2uMode::Everywhere || (options_.w2u == W2uMode::NonStart && state.letterLen > 0U)) {
            Letter created{};
            created.base       = U'u';
            created.mark       = Mark::Horn;
            created.upper      = isUpperKey(upperKey);
            created.syntheticW = true;
            appendLetter(state, created);
            return true;
        }
        return false;
    }

    bool Engine::applyAction(State& state, char32_t key, const KeyAction& action) noexcept {
        switch (action.kind) {
            case ActionKind::Tone: return applyTone(state, key, action);
            case ActionKind::ToneClear: {
                if (findTone(state.letters.data(), state.letterLen) == Tone::None) {
                    return false;
                }
                clearTones(state.letters.data(), state.letterLen);
                updateSyllable(state);
                return true;
            }
            case ActionKind::MarkHat:
            case ActionKind::MarkBreve:
            case ActionKind::MarkHorn:
            case ActionKind::MarkDd: return applyMark(state, key, action);
            case ActionKind::TelexW: return applyTelexW(state, key, key);
            case ActionKind::AppendDirect: {
                appendLetter(state, literalLetter(action.direct));
                return true;
            }
            case ActionKind::None: return false;
        }
        return false;
    }

    bool Engine::applyKeyAt(State& state, char32_t key, bool literalOnly, bool& appendedLiteral) noexcept {
        appendedLiteral = false;
        if (bracketAllowed(key) && !literalOnly) {
            Letter letter{};
            if (key == U'[' || key == U'{') {
                letter.base  = U'o';
                letter.mark  = Mark::Horn;
                letter.upper = key == U'{';
            } else {
                letter.base  = U'u';
                letter.mark  = Mark::Horn;
                letter.upper = key == U'}';
            }
            appendLetter(state, letter);
            return true;
        }
        if (!literalOnly) {
            const KeyAction action = lookupAction(options_.method, toLowerAscii(key), options_.custom);
            if (action.kind != ActionKind::None && applyAction(state, key, action)) {
                return true;
            }
            if (action.kind != ActionKind::None) {
                appendLiteral(state, key);
                appendedLiteral = true;
                return false;
            }
        }
        appendLiteral(state, key);
        appendedLiteral = true;
        return false;
    }

    KeyResult Engine::processKey(char32_t key) noexcept {
        if (depth_ >= kMaxRawKeys) {
            return KeyResult::Full;
        }
        raw_[depth_]           = key;
        rawLiteral_[depth_]    = 0U;
        State      next        = history_[depth_];
        bool       appended    = false;
        const bool transformed = applyKeyAt(next, key, false, appended);
        ++depth_;
        history_[depth_] = next;
        if (transformed) {
            return KeyResult::Handled;
        }
        return appended ? KeyResult::AppendedLiteral : KeyResult::Handled;
    }

    bool Engine::backspace() noexcept {
        if (depth_ == 0U) {
            return false;
        }
        --depth_;
        return true;
    }

    bool Engine::replaceKeyAt(std::size_t index, char32_t key) noexcept {
        if (index >= depth_) {
            return false;
        }
        std::array<char32_t, kMaxRawKeys>     suffixKeys{};
        std::array<std::uint8_t, kMaxRawKeys> suffixLiteral{};
        const std::size_t                     suffixLen = depth_ - index - 1U;
        for (std::size_t i = 0; i < suffixLen; ++i) {
            suffixKeys[i]    = raw_[index + 1U + i];
            suffixLiteral[i] = rawLiteral_[index + 1U + i];
        }
        depth_ = index;
        if (processKey(key) == KeyResult::Full) {
            return false;
        }
        for (std::size_t i = 0; i < suffixLen; ++i) {
            if (depth_ >= kMaxRawKeys) {
                return false;
            }
            raw_[depth_]        = suffixKeys[i];
            rawLiteral_[depth_] = suffixLiteral[i];
            State next          = history_[depth_];
            bool  appended      = false;
            applyKeyAt(next, suffixKeys[i], suffixLiteral[i] != 0U, appended);
            ++depth_;
            history_[depth_] = next;
        }
        return true;
    }

    void Engine::rebuildFromText(std::u32string_view text) noexcept {
        reset();
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char32_t ch = text[i];
            if (depth_ >= kMaxRawKeys) {
                break;
            }
            raw_[depth_]        = ch;
            rawLiteral_[depth_] = 1U;
            State next          = history_[depth_];
            bool  appended      = false;
            applyKeyAt(next, ch, true, appended);
            // A rebuilt ư that could have been produced by a Telex w keeps the synthetic flag so
            // the next w toggles it back to the literal key (same as rewriteHornUAsW2u).
            if (next.letterLen > 0U) {
                Letter& last = next.letters[next.letterLen - 1U];
                if (last.base == U'u' && last.mark == Mark::Horn) {
                    Letter nextLetter{};
                    const bool hasNext = i + 1U < text.size() && decodeLetter(text[i + 1U], nextLetter);
                    const bool beforeO = hasNext && nextLetter.base == U'o';
                    const bool wordStart = i == 0U || (i > 0U && !decodeLetter(text[i - 1U], nextLetter));
                    const bool canRewrite = options_.w2u == W2uMode::Everywhere || (options_.w2u == W2uMode::NonStart && !wordStart);
                    if (!beforeO && canRewrite) {
                        last.syntheticW = true;
                    }
                }
            }
            ++depth_;
            history_[depth_] = next;
        }
    }

    std::size_t Engine::renderRaw(char32_t* out, std::size_t capacity) const noexcept {
        if (out == nullptr) {
            return 0U;
        }
        const std::size_t count = std::min(depth_, capacity);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = raw_[i];
        }
        return count;
    }

    std::size_t Engine::renderOutput(char32_t* out, std::size_t capacity) const noexcept {
        if (out == nullptr) {
            return 0U;
        }
        const State&      state = history_[depth_];
        const std::size_t count = std::min(state.letterLen, capacity);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = renderLetter(state.letters[i]);
        }
        return count;
    }

    bool Engine::isValidPrefix() const noexcept {
        const ParseResult parsed = parseSyllable(history_[depth_].letters.data(), history_[depth_].letterLen, false);
        return parsed.status != SyllableStatus::Invalid;
    }

    bool Engine::isValidComplete() const noexcept {
        const State&      state  = history_[depth_];
        const ParseResult parsed = parseSyllable(state.letters.data(), state.letterLen, true);
        if (parsed.status != SyllableStatus::Complete) {
            return false;
        }
        const Tone tone = findTone(state.letters.data(), state.letterLen);
        return isValidToneForCoda(state.letters.data(), state.letterLen, tone);
    }

    bool Engine::hasAnyVietnameseRune() const noexcept {
        const State& state = history_[depth_];
        return lotus::dfa::hasAnyVietnameseRune(state.letters.data(), state.letterLen);
    }

    bool Engine::containsDd() const noexcept {
        const State& state = history_[depth_];
        return lotus::dfa::containsDd(state.letters.data(), state.letterLen);
    }

    bool Engine::hasAnyVowel() const noexcept {
        const State& state = history_[depth_];
        return lotus::dfa::hasAnyVowel(state.letters.data(), state.letterLen);
    }

} // namespace lotus::dfa
