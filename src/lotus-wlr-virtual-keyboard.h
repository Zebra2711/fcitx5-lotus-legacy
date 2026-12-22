/*
 * SPDX-FileCopyrightText: 2026 Zebra2711
 * SPDX-FileCopyrightText: 2026 Nguyen Hoang Ky <nhktmdzhg@gmail.com>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file lotus-wlr-virtual-keyboard.h
 * @brief wlroots keyboard backend built on zwp_virtual_keyboard_v1.
 */

#ifndef _LOTUS_WLR_VIRTUAL_KEYBOARD_H_
#define _LOTUS_WLR_VIRTUAL_KEYBOARD_H_

#include "common-fd-guard.h"
#include "lotus-delayed-task-runner.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct wl_display;
struct wl_keyboard;
struct wl_registry;
struct wl_seat;
struct zwp_virtual_keyboard_manager_v1;
struct zwp_virtual_keyboard_v1;

namespace fcitx {

    /**
     * @brief Releases a Wayland display connection.
     */
    struct WlDisplayDeleter {
        /**
         * @brief Disconnects the display.
         * @param display Display to release, may be null.
         */
        void operator()(wl_display* display) const noexcept;
    };

    /**
     * @brief Releases a Wayland registry proxy.
     */
    struct WlRegistryDeleter {
        /**
         * @brief Destroys the registry proxy.
         * @param registry Registry to release, may be null.
         */
        void operator()(wl_registry* registry) const noexcept;
    };

    /**
     * @brief Releases a Wayland seat proxy.
     */
    struct WlSeatDeleter {
        /**
         * @brief Destroys the seat proxy.
         * @param seat Seat to release, may be null.
         */
        void operator()(wl_seat* seat) const noexcept;
    };

    /**
     * @brief Releases a wl_keyboard proxy.
     */
    struct WlKeyboardDeleter {
        /**
         * @brief Destroys the keyboard proxy.
         * @param keyboard Keyboard to release, may be null.
         */
        void operator()(wl_keyboard* keyboard) const noexcept;
    };

    /**
     * @brief Releases a zwp_virtual_keyboard_manager_v1 proxy.
     */
    struct ZwpVirtualKeyboardManagerDeleter {
        /**
         * @brief Destroys the manager proxy.
         * @param manager Manager to release, may be null.
         */
        void operator()(zwp_virtual_keyboard_manager_v1* manager) const noexcept;
    };

    /**
     * @brief Releases a zwp_virtual_keyboard_v1 proxy.
     */
    struct ZwpVirtualKeyboardDeleter {
        /**
         * @brief Destroys the virtual keyboard proxy.
         * @param keyboard Virtual keyboard to release, may be null.
         */
        void operator()(zwp_virtual_keyboard_v1* keyboard) const noexcept;
    };

    using WlDisplayPtr                 = std::unique_ptr<wl_display, WlDisplayDeleter>;                                      ///< Owning display
    using WlRegistryPtr                = std::unique_ptr<wl_registry, WlRegistryDeleter>;                                    ///< Owning registry
    using WlSeatPtr                    = std::unique_ptr<wl_seat, WlSeatDeleter>;                                            ///< Owning seat
    using WlKeyboardPtr                = std::unique_ptr<wl_keyboard, WlKeyboardDeleter>;                                    ///< Owning keymap observer
    using ZwpVirtualKeyboardManagerPtr = std::unique_ptr<zwp_virtual_keyboard_manager_v1, ZwpVirtualKeyboardManagerDeleter>; ///< Owning manager
    using ZwpVirtualKeyboardPtr        = std::unique_ptr<zwp_virtual_keyboard_v1, ZwpVirtualKeyboardDeleter>;                ///< Owning virtual keyboard

    /**
     * @brief Wayland zwp_virtual_keyboard_v1 helper.
     *
     * Sends BackSpace, Shift+Left and Unicode on one virtual-keyboard channel so the compositor preserves order.
     * Locked modifiers are re-applied with zwp_virtual_keyboard_v1_modifiers after a keymap change.
     *
     * A keymap swap can recreate the focused client's xkb state and silently drop locked modifiers such as NumLock.
     * The temporary keymap path remains only as a fallback for unknown code points or missing compositor keymaps.
     *
     * The text slots are merged into a persistent copy of the compositor keymap, so the compositor layout stays
     * usable and no keymap is uploaded or restored per burst. If a burst contains a code point outside the static
     * table, the compositor keymap is unavailable, or the client is Chromium/CEF/Electron (which drops keys whose
     * evdev code has no DomCode mapping, crbug 456218402), the temporary per-burst keymap path is used instead.
     * Keymap bytes live in reusable memfds.
     *
     * available() only looks for the manager global; the virtual keyboard device itself is created on the first
     * emit, so simply probing the compositor has no visible side effect.
     */
    class LOTUS_EXPORT LotusWlrVirtualKeyboard {
      public:
        static LotusWlrVirtualKeyboard& instance();

