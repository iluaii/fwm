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

#include "config_internal.h"
#include "toml.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <math.h>

/* ── physics defaults (mirrors old defines.h) ────────────────────────── */

static const PhysicsConfig physics_defaults = {
    .friction               = 0.97,
    .mass_density           = 0.0005,
    .mass_mode              = PHYSICS_MASS_SIZE,
    .mass_ram_ref           = 300.0,
    .mass_ram_max           = 20.0,
    /* Off, and with the break speed left to follow max_throw_speed: a window
     * cannot then be destroyed by anything lighter than itself. */
    .hp                     = 0,
    .hp_break_speed         = 0.0,
    .throw_speed_multiplier = 0.65,
    .max_throw_speed        = 1800.0,
    .stop_speed_threshold   = 1.0,
    .restitution            = 0.75,
    .gravity                = 200.0,
    .tick_rate              = 60.0,
    /* Bars are scenery, not furniture: the world keeps the shape it always
     * had unless the config asks for the other one. */
    .solid_bars             = 0,
    /* No profiles, every desktop on the world's own values, and the gravity
     * ladder cycle_gravity has always climbed. Spelled out because this struct
     * is also assigned wholesale on the paths that never reach load_physics
     * (no config file, unreadable file, syntax error). */
    .profile_count      = 0,
    .desktop_profile    = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 },
    .gravity_steps      = { 0.0, 0.15, 1.0 },
    .gravity_step_count = 3,
};

/* ── diagnostics ─────────────────────────────────────────────────────── */

/* Record a config problem. Never fatal: the caller carries on with defaults for
 * whatever it could not read, so a typo can never cost the user their session. */
void config_report_error(FwmConfig *cfg, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[CONFIG_ERR_LEN];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    fprintf(stderr, "fwm config: %s\n", buf);
    cfg->error_total++;
    if (cfg->error_count < CONFIG_MAX_ERRORS) {
        snprintf(cfg->errors[cfg->error_count].msg, CONFIG_ERR_LEN, "%s", buf);
        cfg->error_count++;
    }
}

/* Actions understood by server_dispatch_action. Kept here so a typo in a bind
 * is reported at load time instead of silently doing nothing when pressed. */
int action_is_known(const char *a) {
    static const char *exact[] = {
        "killclient", "toggle_tiling", "toggle_split", "EXIT", "RESTART", "show_hints",
        "show_errors", "reload_config", "wallpaper_picker", "wallpaper_reroll",
        "group_toggle", "group_next",
        "group_prev", "group_add", "cycle_gravity", "pin_window",
        "toggle_nocollide", "toggle_nocollide_all", "toggle_tiling_all",
        "toggle_floating", "toggle_floating_all",
        "calm_all", "fake_fullscreen", "real_fullscreen",
        "launcher", "toggle_tray", "spin_window", "spin_all", "terminal",
        "expo", "toggle_wrap", "modes_menu", "stats_menu", FWM_RADIAL_ACTION,
        FWM_MIXER_ACTION,
        "toggle_sun", "sun_mode",
        "star_spawn", "star_off", "star_collapse",
        "liquids_menu", "liquid_bucket",
        "screenshot", "screenshot_region",
        "output_off", "toggle_internal_output", "outputs_on", NULL
    };
    static const char *prefixes[] = {
        "spawn:", "view:", "move_camera:", "tile_focus:", "tile_move:",
        /* The screen pair as well as the desktop pair. Missing here, these two
         * were rejected at load time as unknown actions while
         * server_dispatch_action implemented them and config.toml.example
         * shipped nine binds using them: every one of those reported an error
         * and did nothing when pressed. Nothing shadows anything — the colon
         * makes "move_to:" and "move_to_output:" disjoint prefixes — so the
         * order here is only for reading. */
        "move_to_output_view:", "move_to_output:",
        "move_to:", "move_to_view:", "swap_desktop:", "global:",
        "sun_azimuth:", "sun_elevation:", "set:", "volume:", "focus_output:",
        "plane:", FWM_MODE_ACTION, NULL
    };
    for (int i = 0; exact[i]; i++)
        if (strcmp(a, exact[i]) == 0) return 1;
    for (int i = 0; prefixes[i]; i++)
        if (strncmp(a, prefixes[i], strlen(prefixes[i])) == 0) return 1;
    return 0;
}

/* ── mod key parsing ─────────────────────────────────────────────────── */

unsigned int parse_mod_token(const char *tok) {
    if (strcmp(tok, "super") == 0)  return FWM_MOD_LOGO;
    if (strcmp(tok, "alt")   == 0)  return FWM_MOD_ALT;
    if (strcmp(tok, "ctrl")  == 0)  return FWM_MOD_CTRL;
    if (strcmp(tok, "shift") == 0)  return FWM_MOD_SHIFT;
    return 0;
}

// Split string helper because strsep modifies the pointer and we want a clean implementation.
int parse_bind_key(const char *str, unsigned int *mod_out, xkb_keysym_t *key_out) {
    char buf[128];
    strncpy(buf, str, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    *mod_out = 0;
    *key_out = XKB_KEY_NoSymbol;

    char *tokens[8];
    int   n = 0;
    char *p = buf;
    char *tok;
    
    // Using standard strsep-like behavior or manual tokenization.
    // We can use strsep here since we make a local copy in buf.
    while ((tok = strsep(&p, "+")) != NULL && n < 8) {
        tokens[n++] = tok;
    }

    if (n == 0) return 0;

    /* An unknown word in a modifier position is a typo, not a modifier — the
     * same rule parse_mouse_key has always applied to [mouse]. Folding in a
     * zero instead is what made "Super+q" (or "control+q", or "shft+q") a bind
     * on the BARE key: config_binds.c reports nothing, the sheet shows no
     * modifier, and pressing q on its own kills the window. Modifier names are
     * lower case; the keysym after them is the only case-insensitive part. */
    for (int i = 0; i < n - 1; i++) {
        unsigned int m = parse_mod_token(tokens[i]);
        if (!m) return 0;   /* caller reports it with the full bind string */
        *mod_out |= m;
    }

    // Convert keysym name to xkb_keysym_t.
    // If the key is e.g. "Return", xkb_keysym_from_name expects "Return".
    // Special key names in xkbcommon might be slightly different than X11 but mostly they align.
    // XStringToKeysym and xkb_keysym_from_name are highly compatible.
    // We need to map some common ones if they differ, but standard ones like "Return", "space", "q", "Escape" are identical.
    const char *keyname = tokens[n - 1];
    
    // In TOML, we had "Return", "space", "q", "t", "d", "f", "h", "l", "p", "n", "c", "g", "Escape", "question", etc.
    // X11 "Escape" -> xkbcommon "Escape".
    // X11 "Return" -> xkbcommon "Return".
    // X11 "space" -> xkbcommon "space".
    // X11 "question" -> xkbcommon "question".
    *key_out = xkb_keysym_from_name(keyname, XKB_KEYSYM_CASE_INSENSITIVE);
    if (*key_out == XKB_KEY_NoSymbol) {
        // Some fallback matches
        if (strcmp(keyname, "Return") == 0) *key_out = XKB_KEY_Return;
        else if (strcmp(keyname, "Escape") == 0) *key_out = XKB_KEY_Escape;
        else if (strcmp(keyname, "space") == 0) *key_out = XKB_KEY_space;
        else if (strcmp(keyname, "question") == 0) *key_out = XKB_KEY_question;
        else return 0; /* caller reports it with the full bind string */
    }
    return 1;
}

/* ── physics section ─────────────────────────────────────────────────── */

#define LOAD_DOUBLE(tbl, field, cfg_field) \
    do { \
        toml_datum_t _d = toml_double_in(tbl, field); \
        if (_d.ok) cfg_field = _d.u.d; \
    } while (0)

/* One [physics.<name>] profile: the world's values, with whatever the table
 * writes over the top, plus the desktops it claims. */
static void load_physics_profile(FwmConfig *cfg, toml_table_t *tbl, const char *name) {
    PhysicsConfig *p = &cfg->physics;
    if (p->profile_count >= CONFIG_MAX_PROFILES) {
        config_report_error(cfg, "[physics.%s]: too many profiles (max %d) — ignored",
                            name, CONFIG_MAX_PROFILES);
        return;
    }

    PhysicsProfileConfig *pr = &p->profiles[p->profile_count];
    snprintf(pr->name, sizeof(pr->name), "%s", name);
    pr->friction     = p->friction;
    pr->mass_density = p->mass_density;
    pr->restitution  = p->restitution;
    pr->gravity      = p->gravity;

    LOAD_DOUBLE(tbl, "friction",     pr->friction);
    LOAD_DOUBLE(tbl, "mass_density", pr->mass_density);
    LOAD_DOUBLE(tbl, "restitution",  pr->restitution);
    LOAD_DOUBLE(tbl, "gravity",      pr->gravity);

    /* A profile nothing points at is dead weight, and silence about it is the
     * kind of thing that costs an evening. */
    toml_array_t *desks = toml_array_in(tbl, "desktops");
    int claimed = 0;
    for (int i = 0; desks && i < toml_array_nelem(desks); i++) {
        toml_datum_t d = toml_int_at(desks, i);
        if (!d.ok) continue;
        if (d.u.i < 0 || d.u.i >= FWM_DESKTOPS) {
            config_report_error(cfg, "[physics.%s]: desktop %lld out of range 0..%d — ignored",
                                name, (long long)d.u.i, FWM_DESKTOPS - 1);
            continue;
        }
        p->desktop_profile[d.u.i] = p->profile_count;
        claimed++;
    }
    if (!claimed)
        config_report_error(cfg, "[physics.%s]: no desktops = [...] — profile unused", name);

    p->profile_count++;
}

static void load_physics(toml_table_t *root, FwmConfig *cfg) {
    PhysicsConfig *p = &cfg->physics;
    *p = physics_defaults;
    p->profile_count = 0;
    for (int i = 0; i < FWM_DESKTOPS; i++) p->desktop_profile[i] = -1;
    /* Zero-g, a lick of gravity, and earth — what cycle_gravity has always
     * walked, now merely the default list rather than the only one. */
    p->gravity_steps[0] = 0.0;
    p->gravity_steps[1] = 0.15;
    p->gravity_steps[2] = 1.0;
    p->gravity_step_count = 3;

    toml_table_t *tbl = toml_table_in(root, "physics");
    if (!tbl) return;

    LOAD_DOUBLE(tbl, "friction",               p->friction);
    LOAD_DOUBLE(tbl, "mass_density",           p->mass_density);
    LOAD_DOUBLE(tbl, "throw_speed_multiplier", p->throw_speed_multiplier);
    LOAD_DOUBLE(tbl, "max_throw_speed",        p->max_throw_speed);
    LOAD_DOUBLE(tbl, "stop_speed_threshold",   p->stop_speed_threshold);
    LOAD_DOUBLE(tbl, "restitution",            p->restitution);
    LOAD_DOUBLE(tbl, "gravity",                p->gravity);
    LOAD_DOUBLE(tbl, "tick_rate",              p->tick_rate);
    LOAD_DOUBLE(tbl, "mass_ram_ref",           p->mass_ram_ref);
    LOAD_DOUBLE(tbl, "mass_ram_max",           p->mass_ram_max);
    LOAD_DOUBLE(tbl, "hp_break_speed",         p->hp_break_speed);
    toml_datum_t sb = toml_bool_in(tbl, "solid_bars");
    if (sb.ok) p->solid_bars = sb.u.b ? 1 : 0;
    /* There is deliberately no "hp" key to go with it: breakable windows are
     * session state, turned on from the modes menu and never restored from
     * anywhere. See PhysicsConfig.hp. */

    toml_datum_t mm = toml_string_in(tbl, "mass");
    if (mm.ok) {
        if      (strcmp(mm.u.s, "size") == 0) p->mass_mode = PHYSICS_MASS_SIZE;
        else if (strcmp(mm.u.s, "area") == 0) p->mass_mode = PHYSICS_MASS_SIZE;
        else if (strcmp(mm.u.s, "ram")  == 0) p->mass_mode = PHYSICS_MASS_RAM;
        else if (strcmp(mm.u.s, "memory") == 0) p->mass_mode = PHYSICS_MASS_RAM;
        else config_report_error(cfg, "[physics] mass: unknown value \"%s\" (size | ram)",
                                 mm.u.s);
        free(mm.u.s);
    }

    /* A reference of zero divides every window's weight by nothing at all, and
     * a ceiling below 1 would make a memory hog LIGHTER than an idle one. */
    if (p->mass_ram_ref < 1.0)  p->mass_ram_ref = 1.0;
    if (p->mass_ram_max < 1.0)  p->mass_ram_max = 1.0;
    if (p->mass_ram_max > 200.0) p->mass_ram_max = 200.0;

    /* A break speed near zero divides by nothing and makes the gentlest touch
     * lethal, which is not a configuration anybody wants to arrive at by
     * typo. Zero and below keep their meaning ("use max_throw_speed"). */
    if (p->hp_break_speed > 0.0 && p->hp_break_speed < 50.0) {
        config_report_error(cfg, "[physics] hp_break_speed: %.0f is too low to survive — "
                                 "raised to 50", p->hp_break_speed);
        p->hp_break_speed = 50.0;
    }

    toml_array_t *steps = toml_array_in(tbl, "gravity_steps");
    if (steps) {
        int n = toml_array_nelem(steps);
        int count = 0;
        for (int i = 0; i < n && count < CONFIG_MAX_GRAVITY_STEPS; i++) {
            toml_datum_t d = toml_double_at(steps, i);
            if (!d.ok) {
                toml_datum_t di = toml_int_at(steps, i);   /* "1" is not "1.0" */
                if (!di.ok) continue;
                d.u.d = (double)di.u.i;
            }
            p->gravity_steps[count++] = d.u.d;
        }
        if (count > 0) p->gravity_step_count = count;
        else config_report_error(cfg, "[physics] gravity_steps: no usable numbers — "
                                      "keeping the built-in steps");
        if (n > CONFIG_MAX_GRAVITY_STEPS)
            config_report_error(cfg, "[physics] gravity_steps: only the first %d are used",
                                CONFIG_MAX_GRAVITY_STEPS);
    }

    /* Sub-tables of [physics] are profiles; the scalars above are not. Walked
     * after them so a profile inherits the world's final values. */
    for (int i = 0; ; i++) {
        const char *key = toml_key_in(tbl, i);
        if (!key) break;
        toml_table_t *sub = toml_table_in(tbl, key);
        if (sub) load_physics_profile(cfg, sub, key);
    }
}

/* ── tiling section ──────────────────────────────────────────────────── */

/* `[tiling] default` — what the ten desktops come up as. Three spellings, all
 * meaning the same array:
 *
 *   default = true                     every desktop tiled
 *   default = "floating"               every desktop in that mode
 *   default = ["physics", "tiling"]    desktop by desktop
 *
 * The array names desktops from the first one up and stops where it stops: a
 * desktop it does not reach keeps the built-in answer, tiling. That is the
 * predictable reading of a short list — `["physics"]` makes the first desktop
 * the physics one and leaves the other nine as they would have been.
 *
 * The built-in answer is tiling rather than physics so that a first start, with
 * no config at all, is a desktop to work on; physics is a Super+T away. */
static int mode_from_name(const char *s, int *out) {
    if      (strcmp(s, "physics")  == 0) *out = 0;
    else if (strcmp(s, "tiling")   == 0) *out = 1;
    else if (strcmp(s, "floating") == 0) *out = 2;
    else return 0;
    return 1;
}

static void load_default_modes(toml_table_t *tbl, TilingConfig *t, FwmConfig *cfg) {
    toml_datum_t b = toml_bool_in(tbl, "default");
    if (b.ok) {
        for (int d = 0; d < FWM_DESKTOPS; d++) t->default_mode[d] = b.u.b ? 1 : 0;
        return;
    }

    toml_datum_t s = toml_string_in(tbl, "default");
    if (s.ok) {
        int m;
        if (mode_from_name(s.u.s, &m))
            for (int d = 0; d < FWM_DESKTOPS; d++) t->default_mode[d] = m;
        else
            config_report_error(cfg, "[tiling] default: unknown mode \"%s\" "
                                     "(physics, tiling, floating)", s.u.s);
        free(s.u.s);
        return;
    }

    toml_array_t *arr = toml_array_in(tbl, "default");
    if (!arr) return;
    for (int d = 0; d < FWM_DESKTOPS; d++) {
        toml_datum_t e = toml_string_at(arr, d);
        if (!e.ok) break;
        int m;
        if (mode_from_name(e.u.s, &m)) t->default_mode[d] = m;
        else config_report_error(cfg, "[tiling] default[%d]: unknown mode \"%s\" "
                                      "(physics, tiling, floating)", d, e.u.s);
        free(e.u.s);
    }
}

static void load_tiling(toml_table_t *root, TilingConfig *t, FwmConfig *cfg) {
    t->gaps_in    = 6;
    t->gaps_out   = 14;
    t->anim_speed = 12.0; /* ~250 ms glide */
    t->pickup     = 0.28; /* big enough to still be the window you picked up */
    t->spawn_cursor = 1;
    for (int d = 0; d < FWM_DESKTOPS; d++) t->default_mode[d] = 1;  /* tiling */
    t->remember     = 0;
    t->split_ratio  = 0.5;
    t->force_split  = -1;   /* the longer side of the slot */
    t->smart_gaps   = 0;

    toml_table_t *tbl = toml_table_in(root, "tiling");
    if (!tbl) return;

    toml_datum_t d;
    d = toml_int_in(tbl, "gaps_in");
    if (d.ok) t->gaps_in = (int)d.u.i;
    d = toml_int_in(tbl, "gaps_out");
    if (d.ok) t->gaps_out = (int)d.u.i;
    LOAD_DOUBLE(tbl, "anim_speed", t->anim_speed);
    LOAD_DOUBLE(tbl, "pickup", t->pickup);
    toml_datum_t sc = toml_bool_in(tbl, "spawn_cursor");
    if (sc.ok) t->spawn_cursor = sc.u.b;
    toml_datum_t rm = toml_bool_in(tbl, "remember");
    if (rm.ok) t->remember = rm.u.b;
    toml_datum_t sg = toml_bool_in(tbl, "smart_gaps");
    if (sg.ok) t->smart_gaps = sg.u.b;
    LOAD_DOUBLE(tbl, "split_ratio", t->split_ratio);
    d = toml_string_in(tbl, "force_split");
    if (d.ok) {
        if      (strcmp(d.u.s, "auto")       == 0) t->force_split = -1;
        else if (strcmp(d.u.s, "vertical")   == 0) t->force_split = 0;
        else if (strcmp(d.u.s, "horizontal") == 0) t->force_split = 1;
        else config_report_error(cfg, "[tiling] force_split: unknown value \"%s\" "
                                      "(auto, vertical, horizontal)", d.u.s);
        free(d.u.s);
    }
    load_default_modes(tbl, t, cfg);

    /* A window squeezed to nothing is not a split, it is a window that has
     * gone. Either side keeps a tenth of the space at the least; the divider
     * can still be dragged past this by hand, where a floor of its own —
     * bsp_ratio_limits, which knows what the clients will actually accept —
     * takes over. */
    if (t->split_ratio < 0.1) t->split_ratio = 0.1;
    if (t->split_ratio > 0.9) t->split_ratio = 0.9;

    if (t->gaps_in < 0) t->gaps_in = 0;
    if (t->gaps_out < 0) t->gaps_out = 0;
    /* Past most of the screen it is not a window in the hand any more, it is
     * the layout you were trying to leave. */
    if (t->pickup < 0.0) t->pickup = 0.0;
    if (t->pickup > 0.9) t->pickup = 0.9;
}

/* ── camera section ──────────────────────────────────────────────────── */

static void load_camera(toml_table_t *root, CameraConfig *c) {
    c->anim_ms = 350.0;
    c->free_speed = 14.0;
    c->wrap = 0;
    c->back_and_forth = 1;

    toml_table_t *tbl = toml_table_in(root, "camera");
    if (!tbl) return;

    LOAD_DOUBLE(tbl, "anim_ms", c->anim_ms);
    LOAD_DOUBLE(tbl, "free_speed", c->free_speed);
    toml_datum_t w = toml_bool_in(tbl, "wrap");
    if (w.ok) c->wrap = w.u.b ? 1 : 0;
    toml_datum_t bf = toml_bool_in(tbl, "back_and_forth");
    if (bf.ok) c->back_and_forth = bf.u.b ? 1 : 0;
}

/* ── star section ────────────────────────────────────────────────────── */

static void load_star(toml_table_t *root, StarConfig *c, FwmConfig *cfg) {
    c->enabled        = 0;   /* nothing about a desktop needs a star in it */
    c->desktop        = 0;
    c->x              = 480.0;
    c->y              = 260.0;
    c->height         = 620.0;
    c->radius         = 90.0;
    c->mass           = 1.10;  /* an ember, until something is thrown at it */
    c->mass_max       = 6.0;
    c->mass_per_throw = 0.06;
    c->throw_speed    = 1400.0;
    c->pull           = 260.0;
    c->weight         = 480000.0;
    c->orrery_size    = 0.16;
    c->lifetime_s     = 4.0 * 3600.0;
    c->collapse_s     = 2.2;
    c->pulsar_hz      = 2.4;
    c->length         = 18.0;
    c->length_max     = 90.0;
    c->opacity        = 0.5;

    /* Called with no document at all to seed the defaults, before the file is
     * read and again when there is no file to read. */
    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "star");
    if (!tbl) return;

    toml_datum_t e = toml_bool_in(tbl, "enabled");
    if (e.ok) c->enabled = e.u.b ? 1 : 0;
    toml_datum_t d = toml_int_in(tbl, "desktop");
    if (d.ok) {
        /* Range-checked like [[rule]] and [[output]] are, because nothing
         * downstream clamps it back. star_settle clamps a copy to place the
         * star in the world, but star_pull and the shadow pass both ask
         * `body->desktop_id == cfg->desktop` — so a desktop outside the strip
         * lit a star on desktop 0 that pulled on nothing and cast no shadow,
         * silently. */
        if (d.u.i < 0 || d.u.i >= FWM_DESKTOPS)
            config_report_error(cfg, "[star] desktop %lld out of range 0..%d — ignored",
                                (long long)d.u.i, FWM_DESKTOPS - 1);
        else
            c->desktop = (int)d.u.i;
    }
    LOAD_DOUBLE(tbl, "x", c->x);
    LOAD_DOUBLE(tbl, "y", c->y);
    LOAD_DOUBLE(tbl, "height", c->height);
    LOAD_DOUBLE(tbl, "radius", c->radius);
    LOAD_DOUBLE(tbl, "mass", c->mass);
    LOAD_DOUBLE(tbl, "mass_max", c->mass_max);
    LOAD_DOUBLE(tbl, "mass_per_throw", c->mass_per_throw);
    LOAD_DOUBLE(tbl, "throw_speed", c->throw_speed);
    LOAD_DOUBLE(tbl, "pull", c->pull);
    LOAD_DOUBLE(tbl, "weight", c->weight);
    LOAD_DOUBLE(tbl, "orrery_size", c->orrery_size);
    LOAD_DOUBLE(tbl, "lifetime_s", c->lifetime_s);
    LOAD_DOUBLE(tbl, "collapse_s", c->collapse_s);
    LOAD_DOUBLE(tbl, "pulsar_hz", c->pulsar_hz);
    LOAD_DOUBLE(tbl, "length", c->length);
    LOAD_DOUBLE(tbl, "length_max", c->length_max);
    LOAD_DOUBLE(tbl, "opacity", c->opacity);

    if (c->height < 1.0)      c->height = 1.0;
    if (c->radius < 1.0)      c->radius = 1.0;
    if (c->collapse_s < 0.1)  c->collapse_s = 0.1;
    if (c->lifetime_s < 1.0)  c->lifetime_s = 1.0;
}

