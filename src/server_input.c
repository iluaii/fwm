/*
 * fwm — a Wayland compositor
 * Copyright (C) 2026 Ilu
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

/* Keyboard input: modifier state, the bind table, key repeat, and input-device
 * hotplug. Split out of server.c; see server_internal.h. */
#include "server.h"
#include "view.h"
#include "physics.h"
#include "bsp.h"
#include "theme.h"
#include "layer.h"
#include "clipboard.h"
#include "lock.h"
#include "foreign.h"
#include "ipc.h"
#include "session.h"
#include <signal.h>
#include "ui/tray.h"
#include "ui/hints.h"
#include "ui/errors.h"
#include "screenshot.h"
#include "ui/welcome.h"
#include "ui/launcher.h"
#include "ui/radial.h"
#include "ui/mixer.h"
#include "ui/cairo_overlay.h"
#include "wallpaper.h"
#include "group.h"
#include "expo.h"
/* wlr_keyboard_notify_modifiers: the only public way to put a modifier state
 * into a keyboard that no key press produced. Backend-facing header, used here
 * for the same reason a backend would — see caps_lock_toggle. */
#include <wlr/interfaces/wlr_keyboard.h>

static int key_repeat_cb(void *data);

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>
#include <math.h>
#include <wayland-server.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/render/color.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_switch.h>
#include <wlr/backend/libinput.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>
#include "server_internal.h"

uint32_t get_active_modifiers(FwmServer *server) {
    struct wlr_keyboard *kbd = wlr_seat_get_keyboard(server->seat);
    if (!kbd || !kbd->xkb_state) return 0;
    
    uint32_t mods = 0;
    if (xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= FWM_MOD_SHIFT;
    if (xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)  mods |= FWM_MOD_CTRL;
    if (xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0)   mods |= FWM_MOD_ALT;
    if (xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)  mods |= FWM_MOD_LOGO;
    return mods;
}

/* Any real user input resets the idle timers of ext-idle-notify clients
 * (swayidle and friends). Must be called from every input path, or the session
 * dims while the user is actively working. */
void server_notify_activity(FwmServer *server) {
    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }
    /* And fwm's own timers, which answer the same question with their own
     * hands: the screens it put out come back here. */
    server_idle_activity(server);
    /* The clipboard waits for the user to be still before it reads a client's
     * selection, because a paste is input too and the two would race for the
     * client's one slot. This is how it learns the user is not still. */
    clipboard_note_activity(server->clipboard);
    /* Input may set something moving (a throw, a drag, a bind), so leave the
     * idle heartbeat at once rather than waiting it out. */
    server_tick_wake(server);
}

/* Something that has to be drawn frame by frame just started. Between two of
 * them the tick drops to a 200ms heartbeat, and an animation armed in that gap
 * would stand still for up to a fifth of a second before its first frame —
 * which is what a window sent to another desktop by `fwmctl` (rather than by a
 * key, which comes through the input path above) did.
 *
 * ONLY on the idle->busy edge: re-arming the timer on every motion event would
 * push its expiry out again each time, and a 1000Hz mouse would starve the
 * tick completely. */
void server_tick_wake(FwmServer *server) {
    if (server->tick_idle && server->physics_timer) {
        server->tick_idle = 0;
        wl_event_source_timer_update(server->physics_timer, 1);
    }
}

/* Only continuous navigation binds should auto-repeat while held. Repeating
 * one-shot actions (killclient, spawn, toggles, view/fullscreen) would be
 * destructive or spammy, so they fire once per press only. */
/* Call around any code that may toggle the launcher. Opening it takes the
 * keyboard away from the focused client via a wl_keyboard leave — per the
 * Wayland spec the client must then treat every key as released, which is
 * what prevents "stuck" keys (e.g. the space of a super+space toggle bind,
 * whose press was already forwarded but whose release we swallow). Closing
 * re-enters the focused surface. */
void launcher_grab_sync(FwmServer *server, bool was_open) {
    bool open = launcher_is_open(server->launcher);
    if (open == was_open) return;
    if (open) {
        wlr_seat_keyboard_notify_clear_focus(server->seat);
    } else {
        /* Back to whoever had the keyboard, which is not always the focused
         * window: an override-redirect surface (a Wine game's own fullscreen
         * window) can be holding it, and handing the keys to the window behind
         * it would leave the thing on screen unable to be typed into. */
        server_keyboard_enter(server, server_keyboard_target(server));
    }
}

/* The radial menu takes and gives back the keyboard on exactly the launcher's
 * terms, and for the same reasons — see the comment above launcher_grab_sync. */
void radial_grab_sync(FwmServer *server, bool was_open) {
    bool open = radial_is_open(server->radial);
    if (open == was_open) return;
    if (open) wlr_seat_keyboard_notify_clear_focus(server->seat);
    else      server_keyboard_enter(server, server_keyboard_target(server));
}

/* The sound panel, on the ring's terms and for the ring's reasons. */
void mixer_grab_sync(FwmServer *server, bool was_open) {
    bool open = mixer_is_open(server->mixer);
    if (open == was_open) return;
    if (open) wlr_seat_keyboard_notify_clear_focus(server->seat);
    else      server_keyboard_enter(server, server_keyboard_target(server));
}

/* One detent of a knob, in steps.
 *
 * A knob has no velocity to report — it is three keys, and a fast turn differs
 * from a slow one only in how closely the presses arrive. So the rate is read
 * back out of their spacing: detents closer together than KNOB_FAST_MS in the
 * same direction build a run, and a run that keeps going is worth more per
 * click. Pause, or turn back, and it is one step again immediately, which is
 * what makes the last click before the thing you wanted land on it.
 *
 * The curve is deliberately gentle at the start (three detents at one step
 * before anything happens): the first click of a turn is aiming, and a menu
 * that jumped by three on it would be a menu you cannot land on at all. */
