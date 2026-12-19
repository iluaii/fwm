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

/* Config and persisted state: where the config and state files live, applying
 * a loaded config to a running compositor, live reload, and the choices the UI
 * remembers (the picked wallpaper, the modes menu) without ever rewriting the
 * user's config. Split out of server.c; see server_internal.h. */
#include "server.h"
#include "clipboard.h"
#include "view.h"
#include "physics.h"
#include "bsp.h"
#include "theme.h"
#include "layer.h"
#include "lock.h"
#include "foreign.h"
#include "ipc.h"
#include "session.h"
#include "sound.h"
#include <signal.h>
#include "ui/tray.h"
#include "stats.h"
#include "ui/hints.h"
#include "ui/errors.h"
#include "ui/welcome.h"
#include "ui/launcher.h"
#include "ui/cairo_overlay.h"
#include "wallpaper.h"
#include "wpgen.h"
#include "grass.h"
#include "sidebar.h"
#include "group.h"
#include "glass.h"
#include "cava.h"
#include "bgjob.h"
#include "wptrans.h"
#include "star_draw.h"

#include <dirent.h>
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
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>
#include <linux/input-event-codes.h>
#include "server_internal.h"
#include "space_draw.h"
#include "space_gl.h"

void server_config_path(char *buf, size_t cap) {
    const char *home = getenv("HOME");
    if (home) snprintf(buf, cap, "%s%s", home, FWM_CONFIG_PATH);
    else      snprintf(buf, cap, ".config/fwm/config.toml");
}

/* Close the error panel if it is open; the caller decides whether to reopen it
 * against the new config. */
void server_close_errors_panel(FwmServer *server) {
    if (server->errors_buffer) {
        cairo_overlay_destroy(server->errors_buffer);
        server->errors_buffer = NULL;
    }
}

/* ~/.local/state/fwm/<name> — choices made through the UI, kept out of
 * config.toml so the user's file (comments, formatting) is never rewritten by
 * us. `wallpaper` is the picker's image; `modes` is what the modes menu was
 * last left set to. */
static void server_state_path(char *buf, size_t cap, const char *name) {
    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    if (state && state[0]) snprintf(buf, cap, "%s/fwm/%s", state, name);
    else if (home)         snprintf(buf, cap, "%s/.local/state/fwm/%s", home, name);
    else                   snprintf(buf, cap, ".fwm-%s", name);
}

/* mkdir -p of a file's parent, one component at a time. */
static void server_state_mkdir_parents(const char *file) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", file);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = '\0';
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(dir, 0755);
        *p = '/';
    }
    mkdir(dir, 0755);
}

/* ── the liquids made in the menu ─────────────────────────────────────── */

/* [liquids] color is premultiplied (parse_hex_color), the registry's is not. */
static void premul_to_straight(const float in[4], float out[4]) {
    float a = in[3], k = a > 0.0f ? 1.0f / a : 0.0f;
    out[0] = in[0] * k; out[1] = in[1] * k; out[2] = in[2] * k; out[3] = a;
}

/* The config's ready-made liquids, after the user's own: one they made or
 * edited under the same name is theirs and stays. */
static void liquids_ready_add(FwmServer *server) {
    for (int i = 0; i < server->config.liquid_ready_count; i++) {
        const ConfigLiquid *q = &server->config.liquids_ready[i];
        LiquidKind kind = { .viscosity = q->viscosity, .density = q->density };
        snprintf(kind.name, sizeof(kind.name), "%s", q->name);
        memcpy(kind.color, q->color, sizeof(kind.color));
        liquid_kinds_add_preset(&server->liquid_kinds, &kind, LIQUID_PRESET_ID + i);
    }
}

void server_state_apply_liquids(FwmServer *server) {
    LiquidsConfig *cfg = &server->config.liquids;
    float straight[4];
    premul_to_straight(cfg->color, straight);
    liquid_kinds_init(&server->liquid_kinds, straight, cfg->viscosity);

    char sp[512];
    server_state_path(sp, sizeof(sp), "liquids");
    FILE *f = fopen(sp, "r");
    if (!f) {
        liquids_ready_add(server);
        return;
    }
    char *text = NULL;
    size_t cap = 0;
    ssize_t n = getdelim(&text, &cap, '\0', f);
    fclose(f);
    if (n > 0) liquid_kinds_parse(&server->liquid_kinds, text);
    free(text);
    liquids_ready_add(server);

    /* Water edited in the menu speaks over the file it came from, the way the
     * modes menu's choices do — and through the same two keys, so `fwmctl get
     * liquids.viscosity` says what water actually is. */
    if (server->liquid_kinds.water_edited) {
        const LiquidKind *w = &server->liquid_kinds.kind[0];
        for (int i = 0; i < 3; i++) cfg->color[i] = w->color[i] * w->color[3];
        cfg->color[3] = w->color[3];
        cfg->viscosity = w->viscosity;
    }
}

void server_state_save_liquids(FwmServer *server) {
    /* A -debug run writes nothing; see server_state_save_modes. */
    if (server->debug) return;
    LiquidKinds *k = &server->liquid_kinds;
    premul_to_straight(server->config.liquids.color, k->kind[0].color);
    k->kind[0].viscosity = server->config.liquids.viscosity;
    char *text = liquid_kinds_serialize(k);
    if (!text) return;
    char sp[512];
    server_state_path(sp, sizeof(sp), "liquids");
    server_state_mkdir_parents(sp);
    FILE *f = fopen(sp, "w");
    if (!f) {
        wlr_log(WLR_ERROR, "cannot save the liquids to %s", sp);
        free(text);
        return;
    }
    fputs(text, f);
    fclose(f);
    free(text);
}

/* Leaving was asked for: say so before tearing down, with this process's pid
 * in it. Teardown is the part of a run that touches the most at once — every
 * client, the GPU, the seat — and if it crashes, the exit status alone reads
 * like any other crash, and fwm-session would bring the compositor straight
 * back up over a login screen. The pid is what keeps a nested -debug run,
 * which shares this directory, from speaking for the session it is not. */