/* ── decor section ───────────────────────────────────────────────────── */

/* Parse "#RRGGBB" or "#RRGGBBAA" into RGBA floats. Returns 0 on bad input. */
int parse_hex_color(const char *s, float out[4]) {
    if (!s || s[0] != '#') return 0;
    size_t len = strlen(s + 1);
    if (len != 6 && len != 8) return 0;

    unsigned int v[4] = {0, 0, 0, 255};
    for (size_t i = 0; i < len / 2; i++) {
        char buf[3] = { s[1 + i*2], s[2 + i*2], 0 };
        char *end;
        v[i] = (unsigned int)strtoul(buf, &end, 16);
        if (*end) return 0;
    }
    for (int i = 0; i < 4; i++) out[i] = v[i] / 255.0f;
    // wlr_scene_rect expects premultiplied alpha
    for (int i = 0; i < 3; i++) out[i] *= out[3];
    return 1;
}

const char *const wallpaper_transition_names[WALLPAPER_TRANSITION_COUNT] = {
    "random", "fade", "ripple", "burn", "develop", "shatter", "vortex", "glitch",
};

const char *const window_fx_names[WINDOW_FX_COUNT] = {
    "random", "cycle", "none", "fade", "burn", "develop", "glitch", "vortex", "dust",
};

static void load_window_fx(toml_table_t *tbl, FwmConfig *cfg, const char *key, int *out) {
    toml_datum_t d = toml_string_in(tbl, key);
    if (!d.ok) return;
    int found = -1;
    for (int i = 0; i < WINDOW_FX_COUNT; i++)
        if (strcmp(d.u.s, window_fx_names[i]) == 0) found = i;
    if (found >= 0) *out = found;
    else config_report_error(cfg, "[decor] %s: unknown value \"%s\" (use random, cycle, "
                                  "none, fade, burn, develop, glitch, vortex or dust)",
                             key, d.u.s);
    free(d.u.s);
}

static void load_decor(toml_table_t *root, FwmConfig *cfg) {
    DecorConfig *dc = &cfg->decor;
    dc->border_width = 2;
    parse_hex_color("#7aa2f7", dc->col_active);   /* soft blue */
    parse_hex_color("#3b4261", dc->col_inactive); /* muted slate */
    dc->fade_in_ms = 260.0;
    dc->wallpaper_fade_ms = 420.0;
    dc->wallpaper_transition = WALLPAPER_TRANSITION_RANDOM;
    dc->wallpaper_transition_ms = 1100.0;
    dc->window_open = WINDOW_FX_NONE;
    dc->window_close = WINDOW_FX_RANDOM;
    dc->window_fx_ms = 480.0;
    dc->tray_opacity = 0.92;
    dc->tray_yield = 0;
    dc->launcher_opacity = 0.92;
    dc->icon_theme[0] = '\0';
    dc->color_source = COLOR_SOURCE_CONFIG;
    dc->tint_strength = 0.4;
    dc->inactive_opacity = 0.92;
    dc->dim_ms = 140.0;

    toml_table_t *tbl = toml_table_in(root, "decor");
    if (!tbl) return;

    toml_datum_t d;
    d = toml_int_in(tbl, "border_width");
    if (d.ok) dc->border_width = (int)d.u.i;
    if (dc->border_width < 0) dc->border_width = 0;

    d = toml_string_in(tbl, "col_active");
    if (d.ok) {
        if (!parse_hex_color(d.u.s, dc->col_active))
            config_report_error(cfg, "[decor] col_active: \"%s\" is not #RRGGBB[AA]", d.u.s);
        free(d.u.s);
    }
    d = toml_string_in(tbl, "col_inactive");
    if (d.ok) {
        if (!parse_hex_color(d.u.s, dc->col_inactive))
            config_report_error(cfg, "[decor] col_inactive: \"%s\" is not #RRGGBB[AA]", d.u.s);
        free(d.u.s);
    }
    LOAD_DOUBLE(tbl, "fade_in_ms", dc->fade_in_ms);
    LOAD_DOUBLE(tbl, "wallpaper_fade_ms", dc->wallpaper_fade_ms);
    LOAD_DOUBLE(tbl, "wallpaper_transition_ms", dc->wallpaper_transition_ms);
    if (dc->wallpaper_transition_ms < 0.0) dc->wallpaper_transition_ms = 0.0;
    LOAD_DOUBLE(tbl, "window_fx_ms", dc->window_fx_ms);
    if (dc->window_fx_ms < 0.0) dc->window_fx_ms = 0.0;
    load_window_fx(tbl, cfg, "window_open", &dc->window_open);
    load_window_fx(tbl, cfg, "window_close", &dc->window_close);
    d = toml_string_in(tbl, "wallpaper_transition");
    if (d.ok) {
        int found = -1;
        for (int i = 0; i < WALLPAPER_TRANSITION_COUNT; i++)
            if (strcmp(d.u.s, wallpaper_transition_names[i]) == 0) found = i;
        if (found >= 0) dc->wallpaper_transition = found;
        else config_report_error(cfg, "[decor] wallpaper_transition: unknown value \"%s\" "
                                      "(use random, fade, ripple, burn, develop, shatter, "
                                      "vortex or glitch)", d.u.s);
        free(d.u.s);
    }
    d = toml_string_in(tbl, "icon_theme");
    if (d.ok) { snprintf(dc->icon_theme, sizeof(dc->icon_theme), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "color_source");
    if (d.ok) {
        if (strcmp(d.u.s, "wallpaper") == 0)   dc->color_source = COLOR_SOURCE_WALLPAPER;
        else if (strcmp(d.u.s, "config") == 0) dc->color_source = COLOR_SOURCE_CONFIG;
        else config_report_error(cfg, "[decor] color_source: unknown value \"%s\" "
                                      "(use \"config\" or \"wallpaper\")", d.u.s);
        free(d.u.s);
    }
    LOAD_DOUBLE(tbl, "tint_strength", dc->tint_strength);
    if (dc->tint_strength < 0.0) dc->tint_strength = 0.0;
    if (dc->tint_strength > 1.0) dc->tint_strength = 1.0;
    LOAD_DOUBLE(tbl, "tray_opacity", dc->tray_opacity);
    toml_datum_t ty = toml_bool_in(tbl, "tray_yield");
    if (ty.ok) dc->tray_yield = ty.u.b ? 1 : 0;
    LOAD_DOUBLE(tbl, "launcher_opacity", dc->launcher_opacity);
    if (dc->tray_opacity < 0.0) dc->tray_opacity = 0.0;
    if (dc->tray_opacity > 1.0) dc->tray_opacity = 1.0;
    if (dc->launcher_opacity < 0.0) dc->launcher_opacity = 0.0;
    if (dc->launcher_opacity > 1.0) dc->launcher_opacity = 1.0;
    LOAD_DOUBLE(tbl, "inactive_opacity", dc->inactive_opacity);
    if (dc->inactive_opacity < 0.0) dc->inactive_opacity = 0.0;
    if (dc->inactive_opacity > 1.0) dc->inactive_opacity = 1.0;
    LOAD_DOUBLE(tbl, "dim_ms", dc->dim_ms);
    if (dc->dim_ms < 0.0) dc->dim_ms = 0.0;
}

/* ── glass section ───────────────────────────────────────────────────── */

static void load_glass(toml_table_t *root, FwmConfig *cfg) {
    GlassConfig *g = &cfg->glass;

    g->enabled = 0;      /* a decoration, off until asked for */
    /* Wide enough that nothing behind a panel is still legible through it,
     * which is the whole point: a frost you can read a window through is a
     * panel with a window printed on it. */
    g->radius  = 28.0;
    /* Half the island, near enough. Much above this and the frost stops being
     * visible at all; much below and the text on a pill has to compete with
     * whatever is on the wallpaper under it. */
    g->fill    = 0.55;
    g->tint    = 0.0;
    parse_hex_color("#000000", g->tint_color);
    g->brightness = 1.0;

    g->shadow         = 1;
    /* A panel lies ON the desktop; a window floats above it. [sun] length is
     * 34px at 45 degrees for that reason, and this is deliberately a third of
     * it — the same light, a much shorter cast. */
    g->shadow_length  = 10.0;
    g->shadow_blur    = 18.0;
    g->shadow_opacity = 0.5;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "glass");
    if (!tbl) return;

    toml_datum_t e = toml_bool_in(tbl, "enabled");
    if (e.ok) g->enabled = e.u.b ? 1 : 0;
    toml_datum_t s = toml_bool_in(tbl, "shadow");
    if (s.ok) g->shadow = s.u.b ? 1 : 0;

    LOAD_DOUBLE(tbl, "radius",         g->radius);
    LOAD_DOUBLE(tbl, "fill",           g->fill);
    LOAD_DOUBLE(tbl, "tint",           g->tint);
    LOAD_DOUBLE(tbl, "brightness",     g->brightness);
    LOAD_DOUBLE(tbl, "shadow_length",  g->shadow_length);
    LOAD_DOUBLE(tbl, "shadow_blur",    g->shadow_blur);
    LOAD_DOUBLE(tbl, "shadow_opacity", g->shadow_opacity);

    toml_datum_t c = toml_string_in(tbl, "tint_color");
    if (c.ok) {
        if (!parse_hex_color(c.u.s, g->tint_color))
            config_report_error(cfg, "[glass] tint_color: \"%s\" is not #RRGGBB[AA]", c.u.s);
        free(c.u.s);
    }

    if (g->radius < 0.0)     g->radius = 0.0;
    if (g->radius > 128.0)   g->radius = 128.0;
    /* Zero would make the coverage the mask is divided by zero, and every
     * panel would come back as a full rectangle of glass. */
    if (g->fill < 0.02)      g->fill = 0.02;
    if (g->fill > 1.0)       g->fill = 1.0;
    if (g->tint < 0.0)       g->tint = 0.0;
    if (g->tint > 1.0)       g->tint = 1.0;
    if (g->brightness < 0.0) g->brightness = 0.0;
    if (g->brightness > 2.0) g->brightness = 2.0;
    if (g->shadow_length < 0.0)   g->shadow_length = 0.0;
    if (g->shadow_length > 128.0) g->shadow_length = 128.0;
    if (g->shadow_blur < 0.0)     g->shadow_blur = 0.0;
    if (g->shadow_blur > 128.0)   g->shadow_blur = 128.0;
    if (g->shadow_opacity < 0.0)  g->shadow_opacity = 0.0;
    if (g->shadow_opacity > 1.0)  g->shadow_opacity = 1.0;
}

/* ── sun section ─────────────────────────────────────────────────────── */