#define KNOB_FAST_MS  120   /* apart by more than this and the run is over */
#define KNOB_WARMUP     3   /* detents at one step before the run counts */
#define KNOB_PER_STEP   4   /* detents of run per extra step after that */

int server_knob_step(FwmServer *server, int dir) {
    int cap = server->config.input.knob_accel;
    if (cap < 1) cap = 1;

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t now = (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);

    uint32_t gap = now - server->knob_last_ms;
    if (server->knob_last_ms == 0 || gap > KNOB_FAST_MS || dir != server->knob_dir)
        server->knob_run = 0;
    else if (server->knob_run < 1000)
        server->knob_run++;
    server->knob_last_ms = now;
    server->knob_dir = dir;

    if (cap == 1 || server->knob_run < KNOB_WARMUP) return 1;
    int step = 1 + (server->knob_run - KNOB_WARMUP) / KNOB_PER_STEP + 1;
    return step > cap ? cap : step;
}

/* Hand the keyboard to a surface, minus the keys the compositor is keeping.
 *
 * An enter event carries the keys that are down at the time, and a client is
 * entitled to hold them until it sees them released. But the key that caused
 * the focus to move is usually the bind's own letter — its press was swallowed
 * here and its release will be too, so a client told that it is down waits for
 * a release that never comes and repeats the letter for as long as it has the
 * keyboard. That is the key that "sticks" after a bind: killclient moving focus
 * to the next window, `view:` handing it to another desktop's window, a layer
 * surface taking it. Every path that hands the keyboard over goes through here
 * for that reason. */
void server_keyboard_enter(FwmServer *server, struct wlr_surface *surface) {
    if (!surface) return;

    /* Two things outrank whoever is asking, and both are asked here rather
     * than at the call sites because the call sites are everything that can
     * move the focus — a window mapping, a panel click, an activation
     * request, the pointer crossing a window — and every one of them used to
     * be able to walk off with the keyboard.
     *
     * A locked session: the keys belong to the password field. Everything
     * behind the lock screen goes on running, and a window that opened while
     * the session was locked took the keyboard and never gave it back — the
     * password was typed into a window the lock had already hidden. */
    if (lock_is_active(server) && !lock_owns_surface(server, surface)) return;

    /* And a layer surface holding the keyboard exclusively: a menu, a session
     * dialog. It is the one thing focus-follows-pointer may not take from. */
    struct wlr_surface *owner = layer_keyboard_exclusive(server);
    if (owner && surface != owner) return;

    struct wlr_keyboard *kbd = wlr_seat_get_keyboard(server->seat);
    if (!kbd) {
        wlr_seat_keyboard_notify_enter(server->seat, surface, NULL, 0, NULL);
        return;
    }

    uint32_t keys[WLR_KEYBOARD_KEYS_CAP];
    size_t n = 0;
    for (size_t i = 0; i < kbd->num_keycodes && n < WLR_KEYBOARD_KEYS_CAP; i++) {
        uint32_t kc = kbd->keycodes[i];
        if (kc < sizeof(server->key_consumed) && server->key_consumed[kc]) continue;
        keys[n++] = kc;
    }
    wlr_seat_keyboard_notify_enter(server->seat, surface, keys, n, &kbd->modifiers);
}

void server_keyboard_clear(FwmServer *server) {
    /* Guarded the same way the enter above is, and for the same reason: a
     * clear takes the keys off the password field just as surely as an enter
     * somewhere else does. The locker's own teardown does not come through
     * here — see handle_lock_destroy, which clears deliberately while the
     * session stays locked. */
    if (lock_is_active(server)) return;
    if (layer_keyboard_exclusive(server)) return;
    wlr_seat_keyboard_notify_clear_focus(server->seat);
}

/* The three keys a keyboard knob sends: turning it either way, and pressing
 * it. Two overlays have to intercept these BEFORE the bind table gets them —
 * on every keyboard that has a knob they are the volume keys, and a config
 * that binds them (nearly every config does) would answer the knob by changing
 * the volume while the user was only steering a menu. */
/* The same key as the FIRST layout spells it, for the gates that resolve one
 * keysym rather than the array the binds walk.
 *
 * fwm's own panels are keyed by letters, and a letter is exactly what a
 * non-Latin layout replaces: on a Russian one `m` arrives as Cyrillic_softsign
 * and the panel it belongs to has never heard of it. Same fallback the binds
 * make below, same rule about which layout — the first in [input] kbd_layout,
 * so keep Latin first there.
 *
 * XKB_KEY_NoSymbol when there is only one layout, i.e. when there is nothing
 * to fall back to and the caller has nothing to retry. */
static xkb_keysym_t first_layout_sym(struct FwmKeyboard *keyboard, uint32_t keycode) {
    struct xkb_keymap *kmap = keyboard->wlr_keyboard->keymap;
    if (!kmap || xkb_keymap_num_layouts(kmap) <= 1) return XKB_KEY_NoSymbol;
    const xkb_keysym_t *syms;
    int n = xkb_keymap_key_get_syms_by_level(kmap, keycode, 0, 0, &syms);
    return n > 0 ? syms[0] : XKB_KEY_NoSymbol;
}

static bool is_knob_key(xkb_keysym_t sym) {
    return sym == XKB_KEY_XF86AudioRaiseVolume
        || sym == XKB_KEY_XF86AudioLowerVolume
        || sym == XKB_KEY_XF86AudioMute;
}

static void key_repeat_stop(FwmServer *server) {
    server->repeat_action = NULL;
    server->repeat_l_active = 0;
    server->repeat_keycode = 0;
    if (server->key_repeat_timer) {
        wl_event_source_timer_update(server->key_repeat_timer, 0);
    }
}