void server_state_note_exit(void) {
    char path[512];
    server_state_path(path, sizeof(path), "exit-requested");
    server_state_mkdir_parents(path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%ld\n", (long)getpid());
    fclose(f);
}

/* The state file a monitor's pick lives in: `wallpaper` for the un-named set,
 * `wallpaper.DP-1` for one screen. Output names come from the kernel and carry
 * no slashes, so they are their own file name. */
static void server_state_wallpaper_path(char *buf, size_t cap, const char *output) {
    if (output && output[0]) {
        char name[128];
        snprintf(name, sizeof(name), "wallpaper.%s", output);
        server_state_path(buf, cap, name);
    } else {
        server_state_path(buf, cap, "wallpaper");
    }
}

static void server_state_save_wallpaper(const char *output, const char *path) {
    char sp[512];
    server_state_wallpaper_path(sp, sizeof(sp), output);
    server_state_mkdir_parents(sp);

    FILE *f = fopen(sp, "w");
    if (!f) {
        wlr_log(WLR_ERROR, "cannot save wallpaper choice to %s", sp);
        return;
    }
    fprintf(f, "%s\n", path);
    fclose(f);
}

/* ── remembered modes ────────────────────────────────────────────────────
 *
 * A setting flipped in the modes menu has to survive a restart, or the menu is
 * a toy: nobody wants to re-pick "windows weigh what they eat" every login.
 *
 * Written as `key = value` lines rather than as TOML fragments the config
 * loader also reads, deliberately: this file is OURS to rewrite whenever the
 * user clicks something, and the moment a config parser touches it somebody's
 * hand-written config.toml is one bug away from being reformatted. Unknown
 * keys are skipped, so a file written by a newer fwm never stops an older one
 * from starting. */
void server_state_save_modes(FwmServer *server) {
    /* A -debug run writes nothing: it is a second fwm over the first one's
     * HOME, and this file is the first one's. Its own desktop modes are set by
     * hand (session_debug_desktop) and its settings are scratch — saving them
     * would hand the session you are still using the leftovers of a test.
     * Same reasoning as session_maybe_save and session_clear_on_clean_exit. */
    if (server->debug) return;

    char sp[512];
    server_state_path(sp, sizeof(sp), "modes");
    server_state_mkdir_parents(sp);

    FILE *f = fopen(sp, "w");
    if (!f) {
        wlr_log(WLR_ERROR, "cannot save mode choices to %s", sp);
        return;
    }
    fprintf(f, "mass = %s\n",
            server->config.physics.mass_mode == PHYSICS_MASS_RAM ? "ram" : "size");
    fprintf(f, "sound = %s\n", server->config.sound.collisions ? "on" : "off");
    fprintf(f, "grass = %s\n", server->config.grass.enabled ? "on" : "off");
    /* The strength, not just on/off: switching the wind off and restarting must
     * not quietly forget a gale someone had tuned. */
    fprintf(f, "wind = %.3f\n", server->config.grass.wind);
    /* One digit per desktop mode, in strip order, and only while
     * [tiling] remember asks for them: without the line the next start reads
     * `default` from the file, which is what somebody who has just switched
     * remembering off is asking for. */
    if (server->config.tiling.remember) {
        char modes[FWM_DESKTOPS + 1];
        for (int d = 0; d < FWM_DESKTOPS; d++)
            modes[d] = (char)('0' + server->desktop_mode[d]);
        modes[FWM_DESKTOPS] = '\0';
        fprintf(f, "desktops = %s\n", modes);
    }
    /* hp is deliberately NOT written. It is the one mode that can destroy
     * unsaved work, and a setting that survives a restart is one you can be
     * living under without having chosen it today. Every session starts with
     * windows unbreakable; turning it on is always a deliberate act. */
    fclose(f);
}

/* Apply the remembered modes over the loaded config. Called after every config
 * load, so a reload keeps what the menu was set to rather than snapping back —
 * the same contract server_state_apply_wallpaper has. The remembered choice
 * wins over the file because it is the more recent of the two: it exists only
 * because the user clicked it. Deleting the state file goes back to the
 * config. */
void server_state_apply_modes(FwmServer *server) {
    char sp[512];
    server_state_path(sp, sizeof(sp), "modes");
    FILE *f = fopen(sp, "r");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';

        /* Trim the spaces either side of the '='. */
        char *key = line;
        while (*key == ' ' || *key == '\t') key++;
        for (char *e = key + strlen(key); e > key && (e[-1] == ' ' || e[-1] == '\t'); e--)
            e[-1] = '\0';
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') val++;

        if (strcmp(key, "mass") == 0) {
            if      (strcmp(val, "ram")  == 0) server->config.physics.mass_mode = PHYSICS_MASS_RAM;
            else if (strcmp(val, "size") == 0) server->config.physics.mass_mode = PHYSICS_MASS_SIZE;
        } else if (strcmp(key, "sound") == 0) {
            if      (strcmp(val, "on")  == 0) server->config.sound.collisions = 1;
            else if (strcmp(val, "off") == 0) server->config.sound.collisions = 0;
        } else if (strcmp(key, "grass") == 0) {
            if      (strcmp(val, "on")  == 0) server->config.grass.enabled = 1;
            else if (strcmp(val, "off") == 0) server->config.grass.enabled = 0;
        } else if (strcmp(key, "desktops") == 0) {
            /* Over `default`, and only when the config still asks to be
             * remembered — the file is the way back, so switching remember off
             * and reloading is enough to get it, without deleting anything.
             * Read into the config rather than into the live desktops because
             * that is where the starting modes live; only the start reads
             * them, so a reload cannot yank a desktop out from under you. */
            if (server->config.tiling.remember)
                for (int d = 0; d < FWM_DESKTOPS && val[d]; d++)
                    if (val[d] >= '0' && val[d] <= '2')
                        server->config.tiling.default_mode[d] = val[d] - '0';
        } else if (strcmp(key, "wind") == 0) {
            char *end;
            double w = strtod(val, &end);
            if (end != val && w >= 0.0 && w <= 2.0) server->config.grass.wind = w;
        }
        /* No "hp" key: see server_state_save_modes. A file left over from a
         * build that did write one is simply skipped, like any unknown key. */
    }
    fclose(f);
}

