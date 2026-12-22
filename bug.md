# Bug log — fcitx5-lotus (dev-up)

Reference code read while tracing the lost-character/race reports:

- wlroots `types/wlr_virtual_keyboard_v1.c`, `types/wlr_input_method_v2.c`, `types/seat/wlr_seat_keyboard.c`
- sway `sway/input/keyboard.c`, `sway/input/input-manager.c`
- Hyprland `src/protocols/InputMethodV2.cpp`, `src/managers/input/InputManager.cpp`
- umbriel `src/input/keyboard.cpp`, `src/input/text_input.cpp`
- fcitx5 `src/frontend/waylandim/waylandimserverv2.cpp`, `src/frontend/dbusfrontend/dbusfrontend.cpp`, `src/lib/fcitx/instance.cpp`, `src/lib/fcitx/surroundingtext.cpp`
- Chromium `ui/ozone/platform/wayland/host/zwp_text_input_v3.cc`, `wayland_input_method_context.cc`
- Firefox `widget/gtk/IMContextWrapper.*`, GTK `gtkimcontextwayland.c`

Compositor fact that drives the design: Hyprland (`shouldIgnoreVirtualKeyboard`), sway
(`keyboard_get_im_grab`) and umbriel (`InputMethodRelay::ownsKeyboard`) route keys from a
`zwp_virtual_keyboard_v1` whose Wayland client differs from the input-method client back into
the input method grab. Lotus opens its own `wl_display`, so its injected keys always echo into
fcitx5's waylandim and are forwarded through fcitx5's own virtual keyboard (or commit_string on
the same connection). Any ordering fix has to respect that two-client topology.