static int key_repeat_cb(void *data) {
    FwmServer *server = data;
    if (server->repeat_l_active) {
        // Launcher repeat: only while it is still open (Enter/Escape/click
        // may have closed it since the key went down).
        if (launcher_is_open(server->launcher)) {
            launcher_handle_key(server->launcher, server->repeat_l_sym, server->repeat_l_utf8);
            wl_event_source_timer_update(server->key_repeat_timer, 40);
        } else {
            key_repeat_stop(server);
        }
        return 0;
    }
    if (!server->repeat_action) return 0;
    server_dispatch_action(server, server->repeat_action);
    // Re-arm at the keyboard repeat rate (25/s -> 40ms).
    wl_event_source_timer_update(server->key_repeat_timer, 40);
    return 0;
}

/* Inside a [mode.<name>] submap the keyboard belongs to the mode entirely:
 * its own binds fire, Escape leaves, and every other key is swallowed rather
 * than reaching the focused client. Swallowing is what makes a bare "g" safe
 * to bind, and it is why Escape is unconditional — a mode you cannot leave
 * without knowing its binds would be a trap.
 *
 * Returns 1 when the key was consumed here, which in a mode is always. */
static int try_mode_binds(FwmServer *server, struct wlr_keyboard_key_event *event,
                          const xkb_keysym_t *syms, int num_syms, uint32_t active_mods) {
    if (event->keycode < sizeof(server->key_consumed))
        server->key_consumed[event->keycode] = 1;
    key_repeat_stop(server);   /* a mode's keys are one-shot, never held */

    for (int i = 0; i < num_syms; i++) {
        if (syms[i] == XKB_KEY_Escape) {
            server->key_mode = -1;
            server_request_tray_redraw(server);
            return 1;
        }
        const KeyBind *bind = config_match_mode_bind(&server->config, server->key_mode,
                                                     syms[i], active_mods);
        if (!bind) continue;

        /* Leave BEFORE dispatching, not after: the action may be "mode:other",
         * and stepping out of a mode we have already left would undo that. */
        int sticky = server->config.modes[server->key_mode].sticky;
        if (!sticky) server->key_mode = -1;
        server_dispatch_action(server, bind->action);
        server_request_tray_redraw(server);
        return 1;
    }
    return 1;
}

/* Try to match+dispatch a bind for any of `syms`. Returns 1 when consumed. */
static int try_binds(FwmServer *server, struct wlr_keyboard_key_event *event,
                     const xkb_keysym_t *syms, int num_syms, uint32_t active_mods) {
    for (int i = 0; i < num_syms; i++) {
        /* Matching lives in config.c so it can be tested without a
         * compositor; the case-insensitive comparison is explained there. */
        const KeyBind *bind = config_match_bind(&server->config, syms[i], active_mods);
        if (!bind) continue;

        // Consumed by the compositor: the client never sees this key
        // (forwarding it too made super+g type a 'g' into the client).
        if (event->keycode < sizeof(server->key_consumed)) {
            server->key_consumed[event->keycode] = 1;
        }
        server_dispatch_action(server, bind->action);
        // Arm auto-repeat for repeatable binds (e.g. move_camera) so
        // holding the key keeps scrolling; delay before first repeat.
        if (config_action_is_repeatable(bind->action) && server->key_repeat_timer) {
            server->repeat_action = bind->action;
            server->repeat_keycode = event->keycode;
            wl_event_source_timer_update(server->key_repeat_timer, 300);
        } else {
            key_repeat_stop(server);
        }
        return 1;
    }
    return 0;
}

/* ── CapsLock on a hold ──────────────────────────────────────────────────
 *
 * With [input] caps_hold_ms set, only holding CapsLock down that long locks;
 * a tap does nothing, or steps the layout under [input] caps_tap = "layout". Everything below turns on one fact
 * about wlroots: the `key` signal is emitted BEFORE the xkb state is updated,
 * and `update_state` is read after it comes back — so clearing that field is
 * what stops the press from reaching the lock. Nothing else can: by the time a
 * key has been through xkb, the lock has already turned over. */

/* Turn the lock over by hand, which is what the swallowed press would have
 * done. Only the Caps bit moves; depressed, latched and group are handed back
 * exactly as they came, so nothing else in the modifier state is disturbed. */
static void caps_lock_toggle(struct wlr_keyboard *kb) {
    if (!kb || !kb->keymap) return;
    xkb_mod_index_t idx = xkb_keymap_mod_get_index(kb->keymap, XKB_MOD_NAME_CAPS);
    if (idx == XKB_MOD_INVALID) return;
    wlr_keyboard_notify_modifiers(kb, kb->modifiers.depressed, kb->modifiers.latched,
                                  kb->modifiers.locked ^ (uint32_t)(1u << idx),
                                  kb->modifiers.group);
}

static int caps_hold_elapsed(void *data) {
    struct FwmKeyboard *keyboard = data;
    /* Still down — the hold was meant. The key stays claimed until it comes
     * back up, so nothing here has to be undone by the release. */
    keyboard->caps_held = true;
    caps_lock_toggle(keyboard->wlr_keyboard);
    return 0;
}

/* [input] caps_tap = "layout": step the locked layout the way a grp:*
 * toggle would, leaving every modifier as it came. */
static void caps_next_layout(struct wlr_keyboard *kb) {
    if (!kb || !kb->keymap) return;
    xkb_layout_index_t n = xkb_keymap_num_layouts(kb->keymap);
    if (n < 2) return;
    wlr_keyboard_notify_modifiers(kb, kb->modifiers.depressed, kb->modifiers.latched,
                                  kb->modifiers.locked, (kb->modifiers.group + 1) % n);
}

static void caps_disarm(struct FwmKeyboard *keyboard) {
    keyboard->caps_key = 0;
    if (keyboard->caps_timer) wl_event_source_timer_update(keyboard->caps_timer, 0);
}

