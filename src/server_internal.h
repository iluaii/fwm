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

#ifndef FWM_SERVER_INTERNAL_H
#define FWM_SERVER_INTERNAL_H

/* Shared between the server_*.c translation units only — never include this
 * from outside them. The public surface of the compositor is server.h.
 *
 * server.c used to be one 3.4k-line file where all of this was `static`. The
 * split turned exactly the calls that cross a module boundary into the
 * declarations below; everything else stayed private to its own file.
 *
 * Each module wires its own listeners through its *_register() function, so
 * the wl_listener callbacks are not declared here — they are static again, in
 * the file that implements them. */

#include "server.h"

struct wlr_pointer_constraint_v1;

/* Pointers are tracked only so a config reload can reach the touchpads that
 * are already plugged in — wlr_cursor keeps its device list private, and the
 * libinput settings are per device. */
struct FwmPointer {
    struct wl_list link;
    FwmServer *server;
    struct wlr_input_device *device;
    struct wl_listener destroy;
};

/* A lid or tablet-mode switch. Kept only so the listeners can be removed when
 * the device goes; the state it reports is acted on immediately and never
 * cached — the outputs are the record of what the lid did. */
struct FwmSwitch {
    struct wl_list link;
    FwmServer *server;
    struct wlr_switch *wlr_switch;
    struct wl_listener toggle;
    struct wl_listener destroy;
};

struct FwmKeyboard {
    struct wl_list link;
    FwmServer *server;
    struct wlr_keyboard *wlr_keyboard;
    struct wl_listener modifiers;
    struct wl_listener key;
    struct wl_listener destroy;
    /* [input] caps_hold_ms: the CapsLock being held right now, as keycode + 1
     * so that 0 is "none", and the timer counting out the hold. Per keyboard
     * rather than per server — two keyboards are two hands, and a key held on
     * one says nothing about the other. */
    uint32_t caps_key;
    struct wl_event_source *caps_timer;
    /* The held CapsLock has already locked: its release is then not a tap. */
    bool caps_held;
    /* When the claimed press went down and the hold it was armed with. A
     * stalled loop can hand us the release before the overdue timer, and only
     * the key's own timestamps then tell a hold from a tap. */
    uint32_t caps_down_ms;
    int caps_armed_ms;
};

/* ── server.c ─────────────────────────────────────────────────────────── */
void server_shake_tick(FwmServer *server, double dt);
/* The box a fullscreen window on `desktop` should have, in world coordinates:
 * the whole monitor showing that desktop for a real fullscreen, the work area
 * for a fake one. Asked both when a window goes fullscreen and whenever the
 * desktop changes monitors — a screen of a different size is a different box,
 * and the window has to be told. */
void server_fullscreen_box(FwmServer *server, int desktop, bool real,
                           int *x, int *y, int *w, int *h);
/* Create the physics and video timers (server_tick.c owns both callbacks). */
void server_tick_register(FwmServer *server, struct wl_event_loop *event_loop);
void server_video_sync(FwmServer *server);
/* Bring the visualiser in line with [cava] mode: build it, tear it down, or
 * leave it be. Called from the tick, so `fwmctl set cava.mode` and a config
 * reload both land through the same path. */
void server_cava_sync(FwmServer *server);
void server_cava_update_strips(FwmServer *server);
/* Bring the collision mixer in line with [sound]: start it, stop it, or just
 * push a new volume at it. Called from the tick, like the cava sync. */
void server_sound_sync(FwmServer *server);
/* Bring what every window weighs in line with [physics] mass. Does nothing at
 * all while mass = "size" (a body's area already decides), and walks /proc on a
 * timer of its own while mass = "ram" — so the tick can call it unconditionally.
 * Called from the tick, so the menu, `fwmctl set` and a reload all land here. */
void server_mass_sync(FwmServer *server);
/* Move the sun, and the shadows with it. Called from the tick: in clock mode
 * it re-reads the wall clock on a timer of its own, and in manual mode it
 * notices that an action or `fwmctl set` moved the light. Either way the
 * windows are only walked when the answer actually changed. */