static void load_sun(toml_table_t *root, FwmConfig *cfg) {
    SunConfig *sc = &cfg->sun;
    sc->enabled        = 1;
    sc->mode           = SUN_MODE_CLOCK;
    sc->azimuth        = 20.0;
    sc->elevation      = 55.0;
    sc->sunrise        = 7.0;
    sc->sunset         = 21.0;
    sc->dawn_azimuth   = -70.0;
    sc->dusk_azimuth   = 70.0;
    sc->noon_elevation = 65.0;
    sc->length         = 22.0;
    sc->length_max     = 90.0;
    sc->opacity        = 0.5;
    sc->blur           = 10.0;
    sc->under_window   = 0;
    parse_hex_color("#000000", sc->color);

    /* `root` is NULL on the no-config and syntax-error paths, which still have
     * to come out with a sun in the sky — the defaults above are the whole
     * point of getting called then. */
    toml_table_t *tbl = root ? toml_table_in(root, "sun") : NULL;
    if (!tbl) return;

    toml_datum_t d = toml_bool_in(tbl, "enabled");
    if (d.ok) sc->enabled = d.u.b ? 1 : 0;

    d = toml_string_in(tbl, "mode");
    if (d.ok) {
        if (strcmp(d.u.s, "clock") == 0)       sc->mode = SUN_MODE_CLOCK;
        else if (strcmp(d.u.s, "manual") == 0) sc->mode = SUN_MODE_MANUAL;
        else config_report_error(cfg, "[sun] mode: unknown value \"%s\" "
                                      "(use \"manual\" or \"clock\")", d.u.s);
        free(d.u.s);
    }

    LOAD_DOUBLE(tbl, "azimuth",        sc->azimuth);
    LOAD_DOUBLE(tbl, "elevation",      sc->elevation);
    LOAD_DOUBLE(tbl, "sunrise",        sc->sunrise);
    LOAD_DOUBLE(tbl, "sunset",         sc->sunset);
    LOAD_DOUBLE(tbl, "dawn_azimuth",   sc->dawn_azimuth);
    LOAD_DOUBLE(tbl, "dusk_azimuth",   sc->dusk_azimuth);
    LOAD_DOUBLE(tbl, "noon_elevation", sc->noon_elevation);
    LOAD_DOUBLE(tbl, "length",         sc->length);
    LOAD_DOUBLE(tbl, "length_max",     sc->length_max);
    LOAD_DOUBLE(tbl, "opacity",        sc->opacity);
    LOAD_DOUBLE(tbl, "blur",           sc->blur);

    toml_datum_t uw = toml_bool_in(tbl, "under_window");
    if (uw.ok) sc->under_window = uw.u.b ? 1 : 0;

    d = toml_string_in(tbl, "color");
    if (d.ok) {
        if (!parse_hex_color(d.u.s, sc->color))
            config_report_error(cfg, "[sun] color: \"%s\" is not #RRGGBB[AA]", d.u.s);
        free(d.u.s);
    }

    /* A day that ends before it starts has no daylight in it at all, which is
     * a config someone wrote by accident rather than a night they wanted. */
    if (sc->mode == SUN_MODE_CLOCK && sc->sunset <= sc->sunrise)
        config_report_error(cfg, "[sun] sunset (%.2f) is not after sunrise (%.2f): "
                                 "there is no daylight, so nothing casts a shadow",
                            sc->sunset, sc->sunrise);

    if (sc->opacity < 0.0)    sc->opacity = 0.0;
    if (sc->opacity > 1.0)    sc->opacity = 1.0;
    if (sc->blur < 0.0)       sc->blur = 0.0;
    if (sc->length < 0.0)     sc->length = 0.0;
    if (sc->length_max < 0.0) sc->length_max = 0.0;
    if (sc->noon_elevation > 89.0) sc->noon_elevation = 89.0;
    if (sc->elevation > 89.0)      sc->elevation = 89.0;
}

/* ── input section ───────────────────────────────────────────────────── */

/* A boolean the file may simply not mention. Leaves `*out` untouched then, so
 * the tri-state -1 (or tap's 1) survives. */
static void load_tristate(toml_table_t *tbl, const char *key, int *out) {
    toml_datum_t d = toml_bool_in(tbl, key);
    if (d.ok) *out = d.u.b ? 1 : 0;
}

/* One of a fixed set of words, copied verbatim so the applying code can map it
 * to libinput's enum — config.c has no business including libinput.h. */
static void load_enum(FwmConfig *cfg, toml_table_t *tbl, const char *key,
                      const char *const *allowed, char *out, size_t cap) {
    toml_datum_t d = toml_string_in(tbl, key);
    if (!d.ok) return;
    for (int i = 0; allowed[i]; i++) {
        if (strcmp(d.u.s, allowed[i]) == 0) {
            snprintf(out, cap, "%s", d.u.s);
            free(d.u.s);
            return;
        }
    }
    /* Build the list for the message rather than repeating it at each call. */
    char list[128] = "";
    for (int i = 0; allowed[i]; i++) {
        if (i) strncat(list, ", ", sizeof(list) - strlen(list) - 1);
        strncat(list, allowed[i], sizeof(list) - strlen(list) - 1);
    }
    config_report_error(cfg, "[input] %s: unknown value \"%s\" (want %s) — ignored",
                        key, d.u.s, list);
    free(d.u.s);
}

static void load_input(toml_table_t *root, FwmConfig *cfg) {
    InputConfig *in = &cfg->input;
    in->kbd_layout[0]  = '\0';
    in->kbd_variant[0] = '\0';
    in->kbd_options[0] = '\0';
    in->repeat_rate  = 25;
    in->repeat_delay = 600;
    in->caps_hold_ms = 0;
    in->caps_tap     = CAPS_TAP_NONE;
    in->knob_accel   = 4;
    in->seam_nearest = 1;

    /* Everything libinput owns is left alone unless the file says otherwise —
     * except tap, which fwm turns on (see InputConfig). */
    in->tap              = 1;
    in->tap_drag         = -1;
    in->drag_lock        = -1;
    in->natural_scroll   = -1;
    in->dwt              = -1;
    in->middle_emulation = -1;
    in->left_handed      = -1;
    in->accel_speed      = INPUT_ACCEL_UNSET;
    in->accel_profile[0] = '\0';
    in->scroll_method[0] = '\0';
    in->click_method[0]  = '\0';

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "input");
    if (!tbl) return;

    toml_datum_t d;
    d = toml_string_in(tbl, "kbd_layout");
    if (d.ok) { snprintf(in->kbd_layout, sizeof(in->kbd_layout), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "kbd_variant");
    if (d.ok) { snprintf(in->kbd_variant, sizeof(in->kbd_variant), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "kbd_options");
    if (d.ok) { snprintf(in->kbd_options, sizeof(in->kbd_options), "%s", d.u.s); free(d.u.s); }
    d = toml_int_in(tbl, "repeat_rate");
    if (d.ok && d.u.i > 0) in->repeat_rate = (int)d.u.i;
    d = toml_int_in(tbl, "repeat_delay");
    if (d.ok && d.u.i > 0) in->repeat_delay = (int)d.u.i;
    d = toml_int_in(tbl, "caps_hold_ms");
    if (d.ok) {
        if (d.u.i >= 0 && d.u.i <= 5000) in->caps_hold_ms = (int)d.u.i;
        else config_report_error(cfg, "[input] caps_hold_ms %lld out of range 0..5000 — using %d",
                                 (long long)d.u.i, in->caps_hold_ms);
    }
    d = toml_string_in(tbl, "caps_tap");
    if (d.ok) {
        if (strcmp(d.u.s, "layout") == 0) in->caps_tap = CAPS_TAP_LAYOUT;
        else if (strcmp(d.u.s, "none") == 0) in->caps_tap = CAPS_TAP_NONE;
        else config_report_error(cfg, "[input] caps_tap \"%s\" is not none or layout — keeping none",
                                 d.u.s);
        free(d.u.s);
    } else if (toml_key_exists(tbl, "caps_tap")) {
        /* `caps_tap = true` reads like it should work; say why it does not
         * rather than leave the key quietly doing nothing. */
        config_report_error(cfg, "[input] caps_tap must be a string, \"none\" or \"layout\" — keeping none");
    }
    d = toml_int_in(tbl, "knob_accel");
    if (d.ok) {
        if (d.u.i >= 1 && d.u.i <= 16) in->knob_accel = (int)d.u.i;
        else config_report_error(cfg, "[input] knob_accel %lld out of range 1..16 — using %d",
                                 (long long)d.u.i, in->knob_accel);
    }

    d = toml_string_in(tbl, "seam");
    if (d.ok) {
        if (strcmp(d.u.s, "nearest") == 0) in->seam_nearest = 1;
        else if (strcmp(d.u.s, "off") == 0) in->seam_nearest = 0;
        else config_report_error(cfg, "[input] seam \"%s\" is not \"nearest\" or \"off\" — using %s",
                                 d.u.s, in->seam_nearest ? "nearest" : "off");
        free(d.u.s);
    }

    /* Touchpad. A device that cannot do one of these ignores it; see
     * pointer_apply_input_config. */
    load_tristate(tbl, "tap",              &in->tap);
    load_tristate(tbl, "tap_drag",         &in->tap_drag);
    load_tristate(tbl, "drag_lock",        &in->drag_lock);
    load_tristate(tbl, "natural_scroll",   &in->natural_scroll);
    load_tristate(tbl, "dwt",              &in->dwt);
    load_tristate(tbl, "middle_emulation", &in->middle_emulation);
    load_tristate(tbl, "left_handed",      &in->left_handed);

    d = toml_double_in(tbl, "accel_speed");
    if (d.ok) {
        if (d.u.d >= -1.0 && d.u.d <= 1.0) in->accel_speed = d.u.d;
        else config_report_error(cfg, "[input] accel_speed %.3f out of range "
                                 "-1..1 — ignored", d.u.d);
    }

    static const char *const profiles[] = { "adaptive", "flat", NULL };
    static const char *const scrolls[]  = { "two_finger", "edge", "button", "none", NULL };
    static const char *const clicks[]   = { "button_areas", "clickfinger", "none", NULL };
    load_enum(cfg, tbl, "accel_profile", profiles,
              in->accel_profile, sizeof(in->accel_profile));
    load_enum(cfg, tbl, "scroll_method", scrolls,
              in->scroll_method, sizeof(in->scroll_method));
    load_enum(cfg, tbl, "click_method", clicks,
              in->click_method, sizeof(in->click_method));
}

static void load_focus(toml_table_t *root, FocusConfig *f, FwmConfig *cfg) {
    /* Default keeps activation useful without ever yanking the view away from
     * what the user is looking at. */
    f->on_activate = FOCUS_ACTIVATE_SAME_DESKTOP;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "focus");
    if (!tbl) return;

    toml_datum_t d = toml_string_in(tbl, "on_activate");
    if (!d.ok) return;
    if      (strcmp(d.u.s, "never")        == 0) f->on_activate = FOCUS_ACTIVATE_NEVER;
    else if (strcmp(d.u.s, "same_desktop") == 0) f->on_activate = FOCUS_ACTIVATE_SAME_DESKTOP;
    else if (strcmp(d.u.s, "always")       == 0) f->on_activate = FOCUS_ACTIVATE_ALWAYS;
    else config_report_error(cfg, "[focus] on_activate: unknown value \"%s\" "
                                  "(never | same_desktop | always)", d.u.s);
    free(d.u.s);
}

static void load_effects(toml_table_t *root, EffectsConfig *e) {
    /* Shake is OFF by default: it moves the whole view on every hard landing,
     * which reads as intrusive during actual work. Opt in. */
    e->camera_shake = 0.0;
    e->squash = 1.0;
    e->jelly = 1.0;
    e->droplet = 1.0;
    e->droplet_gloss = 1.0;
    e->rubber = 1.0;
    e->spin = 1.0;
    e->live = 1.0;
    e->shot_fly = 1.0;
    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "effects");
    if (!tbl) return;
    LOAD_DOUBLE(tbl, "camera_shake", e->camera_shake);
    if (e->camera_shake < 0.0) e->camera_shake = 0.0;
    if (e->camera_shake > 4.0) e->camera_shake = 4.0;  /* past this it is nausea */
    LOAD_DOUBLE(tbl, "squash", e->squash);
    if (e->squash < 0.0) e->squash = 0.0;
    if (e->squash > 2.0) e->squash = 2.0;
    LOAD_DOUBLE(tbl, "jelly", e->jelly);
    if (e->jelly < 0.0) e->jelly = 0.0;
    if (e->jelly > 2.0) e->jelly = 2.0;
    LOAD_DOUBLE(tbl, "droplet", e->droplet);
    if (e->droplet < 0.0) e->droplet = 0.0;
    /* At 1 the corners are already on the ellipse; past that the mesh folds
     * through itself and the drop turns inside out. */
    if (e->droplet > 1.0) e->droplet = 1.0;
    LOAD_DOUBLE(tbl, "droplet_gloss", e->droplet_gloss);
    if (e->droplet_gloss < 0.0) e->droplet_gloss = 0.0;
    if (e->droplet_gloss > 2.0) e->droplet_gloss = 2.0;
    LOAD_DOUBLE(tbl, "rubber", e->rubber);
    if (e->rubber < 0.0) e->rubber = 0.0;
    if (e->rubber > 1.0) e->rubber = 1.0;   /* a stretch is on or it is off */
    LOAD_DOUBLE(tbl, "live", e->live);
    if (e->live < 0.0) e->live = 0.0;
    if (e->live > 1.0) e->live = 1.0;
    LOAD_DOUBLE(tbl, "spin", e->spin);
    if (e->spin < 0.0) e->spin = 0.0;
    if (e->spin > 4.0) e->spin = 4.0;
    LOAD_DOUBLE(tbl, "shot_fly", e->shot_fly);
    if (e->shot_fly < 0.0) e->shot_fly = 0.0;
    if (e->shot_fly > 3.0) e->shot_fly = 3.0;
}

/* ── cava section ────────────────────────────────────────────────────── */

static void load_cava(toml_table_t *root, FwmConfig *cfg) {
    CavaConfig *c = &cfg->cava;

    /* Off by default. It opens an audio capture stream and puts bodies in the
     * physics world; neither is something a compositor should do because it
     * was merely installed. */
    c->mode        = CAVA_MODE_OFF;
    c->bars        = 48;
    c->height      = 160.0;
    c->gap         = 3.0;
    c->sensitivity = 1.0;
    c->smoothing   = 0.75;
    c->push        = 1.0;
    c->opacity     = 0.85;
    c->min_hz      = 40.0;
    c->max_hz      = 12000.0;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "cava");
    if (!tbl) return;

    toml_datum_t d = toml_string_in(tbl, "mode");
    if (d.ok) {
        if      (strcmp(d.u.s, "off")      == 0) c->mode = CAVA_MODE_OFF;
        else if (strcmp(d.u.s, "false")    == 0) c->mode = CAVA_MODE_OFF;
        else if (strcmp(d.u.s, "visual")   == 0) c->mode = CAVA_MODE_VISUAL;
        else if (strcmp(d.u.s, "physical") == 0) c->mode = CAVA_MODE_PHYSICAL;
        else if (strcmp(d.u.s, "both")     == 0) c->mode = CAVA_MODE_BOTH;
        else config_report_error(cfg, "[cava] mode: unknown value \"%s\" "
                                      "(off | visual | physical | both)", d.u.s);
        free(d.u.s);
    } else {
        /* `mode = false` is what a user writes when they mean "off", and TOML
         * hands it over as a bool rather than a string. Accept it instead of
         * reporting a type error for something perfectly clear. */
        toml_datum_t b = toml_bool_in(tbl, "mode");
        if (b.ok) c->mode = b.u.b ? CAVA_MODE_BOTH : CAVA_MODE_OFF;
    }

    toml_datum_t n = toml_int_in(tbl, "bars");
    if (n.ok) {
        if (n.u.i < 2 || n.u.i > CONFIG_MAX_BARS) {
            config_report_error(cfg, "[cava] bars: %lld out of range 2..%d — using %d",
                                (long long)n.u.i, CONFIG_MAX_BARS, c->bars);
        } else {
            c->bars = (int)n.u.i;
        }
    }

    LOAD_DOUBLE(tbl, "height",      c->height);
    LOAD_DOUBLE(tbl, "gap",         c->gap);
    LOAD_DOUBLE(tbl, "sensitivity", c->sensitivity);
    LOAD_DOUBLE(tbl, "smoothing",   c->smoothing);
    LOAD_DOUBLE(tbl, "push",        c->push);
    LOAD_DOUBLE(tbl, "opacity",     c->opacity);
    LOAD_DOUBLE(tbl, "min_hz",      c->min_hz);
    LOAD_DOUBLE(tbl, "max_hz",      c->max_hz);

    if (c->height < 8.0)   c->height = 8.0;
    if (c->gap < 0.0)      c->gap = 0.0;
    if (c->sensitivity < 0.0) c->sensitivity = 0.0;
    if (c->smoothing < 0.0) c->smoothing = 0.0;
    if (c->smoothing > 0.99) c->smoothing = 0.99;  /* 1.0 would never fall again */
    if (c->push < 0.0)     c->push = 0.0;
    if (c->push > 4.0)     c->push = 4.0;
    if (c->opacity < 0.0)  c->opacity = 0.0;
    if (c->opacity > 1.0)  c->opacity = 1.0;
    if (c->min_hz < 1.0)   c->min_hz = 1.0;
    /* An inverted or collapsed band range divides by zero when the log-spaced
     * edges are built, and a silent fallback beats a NaN row of bars. */
    if (c->max_hz <= c->min_hz * 1.1) {
        config_report_error(cfg, "[cava] max_hz must be well above min_hz — using 40..12000");
        c->min_hz = 40.0;
        c->max_hz = 12000.0;
    }
}

