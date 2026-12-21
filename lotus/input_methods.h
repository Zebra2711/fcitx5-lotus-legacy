/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file input_methods.h
 * @brief Independent Telex, VNI and VIQR key interpreters.
 *
 * Each input method maps one raw key to a small action enum using its own table. This module does
 * not know about phonotactics or orthography; the engine applies the returned action to the
 * incremental syllable state.
 */
#ifndef _LOTUS_INPUT_METHODS_H_
#define _LOTUS_INPUT_METHODS_H_

#include "data/input_method_data.h"
#include "types.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace lotus::dfa {
    using data::InputMethodId;

    /** @brief Action produced by an input method key. */
    enum class ActionKind : std::uint8_t {
        None,
        Tone,
        ToneClear,
        MarkHat,
        MarkBreve,
        MarkHorn,
        MarkDd,
        TelexW,
        AppendDirect,
    };

    /** @brief One key action. target=0 means the last eligible vowel/base; otherwise a base letter. */
    struct KeyAction {
        ActionKind kind   = ActionKind::None;
        Tone       tone   = Tone::None;
        char32_t   target = 0;
        char32_t   direct = 0;
    };

    /** @brief Independent Telex key table. */
    [[nodiscard]] KeyAction telexAction(char32_t lowerKey) noexcept;

    /** @brief Independent VNI key table. */
    [[nodiscard]] KeyAction vniAction(char32_t lowerKey) noexcept;

    /** @brief Independent VIQR key table. */
    [[nodiscard]] KeyAction viqrAction(char32_t lowerKey) noexcept;

    /** @brief Microsoft Vietnamese layout key table. */
    [[nodiscard]] KeyAction microsoftAction(char32_t lowerKey) noexcept;

    /** @brief French VNI layout key table. */
    [[nodiscard]] KeyAction vniFrenchAction(char32_t lowerKey) noexcept;

    /**
     * @brief Looks up the action for a key according to the configured input method.
     * @param method Input method id.
     * @param lowerKey Lowercase key.
     * @param custom Precompiled custom keymap table (128 entries).
     * @return Action; ActionKind::None when the key is a literal.
     */
    [[nodiscard]] KeyAction lookupAction(InputMethodId method, char32_t lowerKey, const std::array<KeyAction, 128>& custom) noexcept;

    /**
     * @brief Parses a custom keymap action name from the configuration.
     * @param name Action name (e.g. "DauSac", "A_Â", "__ă").
     * @param out Parsed action.
     * @return True when recognized.
     */
    [[nodiscard]] bool parseKeyActionName(std::string_view name, KeyAction& out) noexcept;

} // namespace lotus::dfa

#endif // _LOTUS_INPUT_METHODS_H_
