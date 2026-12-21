/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file dfa_engine.h
 * @brief Incremental raw-buffer engine: input transform -> syllable parser -> phonotactics ->
 *        orthography.
 *
 * Every key appends one raw key and computes one next state from the cached previous state. The
 * state history (S0..Sn) lets Backspace restore S(n-1) in O(1); editing an earlier key replays only
 * the affected suffix. All storage is fixed-size and the key path does not allocate.
 */
#ifndef _LOTUS_DFA_ENGINE_H_
#define _LOTUS_DFA_ENGINE_H_

#include "input_methods.h"
#include "orthography.h"
#include "phonotactic.h"
#include "types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lotus::dfa {

    inline constexpr std::size_t kMaxRawKeys = 32U;
    inline constexpr std::size_t kMaxLetters = 24U;
    inline constexpr std::size_t kMaxOutput  = kMaxLetters;

    /** @brief Result of one key stroke. */
    enum class KeyResult : std::uint8_t {
        Handled,         ///< An input-method action was applied.
        AppendedLiteral, ///< No action applied; the key was appended literally.
        Full,            ///< Raw buffer is full; key was not consumed.
    };

    /** @brief Options of the engine (copied, no dynamic storage). */
    struct Options {
        InputMethodId              method           = InputMethodId::Telex;
        bool                       modernStyle      = true;
        bool                       freeMarking      = true;
        bool                       ddFreeStyle      = true;
        bool                       autoNonVnRestore = true;
        W2uMode                    w2u              = W2uMode::NonStart;
        BracketTransformMode       bracket          = BracketTransformMode::Disabled;
        std::array<KeyAction, 128> custom{};
    };

    /** @brief Fixed incremental engine with state history. */
    class Engine {
      public:
        Engine() noexcept;

        /** @brief Replaces options (does not allocate). */
        void setOptions(const Options& options) noexcept;
        /** @brief Current options. */
        [[nodiscard]] const Options& options() const noexcept;

        /** @brief Clears raw buffer and state history. */
        void reset() noexcept;

        /**
         * @brief Processes one raw key.
         * @param key Character produced by the key event.
         * @return Handled, AppendedLiteral or Full.
         */
        [[nodiscard]] KeyResult processKey(char32_t key) noexcept;

        /** @brief Removes the last raw key, restoring S(n-1) without replay. */
        [[nodiscard]] bool backspace() noexcept;

        /** @brief Replaces an earlier raw key and recomputes only the suffix after it. */
        [[nodiscard]] bool replaceKeyAt(std::size_t index, char32_t key) noexcept;

        /** @brief Rebuilds from an existing text (surrounding text), bounded by kMaxRawKeys. */
        void rebuildFromText(std::u32string_view text) noexcept;

        /** @brief Exact raw keystrokes typed for the current word. */
        [[nodiscard]] std::u32string_view rawView() const noexcept;
        /** @brief Renders the exact raw keystrokes (raw-input restoration). */
        [[nodiscard]] std::size_t renderRaw(char32_t* out, std::size_t capacity) const noexcept;
        /** @brief Renders the composed output from the cached current state. */
        [[nodiscard]] std::size_t     renderOutput(char32_t* out, std::size_t capacity) const noexcept;

        [[nodiscard]] bool            isEmpty() const noexcept;
        [[nodiscard]] bool            rawFull() const noexcept;
        [[nodiscard]] bool            isActionKey(char32_t key) const noexcept;
        [[nodiscard]] bool            isValidPrefix() const noexcept;
        [[nodiscard]] bool            isValidComplete() const noexcept;
        [[nodiscard]] bool            hasAnyVietnameseRune() const noexcept;
        [[nodiscard]] bool            containsDd() const noexcept;
        [[nodiscard]] bool            hasAnyVowel() const noexcept;
        [[nodiscard]] const Syllable& syllable() const noexcept;
        [[nodiscard]] std::size_t     rawLength() const noexcept;

      private:
        struct State {
            std::array<Letter, kMaxLetters> letters{};
            std::size_t                     letterLen = 0U;
            Syllable                        syllable{};
            std::int16_t                    dfaState = 0;
        };

        bool                                  applyKeyAt(State& state, char32_t key, bool literalOnly, bool& appendedLiteral) noexcept;
        bool                                  applyAction(State& state, char32_t key, const KeyAction& action) noexcept;
        bool                                  applyTone(State& state, char32_t key, const KeyAction& action) noexcept;
        bool                                  applyMark(State& state, char32_t key, const KeyAction& action) noexcept;
        bool                                  applyTelexW(State& state, char32_t key, char32_t upperKey) noexcept;
        bool                                  bracketAllowed(char32_t key) const noexcept;
        void                                  appendLetter(State& state, const Letter& letter) noexcept;
        void                                  appendLiteral(State& state, char32_t key) noexcept;
        void                                  updateSyllable(State& state) noexcept;
        void                                  recomputeDfa(State& state) noexcept;

        Options                               options_{};
        std::array<char32_t, kMaxRawKeys>     raw_{};
        std::array<std::uint8_t, kMaxRawKeys> rawLiteral_{};
        std::array<State, kMaxRawKeys + 1U>   history_{};
        std::size_t                           depth_ = 0U;
    };

} // namespace lotus::dfa

#endif // _LOTUS_DFA_ENGINE_H_