/* ── grass section ───────────────────────────────────────────────────── */

static void load_grass(toml_table_t *root, FwmConfig *cfg) {
    GrassConfig *g = &cfg->grass;

    g->enabled = 0;      /* a decoration, off until asked for */
    g->height  = 100.0;
    /* Found by looking: at 28 blades per 100px the strip reads as wire rather
     * than as grass, and past ~70 the blades merge into a green bar. */
    g->density = 42.0;
    g->width   = 5.0;
    g->opacity = 1.0;
    g->wind       = GRASS_WIND_DEFAULT;
    g->wind_speed = 260.0;
    /* 24, not 30: the strip is repainted whole, and that repaint is what the
     * feature costs (see grass.c). Nobody can tell grass swaying at 24 from
     * grass swaying at 30, and the difference is a fifth of the cost. */
    g->fps        = 24.0;
    parse_hex_color("#4f7a34", g->color);   /* meadow green */

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "grass");
    if (!tbl) return;

    toml_datum_t e = toml_bool_in(tbl, "enabled");
    if (e.ok) g->enabled = e.u.b ? 1 : 0;

    LOAD_DOUBLE(tbl, "height",  g->height);
    LOAD_DOUBLE(tbl, "density", g->density);
    LOAD_DOUBLE(tbl, "width",   g->width);
    LOAD_DOUBLE(tbl, "opacity", g->opacity);
    LOAD_DOUBLE(tbl, "wind",       g->wind);
    LOAD_DOUBLE(tbl, "wind_speed", g->wind_speed);
    LOAD_DOUBLE(tbl, "fps",        g->fps);

    toml_datum_t c = toml_string_in(tbl, "color");
    if (c.ok) {
        if (!parse_hex_color(c.u.s, g->color))
            config_report_error(cfg, "[grass] color: \"%s\" is not #RRGGBB[AA]", c.u.s);
        free(c.u.s);
    }

    if (g->height < 4.0)     g->height = 4.0;
    if (g->height > 2000.0)  g->height = 2000.0;
    /* Under one blade per 100px there is nothing to look at, and the cap is
     * where the strip stops reading as blades and starts reading as a bar
     * (grass.c caps the count too, for a wide screen at a legal density). */
    if (g->density < 1.0)    g->density = 1.0;
    if (g->density > 200.0)  g->density = 200.0;
    if (g->width < 0.5)      g->width = 0.5;
    if (g->width > 40.0)     g->width = 40.0;
    if (g->opacity < 0.0)    g->opacity = 0.0;
    if (g->opacity > 1.0)    g->opacity = 1.0;
    if (g->wind < 0.0)       g->wind = 0.0;
    /* Past 1 the blades are laid flat on their faces, which is a storm rather
     * than a lawn, but it is a look and it costs nothing to allow. */
    if (g->wind > 2.0)       g->wind = 2.0;
    if (g->wind_speed < 0.0) g->wind_speed = 0.0;
    if (g->wind_speed > 4000.0) g->wind_speed = 4000.0;
    if (g->fps < 5.0)        g->fps = 5.0;
    if (g->fps > 144.0)      g->fps = 144.0;
}

/* ── liquids section ─────────────────────────────────────────────────── */

static void load_liquids(toml_table_t *root, FwmConfig *cfg) {
    LiquidsConfig *q = &cfg->liquids;

    q->enabled   = 0;      /* experimental, and the CPU's cores while it moves */
    q->particles = 30000;
    q->spacing   = 6.0;
    /* Thin enough to splash and run like water, thick enough that a pool
     * settles in under a minute rather than sloshing on for several. */
    q->viscosity = 60.0;
    /* A drop under ~30 px holds itself round, and a blob in zero gravity
     * gathers into a ball in a few seconds rather than a few tens. */
    q->tension   = 30.0;
    parse_hex_color("#3a8be0cc", q->color);   /* clear blue, a little see-through */
    q->threads   = 0;      /* one per core */
    /* Half as dense as water: a window floats half under, and one a rule
     * makes twice as heavy as normal hangs in the water as if it weighed
     * nothing — anything heavier sinks. */
    q->window_density = 0.5;
    q->refraction = 1;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "liquids");
    if (!tbl) return;

    toml_datum_t e = toml_bool_in(tbl, "enabled");
    if (e.ok) q->enabled = e.u.b ? 1 : 0;
    toml_datum_t n = toml_int_in(tbl, "particles");
    if (n.ok) q->particles = (int)n.u.i;
    LOAD_DOUBLE(tbl, "spacing",   q->spacing);
    LOAD_DOUBLE(tbl, "viscosity", q->viscosity);
    LOAD_DOUBLE(tbl, "tension",   q->tension);
    LOAD_DOUBLE(tbl, "window_density", q->window_density);
    toml_datum_t rf = toml_bool_in(tbl, "refraction");
    if (rf.ok) q->refraction = rf.u.b ? 1 : 0;
    toml_datum_t th = toml_int_in(tbl, "threads");
    if (th.ok) q->threads = (int)th.u.i;

    toml_datum_t c = toml_string_in(tbl, "color");
    if (c.ok) {
        if (!parse_hex_color(c.u.s, q->color))
            config_report_error(cfg, "[liquids] color: \"%s\" is not #RRGGBB[AA]", c.u.s);
        free(c.u.s);
    }

    /* The budget is the cost: every step touches every particle. The ceiling
     * is a 4K screen filled at the default spacing; what keeps up in real
     * time is the CPU's business — six cores hold a 1080p screen of it. */
    if (q->particles < 0)      q->particles = 0;
    if (q->particles > 200000) q->particles = 200000;
    /* 16 is the most liquid.c splits a step into. */
    if (q->threads < 0)        q->threads = 0;
    if (q->threads > 16)       q->threads = 16;
    /* Under 3 px the grid is a million cells for a screen; over 20 a drop is a
     * thumbnail-sized blob and the surface reads as lumps. */
    if (q->spacing < 3.0)      q->spacing = 3.0;
    if (q->spacing > 20.0)     q->spacing = 20.0;
    if (q->viscosity < 0.0)    q->viscosity = 0.0;
    if (q->viscosity > 100000.0) q->viscosity = 100000.0;
    if (q->tension < 0.0)      q->tension = 0.0;
    if (q->tension > 500.0)    q->tension = 500.0;
    if (q->window_density < 0.01) q->window_density = 0.01;
    if (q->window_density > 50.0) q->window_density = 50.0;
}

static void load_session(toml_table_t *root, SessionConfig *s, FwmConfig *cfg) {
    s->restore = SESSION_RESTORE_CRASH;
    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "session");
    if (!tbl) return;

    toml_datum_t d = toml_string_in(tbl, "restore");
    if (!d.ok) return;
    if      (strcmp(d.u.s, "crash")  == 0) s->restore = SESSION_RESTORE_CRASH;
    else if (strcmp(d.u.s, "always") == 0) s->restore = SESSION_RESTORE_ALWAYS;
    else if (strcmp(d.u.s, "never")  == 0) s->restore = SESSION_RESTORE_NEVER;
    else config_report_error(cfg, "[session] unknown restore \"%s\" — using \"crash\"", d.u.s);
    free(d.u.s);
}

/* ── space section ───────────────────────────────────────────────────── */

const char *const config_space_kinds[SPACE_KIND_COUNT] = {
    "terra", "ochre", "saturn", "ice", "lava", "ocean", "neptune", "titan", "selva", "jupiter",
};
const char *const config_space_stars[SPACE_STAR_COUNT] = {
    "sun", "red_giant", "blue_giant", "white_dwarf", "pulsar", "black_hole",
};

static int space_name_index(const char *const *names, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (strcmp(names[i], name) == 0) return i;
    return -1;
}

static void load_space(toml_table_t *root, SpaceConfig *c, FwmConfig *cfg) {
    /* Out of the box every kind is on some desktop, in the order the stand
     * that designed them listed them — hot near the star, cold far out is
     * the orbits' business, not this list's. */
    c->star = 0;
    for (int d = 0; d < FWM_DESKTOPS; d++) c->planets[d] = d % SPACE_KIND_COUNT;
    c->fps      = 30.0;
    /* The same as fps out of the box. Half was tried: the slow turning of the
     * planets visibly stepped at 15, at once. It stays a knob for whoever
     * would rather have the GPU back. */
    c->calm_fps = 30.0;
    /* Full resolution. Half was the first default and looked it: stars
     * smeared into blots and every limb gone soft. */
    c->scale    = 1.0;
    c->exposure = 1.0;
    c->speed    = 1.0;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "space");
    if (!tbl) return;

    toml_datum_t st = toml_string_in(tbl, "star");
    if (st.ok) {
        int i = space_name_index(config_space_stars, SPACE_STAR_COUNT, st.u.s);
        if (i < 0)
            config_report_error(cfg, "[space] star \"%s\" is not one of sun, red_giant, "
                                "blue_giant, white_dwarf, pulsar, black_hole — ignored", st.u.s);
        else
            c->star = i;
        free(st.u.s);
    }

    /* One name per desktop, in desktop order. Shorter than the strip is fine —
     * the rest keep their defaults; longer is reported, because the extra
     * names were meant for desktops that do not exist. */
    toml_array_t *arr = toml_array_in(tbl, "planets");
    if (arr) {
        int n = toml_array_nelem(arr);
        if (n > FWM_DESKTOPS)
            config_report_error(cfg, "[space] planets has %d names for %d desktops — "
                                "the extra ones are ignored", n, FWM_DESKTOPS);
        for (int i = 0; i < n && i < FWM_DESKTOPS; i++) {
            toml_datum_t d = toml_string_at(arr, i);
            if (!d.ok) {
                config_report_error(cfg, "[space] planets[%d] is not a string — ignored", i);
                continue;
            }
            int k = space_name_index(config_space_kinds, SPACE_KIND_COUNT, d.u.s);
            if (k < 0)
                config_report_error(cfg, "[space] planets[%d] \"%s\" is not one of terra, ochre, "
                                    "saturn, ice, lava, ocean, neptune, titan, selva, jupiter — "
                                    "ignored", i, d.u.s);
            else
                c->planets[i] = k;
            free(d.u.s);
        }
    }

    LOAD_DOUBLE(tbl, "fps", c->fps);
    LOAD_DOUBLE(tbl, "calm_fps", c->calm_fps);
    LOAD_DOUBLE(tbl, "scale", c->scale);
    LOAD_DOUBLE(tbl, "exposure", c->exposure);
    LOAD_DOUBLE(tbl, "speed", c->speed);
    /* Clamped, not rejected: each of these has a range past which it is not a
     * setting any more but a broken picture or a pinned GPU. */
    if (c->fps < 5.0)       c->fps = 5.0;
    if (c->fps > 120.0)     c->fps = 120.0;
    if (c->calm_fps < 1.0)  c->calm_fps = 1.0;
    if (c->calm_fps > c->fps) c->calm_fps = c->fps;
    if (c->scale < 0.2)     c->scale = 0.2;
    if (c->scale > 1.0)     c->scale = 1.0;
    if (c->exposure < 0.2)  c->exposure = 0.2;
    if (c->exposure > 4.0)  c->exposure = 4.0;
    if (c->speed < 0.0)     c->speed = 0.0;
    if (c->speed > 100.0)   c->speed = 100.0;
}

static void load_startup(toml_table_t *root, StartupConfig *s, FwmConfig *cfg) {
    s->count = 0;
    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "startup");
    if (!tbl) return;

    toml_array_t *arr = toml_array_in(tbl, "exec");
    if (!arr) return;

    int n = toml_array_nelem(arr);
    for (int i = 0; i < n; i++) {
        toml_datum_t d = toml_string_at(arr, i);
        if (!d.ok) {
            config_report_error(cfg, "[startup] exec[%d] is not a string — ignored", i);
            continue;
        }
        if (s->count >= FWM_STARTUP_MAX) {
            config_report_error(cfg, "[startup] more than %d commands — \"%s\" ignored",
                                FWM_STARTUP_MAX, d.u.s);
            free(d.u.s);
            continue;
        }
        /* Silence here would leave a helper that never starts and no way to
         * tell why, which is the same failure as a typo in its name. */
        if (strlen(d.u.s) >= FWM_STARTUP_CMD_LEN)
            config_report_error(cfg, "[startup] command %d is longer than %d bytes — truncated",
                                i, FWM_STARTUP_CMD_LEN - 1);
        snprintf(s->cmd[s->count], FWM_STARTUP_CMD_LEN, "%s", d.u.s);
        s->count++;
        free(d.u.s);
    }
}

/* ── public api ──────────────────────────────────────────────────────── */

/* Expand a leading "~/" — config paths are hand-written, and the shell that
 * would normally do this is not involved. */
void expand_tilde(const char *in, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0') && home)
        snprintf(out, cap, "%s%s", home, in + 1);
    else
        snprintf(out, cap, "%s", in);
}

static void load_wallpaper_picker(toml_table_t *root, FwmConfig *cfg) {
    expand_tilde("~/Pictures", cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir));
    cfg->wallpaper_picker_fps = 0.0; /* 0 = clip's own rate */
    if (!root) return;

    toml_table_t *tbl = toml_table_in(root, "wallpaper_picker");
    if (!tbl) return;

    /* `dir` and `fps` are independent — parse both, so an fps with no dir (or a
     * dir with no fps) still takes effect. */
    toml_datum_t d = toml_string_in(tbl, "dir");
    if (d.ok) {
        expand_tilde(d.u.s, cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir));
        free(d.u.s);
        if (access(cfg->wallpaper_dir, R_OK | X_OK) != 0)
            config_report_error(cfg, "[wallpaper_picker] dir: cannot read \"%s\"",
                                cfg->wallpaper_dir);
    }

    toml_datum_t f = toml_double_in(tbl, "fps");
    if (f.ok) cfg->wallpaper_picker_fps = f.u.d;
}

/* ── stats section ───────────────────────────────────────────────────── */

/* Names the compositor answers itself. Anything else in [stats] is a command. */
static int stats_is_builtin(const char *name) {
    return strcmp(name, "cpu") == 0 || strcmp(name, "ram") == 0 ||
           strcmp(name, "gpu") == 0 || strcmp(name, "bat") == 0 ||
           strcmp(name, "net") == 0;
}

static void load_stats(toml_table_t *root, FwmConfig *cfg) {
    StatsConfig *s = &cfg->stats;
    memset(s, 0, sizeof(*s));
    s->enabled  = 1;
    s->interval = 2.0;

    /* The default is the pill everybody would have written anyway. It is not
     * "nothing": an empty island in the tray teaches nobody that the feature
     * exists, and every one of these costs a read of a file that is already in
     * memory.
     *
     * `bat` is in the default list and `net` is not, which is not an oversight:
     * a sensor the machine cannot answer is dropped from the pill entirely, so
     * the charge appears by itself on a laptop and changes nothing on a desktop
     * — while a network rate is available everywhere and would therefore be a
     * change to every existing tray. */
    snprintf(s->items[0], STATS_NAME_MAX, "cpu");
    snprintf(s->items[1], STATS_NAME_MAX, "ram");
    snprintf(s->items[2], STATS_NAME_MAX, "gpu");
    snprintf(s->items[3], STATS_NAME_MAX, "bat");
    s->item_count = 4;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "stats");
    if (!tbl) return;

    /* Off is the pill gone, not emptied: the readouts can live somewhere else
     * ([sidebar]), and a "○ stats" placeholder left behind is clutter. */
    toml_datum_t en = toml_bool_in(tbl, "enabled");
    if (en.ok) s->enabled = en.u.b ? 1 : 0;

    LOAD_DOUBLE(tbl, "interval", s->interval);
    /* A command every tenth of a second is a fork bomb with a nice UI. The
     * floor is generous rather than tight: sensors are read, not watched. */
    if (s->interval < 0.5) s->interval = 0.5;

    /* Commands first, so `items` can be checked against them below whichever
     * order the two appear in the file. Every key that is not one of the
     * table's own settings, and not a built-in name, defines a sensor. */
    for (int i = 0; ; i++) {
        const char *key = toml_key_in(tbl, i);
        if (!key) break;
        if (strcmp(key, "items") == 0 || strcmp(key, "interval") == 0 ||
            strcmp(key, "enabled") == 0) continue;

        toml_datum_t d = toml_string_in(tbl, key);
        if (!d.ok) continue;   /* not a string: not a command, so not ours */

        if (stats_is_builtin(key)) {
            config_report_error(cfg, "[stats] %s is a built-in sensor and cannot be "
                                     "given a command", key);
            free(d.u.s);
            continue;
        }
        if (strlen(key) >= STATS_NAME_MAX) {
            config_report_error(cfg, "[stats] sensor name \"%s\" is too long (max %d)",
                                key, STATS_NAME_MAX - 1);
            free(d.u.s);
            continue;
        }
        if (s->custom_count >= STATS_MAX_ITEMS) {
            config_report_error(cfg, "[stats] more than %d sensors — \"%s\" ignored",
                                STATS_MAX_ITEMS, key);
            free(d.u.s);
            continue;
        }
        StatsCustom *c = &s->custom[s->custom_count++];
        snprintf(c->name, sizeof(c->name), "%s", key);
        snprintf(c->cmd, sizeof(c->cmd), "%s", d.u.s);
        free(d.u.s);
    }

    toml_array_t *arr = toml_array_in(tbl, "items");
    if (!arr) return;

    s->item_count = 0;
    int n = toml_array_nelem(arr);
    for (int i = 0; i < n; i++) {
        toml_datum_t d = toml_string_at(arr, i);
        if (!d.ok) {
            config_report_error(cfg, "[stats] items: entry %d is not a name", i + 1);
            continue;
        }
        int known = stats_is_builtin(d.u.s);
        for (int c = 0; !known && c < s->custom_count; c++)
            known = strcmp(s->custom[c].name, d.u.s) == 0;

        if (!known) {
            /* Reported rather than dropped in silence: a misspelt sensor and a
             * sensor with nothing to say look identical in the tray. */
            config_report_error(cfg, "[stats] items: no sensor called \"%s\" — "
                                     "built-ins are cpu, ram, gpu, bat, net; anything "
                                     "else needs a line of its own in [stats]", d.u.s);
        } else if (s->item_count >= STATS_MAX_ITEMS) {
            config_report_error(cfg, "[stats] items: more than %d shown — \"%s\" dropped",
                                STATS_MAX_ITEMS, d.u.s);
        } else {
            snprintf(s->items[s->item_count++], STATS_NAME_MAX, "%s", d.u.s);
        }
        free(d.u.s);
    }
}

