/*
 * SPDX-FileCopyrightText: 2018 Luong Thanh Lam <ltlam93@gmail.com>
 * SPDX-FileCopyrightText: 2026 Nguyen Hoang Ky <nhktmdzhg@gmail.com>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file macro_table.cpp
 * @brief Implementation of the text macro expansion table.
 */
#include "macro_table.h"

#include "case_map.h"
#include "utf8.h"

#include <algorithm>
#include <cstdint>

namespace lotus {

    namespace {
        int compareKeyToLowerPrefix(std::u32string_view key, std::u32string_view prefix) noexcept {
            const std::size_t common = std::min(key.size(), prefix.size());
            for (std::size_t i = 0; i < common; ++i) {
                const char32_t prefixChar = case_map::toLower(prefix[i]);
                if (key[i] < prefixChar) {
                    return -1;
                }
                if (key[i] > prefixChar) {
                    return 1;
                }
            }
            return key.size() < prefix.size() ? -1 : 0;
        }

        bool startsWithLowerPrefix(std::u32string_view key, std::u32string_view prefix) noexcept {
            if (key.size() < prefix.size()) {
                return false;
            }
            for (std::size_t i = 0; i < prefix.size(); ++i) {
                if (key[i] != case_map::toLower(prefix[i])) {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    std::size_t MacroTable::Hash::hashText(std::u32string_view text, bool lowercase) noexcept {
        std::uint64_t hash = 1469598103934665603ULL;
        for (char32_t codePoint : text) {
            if (lowercase) {
                codePoint = case_map::toLower(codePoint);
            }
            hash ^= static_cast<std::uint64_t>(codePoint);
            hash *= 1099511628211ULL;
        }
        hash ^= hash >> 33U;
        hash *= 0xff51afd7ed558ccdULL;
        hash ^= hash >> 33U;
        return static_cast<std::size_t>(hash);
    }

    bool MacroTable::Equal::operator()(const std::u32string& stored, LoweredQuery query) const noexcept {
        if (stored.size() != query.text.size()) {
            return false;
        }
        for (std::size_t i = 0; i < stored.size(); ++i) {
            if (stored[i] != case_map::toLower(query.text[i])) {
                return false;
            }
        }
        return true;
    }

    bool MacroTable::empty() const {
        return table_.empty();
    }

    std::optional<std::u32string_view> MacroTable::get(std::u32string_view key) const {
        if (key.empty() || empty()) {
            return std::nullopt;
        }
        const auto found = table_.find(LoweredQuery{key});
        if (found == table_.end()) {
            return std::nullopt;
        }
        return found->second;
    }

    bool MacroTable::hasPrefix(std::u32string_view prefix) const {
        if (prefix.empty() || empty()) {
            return false;
        }
        const auto it = std::lower_bound(sortedKeys_.begin(), sortedKeys_.end(), prefix,
                                         [](const std::u32string& key, std::u32string_view queryPrefix) {
                                             return compareKeyToLowerPrefix(key, queryPrefix) < 0;
                                         });
        return it != sortedKeys_.end() && startsWithLowerPrefix(*it, prefix);
    }

    void MacroTable::set(std::string_view keyUtf8, std::string_view valueUtf8) {
        std::u32string decodedKey = utf8::decode(keyUtf8);
        const bool existed = table_.find(decodedKey) != table_.end();
        table_.insert_or_assign(decodedKey, utf8::decode(valueUtf8));
        if (!existed) {
            const auto pos = std::lower_bound(sortedKeys_.begin(), sortedKeys_.end(), decodedKey);
            sortedKeys_.insert(pos, std::move(decodedKey));
        }
    }

} // namespace lotus