void server_sun_sync(FwmServer *server);
/* Recompute the light NOW and push it at every window, whatever it was doing.
 * The path a config reload and the sun_* actions take, so that turning [sun]
 * on or off, or nudging it by a key, lands on screen in the same frame. */
void server_sun_apply(FwmServer *server);
/* The star: ignite it or put it out to match [star], advance its life by `dt`,
 * draw it on every monitor looking at its desktop, and push the light at the
 * windows while it is moving. Called from the tick, next to the sun.
 *
 * Unlike the sun this cannot skip the windows on a quiet tick: a burning star
 * holds still, but its light depends on WHERE each window is, so a window that
 * moved needs a new answer even when the star did not move at all. The walk is
 * therefore driven by the same thing that moves windows — the tick — and the
 * work per window is the arithmetic in star_light, not nine scene nodes. */
void server_star_sync(FwmServer *server, double dt);
/* Light the fuse: the `star_collapse` action, and the only way to see the end
 * of a star before its fuel runs out. Does nothing if there is no star, or if
 * it has already collapsed. */
void server_star_collapse(FwmServer *server);
/* Light a star where the pointer is, on the desktop being looked at, and put
 * out whatever was burning before it. The `star_spawn` action: a star is a
 * thing with a place, and pointing at the place beats editing [star].x. */
void server_star_spawn(FwmServer *server);
/* Put it out. The `star_off` action. */
void server_star_extinguish(FwmServer *server);
void server_reclaim_memory(void);
FwmView *server_find_view(FwmServer *server, uint32_t id);
void server_camera_settled(FwmServer *server);

/* The slide across the ring's join: the camera has jumped, and this makes that
 * look like one screen of travel instead of a cut. `dir` is +1 when the view
 * moved right off the last desktop onto the first. Stop is idempotent and safe
 * at any time — closing the strip and losing an output both call it. */
void server_wrap_slide_start(FwmServer *server, FwmOutput *out, int dir);
void server_wrap_slide_stop(FwmServer *server, FwmOutput *out);
/* Park the camera on desktop `d`. `seam` marks a step that crossed the ring's
 * join, which is jumped rather than slid. Also the one place that hands the
 * move to the desktop strip when it is open. */
void server_goto_desktop(FwmServer *server, int d, int seam);
/* How much room a window has on `desktop`, in world coordinates: the monitor's
 * usable area minus our status strip minus [tiling] gaps_out. The tiling layout
 * and fake fullscreen share it, so "as large as a window may be" has one
 * answer. See the definition in server_tiling.c. */
void server_work_area(FwmServer *server, int desktop, int *x, int *y, int *w, int *h);
/* Place a spinning window that is being dragged under its grab point. Called
 * once per frame as well as from the physics tick — see the definition. */
void server_drag_swing_place(FwmServer *server);
/* The angle a body should be DRAWN at right now: its simulated angle advanced
 * to this instant. See the definition — this is what keeps a slow rotation from
 * juddering against the display's clock. */
double server_render_angle(FwmServer *server, const PhysicsBody *b);

/* ── server_gestures.c ────────────────────────────────────────────────── */
void server_gestures_register(FwmServer *server);

/* ── server_actions.c ─────────────────────────────────────────────────── */
/* Whether physics is free to rotate this body (see spin_window). */
bool server_can_spin(const PhysicsBody *b);

/* ── server_config.c ──────────────────────────────────────────────────── */
void server_config_path(char *buf, size_t cap);
void server_close_errors_panel(FwmServer *server);

/* ── modes menu (server_actions.c) ────────────────────────────────────── */
/* Declared rather than included: server_internal.h is pulled in by most of the
 * server and has no business dragging cairo along for four ints. */