/* ── sidebar section ─────────────────────────────────────────────────── */

/* The keys [sidebar] spends on itself. Every other string key is a command. */
static int sidebar_own_key(const char *key) {
    static const char *const own[] = {
        "enabled", "width", "margin", "interval", "align", "shadow", "font",
        "color", "lines", "shadow_color", "line_spacing", "letter_spacing",
    };
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        if (strcmp(key, own[i]) == 0) return 1;
    return 0;
}

/* Every `{name}` in a line names something the sidebar can answer. Checked
 * here rather than left blank on screen, like a misspelt [stats] item: a typo
 * and a command with nothing to say look the same in the column. */
static void sidebar_check_line(FwmConfig *cfg, const char *line,
                               char seen[][STATS_NAME_MAX], int *seen_count) {
    const SidebarConfig *sb = &cfg->sidebar;
    for (const char *p = line; *p; p++) {
        if (p[0] == '{' && p[1] == '{') { p++; continue; }
        if (*p != '{') continue;
        const char *end = strchr(p + 1, '}');
        if (!end) return;
        char name[STATS_NAME_MAX];
        size_t n = (size_t)(end - p - 1);
        int known = 0;
        if (n < sizeof(name)) {
            memcpy(name, p + 1, n);
            name[n] = '\0';
            known = stats_is_builtin(name);
            for (int c = 0; !known && c < sb->custom_count; c++)
                known = strcmp(sb->custom[c].name, name) == 0;
        }
        if (!known)
            config_report_error(cfg, "[sidebar] lines: no readout called \"%.*s\" — "
                                     "built-ins are cpu, ram, gpu, bat, net; anything "
                                     "else needs a command of its own in [sidebar]",
                                (int)n, p + 1);
        /* The engine samples so many readouts and no more; past that a line
         * would sit empty for no visible reason, so it is said here. */
        int dup = 0;
        for (int i = 0; known && !dup && i < *seen_count; i++)
            dup = strcmp(seen[i], name) == 0;
        if (known && !dup) {
            if (*seen_count < STATS_MAX_ITEMS)
                snprintf(seen[(*seen_count)++], STATS_NAME_MAX, "%s", name);
            else
                config_report_error(cfg, "[sidebar] lines: more than %d different "
                                         "readouts — \"%s\" stays empty",
                                    STATS_MAX_ITEMS, name);
        }
        p = end;
    }
}

static void load_sidebar(toml_table_t *root, FwmConfig *cfg) {
    SidebarConfig *sb = &cfg->sidebar;
    memset(sb, 0, sizeof(*sb));
    sb->enabled  = 0;   /* a decoration, off until asked for, like the grass */
    sb->width    = 0.10;
    sb->margin   = 16.0;
    sb->interval = 2.0;
    sb->shadow   = 1;
    snprintf(sb->font, sizeof(sb->font), "monospace 10");

    /* Switched on with nothing else said, it shows the machine — the thing it
     * was asked for — rather than an empty column. */
    static const char *const def[] = { "CPU  {cpu}", "RAM  {ram}", "GPU  {gpu}", "NET  {net}" };
    for (size_t i = 0; i < sizeof(def) / sizeof(def[0]); i++)
        snprintf(sb->lines[sb->line_count++], SIDEBAR_LINE_MAX, "%s", def[i]);

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "sidebar");
    if (!tbl) return;

    toml_datum_t e = toml_bool_in(tbl, "enabled");
    if (e.ok) sb->enabled = e.u.b ? 1 : 0;
    toml_datum_t sh = toml_bool_in(tbl, "shadow");
    if (sh.ok) sb->shadow = sh.u.b ? 1 : 0;

    LOAD_DOUBLE(tbl, "width",    sb->width);
    LOAD_DOUBLE(tbl, "margin",   sb->margin);
    LOAD_DOUBLE(tbl, "interval", sb->interval);
    LOAD_DOUBLE(tbl, "line_spacing",   sb->line_spacing);
    LOAD_DOUBLE(tbl, "letter_spacing", sb->letter_spacing);
    if (sb->width < 0.03)    sb->width = 0.03;
    if (sb->width > 0.5)     sb->width = 0.5;
    if (sb->margin < 0.0)    sb->margin = 0.0;
    if (sb->margin > 200.0)  sb->margin = 200.0;
    /* The [stats] floor, for the [stats] reason. */
    if (sb->interval < 0.5)  sb->interval = 0.5;
    /* 0 is "what the font says"; anything set is a multiple of the font's
     * own height, and past 3 the lines stop reading as one column. */
    if (sb->line_spacing < 0.0)    sb->line_spacing = 0.0;
    if (sb->line_spacing > 3.0)    sb->line_spacing = 3.0;
    if (sb->letter_spacing < -5.0) sb->letter_spacing = -5.0;
    if (sb->letter_spacing > 20.0) sb->letter_spacing = 20.0;

    toml_datum_t f = toml_string_in(tbl, "font");
    if (f.ok) {
        snprintf(sb->font, sizeof(sb->font), "%s", f.u.s);
        free(f.u.s);
    }

    toml_datum_t a = toml_string_in(tbl, "align");
    if (a.ok) {
        if      (strcmp(a.u.s, "left")  == 0) sb->align = 0;
        else if (strcmp(a.u.s, "right") == 0) sb->align = 1;
        else config_report_error(cfg, "[sidebar] align: \"%s\" is not left or right", a.u.s);
        free(a.u.s);
    }

    toml_datum_t c = toml_string_in(tbl, "color");
    if (c.ok) {
        if (parse_hex_color(c.u.s, sb->color)) sb->has_color = 1;
        else config_report_error(cfg, "[sidebar] color: \"%s\" is not #RRGGBB[AA]", c.u.s);
        free(c.u.s);
    }

    toml_datum_t scol = toml_string_in(tbl, "shadow_color");
    if (scol.ok) {
        if (parse_hex_color(scol.u.s, sb->shadow_color)) sb->has_shadow_color = 1;
        else config_report_error(cfg, "[sidebar] shadow_color: \"%s\" is not #RRGGBB[AA]",
                                 scol.u.s);
        free(scol.u.s);
    }

    /* Commands first, so `lines` can be checked against them whichever order
     * the two are written in. */
    for (int i = 0; ; i++) {
        const char *key = toml_key_in(tbl, i);
        if (!key) break;
        if (sidebar_own_key(key)) continue;

        toml_datum_t d = toml_string_in(tbl, key);
        if (!d.ok) continue;

        if (stats_is_builtin(key)) {
            config_report_error(cfg, "[sidebar] %s is a built-in readout and cannot be "
                                     "given a command", key);
        } else if (strlen(key) >= STATS_NAME_MAX) {
            config_report_error(cfg, "[sidebar] readout name \"%s\" is too long (max %d)",
                                key, STATS_NAME_MAX - 1);
        } else if (sb->custom_count >= STATS_MAX_ITEMS) {
            config_report_error(cfg, "[sidebar] more than %d commands — \"%s\" ignored",
                                STATS_MAX_ITEMS, key);
        } else {
            StatsCustom *cu = &sb->custom[sb->custom_count++];
            snprintf(cu->name, sizeof(cu->name), "%s", key);
            snprintf(cu->cmd, sizeof(cu->cmd), "%s", d.u.s);
        }
        free(d.u.s);
    }

    toml_array_t *arr = toml_array_in(tbl, "lines");
    if (!arr) return;

    sb->line_count = 0;
    int n = toml_array_nelem(arr);
    for (int i = 0; i < n; i++) {
        toml_datum_t d = toml_string_at(arr, i);
        if (!d.ok) {
            config_report_error(cfg, "[sidebar] lines: entry %d is not a string", i + 1);
            continue;
        }
        if (sb->line_count >= SIDEBAR_MAX_LINES) {
            config_report_error(cfg, "[sidebar] lines: more than %d — the rest dropped",
                                SIDEBAR_MAX_LINES);
            free(d.u.s);
            break;
        }
        if (strlen(d.u.s) >= SIDEBAR_LINE_MAX)
            config_report_error(cfg, "[sidebar] lines: entry %d is longer than %d bytes "
                                     "and was cut", i + 1, SIDEBAR_LINE_MAX - 1);
        snprintf(sb->lines[sb->line_count++], SIDEBAR_LINE_MAX, "%s", d.u.s);
        free(d.u.s);
    }
    char seen[STATS_MAX_ITEMS][STATS_NAME_MAX];
    int seen_count = 0;
    for (int i = 0; i < sb->line_count; i++)
        sidebar_check_line(cfg, sb->lines[i], seen, &seen_count);
}

/* ── orb section ─────────────────────────────────────────────────────── */

static int orb_own_key(const char *key) {
    static const char *const own[] = {
        "enabled", "output", "size", "shape", "petals", "depth", "spin", "fill", "ring", "glow",
        "center", "fill_color", "ring_color", "back_color", "border_color", "text_color",
        "glow_color", "border_width", "ring_width", "opacity", "waves", "wave_amp",
        "wave_len", "wave_speed", "drift", "speed", "gravity", "bounce", "slosh", "font",
    };
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        if (strcmp(key, own[i]) == 0) return 1;
    return 0;
}

static double orb_clamp(double v, double lo, double hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static void orb_color_in(toml_table_t *tbl, FwmConfig *cfg, const char *key, OrbColor *out) {
    toml_datum_t d = toml_string_in(tbl, key);
    if (!d.ok) return;
    if (parse_hex_color(d.u.s, out->c)) out->has = 1;
    else config_report_error(cfg, "[orb] %s: \"%s\" is not #RRGGBB[AA]", key, d.u.s);
    free(d.u.s);
}

/* A readout slot ("fill", "ring", ...): "" is none, anything else must be a
 * built-in or a command defined in the same table — a misspelt name and a
 * sensor with nothing to say look identical on screen. */
static void orb_slot_in(toml_table_t *tbl, FwmConfig *cfg, const char *key, char *out) {
    toml_datum_t d = toml_string_in(tbl, key);
    if (!d.ok) return;
    if (strlen(d.u.s) >= ORB_NAME_MAX) {
        config_report_error(cfg, "[orb] %s: \"%s\" is too long for a readout name", key, d.u.s);
    } else {
        int known = d.u.s[0] == '\0' || stats_is_builtin(d.u.s);
        for (int i = 0; !known && i < cfg->orb.custom_count; i++)
            known = strcmp(cfg->orb.custom[i].name, d.u.s) == 0;
        if (known) snprintf(out, ORB_NAME_MAX, "%s", d.u.s);
        else config_report_error(cfg, "[orb] %s: no readout called \"%s\" — a built-in "
                                      "(cpu, ram, gpu, bat, net) or a command of its own "
                                      "in [orb]", key, d.u.s);
    }
    free(d.u.s);
}

static void load_orb(toml_table_t *root, FwmConfig *cfg) {
    OrbConfig *o = &cfg->orb;
    memset(o, 0, sizeof(*o));
    o->size = 140.0;
    o->shape = ORB_CIRCLE;
    o->petals = 8;
    o->depth = 0.08;
    o->border_width = 2.0;
    o->ring_width = 6.0;
    o->opacity = 1.0;
    o->waves = 2;
    o->wave_amp = 6.0;
    o->wave_len = 0.8;
    o->wave_speed = 0.35;
    o->drift = 1;
    o->speed = 20.0;
    o->bounce = 0.8;
    o->slosh = 1.0;
    snprintf(o->font, sizeof(o->font), "sans Bold");
    snprintf(o->fill, sizeof(o->fill), "ram");
    snprintf(o->ring, sizeof(o->ring), "cpu");
    snprintf(o->glow, sizeof(o->glow), "gpu");
    snprintf(o->center, sizeof(o->center), "cpu");

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "orb");
    if (!tbl) return;

    toml_datum_t e = toml_bool_in(tbl, "enabled");
    if (e.ok) o->enabled = e.u.b ? 1 : 0;
    toml_datum_t dr = toml_bool_in(tbl, "drift");
    if (dr.ok) o->drift = dr.u.b ? 1 : 0;

    LOAD_DOUBLE(tbl, "size", o->size);
    LOAD_DOUBLE(tbl, "depth", o->depth);
    LOAD_DOUBLE(tbl, "spin", o->spin);
    LOAD_DOUBLE(tbl, "border_width", o->border_width);
    LOAD_DOUBLE(tbl, "ring_width", o->ring_width);
    LOAD_DOUBLE(tbl, "opacity", o->opacity);
    LOAD_DOUBLE(tbl, "wave_amp", o->wave_amp);
    LOAD_DOUBLE(tbl, "wave_len", o->wave_len);
    LOAD_DOUBLE(tbl, "wave_speed", o->wave_speed);
    LOAD_DOUBLE(tbl, "speed", o->speed);
    LOAD_DOUBLE(tbl, "gravity", o->gravity);
    LOAD_DOUBLE(tbl, "bounce", o->bounce);
    LOAD_DOUBLE(tbl, "slosh", o->slosh);
    toml_datum_t pe = toml_int_in(tbl, "petals");
    if (pe.ok) o->petals = (int)orb_clamp((double)pe.u.i, 3, 16);
    toml_datum_t wv = toml_int_in(tbl, "waves");
    if (wv.ok) o->waves = (int)orb_clamp((double)wv.u.i, 1, 3);

    o->size = orb_clamp(o->size, 60.0, 500.0);
    o->depth = orb_clamp(o->depth, 0.0, 0.45);
    o->spin = orb_clamp(o->spin, -360.0, 360.0);
    o->border_width = orb_clamp(o->border_width, 0.0, 20.0);
    o->ring_width = orb_clamp(o->ring_width, 0.0, 40.0);
    o->opacity = orb_clamp(o->opacity, 0.0, 1.0);
    o->wave_amp = orb_clamp(o->wave_amp, 0.0, 40.0);
    o->wave_len = orb_clamp(o->wave_len, 0.2, 2.0);
    o->wave_speed = orb_clamp(o->wave_speed, 0.0, 5.0);
    o->speed = orb_clamp(o->speed, 0.0, 600.0);
    o->gravity = orb_clamp(o->gravity, -3000.0, 3000.0);
    o->bounce = orb_clamp(o->bounce, 0.0, 1.0);
    o->slosh = orb_clamp(o->slosh, 0.0, 2.0);

    toml_datum_t od = toml_string_in(tbl, "output");
    if (od.ok) {
        if (strlen(od.u.s) >= sizeof(o->output))
            config_report_error(cfg, "[orb] output: \"%s\" is not a monitor name", od.u.s);
        else snprintf(o->output, sizeof(o->output), "%s", od.u.s);
        free(od.u.s);
    }
    toml_datum_t sh = toml_string_in(tbl, "shape");
    if (sh.ok) {
        if      (strcmp(sh.u.s, "circle")   == 0) o->shape = ORB_CIRCLE;
        else if (strcmp(sh.u.s, "flower")   == 0) o->shape = ORB_FLOWER;
        else if (strcmp(sh.u.s, "squircle") == 0) o->shape = ORB_SQUIRCLE;
        else if (strcmp(sh.u.s, "polygon")  == 0) o->shape = ORB_POLYGON;
        else if (strcmp(sh.u.s, "star")     == 0) o->shape = ORB_STAR;
        else config_report_error(cfg, "[orb] shape: \"%s\" is not circle, flower, squircle, "
                                      "polygon or star", sh.u.s);
        free(sh.u.s);
    }
    toml_datum_t f = toml_string_in(tbl, "font");
    if (f.ok) {
        snprintf(o->font, sizeof(o->font), "%s", f.u.s);
        free(f.u.s);
    }

    orb_color_in(tbl, cfg, "fill_color", &o->fill_color);
    orb_color_in(tbl, cfg, "ring_color", &o->ring_color);
    orb_color_in(tbl, cfg, "back_color", &o->back_color);
    orb_color_in(tbl, cfg, "border_color", &o->border_color);
    orb_color_in(tbl, cfg, "text_color", &o->text_color);
    orb_color_in(tbl, cfg, "glow_color", &o->glow_color);

    /* Commands first, so the slots can be checked against them in any order. */
    for (int i = 0; ; i++) {
        const char *key = toml_key_in(tbl, i);
        if (!key) break;
        if (orb_own_key(key)) continue;
        toml_datum_t d = toml_string_in(tbl, key);
        if (!d.ok) continue;
        if (stats_is_builtin(key)) {
            config_report_error(cfg, "[orb] %s is a built-in readout and cannot be given "
                                     "a command", key);
        } else if (strlen(key) >= ORB_NAME_MAX) {
            config_report_error(cfg, "[orb] readout name \"%s\" is too long (max %d)",
                                key, ORB_NAME_MAX - 1);
        } else if (o->custom_count >= STATS_MAX_ITEMS) {
            config_report_error(cfg, "[orb] more than %d commands — \"%s\" ignored",
                                STATS_MAX_ITEMS, key);
        } else {
            StatsCustom *cu = &o->custom[o->custom_count++];
            snprintf(cu->name, sizeof(cu->name), "%s", key);
            snprintf(cu->cmd, sizeof(cu->cmd), "%s", d.u.s);
        }
        free(d.u.s);
    }
    orb_slot_in(tbl, cfg, "fill", o->fill);
    orb_slot_in(tbl, cfg, "ring", o->ring);
    orb_slot_in(tbl, cfg, "glow", o->glow);
    orb_slot_in(tbl, cfg, "center", o->center);
}