/* ── the settings overlay ────────────────────────────────────────────────
 *
 * `fwmctl set` changes a setting for this session and nothing else: the file
 * is the source of truth and a reload is the way back to it. That is the right
 * default and it is also, on its own, a dead end — everything found by trying
 * it (a shadow length that suits your wallpaper, a gravity you actually like)
 * is lost at the next reload unless you go and edit the file by hand.
 *
 * So `save` writes it HERE instead: one `name = value` per line, applied over
 * the config after every load. It is the same contract the wallpaper and the
 * modes files already carry, for the same reason — this file is fwm's to
 * rewrite whenever the user asks, and the moment a config parser touches
 * config.toml somebody's hand-written comments are one bug away from being
 * reformatted. config.toml is still never written.
 *
 * Order: this goes on FIRST and the modes file second, so the two switches the
 * modes menu owns (mass, sound) still answer to the menu. Saving one of them
 * here is legal and will be overruled by a later click, which is the honest
 * outcome — the pill on screen shows what the menu chose, and a saved value
 * that quietly beat it would make the pill a liar.
 *
 * An unknown key is skipped in silence: a file written by a newer fwm must not
 * stop an older one from starting. A key that exists with a value it will not
 * accept is a config problem and goes to the tray's ⚠ pill like any other,
 * because that one IS the user's mistake and silence about it presents as the
 * setting having been forgotten. */

#define SETTINGS_LINE 256

/* What each option was worth with the config file alone — captured after the
 * file is parsed and before this overlay goes on. `save --all` is the whole
 * reason it exists: "everything I have changed" is a question about the file,
 * and once the overlay has been applied nothing can tell the two apart.
 *
 * One string per option, allocated once and reused across reloads. */
static char (*g_file_value)[64];
static int   g_file_count;

void server_settings_baseline(FwmServer *server) {
    int n = 0;
    const ConfigOption *opts = config_options(&n);
    if (n <= 0) return;
    if (g_file_count != n) {
        free(g_file_value);
        g_file_value = calloc((size_t)n, sizeof(*g_file_value));
        g_file_count = g_file_value ? n : 0;
    }
    if (!g_file_value) return;
    for (int i = 0; i < n; i++)
        config_option_get(&server->config, &opts[i], g_file_value[i], sizeof(g_file_value[i]));
}

/* What each option was worth the last time anyone was told about it.
 *
 * The event has to be emitted from ONE place or it will not be emitted from
 * all of them: an option changes through the socket, through a keybind, and
 * through the modes menu, and three call sites is two chances to add a fourth
 * route and forget. So nobody emits a `setting` by hand — the value is simply
 * compared against what was last announced, wherever the compositor happens to
 * settle after a change. */
static char (*g_live_value)[64];
static int   g_live_count;

void server_settings_notify(FwmServer *server) {
    int n = 0;
    const ConfigOption *opts = config_options(&n);
    if (n <= 0) return;

    if (g_live_count != n) {
        free(g_live_value);
        g_live_value = calloc((size_t)n, sizeof(*g_live_value));
        g_live_count = g_live_value ? n : 0;
        if (!g_live_value) return;
        /* First call of the session: this is what things ARE, not news. */
        for (int i = 0; i < n; i++)
            config_option_get(&server->config, &opts[i], g_live_value[i],
                              sizeof(g_live_value[i]));
        return;
    }

    /* Which of them are written down, read once and only when something
     * actually moved — the answer is part of the event, and a script watching
     * a slider wants to know whether what it is seeing will outlive a reload. */
    char names[SETTINGS_MAX][64], values[SETTINGS_MAX][64];
    int saved_n = -1;

    for (int i = 0; i < n; i++) {
        char now[64];
        config_option_get(&server->config, &opts[i], now, sizeof(now));
        if (strcmp(now, g_live_value[i]) == 0) continue;
        snprintf(g_live_value[i], sizeof(g_live_value[i]), "%s", now);

        if (saved_n < 0) saved_n = server_settings_read(names, values, SETTINGS_MAX);
        bool saved = false;
        for (int k = 0; k < saved_n; k++)
            if (strcmp(names[k], opts[i].name) == 0) { saved = true; break; }

        ipc_emit_setting(server->ipc, opts[i].name, now, saved);
    }
}

int server_settings_file_value(const ConfigOption *opt, char *out, size_t cap) {
    int n = 0;
    const ConfigOption *opts = config_options(&n);
    if (!g_file_value || g_file_count != n) return 0;
    for (int i = 0; i < n; i++) {
        if (&opts[i] != opt) continue;
        snprintf(out, cap, "%s", g_file_value[i]);
        return 1;
    }
    return 0;
}

void server_settings_finish(void) {
    free(g_file_value);
    g_file_value = NULL;
    g_file_count = 0;
    free(g_live_value);
    g_live_value = NULL;
    g_live_count = 0;
}

/* Every saved pair, in file order. Returns how many were written to the
 * arrays; a missing file is simply none of them. */
int server_settings_read(char (*names)[64], char (*values)[64], int max) {
    char sp[512];
    server_state_path(sp, sizeof(sp), "settings");
    FILE *f = fopen(sp, "r");
    if (!f) return 0;

    int n = 0;
    char line[SETTINGS_LINE];
    while (n < max && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line, *val = eq + 1;
        while (*key == ' ' || *key == '\t') key++;
        for (char *e = key + strlen(key); e > key && (e[-1] == ' ' || e[-1] == '\t'); e--) e[-1] = '\0';
        while (*val == ' ' || *val == '\t') val++;
        if (!*key || !*val) continue;
        snprintf(names[n], sizeof(names[n]), "%s", key);
        snprintf(values[n], sizeof(values[n]), "%s", val);
        n++;
    }
    fclose(f);
    return n;
}

