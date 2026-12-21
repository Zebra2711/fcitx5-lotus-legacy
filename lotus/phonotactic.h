/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file phonotactic.h
 * @brief Phonotactic engine: syllable parser, packed validity bitsets and prefix DFA.
 */
#ifndef _LOTUS_PHONOTACTIC_H_
#define _LOTUS_PHONOTACTIC_H_

#include "data/vowel_patterns.h"
#include "orthography.h"

#include <cstddef>
#include <cstdint>

namespace lotus::dfa {

    /** @brief Parsed Vietnamese syllable parts (IDs from the compiled orthographic tables). */
    struct Syllable {
        std::uint8_t onset        = 0;                     ///< Onset id (0 = empty).
        std::uint8_t medial       = 0;                     ///< Medial id ("" / o / u).
        std::uint8_t nucleus      = 0;                     ///< Nucleus id.
        std::uint8_t coda         = 0;                     ///< Coda id (0 = empty).
        std::uint8_t vowelPattern = data::kNoVowelPattern; ///< Full vowel pattern id for tone lookup.
        Tone         tone         = Tone::None;            ///< Tone attached to the syllable.
    };

    /** @brief Result of parsing a raw Letter sequence. */
    enum class SyllableStatus : std::uint8_t {
        Invalid,
        Prefix,
        Complete,
    };

    /** @brief Parser output: syllable parts and complete/prefix status. */
    struct ParseResult {
        Syllable       syllable{};
        SyllableStatus status = SyllableStatus::Invalid;
    };

    /**
     * @brief Validates a parsed onset/medial/nucleus/coda combination via the packed bitset table.
     */
    [[nodiscard]] bool isValidCombination(std::uint8_t onset, std::uint8_t medial, std::uint8_t nucleus, std::uint8_t coda) noexcept;

    /**
     * @brief Parses the letters of the current word into syllable parts.
     * @param letters Letters (base+mark+tone).
     * @param count Number of letters.
     * @param completeOnly Hint that completion is not needed.
     * @return Parsed syllable and status; Prefix is separate from Complete.
     */
    [[nodiscard]] ParseResult parseSyllable(const Letter* letters, std::size_t count, bool completeOnly = false) noexcept;

    /** @brief Reports whether a word is a valid Vietnamese prefix (compiled structural DFA). */
    [[nodiscard]] bool isValidPrefix(const Letter* letters, std::size_t count) noexcept;

    /** @brief Reports whether a word is a complete valid Vietnamese syllable. */
    [[nodiscard]] bool isValidComplete(const Letter* letters, std::size_t count) noexcept;

} // namespace lotus::dfa

#endif // _LOTUS_PHONOTACTIC_H_