/* Is this the key that locks caps? Asked of the keymap, not of the keycode: a
 * CapsLock moved elsewhere by [input] kbd_options is still this key, and a
 * caps key remapped into an Escape is deliberately not. */
static bool key_is_caps(struct FwmKeyboard *keyboard, uint32_t keycode) {
    const xkb_keysym_t *syms;
    int n = xkb_state_key_get_syms(keyboard->wlr_keyboard->xkb_state, keycode + 8, &syms);
    for (int i = 0; i < n; i++)
        if (syms[i] == XKB_KEY_Caps_Lock) return true;
    return false;
}

/* True when the event was ours and nothing else may look at it. */
static bool caps_hold_gate(struct FwmKeyboard *keyboard,
                           struct wlr_keyboard_key_event *event) {
    FwmServer *server = keyboard->server;
    int hold = server->config.input.caps_hold_ms;

    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (hold <= 0 || !key_is_caps(keyboard, event->keycode)) return false;
        /* xkb must not see this go down, and the client must not see it at
         * all: a press nobody is told about is a press with no release owing. */
        event->update_state = false;
        if (!keyboard->caps_timer) {
            keyboard->caps_timer = wl_event_loop_add_timer(
                wl_display_get_event_loop(server->wl_display), caps_hold_elapsed, keyboard);
            /* No timer, no hold to count — let the key work as it always did
             * rather than swallowing it into a lock that can never turn. */
            if (!keyboard->caps_timer) { event->update_state = true; return false; }
        }
        keyboard->caps_key = event->keycode + 1;
        keyboard->caps_held = false;
        keyboard->caps_down_ms = event->time_msec;
        keyboard->caps_armed_ms = hold;
        /* A timer that cannot be armed still leaves the release to judge the
         * hold by timestamps, below. */
        if (wl_event_source_timer_update(keyboard->caps_timer, hold) < 0)
            wlr_log(WLR_ERROR, "caps: could not arm the hold timer");
        return true;
    }

    /* The release of a press this gate took. Claimed by keycode rather than by
     * keymap, so a layout switched while the key was down still gives the key
     * back — and so a caps_hold_ms turned off mid-hold does too. */
    if (keyboard->caps_key != event->keycode + 1) return false;
    event->update_state = false;   /* xkb never saw the down; it gets no up */
    caps_disarm(keyboard);
    if (!keyboard->caps_held) {
        /* The timer has not fired, but the key may still have been down long
         * enough: a busy loop runs the release before the overdue timer. */
        uint32_t down = event->time_msec - keyboard->caps_down_ms;
        if (down >= (uint32_t)keyboard->caps_armed_ms)
            caps_lock_toggle(keyboard->wlr_keyboard);
        else if (server->config.input.caps_tap == CAPS_TAP_LAYOUT)
            caps_next_layout(keyboard->wlr_keyboard);
    }
    return true;
}