/* Rewrite the file from a list of pairs. Through a temporary and a rename, so
 * a full disk or a crash mid-write leaves the previous settings rather than
 * half of them — this file is read at every start, and half a line of it is a
 * config problem reported at a login the user has no idea why. */
static int settings_write_all(char (*names)[64], char (*values)[64], int n) {
    char sp[512], tmp[544];
    server_state_path(sp, sizeof(sp), "settings");
    server_state_mkdir_parents(sp);
    snprintf(tmp, sizeof(tmp), "%s.new", sp);

    FILE *f = fopen(tmp, "w");
    if (!f) {
        wlr_log(WLR_ERROR, "cannot save settings to %s", sp);
        return 0;
    }
    for (int i = 0; i < n; i++) fprintf(f, "%s = %s\n", names[i], values[i]);
    int ok = fflush(f) == 0;
    fclose(f);
    if (!ok || rename(tmp, sp) != 0) {
        wlr_log(WLR_ERROR, "cannot save settings to %s", sp);
        unlink(tmp);
        return 0;
    }
    return 1;
}

int server_settings_write(const char *name, const char *value) {
    char names[SETTINGS_MAX][64], values[SETTINGS_MAX][64];
    int n = server_settings_read(names, values, SETTINGS_MAX);

    int at = -1;
    for (int i = 0; i < n; i++)
        if (strcmp(names[i], name) == 0) { at = i; break; }

    if (!value) {                      /* forget it */
        if (at < 0) return 1;          /* not saved: already the wanted state */
        for (int i = at; i + 1 < n; i++) {
            memcpy(names[i], names[i + 1], sizeof(names[i]));
            memcpy(values[i], values[i + 1], sizeof(values[i]));
        }
        n--;
    } else if (at >= 0) {
        snprintf(values[at], sizeof(values[at]), "%s", value);
    } else {
        if (n >= SETTINGS_MAX) return 0;
        snprintf(names[n], sizeof(names[n]), "%s", name);
        snprintf(values[n], sizeof(values[n]), "%s", value);
        n++;
    }
    return settings_write_all(names, values, n);
}

int server_settings_save_all(FwmServer *server) {
    int n = 0;
    const ConfigOption *opts = config_options(&n);
    if (!g_file_value || g_file_count != n) return -1;

    char names[SETTINGS_MAX][64], values[SETTINGS_MAX][64];
    int saved = 0;
    for (int i = 0; i < n && saved < SETTINGS_MAX; i++) {
        char now[64];
        config_option_get(&server->config, &opts[i], now, sizeof(now));
        if (strcmp(now, g_file_value[i]) == 0) continue;
        snprintf(names[saved], sizeof(names[saved]), "%s", opts[i].name);
        snprintf(values[saved], sizeof(values[saved]), "%s", now);
        saved++;
    }
    /* The whole overlay is replaced rather than added to: "save everything
     * that differs from the file" is a complete statement about the session,
     * and a leftover line from an earlier save that the session has since put
     * back to its configured value is not part of it. */
    if (!settings_write_all(names, values, saved)) return -1;
    return saved;
}

void server_state_apply_settings(FwmServer *server) {
    char names[SETTINGS_MAX][64], values[SETTINGS_MAX][64];
    int n = server_settings_read(names, values, SETTINGS_MAX);

    for (int i = 0; i < n; i++) {
        const ConfigOption *opt = config_option_find(names[i]);
        if (!opt) continue;   /* written by a newer fwm; not our business */
        char err[192];
        if (!config_option_set(&server->config, opt, values[i], err, sizeof(err)))
            config_report_error(&server->config, "saved setting %s", err);
    }
}

/* Read one remembered pick and put it over the configured layers. A stale
 * entry (image deleted since) must not blank the wallpaper: it is dropped and
 * whatever the config says stands. */
static void state_apply_wallpaper_file(FwmServer *server, const char *output,
                                       const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) return;

    char line[512];
    if (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, FWM_SPACE_PICK) == 0) {
            /* The solar system was picked for this monitor last time. */
            server_space_pick(server, output, true);
        } else if (line[0] && access(line, R_OK) == 0) {
            WallpaperLayer *w = config_wallpaper_set_path(&server->config, output, line);
            /* Remembered picks are picker choices, so honour the picker's base
             * fps here too — a restart must not revert to source rate. */
            if (w && server->config.wallpaper_picker_fps > 0.0)
                w->fps = server->config.wallpaper_picker_fps;
        }
    }
    fclose(f);
}

/* Apply the remembered wallpapers over the configured ones. Called after every
 * config load, so a reload keeps the picked images rather than snapping back.
 *
 * The per-monitor files are found by reading the state directory rather than
 * by asking the outputs: this runs while the config is being loaded, before
 * anyone knows which screens are plugged in, and a pick made on a monitor that
 * is currently dark must still be there when it comes back. */
void server_state_apply_wallpaper(FwmServer *server) {
    char sp[512];
    server_state_wallpaper_path(sp, sizeof(sp), NULL);
    state_apply_wallpaper_file(server, "", sp);

    char dir[512];
    snprintf(dir, sizeof(dir), "%s", sp);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = '\0';

    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "wallpaper.", 10) != 0) continue;
        const char *output = e->d_name + 10;
        if (!output[0]) continue;
        char file[600];
        snprintf(file, sizeof(file), "%s/%s", dir, e->d_name);
        state_apply_wallpaper_file(server, output, file);
    }
    closedir(d);
}

/* Finish whatever change of wallpaper this monitor is in the middle of: the
 * incoming set is shown as it will end, the outgoing one and the effect are
 * gone. A pick that is still decoding is not touched — see wallpaper_job. */
