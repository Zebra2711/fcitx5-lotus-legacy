/*
 * SPDX-FileCopyrightText: 2018 Luong Thanh Lam <ltlam93@gmail.com>
 * SPDX-FileCopyrightText: 2026 Nguyen Hoang Ky <nhktmdzhg@gmail.com>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file macro_table.h
 * @brief Text macro expansion table, ported 1:1 from bamboo/macrotable.go.
 *
 * A macro maps the text of the word being typed to its replacement ("vn" -> "Việt Nam"). Like
 * Go's MacroTable, the table stores the keys verbatim and lowercases the query before the lookup,
 * so "VN" typed by the user still matches the "vn" entry. The engine shares one table between
 * input contexts through a std::shared_ptr, so the class owns no raw pointer and stays copyable.
 */

#ifndef _LOTUS_MACRO_TABLE_H_
#define _LOTUS_MACRO_TABLE_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lotus {

    /**
     * @brief Key to replacement text map driving the macro expansion, like Go's MacroTable.
     */
    class MacroTable {
      public:
        /**
         * @brief Reports whether the table holds no entry, like Go's MacroTable.Empty.
         * @return True when the table is empty. A nil Go table also reports true; on the C++ side a
         *         missing table is a null std::shared_ptr, which callers check before the lookup.
         */
        bool empty() const;

        /**
         * @brief Looks a key up case-insensitively, like Go's MacroTable.Get.
         * @param key Text to expand; an empty key never matches. The query is lowercased code point
         *            by code point, like Go lowercases the string.
         * @return The replacement text, or std::nullopt on a miss (what Go returns as ("", false)
         *         there). The view points into the table and stays valid while the table is unchanged.
         */
        [[nodiscard]] std::optional<std::u32string_view> get(std::u32string_view key) const;

        /**
         * @brief Reports whether any macro key starts with a prefix, matched case-insensitively.
         * @param prefix Non-empty prefix to test.
         * @return True when at least one stored key begins with the lowercased prefix.
         */
        [[nodiscard]] bool hasPrefix(std::u32string_view prefix) const;

        /**
         * @brief Stores a replacement text under a key, like the map literal and NewMacroTable of Go.
         * @param keyUtf8 Key, stored as given because Go keeps its configuration keys verbatim, so
         *                an entry only matches when the key is lowercase.
         * @param valueUtf8 Replacement text.
         */
        void set(std::string_view keyUtf8, std::string_view valueUtf8);

      private:
        struct LoweredQuery {
            std::u32string_view text;
        };

        struct Hash {
            using is_transparent = void;

            static std::size_t hashText(std::u32string_view text, bool lowercase) noexcept;

            std::size_t operator()(const std::u32string& key) const noexcept {
                return hashText(key, false);
            }

            std::size_t operator()(LoweredQuery query) const noexcept {
                return hashText(query.text, true);
            }
        };

        struct Equal {
            using is_transparent = void;

            bool operator()(const std::u32string& lhs, const std::u32string& rhs) const noexcept {
                return lhs == rhs;
            }

            bool operator()(const std::u32string& stored, LoweredQuery query) const noexcept;
            bool operator()(LoweredQuery query, const std::u32string& stored) const noexcept {
                return (*this)(stored, query);
            }
        };

        // Go: map[string]string, keyed by code points. Stored keys stay verbatim
        // like Go's map literal; only lowercase keys match a lookup.
        std::unordered_map<std::u32string, std::u32string, Hash, Equal> table_;
        // Sorted copy of the stored keys for O(log N) prefix checks.
        std::vector<std::u32string> sortedKeys_;
    };

} // namespace lotus

#endif // _LOTUS_MACRO_TABLE_H_