struct ModesState;
/* Current mode state, for the tray pill and the menu. */
void server_modes_state(FwmServer *server, struct ModesState *out);
/* Open the menu, or close it if it is already open. */
void server_toggle_modes_menu(FwmServer *server);
void server_close_modes_menu(FwmServer *server);
/* Immediate, unanimated close, for teardown. */
void server_kill_modes_menu(FwmServer *server);
/* Apply a click on menu row `row`. `seg` is the segment under the pointer for
 * the rows that carry a segmented control (cava, mass) and ignored for the
 * switch rows. Returns 1 if anything changed. */
int server_modes_menu_click(FwmServer *server, int row, int seg);

/* ── stats menu (server_actions.c) ────────────────────────────────────── */
/* The same three verbs as the modes menu, for the pill next door, and on the
 * same button (see FwmServer.stats_buffer). */
void server_toggle_stats_menu(FwmServer *server);
void server_close_stats_menu(FwmServer *server);
void server_kill_stats_menu(FwmServer *server);
/* Flip sensor `row` on or off. Returns 1 if anything changed. */
int server_stats_menu_click(FwmServer *server, int row);
void server_state_apply_wallpaper(FwmServer *server);

/* Finish a change of wallpaper in progress on this monitor (effect, fade):
 * the new set shown, the old one gone. */
void server_wallpaper_settle(FwmOutput *out);
/* Drop a pick still decoding for this monitor; it is discarded when done. */
void server_wallpaper_cancel_job(FwmOutput *out);
/* The modes menu's choices, remembered across restarts in
 * ~/.local/state/fwm/modes. Applied over the config after every load; saved the
 * moment one of them is clicked. */
void server_state_apply_modes(FwmServer *server);
void server_state_save_modes(FwmServer *server);
/* The liquids made in the liquids menu, and water as edited there, in
 * ~/.local/state/fwm/liquids. Applied over the config after every load (water's
 * colour and viscosity ARE [liquids] keys); saved whenever the menu changes
 * them. */
void server_state_apply_liquids(FwmServer *server);
void server_state_save_liquids(FwmServer *server);
/* Write ~/.local/state/fwm/exit-requested with our pid; see server_config.c. */
void server_state_note_exit(void);

/* ── the settings overlay (server_config.c) ───────────────────────────────
 *
 * `fwmctl save` writes runtime settings to ~/.local/state/fwm/settings, which
 * is applied over config.toml after every load — a dynamic config the socket
 * owns, next to the file the user owns. config.toml is still never written.
 *
 * The largest overlay we will read or write. Nothing sensible reaches it: it
 * is more lines than there are settable options, so a file that hits the cap
 * is one somebody built by hand out of names fwm does not have. */
#define SETTINGS_MAX 256

/* Applied after every config load, before the modes file — see the comment on
 * the implementation for why that order and not the other one. */
void server_state_apply_settings(FwmServer *server);

/* Save one setting, replacing any line already naming it; `value` NULL forgets
 * it instead. Returns 0 if the file could not be written. */
int server_settings_write(const char *name, const char *value);

/* Replace the overlay with every option that differs from what config.toml
 * alone would have given. Returns how many were written, or -1 if the file
 * could not be written (or the baseline is missing, which cannot happen after
 * a normal load). */
int server_settings_save_all(FwmServer *server);

/* Read the overlay back, in file order: what `fwmctl saved` answers with.
 * Returns how many pairs were written to the arrays. */
int server_settings_read(char (*names)[64], char (*values)[64], int max);

/* What every option was worth with the config file ALONE. Called once per load,
 * between parsing the file and applying anything over it — save_all is a
 * question about the difference, and after the overlay nothing else can tell. */
void server_settings_baseline(FwmServer *server);
void server_settings_finish(void);   /* shutdown; frees the baseline */

/* Emit a `setting` event for every option that has moved since the last call.
 * The ONE place the event comes from: an option changes through the socket,
 * through a keybind and through the modes menu, and a per-site emit is two
 * chances to add a fourth route and forget. Called at the end of
 * server_apply_config and after every dispatched action. */