void server_wallpaper_settle(FwmOutput *out) {
    if (!out) return;
    if (out->wallpaper_trans) {
        wptrans_destroy(out->wallpaper_trans);
        out->wallpaper_trans = NULL;
    }
    if (out->wallpaper_prev) {
        wallpaper_destroy(out->wallpaper_prev);
        out->wallpaper_prev = NULL;
    }
    wallpaper_set_visible(out->wallpaper, true);
}

struct WallpaperJob {
    FwmServer *server;
    FwmOutput *out;        /* only looked at while !cancelled */
    bool cancelled;
    WallpaperPrep *prep;
    char sample[512];      /* the picture the palette will be read from */
    struct timespec t0;
};

/* The decode of a pick nobody wants any more: the monitor went, the config was
 * reloaded under it, or a newer pick came. It finishes on its own and is
 * thrown away. */
void server_wallpaper_cancel_job(FwmOutput *out) {
    if (!out || !out->wallpaper_job) return;
    out->wallpaper_job->cancelled = true;
    out->wallpaper_job = NULL;
}

/* `wp` replaces what the monitor shows, by the configured transition. */
static void wallpaper_swap_in(FwmServer *server, FwmOutput *out, FwmWallpaper *wp) {
    /* A swap still in flight is finished immediately, so rapid picking cannot
     * pile up wallpapers. */
    server_wallpaper_settle(out);
    out->wallpaper_prev = out->wallpaper;
    out->wallpaper = wp;
    if (wp) {
        wallpaper_set_origin(wp, out->box.x, out->box.y);
        wallpaper_update(wp, out->camera_x);
    }

    const DecorConfig *dc = &server->config.decor;
    if (wp && out->wallpaper_prev) {
        int effect = wptrans_resolve(dc->wallpaper_transition);
        if (effect != WALLPAPER_TRANSITION_FADE && dc->wallpaper_transition_ms > 0.0) {
            /* From the pointer when it is on this screen — the picker was
             * just clicked there — and from the middle otherwise. */
            double ox = out->box.width / 2.0, oy = out->box.height / 2.0;
            double cx = server->cursor->x - out->box.x, cy = server->cursor->y - out->box.y;
            if (cx >= 0 && cy >= 0 && cx < out->box.width && cy < out->box.height) {
                ox = cx;
                oy = cy;
            }
            const FwmTheme *th = theme_get_output(out->wlr_output->name);
            FwmWpTrans *t = wptrans_create(server, server->layer_background,
                                           out->box.width, out->box.height, effect,
                                           dc->wallpaper_transition_ms, ox, oy, th->accent);
            if (t) {
                wptrans_place(t, out->box.x, out->box.y);
                /* The first frame now, so there is never a frame with the
                 * effect's node empty and both sets hidden. */
                if (wptrans_frame(t, out->wallpaper_prev, wp, 0.0) == 1) {
                    out->wallpaper_trans = t;
                    wallpaper_set_visible(out->wallpaper_prev, false);
                    wallpaper_set_visible(wp, false);
                    wlr_log(WLR_DEBUG, "wallpaper on %s: transition '%s'",
                            out->wlr_output->name, wallpaper_transition_names[effect]);
                } else {
                    wptrans_destroy(t);
                }
            }
        }
        if (!out->wallpaper_trans)
            wallpaper_fade_in(wp, dc->wallpaper_fade_ms);
    }
    if (out->wallpaper_prev && (!wp || (!out->wallpaper_trans && dc->wallpaper_fade_ms <= 0.0))) {
        wallpaper_destroy(out->wallpaper_prev);
        out->wallpaper_prev = NULL;
        /* Instant cut: the outgoing set is gone right here, so reclaim now.
         * With a fade it happens in server_animate instead, once the new set
         * is opaque. */
        server_reclaim_memory();
    }
    /* The new set went in above everything already in the background layer,
     * grass included — and the solar system, which is drawn over the
     * wallpaper and has to be put back on top of it. */
    if (out->space_draw) space_draw_raise(out->space_draw);
    if (out->grass) grass_raise(out->grass);
    if (out->star_draw) star_draw_raise(out->star_draw);
    if (server->cava) cava_raise(server->cava);
}

static void wallpaper_job_work(void *data) {
    struct WallpaperJob *job = data;
    wallpaper_prep_run(job->prep);
    /* The palette's read of the same file, while we are off the compositor's
     * thread anyway: theme_build then finds it done. */
    if (job->sample[0]) theme_prefetch(job->sample);
}

static void wallpaper_job_done(void *data) {
    struct WallpaperJob *job = data;
    if (!job->cancelled) {
        FwmServer *server = job->server;
        FwmOutput *out = job->out;
        out->wallpaper_job = NULL;
        FwmWallpaper *wp = wallpaper_prep_mount(job->prep, server->layer_background,
                                                server->wlr_renderer);
        /* Before the swap: the transition is drawn in the new palette. */
        theme_build(&server->config);
        ipc_emit_palette(server->ipc);
        server_request_tray_redraw(server);
        wallpaper_swap_in(server, out, wp);
        server_video_sync(server);

        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        wlr_log(WLR_INFO, "wallpaper on %s ready in %.0f ms", out->wlr_output->name,
                (t1.tv_sec - job->t0.tv_sec) * 1000.0 + (t1.tv_nsec - job->t0.tv_nsec) / 1e6);
    }
    wallpaper_prep_free(job->prep);
    free(job);
}

/* Rebuild the wallpaper of every monitor that shows `layer`, changing over from
 * what it had. The monitors that do not show it are left alone: re-decoding
 * another screen's image to fade it into itself is work that buys nothing.
 *
 * The decode happens on a worker and the change starts when it is done; until
 * then the old wallpaper simply stays. Only the generated landscape is still
 * drawn here, where it always was. */
