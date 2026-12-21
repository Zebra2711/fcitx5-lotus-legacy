/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file input_methods.cpp
 * @brief Independent Telex / VNI / VIQR key interpreters.
 */
#include "input_methods.h"

#include <array>

namespace lotus::dfa {
    namespace {
        [[nodiscard]] constexpr KeyAction toneAction(Tone tone) noexcept {
            return KeyAction{.kind = ActionKind::Tone, .tone = tone};
        }

        [[nodiscard]] constexpr KeyAction markAction(ActionKind kind, char32_t target = 0) noexcept {
            return KeyAction{.kind = kind, .target = target};
        }

        [[nodiscard]] constexpr KeyAction clearAction() noexcept {
            return KeyAction{.kind = ActionKind::ToneClear};
        }

        [[nodiscard]] constexpr KeyAction directAction(char32_t ch) noexcept {
            return KeyAction{.kind = ActionKind::AppendDirect, .direct = ch};
        }

        // One independent table per input method. Telex uses letters, VNI digits, VIQR punctuation.
        constexpr std::array<KeyAction, 128> kTelex = [] {
            std::array<KeyAction, 128> table{};
            table['a'] = markAction(ActionKind::MarkHat, U'a');
            table['e'] = markAction(ActionKind::MarkHat, U'e');
            table['o'] = markAction(ActionKind::MarkHat, U'o');
            table['d'] = markAction(ActionKind::MarkDd, U'd');
            table['w'] = markAction(ActionKind::TelexW);
            table['s'] = toneAction(Tone::Acute);
            table['f'] = toneAction(Tone::Grave);
            table['r'] = toneAction(Tone::Hook);
            table['x'] = toneAction(Tone::Tilde);
            table['j'] = toneAction(Tone::Dot);
            table['z'] = clearAction();
            return table;
        }();

        constexpr std::array<KeyAction, 128> kVni = [] {
            std::array<KeyAction, 128> table{};
            table['0'] = clearAction();
            table['1'] = toneAction(Tone::Acute);
            table['2'] = toneAction(Tone::Grave);
            table['3'] = toneAction(Tone::Hook);
            table['4'] = toneAction(Tone::Tilde);
            table['5'] = toneAction(Tone::Dot);
            table['6'] = markAction(ActionKind::MarkHat);
            table['7'] = markAction(ActionKind::MarkHorn);
            table['8'] = markAction(ActionKind::MarkBreve, U'a');
            table['9'] = markAction(ActionKind::MarkDd, U'd');
            return table;
        }();

        constexpr std::array<KeyAction, 128> kViqr = [] {
            std::array<KeyAction, 128> table{};
            table['\''] = toneAction(Tone::Acute);
            table['`']  = toneAction(Tone::Grave);
            table['?']  = toneAction(Tone::Hook);
            table['~']  = toneAction(Tone::Tilde);
            table['.']  = toneAction(Tone::Dot);
            table['^']  = markAction(ActionKind::MarkHat);
            table['(']  = markAction(ActionKind::MarkBreve, U'a');
            table['*']  = markAction(ActionKind::MarkHorn);
            table['+']  = markAction(ActionKind::MarkHorn);
            table['\\'] = markAction(ActionKind::MarkDd, U'd');
            table['d']  = markAction(ActionKind::MarkDd, U'd');
            table['0']  = clearAction();
            return table;
        }();

        constexpr std::array<KeyAction, 128> kMicrosoft = [] {
            std::array<KeyAction, 128> table{};
            table['!'] = directAction(U'Ă');
            table['@'] = directAction(U'Â');
            table['#'] = directAction(U'Ê');
            table['$'] = directAction(U'Ô');
            table[')'] = directAction(U'Đ');
            table['0'] = directAction(U'đ');
            table['1'] = directAction(U'ă');
            table['2'] = directAction(U'â');
            table['3'] = directAction(U'ê');
            table['4'] = directAction(U'ô');
            table['5'] = toneAction(Tone::Grave);
            table['6'] = toneAction(Tone::Hook);
            table['7'] = toneAction(Tone::Tilde);
            table['8'] = toneAction(Tone::Acute);
            table['9'] = toneAction(Tone::Dot);
            return table;
        }();

        constexpr std::array<KeyAction, 128> kVniFrench = [] {
            std::array<KeyAction, 128> table{};
            table['"']  = toneAction(Tone::Grave);
            table['&']  = clearAction();
            table['\''] = toneAction(Tone::Hook);
            table['(']  = toneAction(Tone::Tilde);
            table['-']  = toneAction(Tone::Dot);
            table['_']  = markAction(ActionKind::MarkHorn);
            return table;
        }();
    } // namespace

    KeyAction telexAction(char32_t lowerKey) noexcept {
        return lowerKey < 128U ? kTelex[static_cast<std::size_t>(lowerKey)] : KeyAction{};
    }

    KeyAction vniAction(char32_t lowerKey) noexcept {
        return lowerKey < 128U ? kVni[static_cast<std::size_t>(lowerKey)] : KeyAction{};
    }

