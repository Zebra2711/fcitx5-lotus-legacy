/*
 * SPDX-FileCopyrightText: 2026 fcitx5-lotus contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Per-context Vietnamese input engine abstraction (DFA or vendored Unikey).
 */
#ifndef _FCITX5_LOTUS_INPUT_BACKEND_HPP_
#define _FCITX5_LOTUS_INPUT_BACKEND_HPP_

#include "types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace lotus {
    struct Options;
    class Dictionary;
    class MacroTable;
} // namespace lotus

namespace fcitx {
    class LotusEngine;

    /**
     * @brief Per-context input engine driven by LotusState.
     *
     * The UseDFA configuration selects either the shared incremental DFA engine or the vendored
     * Unikey core; this interface keeps the input state independent of the concrete implementation.
     */
    class LotusInputBackend {
      public:
        LotusInputBackend()                                    = default;
        LotusInputBackend(const LotusInputBackend&)            = delete;
        LotusInputBackend& operator=(const LotusInputBackend&) = delete;
        virtual ~LotusInputBackend()                           = default;

        /**
         * @brief Applies engine options from the Lotus configuration.
         * @param options Current engine options.
         */
        virtual void setOptions(const lotus::Options& options) = 0;

        /**
         * @brief Shares the macro table with the engine.
         * @param table Macro table (may be null).
         */
        virtual void setMacroTable(std::shared_ptr<const lotus::MacroTable> table) = 0;

        /**
         * @brief Shares the custom dictionary with the engine.
         * @param dictionary Dictionary (may be null).
         */
        virtual void setDictionary(std::shared_ptr<const lotus::Dictionary> dictionary) = 0;

        /**
         * @brief Processes one key event.
         * @param keyVal Key value (engineKeyValue of the key symbol).
         * @param states Modifier states.
         * @return True when the engine handled the key.
         */
        virtual bool processKey(uint32_t keyVal, lotus::KeyStates states) = 0;

        /**
         * @brief Current preedit text.
         * @return Encoded preedit text.
         */
        [[nodiscard]] virtual const std::u32string& preedit() const = 0;

        /**
         * @brief Takes the pending commit text and clears it.
         * @return Encoded commit text.
         */
        virtual std::u32string takeCommit() = 0;

        /**
         * @brief Commits the current preedit text.
         */
        virtual void commitPreedit() = 0;

        /**
         * @brief Resets the engine composition and pending commit.
         */
        virtual void reset() = 0;

        /**
         * @brief Rebuilds the composition from an existing word.
         * @param text Word text.
         */
        virtual void rebuildFromText(std::u32string_view text) = 0;

        /**
         * @brief Enables or disables macro expansion for the current word.
         * @param enabled New macro state.
         */
        virtual void setMacroEnabled(bool enabled) = 0;
    };

    /**
     * @brief Creates the backend selected by the UseDFA configuration.
     * @param engine Lotus engine owning the configuration.
     * @return DFA backend when UseDFA is enabled, otherwise the vendored Unikey backend.
     */
    std::unique_ptr<LotusInputBackend> makeLotusInputBackend(const LotusEngine& engine);

} // namespace fcitx

#endif // _FCITX5_LOTUS_INPUT_BACKEND_HPP_