static void wallpaper_rebuild_showing(FwmServer *server, const WallpaperLayer *layer) {
    FwmOutput *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (layer && !config_wallpaper_on_output(&server->config, layer,
                                                 out->wlr_output->name))
            continue;
        server_wallpaper_cancel_job(out);

        WallpaperPrep *prep = wallpaper_prep_new(&server->config, out->wlr_output->name,
                                                 out->box.width, out->box.height);
        if (!prep) {
            wallpaper_swap_in(server, out,
                              wallpaper_create(server->layer_background, &server->config,
                                               out->wlr_output->name,
                                               out->box.width, out->box.height,
                                               server->wlr_renderer));
            continue;
        }
        struct WallpaperJob *job = calloc(1, sizeof(*job));
        if (!job) { wallpaper_prep_free(prep); continue; }
        job->server = server;
        job->out = out;
        job->prep = prep;
        clock_gettime(CLOCK_MONOTONIC, &job->t0);
        const WallpaperLayer *first = config_wallpaper_first(&server->config,
                                                             out->wlr_output->name);
        if (first && server->config.decor.color_source == COLOR_SOURCE_WALLPAPER)
            snprintf(job->sample, sizeof(job->sample), "%s", first->path);
        out->wallpaper_job = job;
        if (!bgjob_run(wl_display_get_event_loop(server->wl_display),
                       wallpaper_job_work, wallpaper_job_done, job)) {
            /* No thread to be had: the old way, all of it here. */
            wallpaper_job_work(job);
            wallpaper_job_done(job);
        }
    }
}

/* Which monitor a pick is for, and therefore which layer and which state file
 * it is written to. */
static const char *wallpaper_pick_target(FwmServer *server) {
    FwmOutput *out = server_active_output(server);
    if (!out) return "";
    const char *name = out->wlr_output->name;

    /* A screen with a layer of its own is written by name whatever else is
     * plugged in: it shows only what names it, so a pick written to the
     * un-named set would land on a layer this monitor never draws — the picker
     * would look like it had done nothing. */
    for (int i = 0; i < server->config.wallpaper_count; i++)
        if (strcmp(server->config.wallpapers[i].output, name) == 0) return name;

    /* Otherwise: with one screen there is nothing to choose and the un-named
     * set is written, so a single-monitor session keeps exactly the state file
     * it always had. With two, the pick lands on the screen you are looking at
     * and the other one keeps its own image. */
    return wl_list_length(&server->outputs) < 2 ? "" : name;
}

/* The solar system, picked in place of an image. It is drawn over whatever
 * wallpaper the monitor has, which stays underneath, untouched, for the day an
 * image is picked again — and for a renderer that cannot draw the shader. */
static void server_set_space(FwmServer *server) {
    const char *output = wallpaper_pick_target(server);
    if (!space_gl_supported(server->wlr_renderer)) {
        wlr_log(WLR_ERROR, "wallpaper: the solar system needs the GLES2 renderer");
        return;
    }
    server_space_pick(server, output, true);
    server_state_save_wallpaper(output, FWM_SPACE_PICK);
    server_space_sync(server);
    if (output[0]) wlr_log(WLR_INFO, "wallpaper on %s set to the solar system", output);
    else           wlr_log(WLR_INFO, "wallpaper set to the solar system");
}

void server_set_wallpaper(FwmServer *server, const char *path) {
    if (!path || !path[0]) return;
    if (strcmp(path, FWM_SPACE_PICK) == 0) {
        server_set_space(server);
        return;
    }
    if (access(path, R_OK) != 0) {
        wlr_log(WLR_ERROR, "wallpaper '%s' is not readable", path);
        return;
    }

    const char *output = wallpaper_pick_target(server);
    /* An image picked where the solar system was takes its place. */
    server_space_pick(server, output, false);
    server_space_sync(server);

    /* Only the path changes: fit and zoom stay as configured, so a "pan" setup
     * keeps panning with the new image. A monitor with no layer of its own
     * gets one, as "cover". */
    WallpaperLayer *layer = config_wallpaper_set_path(&server->config, output, path);
    if (!layer) return;

    /* A video chosen through the picker takes the picker's base fps cap, so the
     * user has a single knob for everything they pick. Only when one is set
     * (>0), so an explicit per-layer [[wallpaper]] fps is not clobbered. */
    if (server->config.wallpaper_picker_fps > 0.0)
        layer->fps = server->config.wallpaper_picker_fps;

    /* The palette may be derived from the image that just changed, and it is
     * the screen the user is looking at that it should come from. It is built
     * when the picture is ready (wallpaper_job_done), so the colours change
     * with the image and not a second before it. */
    snprintf(server->config.palette_output, sizeof(server->config.palette_output),
             "%s", output);
    wallpaper_rebuild_showing(server, layer);

    server_state_save_wallpaper(output, path);
    if (output[0]) wlr_log(WLR_INFO, "wallpaper on %s set to %s", output, path);
    else           wlr_log(WLR_INFO, "wallpaper set to %s", path);
}

void server_reroll_wallpaper(FwmServer *server) {
    if (server->config.wallpaper_count > 0) {
        wlr_log(WLR_INFO, "wallpaper: nothing to reroll — a [[wallpaper]] layer "
                          "or an image picked at runtime is what is on screen");
        return;
    }
    if (!server->config.wallpaper_gen) {
        wlr_log(WLR_INFO, "wallpaper: nothing to reroll — [wallpaper_gen] enabled "
                          "is off, so the desktop has no wallpaper at all");
        return;
    }

    /* A new landscape for the whole session, not for one screen: every monitor
     * builds from the one process seed, so they all have to be rebuilt
     * together or two screens end up in different worlds. NULL asks
     * wallpaper_rebuild_showing for exactly that — every output, no filter. */
    wpgen_reseed();
    wallpaper_rebuild_showing(server, NULL);

    /* The palette came out of the seed that has just been replaced. */
    theme_build(&server->config);
    ipc_emit_palette(server->ipc);
    server_request_tray_redraw(server);
}