static void handle_keyboard_key(struct wl_listener *listener, void *data) {
    struct FwmKeyboard *keyboard = wl_container_of(listener, keyboard, key);
    struct wlr_keyboard_key_event *event = data;
    FwmServer *server = keyboard->server;

    server_notify_activity(server);

    // VT switching (Ctrl+Alt+F1..F12): xkb maps the chord to XF86Switch_VT_*
    // keysyms; only meaningful on the DRM backend where we own a session
    // (nested backends have none). Checked before the lock gate below on
    // purpose — switching VT leads to a login prompt on another TTY, not into
    // this session, so it stays available while locked.
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        uint32_t keycode = event->keycode + 8;
        const xkb_keysym_t *syms;
        int num_syms = xkb_state_key_get_syms(keyboard->wlr_keyboard->xkb_state, keycode, &syms);
        for (int i = 0; i < num_syms; i++) {
            xkb_keysym_t sym = syms[i];
            if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
                if (server->session) {
                    wlr_session_change_vt(server->session,
                                          sym - XKB_KEY_XF86Switch_VT_1 + 1);
                }
                if (event->keycode < sizeof(server->key_consumed))
                    server->key_consumed[event->keycode] = 1;
                return;
            }
        }
    }

    /* The press that lit a dark screen is spent doing exactly that. Without
     * this the key that woke the session would also be typed into whatever had
     * focus when it went dark — and the whole point of waking a screen is to
     * look at it before touching anything.
     *
     * Presses only, and marked consumed so the release goes the same way: a
     * client that never saw the press must not be handed the release. After
     * the VT chord above deliberately — switching to another TTY is not
     * "touching what is on this screen", so it works from a dark one. */
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED &&
        server_idle_consume_wake(server)) {
        if (event->keycode < sizeof(server->key_consumed))
            server->key_consumed[event->keycode] = 1;
        return;
    }

    /* Before the lock gate, and before every bind: what this key means is
     * settled at the lowest level there is, so that a tap on it means the
     * same thing anywhere — in a window, in the launcher, in a password
     * field alike. */
    if (caps_hold_gate(keyboard, event)) return;

    /* Locked: the lock surface owns the keyboard. No binds, no launcher, no
     * overlay shortcuts — a bind still firing here (spawn:kitty, EXIT,
     * killclient) would defeat the lock outright. Forward straight to the seat,
     * which is focused on the lock surface, so the password field gets keys. */
    if (lock_is_active(server)) {
        wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);
        wlr_seat_keyboard_notify_key(server->seat, event->time_msec,
                                     event->keycode, event->state);
        return;
    }

    // Handle overlays dismissal first
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        uint32_t keycode = event->keycode + 8;
        const xkb_keysym_t *syms;
        int num_syms = xkb_state_key_get_syms(keyboard->wlr_keyboard->xkb_state, keycode, &syms);

        for (int i = 0; i < num_syms; i++) {
            xkb_keysym_t sym = syms[i];
            if (sym == XKB_KEY_Escape || sym == XKB_KEY_Return) {
                if (server->welcome_buffer) {
                    welcome_set_welcomed();
                    cairo_overlay_destroy(server->welcome_buffer);
                    server->welcome_buffer = NULL;
                    if (event->keycode < sizeof(server->key_consumed))
                        server->key_consumed[event->keycode] = 1;
                    return;
                }
                if (server->hints_buffer) {
                    cairo_overlay_destroy(server->hints_buffer);
                    server->hints_buffer = NULL;
                    if (event->keycode < sizeof(server->key_consumed))
                        server->key_consumed[event->keycode] = 1;
                    return;
                }
            }
        }
    }
    
    /* The liquid form owns the keyboard while it is up: a name is typed into
     * it, and a key that also ran a bind would be a letter that did two
     * things. Releases of what it took go with them. */
    if (server_liquid_form_open(server)) {
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            uint32_t kc = event->keycode + 8;
            xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, kc);
            char utf8[16] = "";
            xkb_state_key_get_utf8(keyboard->wlr_keyboard->xkb_state, kc, utf8, sizeof(utf8));
            if (event->keycode < sizeof(server->key_consumed))
                server->key_consumed[event->keycode] = 1;
            server_liquid_form_key(server, sym, utf8);
            return;
        }
        if (event->keycode < sizeof(server->key_consumed) &&
            server->key_consumed[event->keycode]) {
            server->key_consumed[event->keycode] = 0;
            return;
        }
    }

    /* Escape puts a bucket down, or closes the liquids menu. Only Escape: the
     * rest of the keyboard stays the keyboard, so gravity can be switched off
     * under a stream in mid pour. */
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED &&
        (server_liquid_hand_held(server) || server->liquids_buffer)) {
        xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state,
                                                     event->keycode + 8);
        if (sym == XKB_KEY_Escape && server_liquid_escape(server)) {
            if (event->keycode < sizeof(server->key_consumed))
                server->key_consumed[event->keycode] = 1;
            return;
        }
    }

    /* The region selector owns the keyboard while it is up — Escape cancels
     * and everything else is swallowed, releases included, so a client never
     * sees half of a key the selector ate. Ahead of the binds on purpose:
     * Super+A must not open the desktop strip under a selection in progress. */
    if (screenshot_selecting(server)) {
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            uint32_t kc = event->keycode + 8;
            xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, kc);
            screenshot_handle_key(server, sym);
        }
        return;
    }

    // While the launcher is open it owns the keyboard entirely: feed it
    // presses (keysym + the text they produce) and swallow releases too, so
    // clients never see stray events from launcher typing.
    if (launcher_is_open(server->launcher)) {
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            uint32_t kc = event->keycode + 8;
            xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, kc);
            char utf8[16] = "";
            xkb_state_key_get_utf8(keyboard->wlr_keyboard->xkb_state, kc, utf8, sizeof(utf8));
            launcher_handle_key(server->launcher, sym, utf8);
            launcher_grab_sync(server, true); /* Escape/Enter may have closed it */

            // Wayland auto-repeat is client-side, and while the launcher is
            // open no client sees the keyboard — so repeat held navigation
            // and typing keys ourselves (same delay/rate as bind repeat).
            bool repeatable = sym == XKB_KEY_Up || sym == XKB_KEY_Down
                || sym == XKB_KEY_Tab || sym == XKB_KEY_BackSpace
                || sym == XKB_KEY_Page_Up || sym == XKB_KEY_Page_Down
                || (utf8[0] && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f);
            if (repeatable && server->key_repeat_timer) {
                server->repeat_l_active = 1;
                server->repeat_l_sym = sym;
                memcpy(server->repeat_l_utf8, utf8, sizeof(server->repeat_l_utf8));
                server->repeat_keycode = event->keycode;
                server->repeat_action = NULL;
                wl_event_source_timer_update(server->key_repeat_timer, 300);
            } else {
                key_repeat_stop(server);
            }
        } else if (server->repeat_l_active && event->keycode == server->repeat_keycode) {
            key_repeat_stop(server);
        }
        return;
    }

    /* The desktop strip's own gate is further down, AFTER the binds, and it
     * stays there: super+a must still close the strip and every other bind
     * must still work while it is up. The knob cannot wait that long, though —
     * its three keys ARE the volume keys, and [binds] would have spent them on
     * wpctl long before the strip was asked. So those three, and only those
     * three, are taken here. */
    if (expo_active(server) && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        uint32_t kc = event->keycode + 8;
        xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, kc);
        if (is_knob_key(sym)) {
            /* Marked before the key is acted on, for the strip's own reason:
             * stepping into a desktop hands the keyboard to a window, and that
             * window must not be told about a key whose release we swallow. */
            if (event->keycode < sizeof(server->key_consumed))
                server->key_consumed[event->keycode] = 1;
            key_repeat_stop(server);
            expo_handle_key(server, sym);
            return;
        }
    }

    /* The radial menu owns the keyboard while the ring is up, and — this is the
     * whole point of where it sits — it is asked BEFORE the binds below.
     *
     * The knob is three ordinary keys: turning it is XF86AudioRaiseVolume /
     * LowerVolume and pressing it is XF86AudioMute. Those are exactly the keys
     * a config binds to `wpctl`, so a gate placed after try_binds (where the
     * desktop strip's is) would change the volume on every click of the knob
     * while the user was only walking the ring. Placed here, the menu takes
     * them and nothing else hears about it.
     *
     * Releases are swallowed with the presses, for the launcher's reason: a
     * client that never saw the press must not be handed the release. */
    /* And the sound panel, ahead of the ring for no reason but that one of the
     * two is ever up: it takes the same three knob keys, on the same terms and
     * for the same reason — the panel is where the knob MOVES a volume, and
     * [binds] must not also move the master one while it does. */
    if (mixer_is_open(server->mixer)) {
        if (event->keycode < sizeof(server->key_consumed))
            server->key_consumed[event->keycode] = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            key_repeat_stop(server);
            uint32_t kc = event->keycode + 8;
            xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, kc);
            if (!mixer_handle_key(server->mixer, sym)) {
                /* Nothing in the active layout. Try the key as the first
                 * layout spells it, which is what keeps `m` (mute) alive on a
                 * Cyrillic one; everything else in the panel is arrows, digits
                 * and the volume keys, which no layout touches. */
                xkb_keysym_t s0 = first_layout_sym(keyboard, kc);
                if (s0 != XKB_KEY_NoSymbol) mixer_handle_key(server->mixer, s0);
            }
            mixer_grab_sync(server, true);   /* Escape may have closed it */
        }
        return;
    }

    if (radial_is_open(server->radial)) {
        if (event->keycode < sizeof(server->key_consumed))
            server->key_consumed[event->keycode] = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            /* Nothing in the ring repeats: a detent is one step, and a held
             * knob press must not fire the same petal over and over. */
            key_repeat_stop(server);
            uint32_t kc = event->keycode + 8;
            xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, kc);
            radial_handle_key(server->radial, sym);
            radial_grab_sync(server, true);   /* Escape, or a petal, may have closed it */
        }
        return;
    }

    if (event->state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        // Stop auto-repeat when the held bind key is released.
        if (server->repeat_action && event->keycode == server->repeat_keycode) {
            key_repeat_stop(server);
        }
        // If the press was eaten by a bind, eat the release too — the client
        // never saw the press, it must not see a stray release.
        if (event->keycode < sizeof(server->key_consumed) &&
            server->key_consumed[event->keycode]) {
            server->key_consumed[event->keycode] = 0;
            return;
        }
        wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);
        wlr_seat_keyboard_notify_key(server->seat, event->time_msec, event->keycode, event->state);
        return;
    }
    
    uint32_t keycode = event->keycode + 8;
    const xkb_keysym_t *syms;
    int num_syms = xkb_state_key_get_syms(keyboard->wlr_keyboard->xkb_state, keycode, &syms);
    uint32_t active_mods = get_active_modifiers(server);

    // Layout-independent binds: with a non-Latin layout active (e.g. Russian),
    // the same key resolves to a Cyrillic keysym and "super+q" would go dead.
    // If the active-layout syms match nothing, retry with layout 0 (the first
    // in [input] kbd_layout — keep Latin first there).
    const xkb_keysym_t *syms0 = NULL;
    int num_syms0 = 0;
    struct xkb_keymap *kmap = keyboard->wlr_keyboard->keymap;
    if (kmap && xkb_keymap_num_layouts(kmap) > 1) {
        num_syms0 = xkb_keymap_key_get_syms_by_level(kmap, keycode, 0, 0, &syms0);
    }

    /* A submap replaces the root map for as long as it is open, and swallows
     * whatever it does not bind — so this is a return, not a fallthrough. */
    if (server->key_mode >= 0 && server->key_mode < server->config.mode_count) {
        if (try_mode_binds(server, event, syms, num_syms, active_mods)) return;
    }

    if (try_binds(server, event, syms, num_syms, active_mods)) return;
    if (try_binds(server, event, syms0, num_syms0, active_mods)) return;

    /* The desktop strip owns the keyboard for everything the binds above did
     * not claim — its own keys (Escape, z, the arrows) and, deliberately,
     * every other key as well: the windows a key would reach are hidden
     * behind the strip, so a client must not receive it. */
    if (expo_active(server)) {
        /* Marked before the key is acted on, not after: leaving the strip on
         * Return hands the keyboard to a window, and that window must not be
         * told about a key whose release is about to be swallowed here. */
        if (event->keycode < sizeof(server->key_consumed))
            server->key_consumed[event->keycode] = 1;
        bool acted = false;
        for (int i = 0; i < num_syms; i++)
            if (expo_handle_key(server, syms[i])) acted = true;
        /* The same fallback the binds above make, for the same reason: with a
         * Cyrillic layout active the strip's own keys resolve to Cyrillic
         * keysyms, and it would swallow every one of them without acting.
         * Only when the active layout said nothing: Escape is spelled the same
         * in both, and a second pass would close the strip twice. */
        if (!acted)
            for (int i = 0; i < num_syms0; i++) expo_handle_key(server, syms0[i]);
        return;
    }

    // No bind matched — only now does the client get the key. Clear any stale
    // consumed mark (e.g. the release was swallowed by the launcher instead of
    // the release path), so this press's release is forwarded normally.
    if (event->keycode < sizeof(server->key_consumed)) {
        server->key_consumed[event->keycode] = 0;
    }
    wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);
    wlr_seat_keyboard_notify_key(server->seat, event->time_msec, event->keycode, event->state);
}