    KeyAction viqrAction(char32_t lowerKey) noexcept {
        return lowerKey < 128U ? kViqr[static_cast<std::size_t>(lowerKey)] : KeyAction{};
    }

    KeyAction microsoftAction(char32_t lowerKey) noexcept {
        return lowerKey < 128U ? kMicrosoft[static_cast<std::size_t>(lowerKey)] : KeyAction{};
    }

    KeyAction vniFrenchAction(char32_t key) noexcept {
        if (key < 128U) {
            return kVniFrench[static_cast<std::size_t>(key)];
        }
        if (key == U'à') {
            return markAction(ActionKind::MarkDd, U'd');
        }
        if (key == U'ç') {
            return markAction(ActionKind::MarkBreve, U'a');
        }
        if (key == U'è') {
            return markAction(ActionKind::MarkHat);
        }
        if (key == U'é') {
            return toneAction(Tone::Acute);
        }
        return KeyAction{};
    }

    KeyAction lookupAction(InputMethodId method, char32_t lowerKey, const std::array<KeyAction, 128>& custom) noexcept {
        switch (method) {
            case InputMethodId::Telex: return telexAction(lowerKey);
            case InputMethodId::Vni: return vniAction(lowerKey);
            case InputMethodId::Viqr: return viqrAction(lowerKey);
            case InputMethodId::MicrosoftLayout: return microsoftAction(lowerKey);
            case InputMethodId::VniFrench: return vniFrenchAction(lowerKey);
            case InputMethodId::TelexVni: {
                const KeyAction action = telexAction(lowerKey);
                return action.kind != ActionKind::None ? action : vniAction(lowerKey);
            }
            case InputMethodId::TelexVniViqr: {
                const KeyAction action = telexAction(lowerKey);
                if (action.kind != ActionKind::None) {
                    return action;
                }
                const KeyAction vni = vniAction(lowerKey);
                return vni.kind != ActionKind::None ? vni : viqrAction(lowerKey);
            }
            case InputMethodId::Custom:
                if (lowerKey < 128U) {
                    return custom[static_cast<std::size_t>(lowerKey)];
                }
                return KeyAction{};
            default: return KeyAction{};
        }
    }

    bool parseKeyActionName(std::string_view name, KeyAction& out) noexcept {
        out = KeyAction{};
        if (name == "DauSac") {
            out = toneAction(Tone::Acute);
        } else if (name == "DauHuyen") {
            out = toneAction(Tone::Grave);
        } else if (name == "DauHoi") {
            out = toneAction(Tone::Hook);
        } else if (name == "DauNga") {
            out = toneAction(Tone::Tilde);
        } else if (name == "DauNang") {
            out = toneAction(Tone::Dot);
        } else if (name == "XoaDauThanh") {
            out = clearAction();
        } else if (name == "A_\xC3\x82") { // A_Â
            out = markAction(ActionKind::MarkHat, U'a');
        } else if (name == "E_\xC3\x8A") { // E_Ê
            out = markAction(ActionKind::MarkHat, U'e');
        } else if (name == "O_\xC3\x94") { // O_Ô
            out = markAction(ActionKind::MarkHat, U'o');
        } else if (name == "AEO_\xC3\x82\xC3\x8A\xC3\x94") { // AEO_ÂÊÔ
            out = markAction(ActionKind::MarkHat);
        } else if (name == "A_\xC4\x82") { // A_Ă
            out = markAction(ActionKind::MarkBreve, U'a');
        } else if (name == "UO_\xC6\xAF\xC6\xA0") { // UO_ƯƠ
            out = markAction(ActionKind::MarkHorn);
        } else if (name == "UOA_\xC6\xAF\xC6\xA0\xC4\x82" || name == "UOA_\xC6\xAF\xC6\xA0\xC4\x82__\xC6\xAF") { // UOA_ƯƠĂ
            out = markAction(ActionKind::TelexW);
        } else if (name == "D_\xC4\x90") { // D_Đ
            out = markAction(ActionKind::MarkDd, U'd');
        } else if (name == "__\xC4\x83" || name == "_\xC4\x82") { // __ă / _Ă
            out = directAction(U'ă');
        } else if (name == "__\xC3\xA2" || name == "_\xC3\x82") { // __â / _Â
            out = directAction(U'â');
        } else if (name == "__\xC3\xAA" || name == "_\xC3\x8A") { // __ê / _Ê
            out = directAction(U'ê');
        } else if (name == "__\xC3\xB4" || name == "_\xC3\x94") { // __ô / _Ô
            out = directAction(U'ô');
        } else if (name == "__\xC6\xB0" || name == "_\xC6\xAF") { // __ư / _Ư
            out = directAction(U'ư');
        } else if (name == "__\xC6\xA1" || name == "_\xC6\xA0") { // __ơ / _Ơ
            out = directAction(U'ơ');
        } else if (name == "__\xC4\x91" || name == "_\xC4\x90") { // __đ / _Đ
            out = directAction(U'đ');
        } else {
            return false;
        }
        return true;
    }

} // namespace lotus::dfa