/* ── volume section ──────────────────────────────────────────────────── */

/* Is `name` an executable on PATH? Used to pick between wpctl and pactl, which
 * is a choice worth making for the user: nearly every machine has exactly one
 * of them, and asking someone to write out three shell commands to make a
 * volume key work is asking them to configure something that has one answer. */
static int mixer_on_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    while (*path) {
        const char *sep = strchr(path, ':');
        size_t len = sep ? (size_t)(sep - path) : strlen(path);
        if (len == 0) { len = 1; path = "."; }
        char full[512];
        if (snprintf(full, sizeof(full), "%.*s/%s", (int)len, path, name) < (int)sizeof(full)
            && access(full, X_OK) == 0) return 1;
        if (!sep) break;
        path = sep + 1;
    }
    return 0;
}

/* A number that may be written either way. TOML tells `5` and `5.0` apart and
 * so does the parser; a user writing `step = 5` and getting silence would be a
 * mean trick — the same reasoning as rule_number further down. */
static bool toml_number_in(toml_table_t *tbl, const char *key, double *out) {
    toml_datum_t d = toml_double_in(tbl, key);
    if (d.ok) { *out = d.u.d; return true; }
    toml_datum_t i = toml_int_in(tbl, key);
    if (i.ok) { *out = (double)i.u.i; return true; }
    return false;
}

/* ── battery section ─────────────────────────────────────────────────── */

static void load_battery(toml_table_t *root, FwmConfig *cfg) {
    BatteryConfig *b = &cfg->battery;
    memset(b, 0, sizeof(*b));
    /* On by default and quiet on a desktop, which is the same trade the `bat`
     * readout makes: a machine with no battery never reaches this code, and a
     * laptop that would otherwise die mid-sentence gets told twice. */
    b->low      = 15;
    b->critical = 5;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "battery");
    if (!tbl) return;

    double v;
    if (toml_number_in(tbl, "low", &v)) {
        if (v >= 0.0 && v <= 100.0) b->low = (int)v;
        else config_report_error(cfg, "[battery] low %.0f out of range 0..100 — using %d",
                                 v, b->low);
    }
    if (toml_number_in(tbl, "critical", &v)) {
        if (v >= 0.0 && v <= 100.0) b->critical = (int)v;
        else config_report_error(cfg, "[battery] critical %.0f out of range 0..100 — using %d",
                                 v, b->critical);
    }

    toml_datum_t d = toml_string_in(tbl, "command");
    if (d.ok) { snprintf(b->command, sizeof(b->command), "%s", d.u.s); free(d.u.s); }

    /* The two thresholds the wrong way round is a config that warns you about
     * the last 30% and never about the last 5. Reported rather than sorted out
     * silently: which of the two the user meant is not fwm's to guess. */
    if (b->low > 0 && b->critical > 0 && b->critical >= b->low)
        config_report_error(cfg, "[battery] critical %d is not below low %d — "
                                 "the critical warning will never be the first one",
                            b->critical, b->low);
}

/* ── clipboard section ───────────────────────────────────────────────── */

static void load_clipboard(toml_table_t *root, FwmConfig *cfg) {
    ClipboardConfig *c = &cfg->clipboard;
    /* On by default, because the behaviour it replaces is one everybody reads
     * as a bug the first time it happens to them. A megabyte is more text than
     * anyone copies on purpose and small enough that holding it is free. */
    c->persist = 1;
    c->max_kb  = 1024.0;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "clipboard");
    if (!tbl) return;

    toml_datum_t b = toml_bool_in(tbl, "persist");
    if (b.ok) c->persist = b.u.b ? 1 : 0;

    double v;
    if (toml_number_in(tbl, "max_kb", &v)) {
        if (v >= 1.0 && v <= 65536.0) c->max_kb = v;
        else config_report_error(cfg, "[clipboard] max_kb %.0f out of range 1..65536 — using %.0f",
                                 v, c->max_kb);
    }
}

/* ── idle section ────────────────────────────────────────────────────── */

static void load_idle(toml_table_t *root, FwmConfig *cfg) {
    IdleConfig *i = &cfg->idle;
    memset(i, 0, sizeof(*i));

    /* Ten minutes, on by default, and the only default here that DOES
     * something: a monitor left burning all night is not a preference anybody
     * holds, and every other desktop the user has ever run turned it off
     * without being asked. `0` is how you say never — see [idle] in the
     * example config.
     *
     * Locking is the opposite and stays off: it needs a locker fwm cannot
     * choose for you, and a session that locked itself unasked would be a
     * surprise with a password prompt on it. */
    i->blank_after = 600.0;
    i->lock_after  = 0.0;

    /* On, because the alternative is the screens going dark in the middle of a
     * film — the one idle behaviour nobody has ever wanted, and the reason this
     * option exists. Off is for a machine whose sound server keeps a device
     * open with nothing playing through it; see [idle] in the example config. */
    i->audio_holds = 1;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "idle");
    if (!tbl) return;

    double v;
    if (toml_number_in(tbl, "blank_after", &v)) {
        if (v >= 0.0) i->blank_after = v;
        else config_report_error(cfg, "[idle] blank_after %.0f is negative — using %.0f",
                                 v, i->blank_after);
    }
    if (toml_number_in(tbl, "lock_after", &v)) {
        if (v >= 0.0) i->lock_after = v;
        else config_report_error(cfg, "[idle] lock_after %.0f is negative — using %.0f",
                                 v, i->lock_after);
    }

    toml_datum_t b = toml_bool_in(tbl, "audio_holds");
    if (b.ok) i->audio_holds = b.u.b ? 1 : 0;

    toml_datum_t d = toml_string_in(tbl, "lock");
    if (d.ok) { snprintf(i->lock, sizeof(i->lock), "%s", d.u.s); free(d.u.s); }

    /* A timer with nothing to run is the one combination that silently does
     * nothing, so it is worth a line in the error panel rather than a puzzle
     * at the end of a lunch break. */
    if (i->lock_after > 0.0 && !i->lock[0])
        config_report_error(cfg, "[idle] lock_after is set but lock is empty — "
                                 "nothing will lock the session");
}