// Layout-independent shortcuts INSIDE clients (ctrl+c in a terminal on a
// Russian layout, etc.). We forward keycodes, not keysyms: the client resolves
// them with the xkb group we announce, so on group 1 (ru) ctrl+<key C> becomes
// ctrl+Cyrillic_es and every app-level shortcut dies. Apps cannot fix this —
// the group is ours to report. So while a non-Shift modifier is held we
// announce group 0 (the first entry in [input] kbd_layout — keep Latin first),
// making the client see the Latin keysym. Typing is untouched: Shift alone
// never triggers this, and ctrl/alt/super chords produce no text anyway.
static void notify_client_modifiers(struct FwmKeyboard *keyboard) {
    FwmServer *server = keyboard->server;
    struct wlr_keyboard *kbd = keyboard->wlr_keyboard;
    struct wlr_keyboard_modifiers mods = kbd->modifiers;

    if (mods.group != 0 && kbd->xkb_state &&
        (xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0 ||
         xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_ALT,  XKB_STATE_MODS_EFFECTIVE) > 0 ||
         xkb_state_mod_name_is_active(kbd->xkb_state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)) {
        mods.group = 0;
    }

    wlr_seat_set_keyboard(server->seat, kbd);
    wlr_seat_keyboard_notify_modifiers(server->seat, &mods);
}