| # | Area / mode | Symptom | Root cause | Fix | Status |
|---|---|---|---|---|---|
| 1 | SurroundingText, all apps reporting `CapabilityFlag::SurroundingText` (Chromium, Firefox, GTK) | Typing fast / CPU 100% deletes or inserts the wrong range; field text becomes invalid | `handleSurroundingText` read `ic->surroundingText()` every key, but `deleteSurroundingText` + `commitString` never update fcitx's cache (`SurroundingText::deleteText` was unused and there is no insert API). Clients refresh surrounding text asynchronously, so the next key rebuilt the engine from stale text and sent a wrong `delete_surrounding_text` offset. | Added `LotusState::syncSurroundingEdit()` (`src/lotus-state.cpp:992`) which mirrors each delete/insert (diff edits, forwarded appends, backspace, `processNormalKey` commits/forwards) back into `ic->surroundingText()` via `setText()` with recomputed cursor. New test `test/surrounding-text-stale-cache.cpp` simulates a client that stops pushing updates and expects `việt`. | Fixed, tested |
| 2 | SurroundingText with non-empty selection | Selection is deleted from the wrong anchor; reordered/garbled text | Code used `cursor = min(anchor, cursor)` and sent relative deletes even when `anchor != cursor`; the client owns selection replacement, so the offsets are meaningless. | Selection branch forwards the key, resets the engine and invalidates the stale surrounding-text cache (`src/lotus-state.cpp:1053`). Cache sync also refuses to guess when a selection exists (`src/lotus-state.cpp:998`). | Fixed |
| 3 | SurroundingText after cursor moves / Tab / Escape / Delete | Subsequent keys edit stale positions, word is rebuilt from wrong text | `forwardSpecialKey()` moves the client cursor but fcitx's cached surrounding text kept the old cursor. | Invalidate the surrounding-text cache when a non-modifier special key is forwarded (`src/lotus-state.cpp:1024`); modifiers keep the cache because they do not edit text. | Fixed |
| 4 | Uinput (Smooth / SuperSmooth) during replacement burst | Ctrl/Alt/Super shortcuts are swallowed and later replayed as bare characters (`Ctrl+C` -> `c`) | `handleKeyWhileDeleting()` buffered any key whose keysym maps to text, ignoring modifier state; replay reads only `Key::keySymToUnicode(sym)` and drops the modifiers. | Shortcut chords (Ctrl/Alt/Super/Super2) are left unaccepted so the frontend forwards the original chord while the replacement continues (`src/lotus-state.cpp:1489-1497`). Plain text and Shift text stay buffered. | Fixed |
| 5 | Uinput + echo-driven replacement under CPU load | Premature "Replacement ack timed out", `KbOp::Cancel` stops remaining backspaces, pending commit lands on un-deleted text -> lost/duplicated chars | Ack slack was 200 ms; a stalled fcitx/compositor or a 100% CPU browser can delay a backspace echo past that window, `finishOverdueReplacement()` cancels the server burst and commits anyway. | Raised `kReplacementAckSlackMs` to 400 ms (`src/lotus-state.cpp:40`), keeping per-echo deadline re-arm. `focus_out_mid_replacement` timeout test still passes (600 ms sleep > 400 ms deadline). | Fixed, tested |
| 6 | Uinput fast typing during a long burst | Keys dropped silently once the replay buffer is full | `KeyBuffer::kMaxEntries` was 50; under load a long replacement plus fast typing exceeds 50 keystrokes and `bufferKey()` drops the overflow. | Raised capacity to 256 (`src/lotus-key-buffer.h:63`). | Fixed |
| 7 | Wlr virtual keyboard (`zwp_virtual_keyboard_v1`) on Hyprland/sway/umbriel | Physical keys arriving while `LotusWlrVirtualKeyboard::emitImpl()` runs on the delayed-task worker are swallowed and lost | `handleKeyEventGuards()` checks `vk.injecting()` before echo matching and calls `filterAndAccept()` on every non-modifier key, dropping real keystrokes; it also cannot tell echoes apart while injecting is true. | Not changed yet (redirected to uinput + surrounding-text scope). Planned: separate echo mutex, match echoes while injecting, buffer remaining printable keys for replay. | Open |
| 8 | Uinput/vk on Wayland v2 (Chromium/Firefox native Wayland) | Next keystroke can overtake a delayed replacement burst | `performReplacement()` non-echo path schedules `wlr.emit` with `wlr.runAfter(preDelay, ...)` without setting `g_isDeleting`, so keys typed during `preDelay` are forwarded and then the later burst backspaces them. | Not changed yet (same scope decision as #7). Planned: serialize through echo-driven buffering or defer in-flight burst completion. | Open |
| 9b | Uinput on Wayland v2 | Probe for a post-Pause async commit settle | fcitx forwarded backspace keys and `commit_string` travel on the same waylandim connection, so wire order is preserved; residual risk is app-side dispatch reordering in Chromium/Firefox under load. | Left unchanged; any settle delay must be an event-loop timer (no main-thread sleep). | Analyzed, not changed |
| 9 | SurroundingText with an unprocessed forwarded key | Client text and cached surrounding text diverge, next key edits the wrong range | `handleSurroundingText`'s `!processed` branch called `keyEvent.forward()` but did not mirror the inserted key into the cache (unlike `processNormalKey`). | Added `syncSurroundingEdit(fromKeySym(currentSym), 0)` on that branch (`src/lotus-state.cpp:1108`). | Fixed |
| 10 | Test harness: `focus_out_no_uinput_clears` | Test failed with `bind/listen failed: Address already in use` whenever a live `fcitx5-lotus-server` was running | `test/CMakeLists.txt` mixed `USES_KB_SOCKET` and `USE_KB_SOCKET`; the parser option and one call site disagreed, so the test missed `RESOURCE_LOCK`/`LOTUS_SOCKET_NAMESPACE=ctest-*` and bound the live user socket name. | Renamed the option consistently to `USE_KB_SOCKET` (matches upstream commit `7aa38e5`). | Fixed, tested |

## Verification

Built `lotus_test_core` + affected test binaries from `build/`, then:

- `ctest -R 'surrounding|focus_out|smooth_buffered|mode_dot_anchor|merged_replacement|nfd_terminal|replacement_delays|dbus_deferred|focus_bounce|uinput_auto' --output-on-failure`
- Result: 13/13 passed, including new `surrounding_text_stale_cache` and previously failing `focus_out_no_uinput_clears`.