void server_apply_physics_config(FwmServer *server) {
    const PhysicsConfig *pc = &server->config.physics;

    /* Physics knobs are plain scalars on the live world. */
    server->physics.friction               = pc->friction;
    server->physics.mass_density           = pc->mass_density;
    server->physics.throw_speed_multiplier = pc->throw_speed_multiplier;
    server->physics.max_throw_speed        = pc->max_throw_speed;
    server->physics.stop_speed_threshold   = pc->stop_speed_threshold;
    server->physics.restitution            = pc->restitution;
    server->physics.gravity                = pc->gravity;

    /* Every desktop starts on those, then takes its profile if it has one.
     * Order matters: reset reads the scalars just written. */
    physics_reset_profiles(&server->physics);
    for (int d = 0; d < FWM_DESKTOPS; d++) {
        int idx = pc->desktop_profile[d];
        if (idx < 0 || idx >= pc->profile_count) continue;
        const PhysicsProfileConfig *pr = &pc->profiles[idx];
        server->physics.desktops[d].friction     = pr->friction;
        server->physics.desktops[d].mass_density = pr->mass_density;
        server->physics.desktops[d].restitution  = pr->restitution;
        server->physics.desktops[d].gravity      = pr->gravity;
    }
}

/* Which monitor the un-tied palette should be taken from: the one the user is
 * on. Empty with a single screen (there is nothing to choose, and the un-named
 * [[wallpaper]] set is what a lone monitor shows) or while no monitor is up
 * yet — then the first layer answers, as it always did. */
static const char *palette_target(FwmServer *server) {
    FwmOutput *active = server_active_output(server);
    return active && wl_list_length(&server->outputs) > 1
               ? active->wlr_output->name : "";
}

void server_palette_sync(FwmServer *server) {
    const char *name = palette_target(server);
    if (strcmp(server->config.palette_output, name) == 0) return;
    snprintf(server->config.palette_output, sizeof(server->config.palette_output),
             "%s", name);
    /* The per-monitor palettes are already built, so this is a lookup. Two
     * screens whose images derive the same colours change nothing on screen,
     * and then nothing is repainted and nobody is told. */
    if (!theme_set_active_output(name)) return;
    ipc_emit_palette(server->ipc);
    server_request_tray_redraw(server);
}

/* Push the current FwmConfig onto the live compositor.
 *
 * Split out of server_reload_config so that a single `fwmctl set` can reuse
 * exactly the same re-apply path as a full reload — the alternative, a
 * per-option apply hook, is a second place to forget about.
 *
 * rebuild_wallpaper is a parameter rather than always-on because rebuilding
 * decodes the image from disk: far too expensive for a knob someone is
 * dragging through a range, and wasted on a reload that did not touch the
 * wallpaper — see wallpaper_snap. */
void server_apply_config(FwmServer *server, int rebuild_wallpaper) {
    /* A reload re-reads the file, which knows nothing about which screen the
     * palette came from; point it back at the active one before the colours
     * are computed. */
    snprintf(server->config.palette_output, sizeof(server->config.palette_output),
             "%s", palette_target(server));

    /* Before anything reads colours: a new wallpaper or color_source repaints
     * the whole system. */
    theme_build(&server->config);
    ipc_emit_palette(server->ipc);

    server_apply_physics_config(server);

    /* Keyboards: layout/variant/options/repeat may all have changed. */
    struct FwmKeyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        keyboard_apply_input_config(server, kb->wlr_keyboard);
    }

    /* Touchpads: tap, scrolling, acceleration. */
    struct FwmPointer *pt;
    wl_list_for_each(pt, &server->pointers, link) {
        pointer_apply_input_config(server, pt->device);
    }

    /* Borders: width and colours are read per view. */
    FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        view_update_border_geometry(view);
        view_refresh_border_color(view);

        ConfigRule rule;
        int have_rule = config_match_rules(&server->config,
                                           view_app_id(view), view_title(view), &rule);
        bool want_blur = have_rule && (rule.blur == 1);
        if (want_blur != view->blur) {
            view->blur = want_blur;
            view->blur_radius = have_rule && !isnan(rule.blur_radius) ? rule.blur_radius : NAN;
            if (view->blur) glass_view_attach(view);
            else            glass_view_detach(view);
        }
    }

    /* The sun: a new [sun] may have turned the shadows on, off, or moved them,
     * and this is also what gives every window its nodes the first time it is
     * switched on at runtime. */
    server_sun_apply(server);

    /* Monitors may have moved, been turned off, or been pointed at another
     * desktop. Before the tiling below, which is sized to a screen. */
    server_outputs_apply_config(server);

    /* After the monitors, so the new set is cut to the size they have now.
     * Through the picker's path: the decode runs on a worker and the old
     * wallpaper stays until the new one is mounted. Rebuilding here on the
     * compositor's thread cost ~0.5 s a layer and froze every reload. An
     * unchanged "no [[wallpaper]]" still comes back as the generated landscape
     * or the black screen — wallpaper_create decides which. */
    if (rebuild_wallpaper) wallpaper_rebuild_showing(server, NULL);

    /* The shape of the next split — [tiling] split_ratio and force_split.
     * Existing splits keep the ratio they were made with, the same as they keep
     * one dragged by hand: this says how a split is BORN, and re-cutting the
     * layout under a reload would throw away every divider ever placed. */
    bsp_configure((float)server->config.tiling.split_ratio,
                  server->config.tiling.force_split);

    /* New gaps / anim settings take effect on tiled desktops. */
    for (int d = 0; d < FWM_DESKTOPS; d++) {
        if (server->desktop_mode[d] == DESKTOP_MODE_TILING) server_apply_tiling(server, d);
    }

    /* The clipboard's two settings, live. Here rather than in
     * server_reload_config because `fwmctl set clipboard.persist=0` never
     * reaches that function — a socket set writes the value and calls this one,
     * so anything that must follow a set belongs on this path. */
    clipboard_configure(server->clipboard, server->config.clipboard.persist != 0,
                        (size_t)(server->config.clipboard.max_kb * 1024.0));

    server_request_tray_redraw(server);

    /* The solar system's planets and star, swapped to what [space] says now —
     * a wave across each planet that changed, a flash for a new star. */
    server_space_config(server);

    /* Last: whatever this changed, the subscribers hear about it here and
     * nowhere else. */
    server_settings_notify(server);
}

