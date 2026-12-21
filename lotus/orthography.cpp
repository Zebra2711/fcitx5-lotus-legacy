/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file orthography.cpp
 * @brief Static orthographic lookup tables and tone placement rules.
 */
#include "orthography.h"

#include "data/vowel_patterns.h"

#include <array>
#include <string_view>

namespace lotus::dfa {
    namespace {
        // Generated tone placement lookup: T[pattern][codaCategory][style], style 0 = oà/uý
        // (ModernStyle=true), style 1 = òa/úy.
        namespace data = lotus::data;
        using data::kVowelPatternCount;
#include "data/tone_placement_table.inc"

        // 12 vowel variants x 6 tones, in the same layout as data::kVowels:
        // (a, ă, â, e, ê, i, o, ô, ơ, u, ư, y) x (none, grave, acute, hook, tilde, dot).
        constexpr std::u32string_view kLowerVowels = U"aàáảãạăằắẳẵặâầấẩẫậeèéẻẽẹêềếểễệiìíỉĩịoòóỏõọôồốổỗộơờớởỡợuùúủũụưừứửữựyỳýỷỹỵ";
        constexpr std::u32string_view kUpperVowels = U"AÀÁẢÃẠĂẰẮẲẴẶÂẦẤẨẪẬEÈÉẺẼẸÊỀẾỂỄỆIÌÍỈĨỊOÒÓỎÕỌÔỒỐỔỖỘƠỜỚỞỠỢUÙÚỦŨỤƯỪỨỬỮỰYỲÝỶỸỴ";

        // Mark bitmask per base letter: bit 0 None, bit 1 Hat, bit 2 Breve, bit 3 Horn, bit 4 Dash.
        constexpr std::uint8_t kBaseMarkMask[26] = {
            1U << 0U | 1U << 1U | 1U << 2U, // a: none, hat, breve
            1U << 0U,                       // b
            1U << 0U,                       // c
            1U << 0U | 1U << 4U,            // d: none, dash (đ)
            1U << 0U | 1U << 1U,            // e: none, hat
            1U << 0U,                       // f
            1U << 0U,                       // g
            1U << 0U,                       // h
            1U << 0U,                       // i
            1U << 0U,                       // j
            1U << 0U,                       // k
            1U << 0U,                       // l
            1U << 0U,                       // m
            1U << 0U,                       // n
            1U << 0U | 1U << 1U | 1U << 3U, // o: none, hat, horn
            1U << 0U,                       // p
            1U << 0U,                       // q
            1U << 0U,                       // r
            1U << 0U,                       // s
            1U << 0U,                       // t
            1U << 0U | 1U << 3U,            // u: none, horn
            1U << 0U,                       // v
            1U << 0U,                       // w
            1U << 0U,                       // x
            1U << 0U | 1U << 1U,            // y: none (hat unused in Vietnamese)
            1U << 0U,                       // z
        };

        // base -> variant index in the 12x6 vowel table; 0xff when not a Vietnamese vowel.
        constexpr std::uint8_t kVariantNone[26] = {
            0, 0xff, 0xff, 0xff, 3, 0xff, 0xff, 0xff, 5, 0xff, 0xff, 0xff, 0xff, 0xff, 6, 0xff, 0xff, 0xff, 0xff, 0xff, 9, 0xff, 0xff, 0xff, 11, 0xff,
        };
        constexpr std::uint8_t kVariantHat[26] = {
            2, 0xff, 0xff, 0xff, 4, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 7, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        };
        constexpr std::uint8_t kVariantBreve[26] = {
            1, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        };
        constexpr std::uint8_t kVariantHorn[26] = {
            0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 8, 0xff, 0xff, 0xff, 0xff, 0xff, 10, 0xff, 0xff, 0xff, 0xff, 0xff,
        };

        [[nodiscard]] constexpr std::uint8_t baseIndex(char32_t base) noexcept {
            return (base >= U'a' && base <= U'z') ? static_cast<std::uint8_t>(base - U'a') : 0xffU;
        }

        [[nodiscard]] constexpr int vowelVariant(char32_t base, Mark mark) noexcept {
            const std::uint8_t index = baseIndex(base);
            if (index == 0xffU) {
                return -1;
            }
            std::uint8_t variant = 0xffU;
            switch (mark) {
                case Mark::None: variant = kVariantNone[index]; break;
                case Mark::Hat: variant = kVariantHat[index]; break;
                case Mark::Breve: variant = kVariantBreve[index]; break;
                case Mark::Horn: variant = kVariantHorn[index]; break;
                default: return -1;
            }
            return variant == 0xffU ? -1 : static_cast<int>(variant);
        }

        [[nodiscard]] bool isStopCoda(const Letter* letters, std::size_t count, std::size_t codaStart) noexcept {
            if (codaStart >= count) {
                return false;
            }
            char32_t          coda[3] = {};
            const std::size_t len     = count - codaStart;
            if (len > 2U) {
                return false;
            }
            for (std::size_t i = 0; i < len; ++i) {
                coda[i] = toLowerAscii(letters[codaStart + i].base);
            }
            if (len == 1U) {
                return coda[0] == U'c' || coda[0] == U'k' || coda[0] == U'p' || coda[0] == U't';
            }
            return coda[0] == U'c' && coda[1] == U'h';
        }
    } // namespace