static void load_volume(toml_table_t *root, FwmConfig *cfg) {
    VolumeConfig *v = &cfg->volume;
    memset(v, 0, sizeof(*v));
    v->max = 100.0;

    /* pactl reads the volume and the mute state with two commands; both lines
     * are handed to one parser, so they are simply run one after the other. */
    if (mixer_on_path("wpctl")) {
        snprintf(v->get,  sizeof(v->get),  "wpctl get-volume @DEFAULT_AUDIO_SINK@");
        snprintf(v->set,  sizeof(v->set),  "wpctl set-volume @DEFAULT_AUDIO_SINK@ %%v%%");
        snprintf(v->mute, sizeof(v->mute), "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle");
    } else if (mixer_on_path("pactl")) {
        snprintf(v->get,  sizeof(v->get),  "pactl get-sink-volume @DEFAULT_SINK@; "
                                           "pactl get-sink-mute @DEFAULT_SINK@");
        snprintf(v->set,  sizeof(v->set),  "pactl set-sink-volume @DEFAULT_SINK@ %%v%%");
        snprintf(v->mute, sizeof(v->mute), "pactl set-sink-mute @DEFAULT_SINK@ toggle");
    }

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "volume");
    if (!tbl) return;

    toml_datum_t d = toml_string_in(tbl, "get");
    if (d.ok) { snprintf(v->get, sizeof(v->get), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "set");
    if (d.ok) { snprintf(v->set, sizeof(v->set), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "mute");
    if (d.ok) { snprintf(v->mute, sizeof(v->mute), "%s", d.u.s); free(d.u.s); }

    double max;
    if (toml_number_in(tbl, "max", &max)) {
        if (max >= 1.0 && max <= 200.0) v->max = max;
        else config_report_error(cfg, "[volume] max %.0f out of range 1..200 — using %.0f",
                                 max, v->max);
    }

    /* A `set` that never mentions %v would move the volume to the same place
     * every time, which looks exactly like a knob that does nothing. */
    if (v->set[0] && !strstr(v->set, "%v"))
        config_report_error(cfg, "[volume] set has no %%v — fwm has nowhere to put "
                                 "the value it wants");
}

/* ── mixer section ───────────────────────────────────────────────────── */

/* The per-application panel. pactl only, even where [volume] chose wpctl: the
 * panel needs a LIST, and the only thing wpctl prints one in is `wpctl status`,
 * a tree with box-drawing characters in it that is meant to be read by a
 * person. pactl's block output is the same information written down. */
static void load_mixer(toml_table_t *root, FwmConfig *cfg) {
    MixerConfig *m = &cfg->mixer;
    memset(m, 0, sizeof(*m));
    m->step = 5.0;
    m->max  = 100.0;

    if (mixer_on_path("pactl")) {
        snprintf(m->list, sizeof(m->list), "pactl list sink-inputs");
        snprintf(m->set,  sizeof(m->set),  "pactl set-sink-input-volume %%i %%v%%");
        snprintf(m->mute, sizeof(m->mute), "pactl set-sink-input-mute %%i toggle");
    }

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "mixer");
    if (!tbl) return;

    toml_datum_t d = toml_string_in(tbl, "list");
    if (d.ok) { snprintf(m->list, sizeof(m->list), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "set");
    if (d.ok) { snprintf(m->set, sizeof(m->set), "%s", d.u.s); free(d.u.s); }
    d = toml_string_in(tbl, "mute");
    if (d.ok) { snprintf(m->mute, sizeof(m->mute), "%s", d.u.s); free(d.u.s); }

    double num;
    if (toml_number_in(tbl, "step", &num)) {
        if (num >= 0.5 && num <= 50.0) m->step = num;
        else config_report_error(cfg, "[mixer] step %.1f out of range 0.5..50 — using %.0f",
                                 num, m->step);
    }
    if (toml_number_in(tbl, "max", &num)) {
        if (num >= 1.0 && num <= 200.0) m->max = num;
        else config_report_error(cfg, "[mixer] max %.0f out of range 1..200 — using %.0f",
                                 num, m->max);
    }

    /* Same trap as [volume] set, one field wider: a command with nowhere to put
     * the stream would move a stream, just never the one that was asked for. */
    if (m->set[0] && !strstr(m->set, "%v"))
        config_report_error(cfg, "[mixer] set has no %%v — fwm has nowhere to put "
                                 "the value it wants");
    if (m->set[0] && !strstr(m->set, "%i"))
        config_report_error(cfg, "[mixer] set has no %%i — every row of the panel "
                                 "would move the same stream");
    if (m->mute[0] && !strstr(m->mute, "%i"))
        config_report_error(cfg, "[mixer] mute has no %%i — every row of the panel "
                                 "would mute the same stream");
}

/* ── sound section ───────────────────────────────────────────────────── */

static void load_sound(toml_table_t *root, FwmConfig *cfg) {
    SoundConfig *s = &cfg->sound;

    /* Off by default: a compositor that starts making noises because it was
     * installed is a compositor people uninstall. */
    s->collisions = 0;
    s->path[0]    = '\0';
    s->volume     = 0.6;
    s->min_speed  = 200.0;
    s->max_speed  = 2000.0;

    if (!root) return;
    toml_table_t *tbl = toml_table_in(root, "sound");
    if (!tbl) return;

    toml_datum_t b = toml_bool_in(tbl, "collisions");
    if (b.ok) s->collisions = b.u.b ? 1 : 0;

    toml_datum_t d = toml_string_in(tbl, "path");
    if (d.ok) {
        expand_tilde(d.u.s, s->path, sizeof(s->path));
        free(d.u.s);
        /* Reported here rather than at play time: the first collision is a bad
         * moment to find out, and the built-in click sounds enough like a
         * working feature to hide the typo completely. */
        if (s->path[0] && access(s->path, R_OK) != 0) {
            config_report_error(cfg, "[sound] path: cannot read \"%s\" — using the built-in click",
                                s->path);
            s->path[0] = '\0';
        }
    }

    LOAD_DOUBLE(tbl, "volume",    s->volume);
    LOAD_DOUBLE(tbl, "min_speed", s->min_speed);
    LOAD_DOUBLE(tbl, "max_speed", s->max_speed);

    if (s->volume < 0.0) s->volume = 0.0;
    if (s->volume > 1.0) s->volume = 1.0;
    if (s->min_speed < 0.0) s->min_speed = 0.0;
    /* Equal or inverted ends divide by zero (or by a negative) when a hit is
     * mapped onto them, and every collision would come out at one volume. */
    if (s->max_speed <= s->min_speed + 1.0) {
        config_report_error(cfg, "[sound] max_speed must be above min_speed — using %.0f..%.0f",
                            s->min_speed, s->min_speed + 1800.0);
        s->max_speed = s->min_speed + 1800.0;
    }
}

static void load_wallpaper(toml_table_t *root, FwmConfig *cfg) {
    cfg->wallpapers      = NULL;
    cfg->wallpaper_count = 0;

    /* On, because the alternative on a machine with no config yet is a black
     * screen that reads as a failed start — which is precisely the machine
     * this matters most on. NULL root is that machine: called from the
     * preamble of config_load so the default survives the paths that never
     * reach a file, exactly as [sun] and [star] do. */
    cfg->wallpaper_gen = 1;
    if (!root) return;

    toml_table_t *gen = toml_table_in(root, "wallpaper_gen");
    if (gen) {
        toml_datum_t d = toml_bool_in(gen, "enabled");
        if (d.ok) cfg->wallpaper_gen = d.u.b;
    }

    toml_array_t *arr = toml_array_in(root, "wallpaper");
    if (!arr) return;

    int n = toml_array_nelem(arr);
    if (n <= 0) return;

    cfg->wallpapers = calloc(n, sizeof(WallpaperLayer));
    if (!cfg->wallpapers) { perror("calloc"); return; }

    int idx = 0;
    for (int i = 0; i < n; i++) {
        toml_table_t *tbl = toml_table_at(arr, i);
        if (!tbl) continue;

        toml_datum_t path = toml_string_in(tbl, "path");
        if (!path.ok) {
            config_report_error(cfg, "[[wallpaper]] #%d: missing or unquoted \"path\"", i + 1);
            continue;
        }
        if (access(path.u.s, R_OK) != 0) {
            config_report_error(cfg, "[[wallpaper]] #%d: cannot read \"%s\"", i + 1, path.u.s);
            free(path.u.s);
            continue;
        }

        strncpy(cfg->wallpapers[idx].path, path.u.s, sizeof(cfg->wallpapers[idx].path) - 1);
        free(path.u.s);

        /* The monitor this layer is for. Not validated against anything: the
         * screen it names may be unplugged right now, and a config that only
         * works with both monitors attached would be the wrong trade. */
        toml_datum_t out = toml_string_in(tbl, "output");
        if (out.ok) {
            strncpy(cfg->wallpapers[idx].output, out.u.s,
                    sizeof(cfg->wallpapers[idx].output) - 1);
            free(out.u.s);
        }

        toml_datum_t fit = toml_string_in(tbl, "fit");
        int mode = WALLPAPER_FIT_COVER;
        if (fit.ok) {
            if (strcmp(fit.u.s, "contain") == 0)   mode = WALLPAPER_FIT_CONTAIN;
            else if (strcmp(fit.u.s, "pan") == 0)  mode = WALLPAPER_FIT_PAN;
            else if (strcmp(fit.u.s, "video") == 0) mode = WALLPAPER_FIT_VIDEO;
            else if (strcmp(fit.u.s, "cover") != 0)
                config_report_error(cfg, "[[wallpaper]] #%d: unknown fit \"%s\" — using cover",
                        i + 1, fit.u.s);
            free(fit.u.s);
        }
        cfg->wallpapers[idx].fit = mode;

        toml_datum_t crop = toml_double_in(tbl, "pan_crop");
        double pc = crop.ok ? crop.u.d : 0.0;
        if (pc < 0.0) pc = 0.0;
        if (pc > 0.9) pc = 0.9;   /* past this nothing recognisable is left */
        cfg->wallpapers[idx].pan_crop = pc;

        toml_datum_t zoom = toml_double_in(tbl, "zoom");
        cfg->wallpapers[idx].zoom = zoom.ok ? zoom.u.d : 0.0; /* 0 = auto (native) */

        toml_datum_t fps = toml_double_in(tbl, "fps");
        cfg->wallpapers[idx].fps = fps.ok ? fps.u.d : 0.0; /* 0 = source rate */

        idx++;
    }
    cfg->wallpaper_count = idx;
}

bool config_wallpaper_on_output(const FwmConfig *cfg, const WallpaperLayer *layer,
                                const char *output) {
    if (!cfg || !layer) return false;
    if (!output) output = "";

    /* A monitor named anywhere in the array has said what it wants, and the
     * general layers are not also stacked underneath it. */
    if (output[0]) {
        for (int i = 0; i < cfg->wallpaper_count; i++)
            if (strcmp(cfg->wallpapers[i].output, output) == 0)
                return strcmp(layer->output, output) == 0;
    }
    return layer->output[0] == '\0';
}

const WallpaperLayer *config_wallpaper_first(const FwmConfig *cfg, const char *output) {
    if (!cfg) return NULL;
    for (int i = 0; i < cfg->wallpaper_count; i++)
        if (config_wallpaper_on_output(cfg, &cfg->wallpapers[i], output))
            return &cfg->wallpapers[i];
    /* Nothing for that monitor (or none named): the first layer is still the
     * best answer to "what is the wallpaper", which is what the palette and
     * `fwmctl theme` are asking. */
    return cfg->wallpaper_count > 0 ? &cfg->wallpapers[0] : NULL;
}

WallpaperLayer *config_wallpaper_set_path(FwmConfig *cfg, const char *output,
                                          const char *path) {
    if (!cfg || !path || !path[0]) return NULL;
    if (!output) output = "";

    for (int i = 0; i < cfg->wallpaper_count; i++) {
        if (strcmp(cfg->wallpapers[i].output, output) != 0) continue;
        snprintf(cfg->wallpapers[i].path, sizeof(cfg->wallpapers[i].path), "%s", path);
        return &cfg->wallpapers[i];
    }

    /* This monitor had nothing of its own. A new layer keeps "cover": a lone
     * layer with pan semantics would scroll an image nobody asked to walk
     * across. */
    WallpaperLayer *grown = realloc(cfg->wallpapers,
                                    (size_t)(cfg->wallpaper_count + 1) * sizeof(*grown));
    if (!grown) return NULL;
    cfg->wallpapers = grown;
    WallpaperLayer *w = &grown[cfg->wallpaper_count++];
    memset(w, 0, sizeof(*w));
    w->fit = WALLPAPER_FIT_COVER;
    snprintf(w->output, sizeof(w->output), "%s", output);
    snprintf(w->path, sizeof(w->path), "%s", path);
    return w;
}

/* ── window rules ────────────────────────────────────────────────────── */

/* Compile one matcher. Returns 1 if the pattern was present AND valid; a
 * broken regex is reported and the rule simply loses that matcher — but a rule
 * left with NO matchers is dropped entirely by the caller, because a matcher-
 * less rule would silently apply to every window. */
static int compile_matcher(FwmConfig *cfg, toml_table_t *tbl, const char *key,
                           int index, regex_t *re, char *pat, size_t patcap,
                           int *present) {
    toml_datum_t d = toml_string_in(tbl, key);
    if (!d.ok) return 0;
    *present = 1;

    int rc = regcomp(re, d.u.s, REG_EXTENDED | REG_NOSUB);
    if (rc != 0) {
        char reason[128];
        regerror(rc, re, reason, sizeof(reason));
        config_report_error(cfg, "[[rule]] #%d: bad %s regex \"%s\" — %s",
                            index + 1, key, d.u.s, reason);
        free(d.u.s);
        return 0;
    }
    snprintf(pat, patcap, "%s", d.u.s);
    free(d.u.s);
    return 1;
}

/* Reads an optional boolean property into a tri-state: -1 keeps "unset", so a
 * later rule can leave an earlier rule's decision standing. */
static int rule_tristate(toml_table_t *tbl, const char *key) {
    toml_datum_t d = toml_bool_in(tbl, key);
    return d.ok ? (d.u.b ? 1 : 0) : -1;
}

/* The same idea for a number, where -1 is a value someone may well mean
 * (gravity = -1 is a window that falls upward). NAN is the "unset" state, and
 * an integer in the file is accepted as the double it obviously is — writing
 * `mass = 8` and getting silence would be a mean trick. */
static double rule_number(FwmConfig *cfg, toml_table_t *tbl, const char *key,
                          int index, double min, double max) {
    toml_datum_t d = toml_double_in(tbl, key);
    if (!d.ok) {
        toml_datum_t di = toml_int_in(tbl, key);
        if (!di.ok) return NAN;
        d.u.d = (double)di.u.i;
    }
    if (d.u.d < min || d.u.d > max) {
        config_report_error(cfg, "[[rule]] #%d: %s %g out of range %g..%g — ignored",
                            index + 1, key, d.u.d, min, max);
        return NAN;
    }
    return d.u.d;
}

/* ── mode and transform spellings ─────────────────────────────────────────
 *
 * Shared with `fwmctl output`, which is why they are public: the file and the
 * socket must accept exactly the same strings, or a mode that works in
 * config.toml would be rejected at runtime for no reason a user could see. */

bool config_parse_mode(const char *s, int *w, int *h, int *refresh_mhz) {
    if (!s) return false;

    char *end;
    long width = strtol(s, &end, 10);
    if (end == s || (*end != 'x' && *end != 'X')) return false;
    const char *p = end + 1;
    long height = strtol(p, &end, 10);
    if (end == p) return false;

    double hz = 0.0;
    if (*end == '@') {
        p = end + 1;
        hz = strtod(p, &end);
        if (end == p || hz <= 0.0 || hz > 1000.0) return false;
    }
    while (*end == ' ') end++;
    if (*end) return false;      /* trailing junk: a typo, not a mode */

    /* A monitor narrower than 64px or wider than 16K is a typo every time, and
     * the cap keeps a bad number away from the backend's own arithmetic. */
    if (width < 64 || width > 16384 || height < 64 || height > 16384) return false;

    if (w) *w = (int)width;
    if (h) *h = (int)height;
    /* +0.5 so 59.94 lands on 59940 rather than 59939. */
    if (refresh_mhz) *refresh_mhz = (int)(hz * 1000.0 + 0.5);
    return true;
}

/* Index is the wl_output_transform value; the names are wlr-randr's. */
static const char *const transform_names[8] = {
    "normal", "90", "180", "270",
    "flipped", "flipped-90", "flipped-180", "flipped-270",
};

int config_parse_transform(const char *s) {
    if (!s) return -1;
    if (strcmp(s, "0") == 0) return 0;    /* "0" is how people write "normal" */
    for (int i = 0; i < 8; i++)
        if (strcmp(s, transform_names[i]) == 0) return i;
    return -1;
}

const char *config_transform_name(int transform) {
    return (transform >= 0 && transform < 8) ? transform_names[transform] : "?";
}

/* [[output]]: where each monitor sits and what it starts on. Everything is
 * optional except the name — an entry that names nothing cannot be matched to
 * a monitor, so it is reported rather than silently ignored. */
static void load_outputs(toml_table_t *root, FwmConfig *cfg) {
    cfg->output_count = 0;

    toml_array_t *arr = toml_array_in(root, "output");
    if (!arr) return;

    int n = toml_array_nelem(arr);
    if (n <= 0) return;
    if (n > CONFIG_MAX_OUTPUTS) {
        config_report_error(cfg, "too many [[output]] entries (%d) — only the first %d are used",
                            n, CONFIG_MAX_OUTPUTS);
        n = CONFIG_MAX_OUTPUTS;
    }

    for (int i = 0; i < n; i++) {
        toml_table_t *tbl = toml_table_at(arr, i);
        if (!tbl) continue;

        ConfigOutput *o = &cfg->outputs[cfg->output_count];
        memset(o, 0, sizeof(*o));
        o->desktop = -1;
        o->enabled = 1;
        o->transform = -1;
        o->adaptive_sync = -1;
        o->allow_tearing = -1;

        toml_datum_t name = toml_string_in(tbl, "name");
        if (!name.ok) {
            config_report_error(cfg, "[[output]] #%d: no name — entry ignored", i + 1);
            continue;
        }
        snprintf(o->name, sizeof(o->name), "%s", name.u.s);
        free(name.u.s);

        toml_datum_t x = toml_int_in(tbl, "x");
        toml_datum_t y = toml_int_in(tbl, "y");
        if (x.ok != y.ok) {
            config_report_error(cfg, "[[output]] %s: x and y must be given together — position ignored",
                                o->name);
        } else if (x.ok) {
            /* Negative is legal: a monitor may sit left of the origin. The cap
             * only keeps a typo from putting a screen a million px away, where
             * nothing would ever be drawn on it. */
            if (x.u.i < -32768 || x.u.i > 32768 || y.u.i < -32768 || y.u.i > 32768) {
                config_report_error(cfg, "[[output]] %s: position %lld,%lld out of range — ignored",
                                    o->name, (long long)x.u.i, (long long)y.u.i);
            } else {
                o->have_pos = 1;
                o->x = (int)x.u.i;
                o->y = (int)y.u.i;
            }
        }

        toml_datum_t desk = toml_int_in(tbl, "desktop");
        if (desk.ok) {
            if (desk.u.i < 0 || desk.u.i >= FWM_DESKTOPS)
                config_report_error(cfg, "[[output]] %s: desktop %lld out of range 0..9 — ignored",
                                    o->name, (long long)desk.u.i);
            else
                o->desktop = (int)desk.u.i;
        }

        toml_datum_t en = toml_bool_in(tbl, "enabled");
        if (en.ok) o->enabled = en.u.b ? 1 : 0;

        /* A mode the monitor cannot do is not knowable here — no monitor has
         * been seen yet — so only the spelling is checked; the compositor
         * reports one the hardware rejects when it tries to apply it. */
        toml_datum_t mode = toml_string_in(tbl, "mode");
        if (mode.ok) {
            if (config_parse_mode(mode.u.s, &o->mode_w, &o->mode_h, &o->mode_refresh))
                o->have_mode = 1;
            else
                config_report_error(cfg, "[[output]] %s: mode \"%s\" is not WIDTHxHEIGHT[@HZ] — ignored",
                                    o->name, mode.u.s);
            free(mode.u.s);
        }

        /* `scale = 2` is TOML for an integer, and toml_double_in will not take
         * it — the one place in this file where a whole number is the value
         * people reach for first, so it is read either way. */
        toml_datum_t scale = toml_double_in(tbl, "scale");
        if (!scale.ok) {
            toml_datum_t si = toml_int_in(tbl, "scale");
            if (si.ok) { scale.ok = 1; scale.u.d = (double)si.u.i; }
        }
        if (scale.ok) {
            /* wlroots refuses a scale of 0 or below with an abort, and past
             * ~10 a desktop holds a single button. */
            if (scale.u.d < 0.25 || scale.u.d > 10.0)
                config_report_error(cfg, "[[output]] %s: scale %g out of range 0.25..10 — ignored",
                                    o->name, scale.u.d);
            else
                o->scale = scale.u.d;
        }

        /* Both are asked of the hardware rather than of fwm, so like `mode`
         * they cannot be checked here: no monitor has been seen yet. A screen
         * that cannot do either says so when the compositor tries. */
        toml_datum_t vrr = toml_bool_in(tbl, "adaptive_sync");
        if (vrr.ok) o->adaptive_sync = vrr.u.b ? 1 : 0;

        toml_datum_t tear = toml_bool_in(tbl, "allow_tearing");
        if (tear.ok) o->allow_tearing = tear.u.b ? 1 : 0;

        toml_datum_t tr = toml_string_in(tbl, "transform");
        if (tr.ok) {
            o->transform = config_parse_transform(tr.u.s);
            if (o->transform < 0)
                config_report_error(cfg, "[[output]] %s: transform \"%s\" is not one of "
                                         "normal, 90, 180, 270, flipped, flipped-90, "
                                         "flipped-180, flipped-270 — ignored",
                                    o->name, tr.u.s);
            free(tr.u.s);
        }

        cfg->output_count++;
    }
}

const ConfigOutput *config_find_output(const FwmConfig *cfg, const char *name) {
    if (!cfg || !name) return NULL;
    for (int i = 0; i < cfg->output_count; i++) {
        if (strcmp(cfg->outputs[i].name, name) == 0) return &cfg->outputs[i];
    }
    return NULL;
}

/* ── ready-made liquids ──────────────────────────────────────────────── */

/* By thickness against water's 60 px²/s and density against water's 1. Not
 * the real numbers, which span ten thousand times between water and tar: a
 * liquid's thickness is worked out a step at a time, and the thickest here
 * already takes several steps a frame — tar as thick as tar would be the
 * whole desktop in slow motion. What they keep is their order. */
static const ConfigLiquid builtin_liquids[] = {
    { "Oil",     { 0.90f, 0.81f, 0.36f, 0.75f }, 300.0,  0.9  },
    { "Honey",   { 0.66f, 0.34f, 0.11f, 0.92f }, 3000.0, 1.4  },
    { "Milk",    { 0.96f, 0.95f, 0.91f, 0.95f }, 100.0,  1.03 },
    { "Coffee",  { 0.29f, 0.18f, 0.10f, 0.93f }, 70.0,   1.01 },
    { "Wine",    { 0.48f, 0.08f, 0.19f, 0.85f }, 70.0,   0.99 },
    { "Syrup",   { 0.61f, 0.26f, 0.08f, 0.90f }, 1500.0, 1.33 },
    { "Brine",   { 0.18f, 0.61f, 0.56f, 0.75f }, 70.0,   1.2  },
    { "Spirit",  { 0.87f, 0.92f, 1.00f, 0.40f }, 40.0,   0.79 },
    { "Slime",   { 0.45f, 0.84f, 0.23f, 0.90f }, 4000.0, 1.05 },
    { "Tar",     { 0.09f, 0.07f, 0.06f, 0.98f }, 6000.0, 1.15 },
    { "Lava",    { 1.00f, 0.35f, 0.08f, 1.00f }, 2500.0, 2.6  },
    { "Mercury", { 0.79f, 0.80f, 0.83f, 1.00f }, 30.0,   13.5 },
};

static void load_liquids_ready(toml_table_t *root, FwmConfig *cfg) {
    cfg->liquid_ready_count = 0;
    toml_array_t *arr = root ? toml_array_in(root, "liquid") : NULL;
    if (!arr) {
        for (size_t i = 0; i < sizeof(builtin_liquids) / sizeof(builtin_liquids[0]); i++)
            cfg->liquids_ready[cfg->liquid_ready_count++] = builtin_liquids[i];
        return;
    }
    int n = toml_array_nelem(arr);
    for (int i = 0; i < n; i++) {
        toml_table_t *tbl = toml_table_at(arr, i);
        if (!tbl) continue;
        if (cfg->liquid_ready_count == CONFIG_MAX_LIQUIDS) {
            config_report_error(cfg, "[[liquid]]: more than %d — the rest ignored",
                                CONFIG_MAX_LIQUIDS);
            break;
        }
        ConfigLiquid q = { .color = { 0.23f, 0.55f, 0.88f, 0.8f }, .viscosity = 60.0,
                           .density = 1.0 };
        toml_datum_t name = toml_string_in(tbl, "name");
        if (!name.ok || !*name.u.s) {
            config_report_error(cfg, "[[liquid]] #%d: no name — ignored", i + 1);
            if (name.ok) free(name.u.s);
            continue;
        }
        snprintf(q.name, sizeof(q.name), "%s", name.u.s);
        free(name.u.s);
        toml_datum_t c = toml_string_in(tbl, "color");
        if (c.ok) {
            float pre[4];
            if (parse_hex_color(c.u.s, pre)) {
                float a = pre[3], k = a > 0.0f ? 1.0f / a : 0.0f;
                for (int j = 0; j < 3; j++) q.color[j] = pre[j] * k;
                q.color[3] = a;
            } else {
                config_report_error(cfg, "[[liquid]] \"%s\": color \"%s\" is not #RRGGBB[AA]",
                                    q.name, c.u.s);
            }
            free(c.u.s);
        }
        for (int f = 0; f < 2; f++) {
            const char *key = f ? "density" : "viscosity";
            toml_datum_t d = toml_double_in(tbl, key);
            toml_datum_t di = toml_int_in(tbl, key);
            if (d.ok || di.ok) {
                double v = d.ok ? d.u.d : (double)di.u.i;
                if (f) q.density = v; else q.viscosity = v;
            }
        }
        if (q.viscosity < 0.0) q.viscosity = 0.0;
        if (q.viscosity > 100000.0) q.viscosity = 100000.0;
        if (q.density < 0.1) q.density = 0.1;
        if (q.density > 20.0) q.density = 20.0;
        cfg->liquids_ready[cfg->liquid_ready_count++] = q;
    }
}

/* ── materials ───────────────────────────────────────────────────────── */

/* What a window can be made of out of the box, by density against water. */
static const ConfigMaterial builtin_materials[] = {
    { "foam",  0.05 },
    { "cork",  0.25 },
    { "wood",  0.6  },
    { "ice",   0.92 },
    { "glass", 2.5  },
    { "stone", 2.7  },
    { "iron",  7.9  },
    { "gold",  19.3 },
};

const ConfigMaterial *config_material(const FwmConfig *cfg, const char *name) {
    if (!name || !*name) return NULL;
    for (int i = 0; i < cfg->material_count; i++)
        if (strcmp(cfg->materials[i].name, name) == 0) return &cfg->materials[i];
    return NULL;
}

static void load_materials(toml_table_t *root, FwmConfig *cfg) {
    cfg->material_count = 0;
    for (size_t i = 0; i < sizeof(builtin_materials) / sizeof(builtin_materials[0]); i++)
        cfg->materials[cfg->material_count++] = builtin_materials[i];
    toml_array_t *arr = root ? toml_array_in(root, "material") : NULL;
    if (!arr) return;
    int n = toml_array_nelem(arr);
    for (int i = 0; i < n; i++) {
        toml_table_t *tbl = toml_table_at(arr, i);
        if (!tbl) continue;
        toml_datum_t name = toml_string_in(tbl, "name");
        if (!name.ok || !*name.u.s) {
            config_report_error(cfg, "[[material]] #%d: no name — ignored", i + 1);
            if (name.ok) free(name.u.s);
            continue;
        }
        /* A whole number is a density too: `density = 2`. */
        toml_datum_t d = toml_double_in(tbl, "density");
        toml_datum_t di = toml_int_in(tbl, "density");
        double density = d.ok ? d.u.d : di.ok ? (double)di.u.i : NAN;
        if (!(density >= 0.001 && density <= 100.0)) {
            config_report_error(cfg, "[[material]] \"%s\": density must be 0.001..100 — ignored",
                                name.u.s);
            free(name.u.s);
            continue;
        }
        ConfigMaterial *m = (ConfigMaterial *)config_material(cfg, name.u.s);
        if (!m) {
            if (cfg->material_count == CONFIG_MAX_MATERIALS) {
                config_report_error(cfg, "[[material]] \"%s\": too many materials (max %d) — ignored",
                                    name.u.s, CONFIG_MAX_MATERIALS);
                free(name.u.s);
                continue;
            }
            m = &cfg->materials[cfg->material_count++];
            snprintf(m->name, sizeof(m->name), "%s", name.u.s);
        }
        m->density = density;
        free(name.u.s);
    }
}

static void load_rules(toml_table_t *root, FwmConfig *cfg) {
    cfg->rules      = NULL;
    cfg->rule_count = 0;

    toml_array_t *arr = toml_array_in(root, "rule");
    if (!arr) return;

    int n = toml_array_nelem(arr);
    if (n <= 0) return;
    if (n > CONFIG_MAX_RULES) {
        config_report_error(cfg, "too many [[rule]] entries (%d) — only the first %d are used",
                            n, CONFIG_MAX_RULES);
        n = CONFIG_MAX_RULES;
    }

    cfg->rules = calloc(n, sizeof(ConfigRule));
    if (!cfg->rules) { perror("calloc"); return; }

    int idx = 0;
    for (int i = 0; i < n; i++) {
        toml_table_t *tbl = toml_table_at(arr, i);
        if (!tbl) continue;

        ConfigRule *r = &cfg->rules[idx];
        int present = 0;
        r->has_app_id = compile_matcher(cfg, tbl, "app_id", i, &r->re_app_id,
                                        r->pat_app_id, sizeof(r->pat_app_id), &present);
        r->has_title  = compile_matcher(cfg, tbl, "title", i, &r->re_title,
                                        r->pat_title, sizeof(r->pat_title), &present);

        if (!r->has_app_id && !r->has_title) {
            /* Only complain about the absence when the user never wrote a
             * matcher. If one was written but would not compile, the regex
             * error above is the actionable message — saying it twice would
             * spend two of the tray pill's slots on a single typo. */
            if (!present)
                config_report_error(cfg, "[[rule]] #%d: no app_id/title matcher — rule ignored",
                                    i + 1);
            continue;   /* nothing compiled, so nothing to regfree */
        }

        r->nocollide = rule_tristate(tbl, "nocollide");
        r->pin       = rule_tristate(tbl, "pin");

        r->desktop = -1;
        toml_datum_t desk = toml_int_in(tbl, "desktop");
        if (desk.ok) {
            if (desk.u.i < 0 || desk.u.i >= FWM_DESKTOPS)
                config_report_error(cfg, "[[rule]] #%d: desktop %lld out of range 0..9 — ignored",
                                    i + 1, (long long)desk.u.i);
            else
                r->desktop = (int)desk.u.i;
        }

        /* Material. Ranges are wide on purpose — a window 100x heavier than
         * normal or one that falls upward is a thing someone may genuinely
         * want — and only bar the values that would break the simulation
         * outright (a massless body, restitution over 1 gaining energy on
         * every bounce, retention over 1 accelerating for free). */
        r->mass     = rule_number(cfg, tbl, "mass",     i, 0.001, 1000.0);
        r->gravity  = rule_number(cfg, tbl, "gravity",  i, -100.0, 100.0);
        r->bounce   = rule_number(cfg, tbl, "bounce",   i, 0.0, 1.0);
        r->friction = rule_number(cfg, tbl, "friction", i, 0.0, 1.0);
        /* Toughness may be 0 — a window made of glass, destroyed by any hit at
         * all — so the floor is 0 and not the 0.001 mass needs. */
        r->toughness = rule_number(cfg, tbl, "toughness", i, 0.0, 1000.0);
        r->hardness  = rule_number(cfg, tbl, "hardness",  i, 0.0, 1000.0);
        r->opacity   = rule_number(cfg, tbl, "opacity",   i, 0.0, 1.0);
        r->bg_alpha  = rule_number(cfg, tbl, "bg_alpha",  i, 0.0, 1.0);
        r->blur      = rule_tristate(tbl, "blur");
        r->blur_radius = rule_number(cfg, tbl, "blur_radius", i, 0.0, 128.0);
        r->material[0] = '\0';
        toml_datum_t mat = toml_string_in(tbl, "material");
        if (mat.ok) {
            if (config_material(cfg, mat.u.s))
                snprintf(r->material, sizeof(r->material), "%s", mat.u.s);
            else
                config_report_error(cfg, "[[rule]] #%d: no material \"%s\" — ignored",
                                    i + 1, mat.u.s);
            free(mat.u.s);
        }
        r->bg_auto   = -1;
        toml_datum_t bgc = toml_string_in(tbl, "bg_color");
        if (bgc.ok) {
            if (strcmp(bgc.u.s, "auto") == 0)
                r->bg_auto = 1;
            else if (parse_hex_color(bgc.u.s, r->bg_color))
                r->bg_auto = 0;
            else
                config_report_error(cfg, "[[rule]] #%d: bg_color \"%s\" is not \"auto\" or #RRGGBB",
                                    i + 1, bgc.u.s);
            free(bgc.u.s);
        }

        if (r->nocollide < 0 && r->pin < 0 && r->desktop < 0 &&
            isnan(r->mass) && isnan(r->gravity) && isnan(r->bounce) &&
            isnan(r->friction) && isnan(r->toughness) && isnan(r->hardness) &&
            isnan(r->opacity) && isnan(r->bg_alpha) && r->bg_auto < 0 &&
            r->blur < 0 && isnan(r->blur_radius) && !r->material[0])
            config_report_error(cfg, "[[rule]] #%d: matches but sets nothing", i + 1);

        idx++;
    }
    cfg->rule_count = idx;
}

int config_match_rules(const FwmConfig *cfg, const char *app_id, const char *title,
                       ConfigRule *out) {
    out->nocollide = -1;
    out->pin       = -1;
    out->desktop   = -1;
    out->mass = out->gravity = out->bounce = out->friction = NAN;
    out->toughness = out->hardness = NAN;
    out->opacity = NAN;
    out->bg_alpha = NAN;
    out->bg_auto = -1;
    out->blur = -1;
    out->blur_radius = NAN;
    out->material[0] = '\0';

    int matched = 0;
    for (int i = 0; i < cfg->rule_count; i++) {
        const ConfigRule *r = &cfg->rules[i];

        /* Every matcher the rule declares has to hit. A window with no app_id
         * (some X11 clients) can never satisfy an app_id matcher. */
        if (r->has_app_id) {
            if (!app_id || regexec(&r->re_app_id, app_id, 0, NULL, 0) != 0) continue;
        }
        if (r->has_title) {
            if (!title || regexec(&r->re_title, title, 0, NULL, 0) != 0) continue;
        }

        /* Later rules override earlier ones field by field. */
        if (r->nocollide >= 0) out->nocollide = r->nocollide;
        if (r->pin       >= 0) out->pin       = r->pin;
        if (r->desktop   >= 0) out->desktop   = r->desktop;
        if (!isnan(r->mass))     out->mass     = r->mass;
        if (!isnan(r->gravity))  out->gravity  = r->gravity;
        if (!isnan(r->bounce))   out->bounce   = r->bounce;
        if (!isnan(r->friction)) out->friction = r->friction;
        if (!isnan(r->toughness)) out->toughness = r->toughness;
        if (!isnan(r->hardness))  out->hardness  = r->hardness;
        if (!isnan(r->opacity))   out->opacity   = r->opacity;
        if (!isnan(r->bg_alpha))  out->bg_alpha  = r->bg_alpha;
        if (r->blur >= 0)         out->blur      = r->blur;
        if (!isnan(r->blur_radius)) out->blur_radius = r->blur_radius;
        if (r->material[0]) memcpy(out->material, r->material, sizeof(out->material));
        if (r->bg_auto >= 0) {
            out->bg_auto = r->bg_auto;
            memcpy(out->bg_color, r->bg_color, sizeof(out->bg_color));
        }
        matched = 1;
    }
    return matched;
}

void config_load(FwmConfig *cfg, const char *path) {
    cfg->physics         = physics_defaults;
    cfg->tiling          = (TilingConfig){ .gaps_in = 6, .gaps_out = 14, .anim_speed = 12.0,
                                           .pickup = 0.28, .spawn_cursor = 1,
                                           .split_ratio = 0.5, .force_split = -1 };
    cfg->camera          = (CameraConfig){ .anim_ms = 350.0, .free_speed = 14.0 };
    // Defaults for the no-config-file path; load_decor re-applies them anyway.
    cfg->decor.border_width = 2;
    parse_hex_color("#7aa2f7", cfg->decor.col_active);
    parse_hex_color("#3b4261", cfg->decor.col_inactive);
    cfg->decor.fade_in_ms = 260.0;
    cfg->decor.wallpaper_fade_ms = 420.0;
    cfg->decor.wallpaper_transition = WALLPAPER_TRANSITION_RANDOM;
    cfg->decor.wallpaper_transition_ms = 1100.0;
    cfg->decor.window_open = WINDOW_FX_NONE;
    cfg->decor.window_close = WINDOW_FX_RANDOM;
    cfg->decor.window_fx_ms = 480.0;
    cfg->decor.tray_opacity = 0.92;
    cfg->decor.tray_yield = 0;
    cfg->decor.launcher_opacity = 0.92;
    cfg->decor.icon_theme[0] = '\0';
    cfg->decor.color_source = COLOR_SOURCE_CONFIG;
    cfg->decor.tint_strength = 0.4;
    cfg->decor.inactive_opacity = 0.92;
    cfg->decor.dim_ms = 140.0;
    cfg->keys            = NULL;
    cfg->key_count       = 0;
    cfg->mode_count      = 0;
    cfg->wallpapers      = NULL;
    cfg->wallpaper_count = 0;
    cfg->palette_output[0] = '\0';  /* the compositor points this at a monitor */
    cfg->rules           = NULL;
    cfg->rule_count      = 0;
    cfg->error_count     = 0;
    cfg->error_total     = 0;
    cfg->fallback_binds  = 0;
    snprintf(cfg->source, sizeof(cfg->source), "%s", path ? path : "");
    load_input(NULL, cfg); /* defaults for the no-config-file path */
    load_focus(NULL, &cfg->focus, cfg);
    load_effects(NULL, &cfg->effects);
    load_session(NULL, &cfg->session, cfg);
    load_startup(NULL, &cfg->startup, cfg);
    load_gestures(NULL, cfg);
    load_cava(NULL, cfg);
    load_glass(NULL, cfg);
    load_grass(NULL, cfg);
    load_liquids(NULL, cfg);
    load_liquids_ready(NULL, cfg);
    load_materials(NULL, cfg);
    load_sound(NULL, cfg);
    load_volume(NULL, cfg);
    load_idle(NULL, cfg);
    load_clipboard(NULL, cfg);
    load_battery(NULL, cfg);
    load_mixer(NULL, cfg);
    load_stats(NULL, cfg);
    load_sidebar(NULL, cfg);
    load_orb(NULL, cfg);
    load_mouse(NULL, cfg);   /* the built-in drag verbs, for every early-out below */
    load_sun(NULL, cfg);     /* likewise: a sun in the sky before anything is read */
    load_star(NULL, &cfg->star, cfg);
    load_space(NULL, &cfg->space, cfg);
    load_wallpaper(NULL, cfg); /* and a wallpaper under them, for the same reason */

    FILE *f = fopen(path, "r");
    if (!f) {
        config_report_error(cfg, "cannot open %s — using defaults", path);
        apply_default_binds(cfg);
        load_radial(NULL, cfg);
        load_wallpaper_picker(NULL, cfg);
        return;
    }

    char errbuf[256];
    toml_table_t *root = toml_parse_file(f, errbuf, sizeof(errbuf));
    fclose(f);

    /* A syntax error used to abandon the whole load, leaving zero binds — a
     * running compositor the user could not control. Now the defaults stand in
     * and the tray reports the error. */
    if (!root) {
        config_report_error(cfg, "syntax error: %s", errbuf);
        config_report_error(cfg, "config ignored — using defaults and built-in keybindings");
        apply_default_binds(cfg);
        load_radial(NULL, cfg);
        load_wallpaper_picker(NULL, cfg);
        return;
    }

    load_physics(root, cfg);
    load_tiling(root, &cfg->tiling, cfg);
    load_camera(root, &cfg->camera);
    load_decor(root, cfg);
    load_sun(root, cfg);
    load_star(root, &cfg->star, cfg);
    load_space(root, &cfg->space, cfg);
    load_input(root, cfg);
    load_focus(root, &cfg->focus, cfg);
    load_idle(root, cfg);
    load_clipboard(root, cfg);
    load_battery(root, cfg);
    load_effects(root, &cfg->effects);
    load_session(root, &cfg->session, cfg);
    load_startup(root, &cfg->startup, cfg);
    load_binds(root, cfg);
    load_modes(root, cfg);   /* after [binds]: each mode's `enter` key joins the root map */
    load_radial(root, cfg);  /* likewise: [radial] enter joins the root map too */
    load_mouse(root, cfg);
    load_gestures(root, cfg);
    load_cava(root, cfg);
    load_glass(root, cfg);
    load_grass(root, cfg);
    load_liquids(root, cfg);
    load_sound(root, cfg);
    load_volume(root, cfg);
    load_mixer(root, cfg);
    load_stats(root, cfg);
    load_sidebar(root, cfg);
    load_orb(root, cfg);
    load_wallpaper(root, cfg);
    load_wallpaper_picker(root, cfg);
    load_liquids_ready(root, cfg);
    load_materials(root, cfg);
    load_rules(root, cfg);
    load_outputs(root, cfg);

    toml_free(root);
}

void config_free(FwmConfig *cfg) {
    free(cfg->keys);
    cfg->keys      = NULL;
    cfg->key_count = 0;
    for (int i = 0; i < cfg->mode_count; i++) free(cfg->modes[i].keys);
    cfg->mode_count = 0;
    free(cfg->wallpapers);
    cfg->wallpapers      = NULL;
    cfg->wallpaper_count = 0;
    /* Compiled regexes own heap memory of their own: without regfree every
     * hot reload (super+shift+r) would leak one allocation per matcher. */
    for (int i = 0; i < cfg->rule_count; i++) {
        if (cfg->rules[i].has_app_id) regfree(&cfg->rules[i].re_app_id);
        if (cfg->rules[i].has_title)  regfree(&cfg->rules[i].re_title);
    }
    free(cfg->rules);
    cfg->rules      = NULL;
    cfg->rule_count = 0;
}

/* ── bind lookup ─────────────────────────────────────────────────────── */

const KeyBind *config_match_bind(const FwmConfig *cfg, xkb_keysym_t sym, unsigned int mods) {
    if (!cfg) return NULL;
    /* Compare case-insensitively: xkb_state_key_get_syms() reflects the live
     * CapsLock state, so with Caps Lock on a letter key resolves to its
     * uppercase keysym ('q' -> 'Q') while binds are parsed from lowercase
     * config strings. Without normalising, every letter bind silently stops
     * working the moment Caps Lock is on, while digit and Return binds — which
     * Caps Lock does not touch — keep working, which is a maddening way to
     * find out. */
    xkb_keysym_t want = xkb_keysym_to_lower(sym);
    for (int i = 0; i < cfg->key_count; i++) {
        const KeyBind *bind = &cfg->keys[i];
        if (xkb_keysym_to_lower(bind->key) == want && bind->mod == mods)
            return bind;
    }
    return NULL;
}

int config_action_is_repeatable(const char *action) {
    if (!action) return 0;
    return strncmp(action, "move_camera:", 12) == 0;
}