void server_settings_notify(FwmServer *server);

/* What config.toml alone said this option was. What lets `unsave` put a
 * setting back in the same frame instead of asking for a reload — a reload
 * would also throw away every other `set` the session is standing on, which is
 * a heavy price for taking back one line. 0 if there is no baseline. */
int server_settings_file_value(const ConfigOption *opt, char *out, size_t cap);

/* ── server_actions.c ─────────────────────────────────────────────────── */
/* Run a command line through a shell, orphaned so it outlives the key that
 * asked for it. `spawn:`, the terminal action, and the idle locker all use it —
 * there is one way fwm starts a process, not three. */

/* ── server_desktop.c ─────────────────────────────────────────────────── */
void server_toggle_desktop_tiling(FwmServer *server, int d);
void server_toggle_desktop_floating(FwmServer *server, int d);
void server_move_view_to_desktop(FwmServer *server, FwmView *view, int target,
                                 int from_drag);
/* Hand a window over to the rules of the desktop it is now standing on.
 *
 * A desktop's mode is remembered per desktop, but "floating" is worn per
 * window — the flag physics.c reads to hold a window still and let the others
 * through it. The two are put in step when the mode changes and when a window
 * is SENT to another desktop; a window CARRIED there by hand crosses the seam
 * on its coordinates alone, and nothing was telling it whose rules it had just
 * walked under. On two monitors that is a whole screen of the strip you can
 * drag into: drop a window on a floating desktop and it would keep falling. */
void server_body_take_desktop_mode(FwmServer *server, PhysicsBody *b);

/* ── server_input.c ───────────────────────────────────────────────────── */
void server_input_register(FwmServer *server);
uint32_t get_active_modifiers(FwmServer *server);
void server_notify_activity(FwmServer *server);
void server_tick_wake(FwmServer *server);
void launcher_grab_sync(FwmServer *server, bool was_open);
void radial_grab_sync(FwmServer *server, bool was_open);
void mixer_grab_sync(FwmServer *server, bool was_open);
void keyboard_apply_input_config(FwmServer *server, struct wlr_keyboard *kb);
void pointer_apply_input_config(FwmServer *server, struct wlr_input_device *device);

/* ── server_idle.c ────────────────────────────────────────────────────── */
/* fwm's own idle timers: the screens after [idle] blank_after, the locker after
 * lock_after. Driven by the tick's clock and reset by every input path. */
void server_idle_tick(FwmServer *server, double dt);
void server_idle_activity(FwmServer *server);
int  server_idle_consume_wake(FwmServer *server);
void server_idle_set_blanked(FwmServer *server, FwmOutput *out, int blanked);

/* ── server_output.c ──────────────────────────────────────────────────── */
void server_output_register(FwmServer *server);
/* Which monitor a panel (the modes menu, the stats menu) is standing on, from
 * where its node actually is. NULL if it is nowhere on screen. */
FwmOutput *server_panel_output(FwmServer *server, struct wlr_scene_buffer *buf);
/* Re-place every monitor from the current [[output]] entries. Called on reload;
 * a monitor arriving applies its own entry as it joins. */
void server_outputs_apply_config(FwmServer *server);
/* Bring every monitor's grass in line with [grass]: grow it, tear it out, or
 * regrow it for knobs that changed. Called from the tick, like the cava sync,
 * so `fwmctl set grass.*` and a config reload both land through one path. */
void server_grass_sync(FwmServer *server);
/* The same for [sidebar]: start or stop the feed, build, rebuild or drop each
 * monitor's column, sample the readouts for `dt` seconds and repaint whatever
 * changed. Called from the tick. */
void server_sidebar_sync(FwmServer *server, double dt);
/* [orb]: built while it is on, dropped when it is off, moved and repainted
 * once a tick on the first monitor that is up. */
void server_orb_sync(FwmServer *server, double dt);