        bool                            emit(int backspaces, std::string_view utf8, bool trackEcho = true, bool anchorDot = false,
                                             std::optional<uint32_t> lockedMods = std::nullopt, bool allowMergedKeymap = true);
        [[nodiscard]] bool              injecting() const {
            return injecting_.load(std::memory_order_acquire);
        }
        bool consumeEcho(uint32_t code, uint32_t time);

        /**
         * @brief Hands a delayed task to the shared runner.
         * @param delayMs Delay in milliseconds.
         * @param task Task to run on the worker thread.
         */
        void runAfter(int delayMs, std::function<void()> task, int priority = 0, std::uint64_t coalesceKey = 0) {
            runner_.runAfter(delayMs, std::move(task), priority, coalesceKey);
        }

        /**
         * @brief Drops queued delayed tasks and joins the worker.
         */
        void cancelPendingTasks() {
            runner_.cancelPendingTasks();
        }

        /**
         * @brief Probes the compositor once for zwp_virtual_keyboard_manager_v1.
         * @return True when the compositor can take a virtual keyboard.
         */
        bool available();

        LotusWlrVirtualKeyboard(const LotusWlrVirtualKeyboard&)            = delete;
        LotusWlrVirtualKeyboard& operator=(const LotusWlrVirtualKeyboard&) = delete;
        LotusWlrVirtualKeyboard(LotusWlrVirtualKeyboard&&)                 = delete;
        LotusWlrVirtualKeyboard& operator=(LotusWlrVirtualKeyboard&&)      = delete;

      private:
        LotusWlrVirtualKeyboard() = default;
        ~LotusWlrVirtualKeyboard();

        bool                                      probe();
        bool                                      ensureDevice();
        bool                                      uploadKeymap(const uint32_t* cps, size_t n);
        bool                                      uploadKeymapBytes(std::string_view keymap);
        bool                                      uploadMergedKeymap();
        bool                                      buildMergedKeymap();
        bool                                      restoreBaseKeymap(bool allowMergedKeymap);
        bool                                      restoreCompositorKeymap();
        static bool                               writeKeymapToFd(int fd, std::string_view keymap);
        int                                       keymapFdForUpload();
        void                                      resetKeymapFds();
        void                                      watchCompositorKeymap();
        void                                      storeCompositorKeymap(uint32_t format, int fd, uint32_t size);
        static void                               compositorKeymap(void* data, wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size);
        void                                      tap(uint32_t evdevKey, bool track);
        void                                      tapTextSlot(size_t slot, bool track);
        void                                      applyLockedModifiers(std::optional<uint32_t> lockedMods);
        bool                                      emitImpl(int count, std::string_view utf8, bool trackEcho, bool anchorDot,
                                                           std::optional<uint32_t> lockedMods, bool allowMergedKeymap);
        void                                      disconnect();

        WlDisplayPtr                              display_;          ///< Display opened on the first probe
        WlRegistryPtr                             registry_;         ///< Registry of that display
        WlSeatPtr                                 seat_;             ///< Seat the virtual keyboard is bound to
        WlKeyboardPtr                             keymapObserver_;   ///< wl_keyboard used only to read the seat keymap
        ZwpVirtualKeyboardManagerPtr              manager_;          ///< Manager global of the compositor
        ZwpVirtualKeyboardPtr                     keyboard_;         ///< Virtual keyboard device, created on the first emit
        std::string                               compositorKeymap_; ///< Exact XKB_V1 keymap the compositor uses for the seat
        std::string                               mergedKeymap_;     ///< Persistent compositor keymap plus static text slots
        uint32_t                                  mergedTextXkbBase_ = 0; ///< First XKB keycode of the static text slots
        size_t                                    mergedTextCount_   = 0; ///< Number of static text slots in mergedKeymap_
        bool                                      mergedKeymapValid_ = false;
        std::vector<FdGuard>                      keymapFds_;        ///< Reusable memfds, one per in-flight custom upload
        size_t                                    keymapFdSlot_ = 0;
        FdGuard                                   compositorKeymapFd_;             ///< Memfd holding the cached compositor keymap
        bool                                      compositorKeymapCached_ = false; ///< Whole compositorKeymap_ already written to the fd
        bool                                      modifiersApplied_       = false; ///< Locked modifiers were sent after the last keymap upload
        uint32_t                                  appliedLockedMods_      = 0;     ///< Last locked modifier mask sent to the compositor
        uint32_t                                  time_                   = 1;
        std::atomic<bool>                         injecting_              = false;
        bool                                      probed_                 = false;
        bool                                      keymapSet_              = false;
        bool                                      keymapIsCompositor_     = false;
        bool                                      keymapIsMerged_         = false;
        bool                                      supported_              = false;
        std::deque<std::pair<uint32_t, uint32_t>> echo_;
        std::mutex                                deviceMutex_; ///< Serialises the Wayland device: all device, keymap and fd state below requires it

        LotusDelayedTaskRunner                    runner_; ///< Delivers the replacement pre/post delay off the main thread
    };

} // namespace fcitx

#endif
