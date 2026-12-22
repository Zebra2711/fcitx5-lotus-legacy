/*
 * SPDX-FileCopyrightText: 2026 Zebra2711
 * SPDX-FileCopyrightText: 2026 Nguyen Hoang Ky <nhktmdzhg@gmail.com>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "lotus-wlr-virtual-keyboard.h"
#include "common-fd-guard.h"
#include "lotus-log.h"
#include "lotus-utils.h"

#include <atomic>
#include <fcitx-utils/utf8.h>

#include <algorithm>
#include <array>
#include <utility>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include "virtual-keyboard-unstable-v1-client-protocol.h"

namespace fcitx {
    void WlDisplayDeleter::operator()(wl_display* display) const noexcept {
        if (display != nullptr) {
            wl_display_disconnect(display);
        }
    }

    void WlRegistryDeleter::operator()(wl_registry* registry) const noexcept {
        if (registry != nullptr) {
            wl_registry_destroy(registry);
        }
    }

    void WlSeatDeleter::operator()(wl_seat* seat) const noexcept {
        if (seat != nullptr) {
            wl_seat_destroy(seat);
        }
    }

    void WlKeyboardDeleter::operator()(wl_keyboard* keyboard) const noexcept {
        if (keyboard != nullptr) {
            wl_keyboard_destroy(keyboard);
        }
    }

    void ZwpVirtualKeyboardManagerDeleter::operator()(zwp_virtual_keyboard_manager_v1* manager) const noexcept {
        if (manager != nullptr) {
            zwp_virtual_keyboard_manager_v1_destroy(manager);
        }
    }

    void ZwpVirtualKeyboardDeleter::operator()(zwp_virtual_keyboard_v1* keyboard) const noexcept {
        if (keyboard != nullptr) {
            zwp_virtual_keyboard_v1_destroy(keyboard);
        }
    }

    namespace {
        // Linux evdev codes for the printable section of a PC keyboard. Chromium may
        // fall back to a key's physical meaning even when its keysym is printable.
        // Never put literal text on Escape, Backspace, Tab, Enter, or modifier codes.
        constexpr auto kTextKeys = std::to_array<uint32_t>({
            2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
            30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 57,
        });

        struct RegistryData {
            wl_seat*                         seat    = nullptr;
            zwp_virtual_keyboard_manager_v1* manager = nullptr;
        };

        void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t /*version*/) {
            auto* d = static_cast<RegistryData*>(data);
            if (std::strcmp(interface, wl_seat_interface.name) == 0) {
                if (d->seat == nullptr) {
                    d->seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
                }
            } else if (std::strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name) == 0 && d->manager == nullptr) {
                d->manager = static_cast<zwp_virtual_keyboard_manager_v1*>(wl_registry_bind(registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1));
            }
        }

        void                       registryGlobalRemove(void* /*data*/, wl_registry* /*registry*/, uint32_t /*name*/) {}

        const wl_registry_listener kRegistryListener = {.global = registryGlobal, .global_remove = registryGlobalRemove};

        int                        createMemfd(const char* name) {
#ifdef SYS_memfd_create
            int fd = static_cast<int>(syscall(SYS_memfd_create, name, 1 /* MFD_CLOEXEC */));
            if (fd >= 0) {
                return fd;
            }
#endif
            auto path  = std::to_array("/tmp/lotus-vk-keymap-XXXXXX");
            int  tmpFd = mkostemp(path.data(), O_CLOEXEC);
            if (tmpFd < 0) {
                return -1;
            }
            unlink(path.data());
            return tmpFd;
        }

        void appendXkbSymName(std::string& out, uint32_t cp) {
            if (cp == '\n' || cp == '\r') {
                out += "Return";
                return;
            }
            if (cp == '\t') {
                out += "Tab";
                return;
            }
            std::array<char, 16> buf{};
            if (cp <= 0xFFFF) {
                std::snprintf(buf.data(), buf.size(), "U%04X", cp);
            } else {
                std::snprintf(buf.data(), buf.size(), "U%08X", cp);
            }
            out += buf.data();
        }

        // Long commits need more uploads than the normal text+restore pair. Reuse a
        // small set of memfds rather than keeping one per chunk alive forever.
        constexpr size_t kMaxKeymapFds = 8;

        // These events belong to a wl_keyboard we only use to read the seat keymap.
        void ignoreKeyboardEnter(void* /*data*/, wl_keyboard* /*keyboard*/, uint32_t /*serial*/, wl_surface* /*surface*/, wl_array* /*keys*/) {}

        void ignoreKeyboardLeave(void* /*data*/, wl_keyboard* /*keyboard*/, uint32_t /*serial*/, wl_surface* /*surface*/) {}

        void ignoreKeyboardKey(void* /*data*/, wl_keyboard* /*keyboard*/, uint32_t /*serial*/, uint32_t /*time*/, uint32_t /*key*/, uint32_t /*state*/) {}

        void ignoreKeyboardModifiers(void* /*data*/, wl_keyboard* /*keyboard*/, uint32_t /*serial*/, uint32_t /*depressed*/, uint32_t /*latched*/, uint32_t /*locked*/,
                                     uint32_t /*group*/) {}

        void ignoreKeyboardRepeatInfo(void* /*data*/, wl_keyboard* /*keyboard*/, int32_t /*rate*/, int32_t /*delay*/) {}

        constexpr std::string_view kCustomKeymapName = "lotus-wlr-virtual-keyboard";
        constexpr std::string_view kMergedTypeName    = "LOTUS_VK_LITERAL";

        // Static text keymap covers ASCII, Vietnamese precomposed/decomposed letters,
        // and the Smooth anchor. Unsupported code points fall back to the temporary
        // per-burst keymap path.
        constexpr size_t   kStaticTextCapacity = 512;
        constexpr size_t   kStaticSlotLimit    = 0x2100;
        constexpr uint16_t kStaticSlotNone     = 0xFFFF;

        struct StaticTextTable {
            std::array<uint32_t, kStaticTextCapacity> codePoints{};
            std::array<uint16_t, kStaticSlotLimit>    slots{};
            size_t                                    count = 0;

            StaticTextTable() {
                slots.fill(kStaticSlotNone);
                const auto add = [this](uint32_t cp) {
                    if (cp >= slots.size() || slots[cp] != kStaticSlotNone || count >= codePoints.size()) {
                        return;
                    }
                    slots[cp]    = static_cast<uint16_t>(count);
                    codePoints[count++] = cp;
                };
                add('\t');
                add('\n');
                add('\r');
                for (uint32_t cp = 0x20; cp <= 0x7E; ++cp) {
                    add(cp);
                }
                for (uint32_t cp = 0xC0; cp <= 0xFF; ++cp) {
                    if (cp != 0xD7 && cp != 0xF7) {
                        add(cp);
                    }
                }
                for (uint32_t cp = 0x100; cp <= 0x17F; ++cp) {
                    add(cp);
                }
                add(0x1A0);
                add(0x1A1);
                add(0x1AF);
                add(0x1B0);
                add(0x300);
                add(0x301);
                add(0x303);
                add(0x309);
                add(0x323);
                for (uint32_t cp = 0x1EA0; cp <= 0x1EF9; ++cp) {
                    add(cp);
                }
                add(kDotAnchorCodePoint);
            }

            [[nodiscard]] int slotFor(uint32_t cp) const {
                if (cp >= slots.size() || slots[cp] == kStaticSlotNone) {
                    return -1;
                }
                return slots[cp];
            }
        };

        const StaticTextTable& staticTextTable() {
            static const StaticTextTable table;
            return table;
        }
    } // namespace

    LotusWlrVirtualKeyboard& LotusWlrVirtualKeyboard::instance() {
        static LotusWlrVirtualKeyboard k;
        return k;
    }

    LotusWlrVirtualKeyboard::~LotusWlrVirtualKeyboard() {
        cancelPendingTasks();
        disconnect();
    }

    void LotusWlrVirtualKeyboard::disconnect() {
        // Proxies first, then the display that owns the underlying connection.
        keyboard_.reset();
        keymapObserver_.reset();
        keymapSet_          = false;
        keymapIsCompositor_ = false;
        keymapIsMerged_     = false;
        compositorKeymap_.clear();
        mergedKeymap_.clear();
        mergedTextXkbBase_ = 0;
        mergedTextCount_   = 0;
        mergedKeymapValid_ = false;
        resetKeymapFds();
        manager_.reset();
        seat_.reset();
        registry_.reset();
        display_.reset();
    }

    bool LotusWlrVirtualKeyboard::probe() {
        if (display_) {
            return manager_ != nullptr && seat_ != nullptr;
        }
        display_.reset(wl_display_connect(nullptr));
        if (!display_) {
            return false;
        }
        registry_.reset(wl_display_get_registry(display_.get()));
        RegistryData data; // Non-owning: the proxies move into the members below.
        wl_registry_add_listener(registry_.get(), &kRegistryListener, &data);
        if (wl_display_roundtrip(display_.get()) < 0) {
            disconnect();
            return false;
        }
        seat_.reset(data.seat);
        manager_.reset(data.manager);
        if (!seat_ || !manager_) {
            disconnect();
            return false;
        }
        return true;
    }

    bool LotusWlrVirtualKeyboard::ensureDevice() {
        if (keyboard_) {
            return true;
        }
        if (!probe()) {
            return false;
        }
        watchCompositorKeymap();
        keyboard_.reset(zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(manager_.get(), seat_.get()));
        if (!keyboard_ || wl_display_roundtrip(display_.get()) < 0) {
            disconnect();
            return false;
        }
        return true;
    }

    bool LotusWlrVirtualKeyboard::available() {
        std::scoped_lock lock(deviceMutex_);
        if (probed_) {
            return supported_;
        }
        probed_ = true;
        if (getEnv("WAYLAND_DISPLAY").empty()) {
            supported_ = false;
            LOTUS_INFO("no WAYLAND_DISPLAY, wlr virtual keyboard unavailable, using uinput");
            return supported_;
        }
        supported_ = probe();
        if (supported_) {
            LOTUS_INFO("compositor supports zwp_virtual_keyboard_v1, using the wlr virtual keyboard");
        } else {
            LOTUS_INFO("compositor has no zwp_virtual_keyboard_v1, using uinput");
        }
        return supported_;
    }

    int LotusWlrVirtualKeyboard::keymapFdForUpload() {
        // Every upload needs its own fd: the compositor may not have read the
        // previous one yet, and all requests are batched into a single flush.
        if (keymapFdSlot_ >= keymapFds_.size() && keymapFds_.size() >= kMaxKeymapFds) {
            // Extremely long commits only: drain the batch so the slots are reusable.
            if (wl_display_roundtrip(display_.get()) < 0) {
                return -1;
            }
            keymapFdSlot_ = 0;
        }
        if (keymapFdSlot_ < keymapFds_.size()) {
            return keymapFds_[keymapFdSlot_++].get();
        }
        FdGuard fd(createMemfd("lotus-wlr-virtual-keyboard-keymap"));
        if (!fd.isValid()) {
            return -1;
        }
        keymapFds_.push_back(std::move(fd));
        ++keymapFdSlot_;
        return keymapFds_.back().get();
    }

    void LotusWlrVirtualKeyboard::resetKeymapFds() {
        keymapFds_.clear();
        compositorKeymapFd_.reset();
        keymapFdSlot_           = 0;
        compositorKeymapCached_ = false;
        modifiersApplied_       = false;
        appliedLockedMods_      = 0;
    }

    bool LotusWlrVirtualKeyboard::writeKeymapToFd(int fd, std::string_view keymap) {
        const auto size = static_cast<size_t>(keymap.size() + 1);
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            return false;
        }
        size_t written = 0;
        while (written < keymap.size()) {
            const ssize_t w = pwrite(fd, keymap.data() + written, keymap.size() - written, static_cast<off_t>(written)); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            if (w < 0 && errno == EINTR) {
                continue;
            }
            if (w <= 0) {
                return false;
            }
            written += static_cast<size_t>(w);
        }
        const char terminator = '\0';
        for (;;) {
            const ssize_t w = pwrite(fd, &terminator, 1, static_cast<off_t>(keymap.size()));
            if (w == 1) {
                return true;
            }
            if (w < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
    }

    bool LotusWlrVirtualKeyboard::uploadKeymapBytes(std::string_view keymap) {
        const int fd = keymapFdForUpload();
        if (fd < 0) {
            LOTUS_ERROR("wlr-virtual-keyboard: memfd_create failed");
            return false;
        }
        if (!writeKeymapToFd(fd, keymap)) {
            return false;
        }
        // The received fd shares this open file description, so a compositor
        // that reads instead of preads may have advanced the offset.
        lseek(fd, 0, SEEK_SET);
        zwp_virtual_keyboard_v1_keymap(keyboard_.get(), WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, static_cast<uint32_t>(keymap.size() + 1));
        keymapSet_ = true;
        // The caller batches the actual key events and drains the connection once.
        return true;
    }

    bool LotusWlrVirtualKeyboard::uploadKeymap(const uint32_t* cps, size_t n) {
        if (n > kTextKeys.size()) {
            return false;
        }
        const uint32_t maxXkb = std::max(kTextKeys.back() + 8U, KEY_DELETE + 8U);
        std::string    keycodes;
        std::string    symbols;
        keycodes.reserve(128 + (n * 24));
        symbols.reserve(160 + (n * 40));
        keycodes += "    <BKSP> = ";
        keycodes += std::to_string(KEY_BACKSPACE + 8U);
        keycodes += ";\n    <LFSH> = ";
        keycodes += std::to_string(KEY_LEFTSHIFT + 8U);
        keycodes += ";\n    <CAPS> = ";
        keycodes += std::to_string(KEY_CAPSLOCK + 8U);
        keycodes += ";\n    <LEFT> = ";
        keycodes += std::to_string(KEY_LEFT + 8U);
        keycodes += ";\n    <DELE> = ";
        keycodes += std::to_string(KEY_DELETE + 8U);
        keycodes += ";\n";
        symbols += "    key <BKSP> { [ BackSpace ] };\n";
        symbols += "    key <LFSH> { [ Shift_L ] };\n";
        symbols += "    key <CAPS> { [ Caps_Lock ] };\n";
        symbols += "    key <LEFT> { [ Left ] };\n";
        symbols += "    key <DELE> { [ Delete ] };\n";
        symbols += "    modifier_map Shift { <LFSH> };\n";
        symbols += "    modifier_map Lock { <CAPS> };\n";
        for (size_t i = 0; i < n; ++i) {
            const uint32_t xkb = kTextKeys[i] + 8U; // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            keycodes += "    <K";
            if (i < 10) {
                keycodes += '0';
            }
            keycodes += std::to_string(i);
            keycodes += "> = ";
            keycodes += std::to_string(xkb);
            keycodes += ";\n";
            symbols += "    key <K";
            if (i < 10) {
                symbols += '0';
            }
            symbols += std::to_string(i);
            // Consume Shift and Lock in LOTUS_LITERAL so libxkbcommon never auto-capitalizes
            // injected lowercase symbols when CapsLock is active on the seat.
            symbols += "> { type = \"LOTUS_LITERAL\", [ ";
            const uint32_t cp = cps[i]; // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            appendXkbSymName(symbols, cp);
            symbols += " ] };\n";
        }

        std::string keymap;
        keymap.reserve(512 + keycodes.size() + symbols.size());
        keymap += "xkb_keymap {\n";
        keymap += "xkb_keycodes \"lotus-wlr-virtual-keyboard\" {\n";
        keymap += "    minimum = 8;\n";
        keymap += "    maximum = ";
        keymap += std::to_string(maxXkb);
        keymap += ";\n";
        keymap += keycodes;
        keymap += "};\n";
        keymap += "xkb_types \"complete\" {\n";
        keymap += "    include \"complete\"\n";
        keymap += "    type \"LOTUS_LITERAL\" {\n";
        keymap += "        modifiers = Shift + Lock;\n";
        keymap += "        map[Shift] = Level1;\n";
        keymap += "        map[Lock] = Level1;\n";
        keymap += "        map[Shift+Lock] = Level1;\n";
        keymap += "        level_name[Level1] = \"Base\";\n";
        keymap += "    };\n";
        keymap += "};\n";
        keymap += "xkb_compatibility \"complete\" { include \"complete\" };\n";
        keymap += "xkb_symbols \"lotus_vk\" {\n";
        keymap += "    name[Group1] = \"lotus-wlr-virtual-keyboard\";\n";
        keymap += symbols;
        keymap += "};\n";
        keymap += "};\n";

        if (!uploadKeymapBytes(keymap)) {
            return false;
        }
        keymapIsCompositor_ = false;
        keymapIsMerged_     = false;
        modifiersApplied_   = false;
        return true;
    }

    bool LotusWlrVirtualKeyboard::buildMergedKeymap() {
        if (compositorKeymap_.empty() || compositorKeymap_.find(kMergedTypeName) != std::string::npos) {
            return false;
        }

        const auto sectionEnd = [this](std::string_view header) -> size_t {
            const size_t start = compositorKeymap_.find(header);
            if (start == std::string::npos) {
                return std::string::npos;
            }
            return compositorKeymap_.find("\n};", start);
        };

        const size_t keycodesEnd = sectionEnd("xkb_keycodes");
        const size_t typesEnd    = sectionEnd("xkb_types");
        const size_t symbolsEnd  = sectionEnd("xkb_symbols");
        if (keycodesEnd == std::string::npos || typesEnd == std::string::npos || symbolsEnd == std::string::npos || keycodesEnd >= typesEnd || typesEnd >= symbolsEnd) {
            return false;
        }

        const size_t maxKeyword = compositorKeymap_.find("maximum", compositorKeymap_.find("xkb_keycodes"));
        if (maxKeyword == std::string::npos || maxKeyword >= keycodesEnd) {
            return false;
        }
        const size_t eq = compositorKeymap_.find('=', maxKeyword);
        if (eq == std::string::npos || eq >= keycodesEnd) {
            return false;
        }
        size_t maxBegin = eq + 1;
        while (maxBegin < keycodesEnd && (compositorKeymap_[maxBegin] == ' ' || compositorKeymap_[maxBegin] == '\t')) {
            ++maxBegin;
        }
        size_t maxEnd = maxBegin;
        uint64_t existingMax = 0;
        while (maxEnd < keycodesEnd && compositorKeymap_[maxEnd] >= '0' && compositorKeymap_[maxEnd] <= '9') {
            existingMax = existingMax * 10U + static_cast<uint64_t>(compositorKeymap_[maxEnd] - '0');
            if (existingMax > 0xFFFFFFF0ULL) {
                return false;
            }
            ++maxEnd;
        }
        if (maxEnd == maxBegin) {
            return false;
        }

        const auto&  table = staticTextTable();
        const uint64_t base = std::max<uint64_t>(1024U, existingMax + 1U);
        if (table.count == 0 || base + table.count - 1U > 0xFFFFFFF0ULL) {
            return false;
        }

        std::string keycodeDecls;
        std::string symbolDecls;
        keycodeDecls.reserve(table.count * 24U);
        symbolDecls.reserve(table.count * 80U);
        for (size_t i = 0; i < table.count; ++i) {
            const std::string index = std::to_string(i);
            const auto        pad   = index.size() < 3U ? std::string(3U - index.size(), '0') : std::string();
            keycodeDecls += "\t<L";
            keycodeDecls += pad;
            keycodeDecls += index;
            keycodeDecls += "> = ";
            keycodeDecls += std::to_string(base + i);
            keycodeDecls += ";\n";

            symbolDecls += "\tkey <L";
            symbolDecls += pad;
            symbolDecls += index;
            symbolDecls += "> { type = \"";
            symbolDecls += kMergedTypeName;
            symbolDecls += "\", [ ";
            appendXkbSymName(symbolDecls, table.codePoints[i]); // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
            symbolDecls += " ] };\n";
        }

        constexpr std::string_view literalType =
            "\n\ttype \"LOTUS_VK_LITERAL\" {\n"
            "\t\tmodifiers = Shift + Lock;\n"
            "\t\tmap[Shift] = Level1;\n"
            "\t\tmap[Lock] = Level1;\n"
            "\t\tmap[Shift+Lock] = Level1;\n"
            "\t\tlevel_name[Level1] = \"Base\";\n"
            "\t};\n";

        std::string out;
        out.reserve(compositorKeymap_.size() + keycodeDecls.size() + symbolDecls.size() + literalType.size() + 64U);
        const auto appendRange = [&out, this](size_t from, size_t to) { out.append(compositorKeymap_, from, to - from); };

        size_t cursor = 0;
        appendRange(cursor, maxBegin);
        out += std::to_string(base + table.count - 1U);
        cursor = maxEnd;
        appendRange(cursor, keycodesEnd);
        out += keycodeDecls;
        cursor = keycodesEnd;
        appendRange(cursor, typesEnd);
        out += literalType;
        cursor = typesEnd;
        appendRange(cursor, symbolsEnd);
        out += symbolDecls;
        cursor = symbolsEnd;
        appendRange(cursor, compositorKeymap_.size());

        mergedKeymap_      = std::move(out);
        mergedTextXkbBase_ = static_cast<uint32_t>(base);
        mergedTextCount_   = table.count;
        mergedKeymapValid_ = true;
        return true;
    }

    bool LotusWlrVirtualKeyboard::uploadMergedKeymap() {
        if (!mergedKeymapValid_ && !buildMergedKeymap()) {
            return false;
        }
        if (!uploadKeymapBytes(mergedKeymap_)) {
            return false;
        }
        keymapIsCompositor_ = false;
        keymapIsMerged_     = true;
        modifiersApplied_   = false;
        return true;
    }

    bool LotusWlrVirtualKeyboard::restoreBaseKeymap(bool allowMergedKeymap) {
        if (allowMergedKeymap && !compositorKeymap_.empty()) {
            if (!mergedKeymapValid_ && !buildMergedKeymap()) {
                return restoreCompositorKeymap();
            }
            if (uploadMergedKeymap()) {
                return true;
            }
        }
        return restoreCompositorKeymap();
    }

    bool LotusWlrVirtualKeyboard::restoreCompositorKeymap() {
        if (compositorKeymap_.empty()) {
            return false;
        }
        if (keymapIsCompositor_ && keymapSet_) {
            return true;
        }
        // The compositor keymap is much larger than our text keymap. Keep its
        // bytes in a dedicated memfd so an unload only re-sends the fd instead
        // of copying the whole keymap again.
        if (!compositorKeymapFd_.isValid()) {
            compositorKeymapFd_.reset(createMemfd("lotus-wlr-virtual-keyboard-compositor"));
            if (!compositorKeymapFd_.isValid()) {
                LOTUS_ERROR("wlr-virtual-keyboard: compositor keymap memfd_create failed");
                return false;
            }
            compositorKeymapCached_ = false;
        }
        if (!compositorKeymapCached_) {
            if (!writeKeymapToFd(compositorKeymapFd_.get(), compositorKeymap_)) {
                return false;
            }
            compositorKeymapCached_ = true;
        }
        lseek(compositorKeymapFd_.get(), 0, SEEK_SET);
        zwp_virtual_keyboard_v1_keymap(keyboard_.get(), WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, compositorKeymapFd_.get(), static_cast<uint32_t>(compositorKeymap_.size() + 1));
        keymapSet_          = true;
        keymapIsCompositor_ = true;
        keymapIsMerged_     = false;
        modifiersApplied_   = false;
        return true;
    }

    void LotusWlrVirtualKeyboard::watchCompositorKeymap() {
        if (keymapObserver_ || !seat_) {
            return;
        }
        keymapObserver_.reset(wl_seat_get_keyboard(seat_.get()));
        if (!keymapObserver_) {
            return;
        }
        static const wl_keyboard_listener listener = {
            .keymap      = &LotusWlrVirtualKeyboard::compositorKeymap,
            .enter       = ignoreKeyboardEnter,
            .leave       = ignoreKeyboardLeave,
            .key         = ignoreKeyboardKey,
            .modifiers   = ignoreKeyboardModifiers,
            .repeat_info = ignoreKeyboardRepeatInfo,
        };
        wl_keyboard_add_listener(keymapObserver_.get(), &listener, this);
        // The compositor sends the active keyboard's keymap as soon as the resource is created.
        wl_display_roundtrip(display_.get());
    }

    void LotusWlrVirtualKeyboard::storeCompositorKeymap(uint32_t format, int fd, uint32_t size) {
        // The fd belongs to this event; the client closes it.
        FdGuard guard(fd);
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0) {
            return;
        }
        std::string data(size, '\0');
        uint32_t    total = 0;
        while (total < size) {
            const ssize_t r = pread(guard.get(), data.data() + total, size - total, total); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return;
            }
            if (r == 0) {
                break;
            }
            total += static_cast<uint32_t>(r);
        }
        size_t len = total;
        while (len > 0 && data[len - 1] == '\0') {
            --len;
        }
        if (len == 0) {
            return;
        }
        // Our own keymaps are echoed back whenever the virtual keyboard owns the
        // seat; only remember keymaps that belong to the real keyboards.
        const std::string_view received(data.data(), len);
        if (received.find(kCustomKeymapName) != std::string_view::npos || received.find(kMergedTypeName) != std::string_view::npos) {
            return;
        }
        const std::string_view keymap(data.data(), len);
        // Keymaps from other virtual keyboards (wtype, ydotool) have no standard letter keys.
        if (keymap.find("<AC01>") == std::string_view::npos) {
            return;
        }
        if (keymap == compositorKeymap_) {
            return;
        }
        compositorKeymap_.assign(keymap);
        compositorKeymapCached_ = false;
        keymapIsCompositor_     = false;
        keymapIsMerged_         = false;
        mergedKeymap_.clear();
        mergedTextXkbBase_ = 0;
        mergedTextCount_   = 0;
        mergedKeymapValid_ = false;
        modifiersApplied_  = false;
    }

    void LotusWlrVirtualKeyboard::compositorKeymap(void* data, wl_keyboard* /*keyboard*/, uint32_t format, int32_t fd, uint32_t size) {
        static_cast<LotusWlrVirtualKeyboard*>(data)->storeCompositorKeymap(format, fd, size);
    }

    void LotusWlrVirtualKeyboard::tap(uint32_t evdevKey, bool track) {
        noteBackendInjection();
        if (track) {
            echo_.emplace_back(evdevKey + 8U, time_);
        }
        zwp_virtual_keyboard_v1_key(keyboard_.get(), time_++, evdevKey, WL_KEYBOARD_KEY_STATE_PRESSED);
        zwp_virtual_keyboard_v1_key(keyboard_.get(), time_++, evdevKey, WL_KEYBOARD_KEY_STATE_RELEASED);
    }

    void LotusWlrVirtualKeyboard::tapTextSlot(size_t slot, bool track) {
        if (slot >= mergedTextCount_ || mergedTextXkbBase_ == 0) {
            return;
        }
        tap(mergedTextXkbBase_ + static_cast<uint32_t>(slot) - 8U, track);
    }

    void LotusWlrVirtualKeyboard::applyLockedModifiers(std::optional<uint32_t> lockedMods) {
        if (!keyboard_ || !keymapSet_ || !lockedMods.has_value()) {
            return;
        }
        if (modifiersApplied_ && appliedLockedMods_ == *lockedMods) {
            return;
        }
        zwp_virtual_keyboard_v1_modifiers(keyboard_.get(), 0, 0, *lockedMods, 0);
        appliedLockedMods_ = *lockedMods;
        modifiersApplied_  = true;
    }

    bool LotusWlrVirtualKeyboard::consumeEcho(uint32_t code, uint32_t time) {
        std::scoped_lock lock(deviceMutex_);
        for (auto it = echo_.begin(); it != echo_.end(); ++it) {
            if (it->first == code && it->second == time) {
                echo_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool LotusWlrVirtualKeyboard::emit(int backspaces, std::string_view utf8, bool trackEcho, bool anchorDot, std::optional<uint32_t> lockedMods,
                                       bool allowMergedKeymap) {
        return emitImpl(backspaces, utf8, trackEcho, anchorDot, lockedMods, allowMergedKeymap);
    }

    bool LotusWlrVirtualKeyboard::emitImpl(int count, std::string_view utf8, bool trackEcho, bool anchorDot, std::optional<uint32_t> lockedMods,
                                          bool allowMergedKeymap) {
        count = std::max(count, 0);
        std::vector<uint32_t> cps;
        if (!utf8.empty()) {
            if (!utf8::validate(utf8)) {
                LOTUS_ERROR("wlr-virtual-keyboard: invalid UTF-8");
                return false;
            }
            for (auto cp : utf8::MakeUTF8CharRange(utf8)) {
                cps.push_back(static_cast<uint32_t>(cp));
            }
        }
        if (count == 0 && cps.empty()) {
            return true;
        }
        bool anchored = false;
        if (anchorDot && !cps.empty() && cps.size() < kTextKeys.size()) {
            cps.insert(cps.begin(), kDotAnchorCodePoint);
            anchored = true;
        }
        std::scoped_lock lock(deviceMutex_);
        if (!ensureDevice()) {
            return false;
        }
        keymapFdSlot_ = 0;
        injecting_.store(true, std::memory_order_release);
        if (echo_.size() > 512) {
            echo_.clear();
        }

        const auto& table = staticTextTable();
        bool        useMerged = allowMergedKeymap && !compositorKeymap_.empty();
        if (useMerged) {
            for (const uint32_t cp : cps) {
                if (table.slotFor(cp) < 0) {
                    useMerged = false;
                    break;
                }
            }
            if (useMerged && anchorDot && table.slotFor(kDotAnchorCodePoint) < 0) {
                useMerged = false;
            }
            if (useMerged && !mergedKeymapValid_) {
                useMerged = buildMergedKeymap();
            }
            if (useMerged && !keymapIsMerged_) {
                useMerged = uploadMergedKeymap();
            }
        }

        bool ok = true;
        if (useMerged) {
            // The persistent merged keymap already contains the physical layout and all
            // static text slots, so the whole burst is one batch and one final drain.
            applyLockedModifiers(lockedMods);
            if (anchorDot) {
                const int anchorSlot = table.slotFor(kDotAnchorCodePoint);
                if (anchorSlot >= 0) {
                    // Wayland keeps request order; the final drain releases the anchor
                    // before the backspaces without a separate roundtrip.
                    tapTextSlot(static_cast<size_t>(anchorSlot), trackEcho);
                } else {
                    ok = false;
                }
            }
            if (ok) {
                for (int i = 0; i < count; ++i) {
                    tap(KEY_BACKSPACE, trackEcho);
                }
                const size_t start = anchored ? 1U : 0U;
                for (size_t i = start; i < cps.size(); ++i) {
                    const int slot = table.slotFor(cps[i]); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                    if (slot < 0) {
                        ok = false;
                        break;
                    }
                    tapTextSlot(static_cast<size_t>(slot), trackEcho);
                }
            }
            if (wl_display_roundtrip(display_.get()) < 0) {
                ok = false;
            }
            keymapFdSlot_ = 0;
            injecting_.store(false, std::memory_order_release);
            if (!ok) {
                echo_.clear();
                LOTUS_ERROR("wlr-virtual-keyboard: merged keymap burst failed");
            }
            return ok;
        }

        // Fallback for unsupported code points or when the compositor keymap was not
        // observed yet: keep the temporary per-burst keymap path.
        if (anchorDot && !anchored) {
            const std::array<uint32_t, 1> anchor{kDotAnchorCodePoint};
            ok = uploadKeymap(anchor.data(), anchor.size());
            if (ok) {
                applyLockedModifiers(lockedMods);
                tap(kTextKeys[0], trackEcho);
                wl_display_roundtrip(display_.get());
            }
        }
        // Wayland processes requests from one client in order, so the keymap
        // upload, the movement/text keys and the final restore can travel in a
        // single batch. Only the final drain needs a roundtrip.
        const auto moveKeys = [&] {
            if (anchored) {
                tap(kTextKeys[0], trackEcho);
                wl_display_roundtrip(display_.get());
            }
            for (int i = 0; i < count; ++i) {
                tap(KEY_BACKSPACE, trackEcho);
            }
        };
        size_t pos = 0;
        if (cps.empty()) {
            // Movement-only bursts stay on the base keymap so its xkb state is not recreated.
            if (!restoreBaseKeymap(allowMergedKeymap)) {
                ok = uploadKeymap(nullptr, 0);
            }
            if (ok) {
                applyLockedModifiers(lockedMods);
                moveKeys();
            }
        } else {
            bool first = true;
            while (ok && (first || pos < cps.size())) {
                const size_t n = std::min(kTextKeys.size(), cps.size() - pos);
                ok             = uploadKeymap(cps.data() + pos, n); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                if (!ok) {
                    break;
                }
                applyLockedModifiers(lockedMods);
                if (first) {
                    moveKeys();
                    first = false;
                }
                for (size_t i = (anchored && pos == 0) ? 1 : 0; i < n; ++i) {
                    tap(kTextKeys[i], trackEcho); // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
                }
                // Drain key taps under the temporary keymap before overwriting it with
                // the next chunk or restoring the base keymap.
                if (wl_display_roundtrip(display_.get()) < 0) {
                    ok = false;
                    break;
                }
                pos += n;
            }
            // Always put the base keymap back, even when a later chunk
            // failed, so a broken burst cannot leave the text keymap behind.
            restoreBaseKeymap(allowMergedKeymap);
            applyLockedModifiers(lockedMods);
        }
        if (wl_display_roundtrip(display_.get()) < 0) {
            ok = false;
        }
        keymapFdSlot_ = 0;
        injecting_.store(false, std::memory_order_release);
        if (!ok) {
            echo_.clear();
            LOTUS_ERROR("wlr-virtual-keyboard: keymap upload failed");
        }
        return ok;
    }
} // namespace fcitx