/* ── server_space.c ───────────────────────────────────────────────────── */
/* The solar-system wallpaper. Picked like an image (FWM_SPACE_PICK through
 * server_set_wallpaper) for one monitor or the un-named set; drawn on its own
 * timer at [space] fps, not on the physics tick. */
bool server_space_on_output(FwmServer *server, FwmOutput *out);
/* A pick for `output` ("" = the un-named set): on for the solar system, off
 * when an image was picked instead. Only records; the timer does the rest. */
void server_space_pick(FwmServer *server, const char *output, bool on);
/* Once a tick: (dis)arm the timer for what is on screen now. Cheap. */
void server_space_sync(FwmServer *server);
/* After a config reload: planets and star swap to what [space] now says. */
void server_space_config(FwmServer *server);
/* GPU reset: drop the pictures and the program; the next frame builds both. */
void server_space_gpu_release(FwmServer *server);
void server_space_output_gone(FwmServer *server, FwmOutput *out);
void server_space_finish(FwmServer *server);

/* ── server_liquid.c ──────────────────────────────────────────────────── */
/* Once a tick, after the windows are placed: hand the worker its next step if
 * the last one is done, and put the newest picture on every screen that can
 * see it. `elapsed` is the real time the tick covers. */
void server_liquid_sync(FwmServer *server, double elapsed);
/* Before the physics steps: what the liquid did to the windows in it over its
 * last step, for the physics to carry on over the same stretch of time. */
void server_liquid_forces(FwmServer *server);
/* Whether the frame loop must keep running at full rate for the liquid. */
bool server_liquid_busy(FwmServer *server);
/* GPU reset: let go of the picture; the next tick paints a new one. */
void server_liquid_gpu_release(FwmServer *server);
void server_liquid_output_gone(FwmServer *server, FwmOutput *out);
/* Teardown: stop the worker and drop everything, while the renderer the
 * picture came from is still standing. */
void server_liquid_finish(FwmServer *server);

/* ── server_pointer.c ─────────────────────────────────────────────────── */
void server_pointer_register(FwmServer *server);
struct FwmView *view_at(FwmServer *server, double lx, double ly,
                        struct wlr_surface **surface, double *sx, double *sy);
void idle_inhibit_refresh(FwmServer *server);
/* Put the cursor where a lock that is letting go asked for it to be found. */
void pointer_apply_constraint_hint(FwmServer *server,
                                   struct wlr_pointer_constraint_v1 *constraint);

/* ── server_shell.c ───────────────────────────────────────────────────── */
void server_shell_register(FwmServer *server);

/* ── server_seat.c ────────────────────────────────────────────────────────
 * The seat's own business: selections, drag-and-drop, pointer constraints,
 * cursor shape, activation. The cursor half calls into these three. */
void server_seat_register(FwmServer *server);
void drag_icon_update_position(FwmServer *server);
FwmView *view_from_surface(FwmServer *server, struct wlr_surface *surface);
void constraints_follow_focus(FwmServer *server, struct wlr_surface *surface);
void constraints_drop_unless(FwmServer *server, struct wlr_surface *surface);

/* ── server_drag.c ────────────────────────────────────────────────────────
 * What a held mouse button MEANS: moving, resizing, turning, swapping. All of
 * it lives between a press and its release, and ends by handing momentum to
 * the simulation. */
bool server_drag_motion(FwmServer *server, double lx, double ly,
                        const struct timespec *now);
bool server_drag_press(FwmServer *server, uint32_t button, double lx, double ly,
                       const struct timespec *now);
void server_drag_release(FwmServer *server, double lx, double ly);
/* Bring a dragged window along when the camera slides under it — edge
 * auto-scroll, above all. Called from the tick while any camera is moving. */
void server_drag_follow_camera(FwmServer *server);

/* A wlroots button code as [mouse] names it, or -1. */
int button_to_fwm(uint32_t button);

#endif /* FWM_SERVER_INTERNAL_H */