static void handle_keyboard_modifiers(struct wl_listener *listener, void *data) {
    struct FwmKeyboard *keyboard = wl_container_of(listener, keyboard, modifiers);
    notify_client_modifiers(keyboard);
    // Layout switches arrive as group changes inside the modifiers event —
    // refresh the tray's layout tag (its signature dedupes the no-op case).
    server_request_tray_redraw(keyboard->server);
}

static void handle_keyboard_destroy(struct wl_listener *listener, void *data) {
    struct FwmKeyboard *keyboard = wl_container_of(listener, keyboard, destroy);
    /* A keyboard unplugged mid-hold leaves a timer that would fire into freed
     * memory — and a lock turned over by a keyboard that is no longer there. */
    if (keyboard->caps_timer) wl_event_source_remove(keyboard->caps_timer);
    wl_list_remove(&keyboard->modifiers.link);
    wl_list_remove(&keyboard->key.link);
    wl_list_remove(&keyboard->destroy.link);
    wl_list_remove(&keyboard->link);
    free(keyboard);
}

/* Build the keymap from [input] and hand it to one keyboard. Shared by device
 * hotplug and config reload, so a reloaded layout reaches keyboards already
 * attached. */
void keyboard_apply_input_config(FwmServer *server, struct wlr_keyboard *kb) {
    struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    // [input] config: multiple layouts + a grp:* switch option give layout
    // switching for free — xkb tracks the active group internally.
    const InputConfig *in = &server->config.input;
    struct xkb_rule_names rules = {
        .layout  = in->kbd_layout[0]  ? in->kbd_layout  : NULL,
        .variant = in->kbd_variant[0] ? in->kbd_variant : NULL,
        .options = in->kbd_options[0] ? in->kbd_options : NULL,
    };
    struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) {
        wlr_log(WLR_ERROR, "bad [input] xkb config, falling back to environment");
        keymap = xkb_keymap_new_from_names(context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    wlr_keyboard_set_keymap(kb, keymap);
    xkb_keymap_unref(keymap);
    xkb_context_unref(context);
    wlr_keyboard_set_repeat_info(kb, in->repeat_rate, in->repeat_delay);
}

/* Hand the [input] touchpad settings to one device.
 *
 * Every knob is asked for permission first, because these are per-device
 * capabilities: a mouse has no tap and no disable-while-typing, and a config
 * that mentions them must not become an error message about hardware the user
 * cannot change. Anything the device cannot do is simply skipped, and anything
 * the config did not mention is left at whatever libinput chose for the model.
 *
 * Shared by device hotplug and config reload, so a reloaded [input] reaches the
 * touchpad that was already plugged in. */
void pointer_apply_input_config(FwmServer *server, struct wlr_input_device *device) {
    /* Only the real libinput backend has any of this; nested under another
     * compositor the pointer is a Wayland protocol object with no knobs. */
    if (!wlr_input_device_is_libinput(device)) return;
    struct libinput_device *dev = wlr_libinput_get_device_handle(device);
    if (!dev) return;

    const InputConfig *in = &server->config.input;

    if (libinput_device_config_tap_get_finger_count(dev) > 0) {
        if (in->tap >= 0)
            libinput_device_config_tap_set_enabled(dev, in->tap
                ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
        if (in->tap_drag >= 0)
            libinput_device_config_tap_set_drag_enabled(dev, in->tap_drag
                ? LIBINPUT_CONFIG_DRAG_ENABLED : LIBINPUT_CONFIG_DRAG_DISABLED);
        if (in->drag_lock >= 0)
            libinput_device_config_tap_set_drag_lock_enabled(dev, in->drag_lock
                ? LIBINPUT_CONFIG_DRAG_LOCK_ENABLED
                : LIBINPUT_CONFIG_DRAG_LOCK_DISABLED);
    }

    if (in->natural_scroll >= 0 && libinput_device_config_scroll_has_natural_scroll(dev))
        libinput_device_config_scroll_set_natural_scroll_enabled(dev, in->natural_scroll);

    if (in->dwt >= 0 && libinput_device_config_dwt_is_available(dev))
        libinput_device_config_dwt_set_enabled(dev, in->dwt
            ? LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED);

    if (in->middle_emulation >= 0 && libinput_device_config_middle_emulation_is_available(dev))
        libinput_device_config_middle_emulation_set_enabled(dev, in->middle_emulation
            ? LIBINPUT_CONFIG_MIDDLE_EMULATION_ENABLED
            : LIBINPUT_CONFIG_MIDDLE_EMULATION_DISABLED);

    if (in->left_handed >= 0 && libinput_device_config_left_handed_is_available(dev))
        libinput_device_config_left_handed_set(dev, in->left_handed);

    if (in->accel_speed != INPUT_ACCEL_UNSET && libinput_device_config_accel_is_available(dev))
        libinput_device_config_accel_set_speed(dev, in->accel_speed);

    if (in->accel_profile[0]) {
        enum libinput_config_accel_profile p =
            strcmp(in->accel_profile, "flat") == 0 ? LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT
                                                   : LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
        if (libinput_device_config_accel_get_profiles(dev) & p)
            libinput_device_config_accel_set_profile(dev, p);
    }

    if (in->scroll_method[0]) {
        enum libinput_config_scroll_method m;
        if      (!strcmp(in->scroll_method, "two_finger")) m = LIBINPUT_CONFIG_SCROLL_2FG;
        else if (!strcmp(in->scroll_method, "edge"))       m = LIBINPUT_CONFIG_SCROLL_EDGE;
        else if (!strcmp(in->scroll_method, "button"))     m = LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN;
        else                                              m = LIBINPUT_CONFIG_SCROLL_NO_SCROLL;
        /* NO_SCROLL is 0, so it is always "available" — the mask test is for
         * the three real methods. */
        if (m == LIBINPUT_CONFIG_SCROLL_NO_SCROLL ||
            (libinput_device_config_scroll_get_methods(dev) & m))
            libinput_device_config_scroll_set_method(dev, m);
    }

    if (in->click_method[0]) {
        enum libinput_config_click_method m;
        if      (!strcmp(in->click_method, "button_areas")) m = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
        else if (!strcmp(in->click_method, "clickfinger"))  m = LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER;
        else                                               m = LIBINPUT_CONFIG_CLICK_METHOD_NONE;
        if (m == LIBINPUT_CONFIG_CLICK_METHOD_NONE ||
            (libinput_device_config_click_get_methods(dev) & m))
            libinput_device_config_click_set_method(dev, m);
    }

    wlr_log(WLR_INFO, "input: %s — tap %s", device->name,
            libinput_device_config_tap_get_finger_count(dev) == 0 ? "n/a"
            : libinput_device_config_tap_get_enabled(dev) == LIBINPUT_CONFIG_TAP_ENABLED
              ? "on" : "off");
}

static void handle_pointer_destroy(struct wl_listener *listener, void *data) {
    struct FwmPointer *pointer = wl_container_of(listener, pointer, destroy);
    wl_list_remove(&pointer->destroy.link);
    wl_list_remove(&pointer->link);
    free(pointer);
}

/* Laptop lid (and tablet-mode) switches. Only the lid is acted on: closing it
 * puts the built-in panel out, so the machine can be shut with an external
 * monitor plugged in and go on working — without this the closed panel stays
 * lit, holding a desktop and half the windows on a screen inside the case. */
static void handle_switch_toggle(struct wl_listener *listener, void *data) {
    struct FwmSwitch *sw = wl_container_of(listener, sw, toggle);
    struct wlr_switch_toggle_event *event = data;
    if (event->switch_type != WLR_SWITCH_TYPE_LID) return;
    server_lid_changed(sw->server, event->switch_state == WLR_SWITCH_STATE_ON);
}

static void handle_switch_destroy(struct wl_listener *listener, void *data) {
    struct FwmSwitch *sw = wl_container_of(listener, sw, destroy);
    wl_list_remove(&sw->toggle.link);
    wl_list_remove(&sw->destroy.link);
    wl_list_remove(&sw->link);
    free(sw);
}

static void handle_new_input(struct wl_listener *listener, void *data) {
    FwmServer *server = wl_container_of(listener, server, new_input);
    struct wlr_input_device *device = data;
    
    if (device->type == WLR_INPUT_DEVICE_KEYBOARD) {
        struct FwmKeyboard *keyboard = calloc(1, sizeof(struct FwmKeyboard));
        /* Checked like the pointer and the switch below it: a keyboard fwm
         * cannot allocate is a keyboard that does not work, not a session that
         * dies the moment one is plugged in. */
        if (keyboard) {
            keyboard->server = server;
            keyboard->wlr_keyboard = wlr_keyboard_from_input_device(device);

            keyboard_apply_input_config(server, keyboard->wlr_keyboard);

            keyboard->modifiers.notify = handle_keyboard_modifiers;
            keyboard->key.notify = handle_keyboard_key;
            keyboard->destroy.notify = handle_keyboard_destroy;

            wl_signal_add(&keyboard->wlr_keyboard->events.modifiers, &keyboard->modifiers);
            wl_signal_add(&keyboard->wlr_keyboard->events.key, &keyboard->key);
            wl_signal_add(&device->events.destroy, &keyboard->destroy);

            wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);
            wl_list_insert(&server->keyboards, &keyboard->link);
        }
    } else if (device->type == WLR_INPUT_DEVICE_POINTER) {
        wlr_cursor_attach_input_device(server->cursor, device);
        pointer_apply_input_config(server, device);

        struct FwmPointer *pointer = calloc(1, sizeof(*pointer));
        if (pointer) {
            pointer->server = server;
            pointer->device = device;
            pointer->destroy.notify = handle_pointer_destroy;
            wl_signal_add(&device->events.destroy, &pointer->destroy);
            wl_list_insert(&server->pointers, &pointer->link);
        }
    } else if (device->type == WLR_INPUT_DEVICE_SWITCH) {
        struct FwmSwitch *sw = calloc(1, sizeof(*sw));
        if (sw) {
            sw->server = server;
            sw->wlr_switch = wlr_switch_from_input_device(device);
            sw->toggle.notify = handle_switch_toggle;
            sw->destroy.notify = handle_switch_destroy;
            wl_signal_add(&sw->wlr_switch->events.toggle, &sw->toggle);
            wl_signal_add(&device->events.destroy, &sw->destroy);
            wl_list_insert(&server->switches, &sw->link);
            wlr_log(WLR_INFO, "input: %s (switch)", device->name);
        }
    }

    uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
    if (!wl_list_empty(&server->keyboards)) {
        caps |= WL_SEAT_CAPABILITY_KEYBOARD;
    }
    wlr_seat_set_capabilities(server->seat, caps);
}


/* Called once from server_init(). Key repeat is driven entirely from this
 * file, so the timer is created here too; it stays disarmed until a bind that
 * repeats is actually held. */
void server_input_register(FwmServer *server) {
    server->new_input.notify = handle_new_input;
    wl_signal_add(&server->wlr_backend->events.new_input, &server->new_input);

    server->key_repeat_timer = wl_event_loop_add_timer(
        wl_display_get_event_loop(server->wl_display), key_repeat_cb, server);
}
