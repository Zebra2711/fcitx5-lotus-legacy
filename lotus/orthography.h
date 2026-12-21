/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file orthography.h
 * @brief Orthographic lookup tables for Vietnamese letters, marks and tone placement.
 *
 * The tables are static and bounded: no regex, no recursion, no dynamic allocation. A letter is
 * kept as its ASCII base + mark + tone + case so all transformations are small integer operations.
 */
#ifndef _LOTUS_ORTHOGRAPHY_H_
#define _LOTUS_ORTHOGRAPHY_H_

#include "types.h"

#include <cstddef>
#include <cstdint>

namespace lotus::dfa {

    /** @brief One composed letter: lowercase ASCII base, diacritic mark, tone and case. */
    struct Letter {
        char32_t base       = 0;          ///< Lowercase base letter (a-z) or literal non-letter.
        Mark     mark       = Mark::None; ///< Hat/Breve/Horn/Dash diacritic.
        Tone     tone       = Tone::None; ///< Tone mark.
        bool     upper      = false;      ///< Uppercase variant.
        bool     syntheticW = false;      ///< Created from a lone Telex w (W2U).
    };

    /** @brief Reports whether a base is one of the 6 Vietnamese vowel bases. */
    [[nodiscard]] constexpr bool isVowelBase(char32_t base) noexcept {
        return base == U'a' || base == U'e' || base == U'i' || base == U'o' || base == U'u' || base == U'y';
    }

    /** @brief Reports whether a code point is an ASCII letter. */
    [[nodiscard]] constexpr bool isAsciiLetter(char32_t ch) noexcept {
        return (ch >= U'a' && ch <= U'z') || (ch >= U'A' && ch <= U'Z');
    }

    /** @brief Lowercases an ASCII letter, leaving other code points unchanged. */
    [[nodiscard]] constexpr char32_t toLowerAscii(char32_t ch) noexcept {
        return (ch >= U'A' && ch <= U'Z') ? ch + (U'a' - U'A') : ch;
    }

    /** @brief Uppercases an ASCII letter, leaving other code points unchanged. */
    [[nodiscard]] constexpr char32_t toUpperAscii(char32_t ch) noexcept {
        return (ch >= U'a' && ch <= U'z') ? ch - (U'a' - U'A') : ch;
    }

    /** @brief Builds a literal letter from a raw key. */
    [[nodiscard]] Letter makeLiteral(char32_t key) noexcept;

    /**
     * @brief Decodes a precomposed Vietnamese/ASCII character into a Letter.
     * @param ch Character to decode.
     * @param out Decoded letter.
     * @return True when the character is a recognized letter.
     */
    [[nodiscard]] bool decodeLetter(char32_t ch, Letter& out) noexcept;

    /** @brief Renders a Letter to its Unicode code point using the orthographic tables. */
    [[nodiscard]] char32_t renderLetter(const Letter& letter) noexcept;

    /** @brief Reports whether a base accepts a diacritic mark. */
    [[nodiscard]] bool supportsMark(char32_t base, Mark mark) noexcept;

    /** @brief Applies a mark if the base supports it. */
    [[nodiscard]] bool applyMark(Letter& letter, Mark mark) noexcept;

    /** @brief Variant code (0..11) of a vowel base+mark, or -1 when not a vowel/mark combination. */
    [[nodiscard]] int vowelVariantCode(char32_t base, Mark mark) noexcept;

    /** @brief Reports whether a letter carries any Vietnamese mark or tone. */
    [[nodiscard]] constexpr bool isVietnameseLetter(const Letter& letter) noexcept {
        return letter.mark != Mark::None || letter.tone != Tone::None;
    }

    /** @brief Reports whether any letter carries a Vietnamese mark or tone. */
    [[nodiscard]] bool hasAnyVietnameseRune(const Letter* letters, std::size_t count) noexcept;

    /** @brief Reports whether any letter is a vowel base. */
    [[nodiscard]] bool hasAnyVowel(const Letter* letters, std::size_t count) noexcept;

    /** @brief Reports whether any letter is d with the Dash mark (đ). */
    [[nodiscard]] bool containsDd(const Letter* letters, std::size_t count) noexcept;

    /** @brief Finds the vowel span of the last syllable, excluding the u/i of qu/gi onsets. */
    [[nodiscard]] bool findVowelSpan(const Letter* letters, std::size_t count, std::size_t& start, std::size_t& end) noexcept;

    /**
     * @brief Chooses the tone target index using the configurable modern/traditional placement rules.
     * @param letters Letters of the word.
     * @param count Number of letters.
     * @param modernStyle True for oà/uý style, false for òa/úy style (the addon's ModernStyle flag).
     * @param freeMarking Free tone marking; when false only the last typed vowel can take a tone.
     * @return Index of the tone target, or -1 when none applies.
     */
    [[nodiscard]] int toneTarget(const Letter* letters, std::size_t count, bool modernStyle, bool freeMarking, std::uint8_t patternId = 0xffU) noexcept;

    /** @brief Returns the tone-bearing vowel position from the lookup table for a vowel pattern. */
    [[nodiscard]] int tonePosition(std::uint8_t patternId, std::uint8_t codaCategory, bool modernStyle) noexcept;

    /**
     * @brief Checks whether a tone is allowed with the coda of the current syllable.
     * @param letters Letters of the word.
     * @param count Number of letters.
     * @param tone Tone to apply.
     * @return False when a grave/hook/tilde tone meets a stop coda (c, k, p, t, ch).
     */
    [[nodiscard]] bool isValidToneForCoda(const Letter* letters, std::size_t count, Tone tone) noexcept;

    /**
     * @brief Moves an existing tone to the target selected by the current orthography.
     * @param letters Letters of the word.
     * @param count Number of letters.
     * @param modernStyle Tone placement style.
     * @param freeMarking Free tone marking flag.
     */
    void normalizeTone(Letter* letters, std::size_t count, bool modernStyle, bool freeMarking, std::uint8_t patternId = 0xffU) noexcept;

    /** @brief Clears the tone of every letter. */
    void clearTones(Letter* letters, std::size_t count) noexcept;

    /** @brief Returns the tone carried by any letter, or Tone::None. */
    [[nodiscard]] Tone findTone(const Letter* letters, std::size_t count) noexcept;

    /** @brief Applies a tone to a letter index and normalizes placement. */
    void setTone(Letter* letters, std::size_t count, int target, Tone tone, bool modernStyle, bool freeMarking, std::uint8_t patternId = 0xffU) noexcept;

    /** @brief Classifies the coda of the last syllable: 0 none, 1 stop (c,k,p,t,ch), 2 other. */
    [[nodiscard]] std::uint8_t codaCategory(const Letter* letters, std::size_t count) noexcept;

} // namespace lotus::dfa

#endif // _LOTUS_ORTHOGRAPHY_H_