    Letter makeLiteral(char32_t key) noexcept {
        Letter letter;
        letter.base  = toLowerAscii(key);
        letter.upper = key >= U'A' && key <= U'Z';
        return letter;
    }

    int vowelVariantCode(char32_t base, Mark mark) noexcept {
        return vowelVariant(toLowerAscii(base), mark);
    }

    bool decodeLetter(char32_t ch, Letter& out) noexcept {
        out = Letter{};
        if (ch >= U'a' && ch <= U'z') {
            out.base = ch;
            return true;
        }
        if (ch >= U'A' && ch <= U'Z') {
            out.base  = ch + (U'a' - U'A');
            out.upper = true;
            return true;
        }
        if (ch == U'đ' || ch == U'Đ') {
            out.base  = U'd';
            out.mark  = Mark::Dash;
            out.upper = ch == U'Đ';
            return true;
        }
        const auto foundLower = kLowerVowels.find(ch);
        if (foundLower != std::u32string_view::npos) {
            const auto                                                 variant   = static_cast<std::uint8_t>(foundLower / 6U);
            const auto                                                 tone      = static_cast<Tone>(foundLower % 6U);
            static constexpr std::array<std::pair<char32_t, Mark>, 12> kVariants = {
                {{U'a', Mark::None},
                 {U'a', Mark::Breve},
                 {U'a', Mark::Hat},
                 {U'e', Mark::None},
                 {U'e', Mark::Hat},
                 {U'i', Mark::None},
                 {U'o', Mark::None},
                 {U'o', Mark::Hat},
                 {U'o', Mark::Horn},
                 {U'u', Mark::None},
                 {U'u', Mark::Horn},
                 {U'y', Mark::None}},
            };
            out.base = kVariants[variant].first;
            out.mark = kVariants[variant].second;
            out.tone = tone;
            return true;
        }
        const auto foundUpper = kUpperVowels.find(ch);
        if (foundUpper != std::u32string_view::npos) {
            const auto                                                 variant   = static_cast<std::uint8_t>(foundUpper / 6U);
            const auto                                                 tone      = static_cast<Tone>(foundUpper % 6U);
            static constexpr std::array<std::pair<char32_t, Mark>, 12> kVariants = {
                {{U'a', Mark::None},
                 {U'a', Mark::Breve},
                 {U'a', Mark::Hat},
                 {U'e', Mark::None},
                 {U'e', Mark::Hat},
                 {U'i', Mark::None},
                 {U'o', Mark::None},
                 {U'o', Mark::Hat},
                 {U'o', Mark::Horn},
                 {U'u', Mark::None},
                 {U'u', Mark::Horn},
                 {U'y', Mark::None}},
            };
            out.base  = kVariants[variant].first;
            out.mark  = kVariants[variant].second;
            out.tone  = tone;
            out.upper = true;
            return true;
        }
        return false;
    }

    char32_t renderLetter(const Letter& letter) noexcept {
        if (letter.base == U'd' && letter.mark == Mark::Dash) {
            return letter.upper ? U'Đ' : U'đ';
        }
        const int variant = vowelVariant(letter.base, letter.mark);
        if (variant >= 0) {
            const auto index = static_cast<std::size_t>(variant) * 6U + static_cast<std::size_t>(letter.tone);
            const auto table = letter.upper ? kUpperVowels : kLowerVowels;
            return index < table.size() ? table[index] : letter.base;
        }
        if (letter.base >= U'a' && letter.base <= U'z') {
            return letter.upper ? letter.base - (U'a' - U'A') : letter.base;
        }
        return letter.base;
    }

    bool supportsMark(char32_t base, Mark mark) noexcept {
        const std::uint8_t index = baseIndex(base);
        if (index == 0xffU) {
            return false;
        }
        const auto bit = static_cast<std::uint8_t>(1U << static_cast<unsigned>(mark));
        return (kBaseMarkMask[index] & bit) != 0U;
    }

    bool applyMark(Letter& letter, Mark mark) noexcept {
        if (!supportsMark(letter.base, mark)) {
            return false;
        }
        letter.mark = mark;
        return true;
    }