/* What the wallpaper is made of, kept across a reload to tell whether it has
 * to be rebuilt at all. Most reloads are for a bind or a colour; rebuilding
 * every monitor's set for them re-decoded every image and cut the screen over
 * to a copy of itself. The mtimes catch an image edited in place, which the
 * paths alone would not. */
typedef struct {
    WallpaperLayer *layers;
    time_t         *mtimes;
    int             count;
    int             gen;
    SunConfig       sun;   /* the generated landscape lights itself from it */
} WallpaperSnap;

static void wallpaper_snap_mtimes(const WallpaperLayer *layers, int n, time_t *out) {
    for (int i = 0; i < n; i++) {
        struct stat st;
        out[i] = stat(layers[i].path, &st) == 0 ? st.st_mtime : 0;
    }
}

static void wallpaper_snap_take(WallpaperSnap *sn, const FwmConfig *cfg) {
    memset(sn, 0, sizeof(*sn));
    sn->count = cfg->wallpaper_count;
    sn->gen   = cfg->wallpaper_gen;
    sn->sun   = cfg->sun;
    if (sn->count <= 0) return;
    sn->layers = malloc(sn->count * sizeof(*sn->layers));
    sn->mtimes = malloc(sn->count * sizeof(*sn->mtimes));
    if (!sn->layers || !sn->mtimes) {
        /* Unknown is "changed": a needless rebuild beats a stale wallpaper. */
        free(sn->layers);
        free(sn->mtimes);
        sn->layers = NULL;
        sn->mtimes = NULL;
        sn->count = -1;
        return;
    }
    memcpy(sn->layers, cfg->wallpapers, sn->count * sizeof(*sn->layers));
    wallpaper_snap_mtimes(sn->layers, sn->count, sn->mtimes);
}

static bool wallpaper_snap_changed(const WallpaperSnap *sn, const FwmConfig *cfg) {
    if (sn->count != cfg->wallpaper_count) return true;
    /* The generated landscape is the only thing that reads these, and only
     * when there are no layers. memcmp may see padding as a change, which
     * costs a rebuild and nothing else. */
    if (sn->count == 0)
        return sn->gen != cfg->wallpaper_gen ||
               (sn->gen && memcmp(&sn->sun, &cfg->sun, sizeof(sn->sun)) != 0);
    for (int i = 0; i < sn->count; i++) {
        const WallpaperLayer *a = &sn->layers[i], *b = &cfg->wallpapers[i];
        if (strcmp(a->path, b->path) != 0 || strcmp(a->output, b->output) != 0 ||
            a->fit != b->fit || a->pan_crop != b->pan_crop ||
            a->zoom != b->zoom || a->fps != b->fps)
            return true;
        struct stat st;
        time_t m = stat(b->path, &st) == 0 ? st.st_mtime : 0;
        if (m != sn->mtimes[i]) return true;
    }
    return false;
}

static void wallpaper_snap_free(WallpaperSnap *sn) {
    free(sn->layers);
    free(sn->mtimes);
}

void server_reload_config(FwmServer *server) {
    /* Held-key repeat points into config.keys[].action, which is about to be
     * freed — disarm it before the old config goes away. */
    server->repeat_action = NULL;
    server->repeat_keycode = 0;
    if (server->key_repeat_timer) wl_event_source_timer_update(server->key_repeat_timer, 0);

    /* Modes are rebuilt from scratch, so an index into the old ones would point
     * at whatever happens to sit there now. Back to the root map. */
    server->key_mode = -1;

    /* Panels are rebuilt from the new config rather than patched. */
    server_close_errors_panel(server);
    if (server->hints_buffer) {
        cairo_overlay_destroy(server->hints_buffer);
        server->hints_buffer = NULL;
    }

    WallpaperSnap wp_before;
    wallpaper_snap_take(&wp_before, &server->config);

    char path[512];
    server_config_path(path, sizeof(path));
    config_free(&server->config);
    config_load(&server->config, path);
    /* Between the file and everything that goes over it: what save --all
     * later means by "changed". */
    server_settings_baseline(server);
    server_state_apply_settings(server);
    server_state_apply_wallpaper(server);
    server_state_apply_modes(server);
    server_state_apply_liquids(server);

    /* The collision sample is loaded once and then read by the mixer thread
     * without a lock, so a new [sound] path is a rebuild rather than an update.
     * Dropping the mixer here is the whole of it: the next tick sees the
     * feature on with nothing running and starts it again, with the new file.
     * Cheap, because a mixer that is not playing holds no audio device. */
    if (server->sound) {
        sound_destroy(server->sound);
        server->sound = NULL;
    }
    server->sound_applied = 0;

    /* The sensors are rebuilt against the new [stats]: names that survived keep
     * their value and their on/off, so a reload does not blank the pill for an
     * interval nor undo what the menu was used to choose. */
    stats_reconfigure(server->stats, &server->config.stats);
    /* And the sidebar's: whether it is on at all is server_sidebar_sync's
     * business, on the next tick. */
    sidebar_feed_reconfigure(server->sidebar_feed, &server->config.sidebar);

    /* An open menu is a list of the OLD sensors, and the click that would arrive
     * next is indexed into it. */
    server_close_stats_menu(server);

    /* Rereading the file also discards any `fwmctl set` overrides — the file
     * is the source of truth, and this is the documented way back to it. */
    bool wp_changed = wallpaper_snap_changed(&wp_before, &server->config);
    wallpaper_snap_free(&wp_before);
    server_apply_config(server, wp_changed);

    /* Surface whatever the new file got wrong straight away. */
    if (server->config.error_count > 0) {
        server->errors_buffer = errors_show(server->layer_overlay, server->screen_width,
                                            server->screen_height, &server->config);
    }
    wlr_log(WLR_INFO, "config reloaded from %s (%d problem(s))",
            path, server->config.error_total);

    /* Anything a subscriber cached from `config` or `get` is now stale. */
    ipc_emit_config_reload(server->ipc);
}