    bool hasAnyVietnameseRune(const Letter* letters, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (isVietnameseLetter(letters[i])) {
                return true;
            }
        }
        return false;
    }

    bool hasAnyVowel(const Letter* letters, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (isVowelBase(letters[i].base)) {
                return true;
            }
        }
        return false;
    }

    bool containsDd(const Letter* letters, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (letters[i].base == U'd' && letters[i].mark == Mark::Dash) {
                return true;
            }
        }
        return false;
    }

    bool findVowelSpan(const Letter* letters, std::size_t count, std::size_t& start, std::size_t& end) noexcept {
        if (letters == nullptr || count == 0U) {
            return false;
        }
        std::size_t last = count;
        for (std::size_t i = count; i > 0U; --i) {
            if (isVowelBase(letters[i - 1U].base)) {
                last = i - 1U;
                break;
            }
        }
        if (last == count) {
            return false;
        }
        std::size_t first = last;
        while (first > 0U && isVowelBase(letters[first - 1U].base)) {
            --first;
        }
        // qu and gi: u/i belongs to the onset when another vowel follows.
        if (last > first) {
            if (first > 0U && letters[first].base == U'u' && letters[first - 1U].base == U'q') {
                ++first;
            } else if (first > 0U && letters[first].base == U'i' && letters[first - 1U].base == U'g') {
                ++first;
            }
        }
        start = first;
        end   = last;
        return first <= last;
    }

    Tone findTone(const Letter* letters, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (letters[i].tone != Tone::None) {
                return letters[i].tone;
            }
        }
        return Tone::None;
    }

    void clearTones(Letter* letters, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            letters[i].tone = Tone::None;
        }
    }

    bool isValidToneForCoda(const Letter* letters, std::size_t count, Tone tone) noexcept {
        if (tone == Tone::None || tone == Tone::Acute || tone == Tone::Dot) {
            return true;
        }
        std::size_t start = 0;
        std::size_t end   = 0;
        if (!findVowelSpan(letters, count, start, end)) {
            return true;
        }
        return !isStopCoda(letters, count, end + 1U);
    }

    std::uint8_t codaCategory(const Letter* letters, std::size_t count) noexcept {
        std::size_t start = 0;
        std::size_t end   = 0;
        if (!findVowelSpan(letters, count, start, end) || end + 1U >= count) {
            return 0U;
        }
        return isStopCoda(letters, count, end + 1U) ? 1U : 2U;
    }

    int tonePosition(std::uint8_t patternId, std::uint8_t codaCategoryValue, bool modernStyle) noexcept {
        if (patternId >= data::kVowelPatternCount || codaCategoryValue >= data::kToneCodaCategories) {
            return -1;
        }
        return kTonePosition[patternId][codaCategoryValue][modernStyle ? 0 : 1];
    }

    int toneTarget(const Letter* letters, std::size_t count, bool modernStyle, bool freeMarking, std::uint8_t patternId) noexcept {
        std::size_t start = 0;
        std::size_t end   = 0;
        if (!findVowelSpan(letters, count, start, end)) {
            return -1;
        }
        if (!freeMarking) {
            return end + 1U == count ? static_cast<int>(end) : -1;
        }
        if (patternId != data::kNoVowelPattern) {
            const int pos = tonePosition(patternId, codaCategory(letters, count), modernStyle);
            if (pos >= 0) {
                const auto target = start + static_cast<std::size_t>(pos);
                if (target <= end) {
                    return static_cast<int>(target);
                }
            }
        }
        const std::size_t vowelCount = end - start + 1U;
        if (vowelCount == 1U) {
            return static_cast<int>(start);
        }
        if (vowelCount == 2U) {
            const bool hasCoda = end + 1U < count;
            if (modernStyle) {
                if (hasCoda) {
                    return static_cast<int>(start + 1U);
                }
                const char32_t first    = toLowerAscii(letters[start].base);
                const char32_t second   = toLowerAscii(letters[start + 1U].base);
                const bool     openPair = (first == U'o' && (second == U'a' || second == U'e')) || (first == U'u' && (second == U'y' || second == U'e' || second == U'o'));
                return static_cast<int>(openPair ? start + 1U : start);
            }
            for (std::size_t i = start; i <= end; ++i) {
                const Letter& letter = letters[i];
                if ((letter.base == U'o' && letter.mark == Mark::Horn) || (letter.base == U'e' && letter.mark == Mark::Hat)) {
                    return static_cast<int>(i);
                }
            }
            return static_cast<int>(hasCoda ? start + 1U : start);
        }
        if (vowelCount == 3U) {
            const char32_t a = toLowerAscii(letters[start].base);
            const char32_t b = toLowerAscii(letters[start + 1U].base);
            const char32_t c = toLowerAscii(letters[start + 2U].base);
            if (a == U'u' && b == U'y' && c == U'e') {
                return static_cast<int>(start + 2U);
            }
            return static_cast<int>(start + 1U);
        }
        return static_cast<int>(start + 1U < count ? start + 1U : start);
    }

    void normalizeTone(Letter* letters, std::size_t count, bool modernStyle, bool freeMarking, std::uint8_t patternId) noexcept {
        const Tone tone = findTone(letters, count);
        if (tone == Tone::None) {
            return;
        }
        const int target = toneTarget(letters, count, modernStyle, freeMarking, patternId);
        if (target < 0 || static_cast<std::size_t>(target) >= count) {
            return;
        }
        clearTones(letters, count);
        letters[target].tone = tone;
    }

    void setTone(Letter* letters, std::size_t count, int target, Tone tone, bool modernStyle, bool freeMarking, std::uint8_t patternId) noexcept {
        clearTones(letters, count);
        if (tone != Tone::None && target >= 0 && static_cast<std::size_t>(target) < count) {
            letters[target].tone = tone;
        }
        normalizeTone(letters, count, modernStyle, freeMarking, patternId);
    }

} // namespace lotus::dfa
