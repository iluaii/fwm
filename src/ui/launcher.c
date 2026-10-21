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

#include "launcher.h"
#include "../theme.h"
#include "cairo_overlay.h"
#include "icons.h"
#include "launcher_search.h"
#include "../server.h"
#include "../video.h"
#include "../launched.h"
#include "../glass.h"
#include "../space_gl.h"

#include "../box2d_compat.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <stdint.h>
#include <unistd.h>
#include <wlr/util/log.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

/* Search-bar launcher in the tray's "sharp islands" style: a chevron-ended
 * bar in the upper third; result tiles are Box2D bodies, each pulled to its
 * rank's slot by an under-damped spring. New results fly in from below with
 * an overshoot; results that survive a query change glide to their new rank
 * instead of re-flying, so typing doesn't restart the whole animation. */

#define BAR_H       44.0
#define BAR_GAP     8.0   /* bar bottom -> first tile */
#define TILE_H      36.0
#define TILE_GAP    4.0   /* visual gap: body is TILE_H+TILE_GAP tall, drawn TILE_H */
#define MAX_SHOW    8
#define SPAWN_DROP  220.0 /* how far below its slot a new tile spawns */
#define SPAWN_STEP  30.0  /* extra per rank: staggers arrivals */
#define SPRING_W    14.0  /* spring frequency toward the slot, rad/s */
#define SPRING_Z    0.5   /* damping ratio: < 1 = springy overshoot */
/* The listing is one flat array of this many slots, allocated whole. A row is
 * ~1.1 KB now that it carries its folded name and alias, so the array is
 * ~2.2 MB against ~1.5 MB before the search side needed them — the price of
 * folding once at scan time instead of on every keystroke. */
#define MAX_APPS    2048
/* XDG_DATA_HOME plus however many XDG_DATA_DIRS a distribution sets; the
 * longest seen in the wild is a handful. */
#define APP_DIRS_MAX 16

#define QUERY_MAX   120

/* Palette follows the live theme (src/theme.h). */

#define ICON_SZ 24
#define THUMB_W 50.0   /* wallpaper preview width inside a tile (16:9-ish) */
#define THUMB_H 28.0

/* One row in the list. The launcher has two modes and both use this struct:
 * in LMODE_APPS it is a .desktop entry; in LMODE_WALLPAPERS `exec` holds the
 * image path, `icon`/`terminal` are unused and `icon_surf` is the thumbnail. */
typedef struct {
    char name[128];
    char exec[512];
    char icon[128];             /* Icon= value: theme name or absolute path */
    int  terminal;
    cairo_surface_t *icon_surf; /* lazily resolved+loaded; NULL if none */
    int  icon_tried;
    int  is_video;              /* wallpaper row backed by a video file */
    int  is_space;              /* the solar system, not a file (FWM_SPACE_PICK) */
    /* Everything the search side needs, prepared once at scan time: the name
     * case-folded, and the text you might type that is not the name (generic
     * name, keywords, binary) folded into one string. Folding here rather
     * than per keystroke is what lets a query be matched with plain strstr
     * over a couple of thousand rows. */
    char fold[LS_FOLD_MAX];
    char alias[LS_ALIAS_MAX];
    double frec;                /* how much this row has been used lately */
} LApp;

enum { LMODE_APPS = 0, LMODE_WALLPAPERS = 1 };

struct Launcher {
    struct FwmServer *server;
    bool open;
    bool scanned;
    bool dirty; /* state changed since the last drawn frame */

    int   mode;      /* LMODE_* — which list is showing */

    LApp *apps;
    int   app_count;
    time_t apps_stamp;  /* newest .desktop directory mtime at the last scan */
    LApp *walls;      /* wallpaper files, scanned from config wallpaper_dir */
    int   wall_count;
    bool  wall_scanned;

    char query[QUERY_MAX + 8];
    char qfold[QUERY_MAX * 4 + 8]; /* the query, folded; case folding can grow it */
    int *match;      /* indices into apps, ranked */
    /* Rank of every item, keyed by item index rather than by position in
     * `match`, because qsort permutes that. Filled by the filter pass so the
     * comparator only compares — a fuzzy rank is not cheap enough to redo the
     * O(n log n) times qsort would ask for it. */
    int *mtier;
    int *mscore;
    int  match_count;
    int  sel;        /* selection, an index into match */
    /* First match the tiles show. The list on screen is a window of MAX_SHOW
     * rows sliding over all the matches, so a folder of wallpapers can be
     * walked end to end without knowing a single name to type. */
    int  top;
    double wheel;    /* scroll not yet worth a whole row */

    LsFrec *frec;              /* launch history, loaded per open */
    char    frec_path[512];

    struct wl_event_source *prewarm;  /* one-shot, see launcher_prewarm */

    struct wlr_scene_buffer *overlay;
    /* Panel that is fading out. It is no longer ours to draw into — the
     * animation owns and destroys it — we only keep the pointer so a reopen
     * can cut it short instead of leaving a ghost under the new panel. */
    struct wlr_scene_buffer *closing;
    int panel_w, panel_h;
    int bar_w, tile_w;
    int px, py;

    bool      world_ok;
    b2WorldId world;
    b2BodyId  tiles[MAX_SHOW];
    int       tile_app[MAX_SHOW]; /* app index each tile body represents */
    int       tile_count;
};

static inline float px2m(double px) { return (float)(px / 100.0); }
static inline double m2px(float m)  { return (double)m * 100.0; }

/* The list currently on screen. Everything below (filtering, ranking, tiles,
 * drawing) works through these two so both modes share one code path. */
static LApp *items(Launcher *l)     { return l->mode == LMODE_WALLPAPERS ? l->walls : l->apps; }
static int   item_count(Launcher *l) { return l->mode == LMODE_WALLPAPERS ? l->wall_count : l->app_count; }

/* ── desktop entry scan ──────────────────────────────────────────────── */

static void strip_field_codes(char *exec) {
    char *src = exec, *dst = exec;
    while (*src) {
        if (src[0] == '%' && src[1]) { src += 2; continue; }
        *dst++ = *src++;
    }
    *dst = '\0';
    /* trim trailing spaces */
    while (dst > exec && dst[-1] == ' ') *--dst = '\0';
}

static void scan_desktop_file(Launcher *l, const LsLocale *loc, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;

    LApp app = {0};
    /* Not stored on the row: they exist only to be folded into the alias. */
    char generic[128] = "", keywords[256] = "";
    /* How well the locale suffix of the best Name=/GenericName=/Keywords= seen
     * so far matches ours. -1 is "nothing yet", and a strictly-greater test
     * keeps the first of equals — the same first-wins rule the other keys
     * have always had. */
    int name_prec = -1, gen_prec = -1, kw_prec = -1;
    int in_entry = 0, hidden = 0, is_app = 1;
    char line[600];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '[') {
            if (in_entry) break; /* keys of later groups don't apply */
            in_entry = strncmp(line, "[Desktop Entry]", 15) == 0;
            continue;
        }
        if (!in_entry) continue;
        line[strcspn(line, "\r\n")] = '\0';

        const char *v;
        int prec;
        /* Name is read through the locale so a Russian session lists (and
         * searches) "Настройки" rather than "Settings" — the entry carries
         * both, and only one of them is the one on screen. */
        if ((prec = ls_entry_value(loc, line, "Name", &v)) > name_prec) {
            name_prec = prec;
            snprintf(app.name, sizeof(app.name), "%s", v);
        } else if ((prec = ls_entry_value(loc, line, "GenericName", &v)) > gen_prec) {
            gen_prec = prec;
            snprintf(generic, sizeof(generic), "%s", v);
        } else if ((prec = ls_entry_value(loc, line, "Keywords", &v)) > kw_prec) {
            kw_prec = prec;
            snprintf(keywords, sizeof(keywords), "%s", v);
        } else if (!app.exec[0] && strncmp(line, "Exec=", 5) == 0) {
            /* A command too long to keep whole is not listed: the cut-off
             * half would run as something else. */
            if (strlen(line + 5) >= sizeof(app.exec)) hidden = 1;
            else snprintf(app.exec, sizeof(app.exec), "%.*s", (int)sizeof(app.exec) - 1, line + 5);
        } else if (!app.icon[0] && strncmp(line, "Icon=", 5) == 0) {
            /* Same for the icon: half a path finds no file, or the wrong one. */
            if (strlen(line + 5) < sizeof(app.icon))
                snprintf(app.icon, sizeof(app.icon), "%.*s", (int)sizeof(app.icon) - 1, line + 5);
        } else if (strncmp(line, "Terminal=", 9) == 0) {
            app.terminal = strcmp(line + 9, "true") == 0;
        } else if (strncmp(line, "NoDisplay=", 10) == 0) {
            hidden |= strcmp(line + 10, "true") == 0;
        } else if (strncmp(line, "Hidden=", 7) == 0) {
            hidden |= strcmp(line + 7, "true") == 0;
        } else if (strncmp(line, "Type=", 5) == 0) {
            is_app = strcmp(line + 5, "Application") == 0;
        }
    }
    fclose(f);

    if (hidden || !is_app || !app.name[0] || !app.exec[0]) return;
    if (l->app_count >= MAX_APPS) return;
    strip_field_codes(app.exec);

    ls_fold(app.fold, sizeof(app.fold), app.name);
    /* The alias is everything else you might reasonably type: what the entry
     * calls itself generically ("Web Browser"), the keywords it advertises,
     * and the binary. It ranks below every match on the name, so it widens
     * the net without ever pushing a name match down the list. */
    for (char *c = keywords; *c; c++) if (*c == ';') *c = ' ';
    char bin[128];
    ls_exec_binary(app.exec, bin, sizeof(bin));
    ls_fold_append(app.alias, sizeof(app.alias), generic);
    ls_fold_append(app.alias, sizeof(app.alias), keywords);
    ls_fold_append(app.alias, sizeof(app.alias), bin);

    l->apps[l->app_count++] = app;
}

static void scan_dir(Launcher *l, const LsLocale *loc, const char *dir,
                     char ***seen, int *seen_count) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n < 9 || strcmp(e->d_name + n - 8, ".desktop") != 0) continue;
        /* XDG: the first data dir (user first) that provides an id wins */
        int dup = 0;
        for (int i = 0; i < *seen_count; i++) {
            if (strcmp((*seen)[i], e->d_name) == 0) { dup = 1; break; }
        }
        if (dup) continue;
        /* Out of memory: this entry goes unrecorded and the file is still
         * read, rather than the old realloc-into-NULL, which crashed the
         * compositor for want of a few bytes. Losing the record costs at most
         * one entry listed twice, when a user override shadows a system one. */
        char **grown = realloc(*seen, sizeof(char *) * (*seen_count + 1));
        if (grown) {
            *seen = grown;
            char *id = strdup(e->d_name);
            if (id) (*seen)[(*seen_count)++] = id;
        }

        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        scan_desktop_file(l, loc, path);
    }
    closedir(d);
}

/* The application directories in XDG precedence order, user's first. Both the
 * scan and the staleness check below walk this one list, so the two can never
 * disagree about what "the installed set" means. */
static int app_dirs_add(char *out[], int n, int max, const char *dir) {
    if (n >= max) return n;
    char *copy = strdup(dir);
    if (!copy) return n;
    out[n] = copy;
    return n + 1;
}

static int app_dirs(char *out[], int max) {
    int n = 0;
    char dir[1024];

    const char *home = getenv("HOME");
    const char *data_home = getenv("XDG_DATA_HOME");
    if (data_home && data_home[0]) {
        snprintf(dir, sizeof(dir), "%s/applications", data_home);
        n = app_dirs_add(out, n, max, dir);
    } else if (home) {
        snprintf(dir, sizeof(dir), "%s/.local/share/applications", home);
        n = app_dirs_add(out, n, max, dir);
    }

    const char *data_dirs = getenv("XDG_DATA_DIRS");
    if (!data_dirs || !data_dirs[0]) data_dirs = "/usr/local/share:/usr/share";
    char dirs[2048];
    snprintf(dirs, sizeof(dirs), "%s", data_dirs);
    for (char *save = NULL, *tok = strtok_r(dirs, ":", &save); tok;
         tok = strtok_r(NULL, ":", &save)) {
        snprintf(dir, sizeof(dir), "%s/applications", tok);
        n = app_dirs_add(out, n, max, dir);
    }
    return n;
}

static void app_dirs_free(char *dirs[], int n) {
    for (int i = 0; i < n; i++) free(dirs[i]);
}

/* Newest mtime across those directories. A directory's mtime moves when an
 * entry is added to or removed from it, which is exactly what installing or
 * uninstalling an application does — so this is the cheap question "has the
 * installed set changed since the last scan", answered with a few stat()s
 * rather than by re-reading every .desktop file on every open. */
static time_t app_dirs_stamp(void) {
    char *dirs[APP_DIRS_MAX];
    int n = app_dirs(dirs, APP_DIRS_MAX);
    time_t newest = 0;
    for (int i = 0; i < n; i++) {
        struct stat st;
        if (stat(dirs[i], &st) == 0 && st.st_mtime > newest) newest = st.st_mtime;
    }
    app_dirs_free(dirs, n);
    return newest;
}

static void scan_apps(Launcher *l) {
    /* Built aside and swapped in, so a scan that cannot allocate leaves the
     * listing that is already there rather than a NULL the draw path would
     * walk into. `scanned` stays false and the next open tries again. */
    LApp *apps = calloc(MAX_APPS, sizeof(LApp));
    if (!apps) return;

    /* Stamped before the walk, not after: a .desktop file that lands while the
     * scan is running would otherwise be both missed by it and covered by the
     * stamp, and never picked up at all. Taken first, the worst case is one
     * redundant rescan on the next open. */
    l->apps_stamp = app_dirs_stamp();

    /* Icons are resolved lazily on draw, so dropping them costs a re-decode of
     * the few tiles actually on screen — and only on the rare open that finds
     * the installed set changed. */
    for (int i = 0; i < l->app_count; i++) {
        if (l->apps[i].icon_surf) cairo_surface_destroy(l->apps[i].icon_surf);
    }
    free(l->apps);
    l->apps = apps;
    l->app_count = 0;

    char **seen = NULL;
    int seen_count = 0;

    char *dirs[APP_DIRS_MAX];
    int ndirs = app_dirs(dirs, APP_DIRS_MAX);
    LsLocale loc;
    ls_locale_init(&loc);
    for (int i = 0; i < ndirs; i++) scan_dir(l, &loc, dirs[i], &seen, &seen_count);
    app_dirs_free(dirs, ndirs);

    for (int i = 0; i < seen_count; i++) free(seen[i]);
    free(seen);
    l->scanned = true;
}

/* ── icons ───────────────────────────────────────────────────────────── */

/* Lookup and decoding live in ui/icons.c, shared with the radial menu. */
static void ensure_icon(Launcher *l, LApp *app) {
    if (app->icon_tried) return;
    app->icon_tried = 1;
    app->icon_surf = icon_load(app->icon, l->server->config.decor.icon_theme, ICON_SZ);
}

/* Thumbnail for a wallpaper row. gdk-pixbuf scales while decoding, so a 4K
 * image costs a decode and a 50x28 surface, not a full-size copy. */
static void ensure_thumb(Launcher *l, LApp *item) {
    (void)l;
    if (item->icon_tried) return;
    item->icon_tried = 1;

    /* A video row previews a single frame grabbed from a random point in the
     * clip — same cost profile as an image decode, so it rides the same
     * one-per-frame loading in launcher_tick. */
    if (item->is_video) {
        item->icon_surf = video_thumbnail(item->exec, (int)THUMB_W, (int)THUMB_H);
        return;
    }

    /* Aspect preserved: the preview is meant to tell wallpapers apart, and a
     * squashed portrait image defeats that. It is centred in the THUMB box by
     * the draw code, so rows stay aligned whatever the shape. */
    GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(item->exec, (int)THUMB_W, (int)THUMB_H,
                                                      TRUE, NULL);
    if (!pb) return;
    item->icon_surf = icon_surface_from_pixbuf(pb);
    g_object_unref(pb);
}

static int has_image_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    static const char *ext[] = { ".png", ".jpg", ".jpeg", ".webp", ".bmp", ".gif", NULL };
    for (int i = 0; ext[i]; i++)
        if (strcasecmp(dot, ext[i]) == 0) return 1;
    return 0;
}

/* Kept in step with is_video_layer() in src/wallpaper.c. */
static int has_video_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    static const char *ext[] = { ".mp4", ".mkv", ".webm", ".mov", ".m4v", ".avi", NULL };
    for (int i = 0; ext[i]; i++)
        if (strcasecmp(dot, ext[i]) == 0) return 1;
    return 0;
}

static int wall_name_cmp(const void *va, const void *vb) {
    return strcasecmp(((const LApp *)va)->name, ((const LApp *)vb)->name);
}

/* The solar system's preview, painted rather than decoded — there is no file.
 * A sliver of the real thing: black sky with a few stars, the star's glow at
 * one edge, and a ringed planet lit from that side. */
static cairo_surface_t *space_thumb(int w, int h) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(s); return NULL; }
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 0.012, 0.014, 0.03);
    cairo_paint(cr);

    static const double stars[][3] = {
        { 0.08, 0.20, 0.7 }, { 0.22, 0.75, 0.5 }, { 0.45, 0.12, 0.8 }, { 0.58, 0.85, 0.4 },
        { 0.88, 0.18, 0.6 }, { 0.93, 0.70, 0.5 }, { 0.33, 0.45, 0.35 }, { 0.70, 0.40, 0.3 },
    };
    for (size_t i = 0; i < sizeof(stars) / sizeof(stars[0]); i++) {
        cairo_set_source_rgba(cr, 1.0, 0.97, 0.9, stars[i][2]);
        cairo_rectangle(cr, stars[i][0] * w, stars[i][1] * h, 1.0, 1.0);
        cairo_fill(cr);
    }

    /* The star, just off the left edge. */
    cairo_pattern_t *glow = cairo_pattern_create_radial(-2.0, h * 0.3, 0.0, -2.0, h * 0.3, w * 0.55);
    cairo_pattern_add_color_stop_rgba(glow, 0.0, 1.0, 0.95, 0.85, 1.0);
    cairo_pattern_add_color_stop_rgba(glow, 0.12, 1.0, 0.85, 0.6, 0.6);
    cairo_pattern_add_color_stop_rgba(glow, 1.0, 1.0, 0.7, 0.4, 0.0);
    cairo_set_source(cr, glow);
    cairo_paint(cr);
    cairo_pattern_destroy(glow);

    /* The planet, lit from the star's side, and its ring across it: the far
     * half of the ring behind the disc, the near half over it. */
    double cx = w * 0.64, cy = h * 0.56, r = h * 0.34;
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, -0.32);
    cairo_scale(cr, 1.0, 0.28);
    cairo_set_line_width(cr, 2.2);
    cairo_set_source_rgba(cr, 0.85, 0.78, 0.62, 0.75);
    cairo_arc(cr, 0, 0, r * 1.75, M_PI, 2.0 * M_PI);
    cairo_stroke(cr);
    cairo_restore(cr);

    cairo_pattern_t *body = cairo_pattern_create_radial(cx - r * 0.55, cy - r * 0.35, r * 0.1, cx, cy, r);
    cairo_pattern_add_color_stop_rgb(body, 0.0, 0.62, 0.78, 0.95);
    cairo_pattern_add_color_stop_rgb(body, 0.55, 0.18, 0.36, 0.66);
    cairo_pattern_add_color_stop_rgb(body, 1.0, 0.02, 0.04, 0.10);
    cairo_set_source(cr, body);
    cairo_arc(cr, cx, cy, r, 0, 2.0 * M_PI);
    cairo_fill(cr);
    cairo_pattern_destroy(body);

    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, -0.32);
    cairo_scale(cr, 1.0, 0.28);
    cairo_set_line_width(cr, 2.2);
    cairo_set_source_rgba(cr, 0.92, 0.85, 0.70, 0.9);
    cairo_arc(cr, 0, 0, r * 1.75, 0.0, M_PI);
    cairo_stroke(cr);
    cairo_restore(cr);

    cairo_destroy(cr);
    return s;
}

/* One flat scan of the configured directory — no recursion: a wallpaper folder
 * is a wallpaper folder, and descending into it risks walking a whole Pictures
 * tree on every open. */
static void scan_wallpapers(Launcher *l) {
    /* Thumbnails are expensive (a full image decode each), so carry the ones
     * already decoded over to the new listing instead of freeing and redoing
     * them — reopening the picker is then instant. */
    LApp *old = l->walls;
    int old_count = l->wall_count;

    l->wall_scanned = true;
    l->wall_count = 0;
    l->walls = calloc(MAX_APPS, sizeof(LApp));
    if (!l->walls) { l->walls = old; l->wall_count = old_count; return; }

    /* First, ahead of every file: the solar system. It is not in the folder
     * and never could be, and it is the one choice that is the same on every
     * machine — so it stands at the top, where it is found without a search.
     * Only where it can be drawn at all. */
    if (space_gl_supported(l->server->wlr_renderer)) {
        LApp *it = &l->walls[l->wall_count++];
        memset(it, 0, sizeof(*it));
        it->is_space = 1;
        snprintf(it->name, sizeof(it->name), "Solar system");
        snprintf(it->exec, sizeof(it->exec), "%s", FWM_SPACE_PICK);
        ls_fold(it->fold, sizeof(it->fold), it->name);
        ls_fold(it->alias, sizeof(it->alias),
                "space live planets orbit cosmos космос живые обои планеты солнечная система");
        it->icon_surf = space_thumb((int)THUMB_W, (int)THUMB_H);
        it->icon_tried = 1;
    }
    int files_from = l->wall_count;

    const char *dir = l->server->config.wallpaper_dir;
    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *e;
    while ((e = readdir(d)) && l->wall_count < MAX_APPS) {
        if (e->d_name[0] == '.') continue;
        int is_video = has_video_ext(e->d_name);
        if (!has_image_ext(e->d_name) && !is_video) continue;

        LApp *it = &l->walls[l->wall_count];
        memset(it, 0, sizeof(*it));
        it->is_video = is_video;
        /* A truncated path is not this file's path: it names some shorter one
         * that may well exist, so stat() is no guard. Drop the entry instead
         * of listing a thumbnail that loads the wrong image, or none. */
        int n = snprintf(it->exec, sizeof(it->exec), "%s/%s", dir, e->d_name);
        if (n < 0 || (size_t)n >= sizeof(it->exec)) continue;

        struct stat st;
        if (stat(it->exec, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        /* Show the bare filename: extensions add nothing when every row is an
         * image, and they cost width in a narrow tile. Strip the extension off
         * the ORIGINAL name — copying first and cutting at the last dot
         * afterwards loses the extension to truncation on long names, and then
         * cuts at whatever dot is left ("Konachan.com - 12345 ..." collapsed to
         * "Konachan" for every file). */
        const char *base = e->d_name;
        const char *ext = strrchr(base, '.');
        size_t base_len = ext ? (size_t)(ext - base) : strlen(base);
        if (base_len >= sizeof(it->name)) base_len = sizeof(it->name) - 1;
        memcpy(it->name, base, base_len);
        it->name[base_len] = '\0';
        /* No alias: a file has nothing to advertise beyond what it is called.
         * Folding it still buys the picker case-insensitive Cyrillic and the
         * fuzzy pass. */
        ls_fold(it->fold, sizeof(it->fold), it->name);

        /* Reuse a previously decoded thumbnail for the same file. */
        for (int k = 0; k < old_count; k++) {
            if (strcmp(old[k].exec, it->exec) != 0) continue;
            it->icon_surf = old[k].icon_surf;
            it->icon_tried = old[k].icon_tried;
            old[k].icon_surf = NULL;   /* ownership moved */
            break;
        }
        l->wall_count++;
    }
    closedir(d);

    /* Whatever was not carried over belonged to files that are gone. */
    for (int k = 0; k < old_count; k++) {
        if (old[k].icon_surf) cairo_surface_destroy(old[k].icon_surf);
    }
    free(old);

    qsort(l->walls + files_from, (size_t)(l->wall_count - files_from), sizeof(LApp), wall_name_cmp);
}

/* ── filtering ───────────────────────────────────────────────────────── */

/* Matching itself lives in launcher_search.c; what is here is the policy for
 * putting the matches in an order. */

static const LApp *g_sort_apps;
static const int  *g_sort_tier;
static const int  *g_sort_score;

static int match_cmp(const void *va, const void *vb) {
    int ia = *(const int *)va, ib = *(const int *)vb;

    /* How well the query matched decides first. Anything else ahead of it and
     * typing would stop steering the list — the row you use most would sit on
     * top no matter what letters were in the bar. */
    if (g_sort_tier[ia] != g_sort_tier[ib]) return g_sort_tier[ia] - g_sort_tier[ib];

    /* The solar system heads the wallpapers wherever it ties: on an empty
     * query that is always, so the picker opens on it — it is not in the
     * folder, so there is no file name for the list to file it under. */
    if (g_sort_apps[ia].is_space != g_sort_apps[ib].is_space)
        return g_sort_apps[ib].is_space - g_sort_apps[ia].is_space;

    /* Then what you actually run. This is the whole of what frecency buys:
     * among matches that are equally good, the one you reach for wins, and on
     * an empty query — where every row ties at the top tier — the list opens
     * on what you have been using rather than on whatever is alphabetically
     * first. */
    double fa = g_sort_apps[ia].frec, fb = g_sort_apps[ib].frec;
    if (fa != fb) return fa > fb ? -1 : 1;

    if (g_sort_score[ia] != g_sort_score[ib]) return g_sort_score[ia] - g_sort_score[ib];
    /* Folded, not strcasecmp: that one only knows how to lower an ASCII
     * letter, and a list of Russian names sorted by it comes out in byte
     * order with the capitals in a block of their own. */
    return strcmp(g_sort_apps[ia].fold, g_sort_apps[ib].fold);
}

static void refilter(Launcher *l) {
    ls_fold(l->qfold, sizeof(l->qfold), l->query);

    LApp *list = items(l);
    int n = item_count(l);
    l->match_count = 0;
    for (int i = 0; i < n; i++) {
        int score;
        int tier = ls_rank(list[i].fold, list[i].alias, l->qfold, &score);
        if (tier == LS_TIER_NONE) continue;
        l->mtier[i] = tier;
        l->mscore[i] = score;
        l->match[l->match_count++] = i;
    }

    g_sort_apps = list;
    g_sort_tier = l->mtier;
    g_sort_score = l->mscore;
    qsort(l->match, l->match_count, sizeof(int), match_cmp);
    l->sel = 0;
    l->top = 0;
}

/* How many tiles the window holds: MAX_SHOW, or fewer at the end of a short
 * list. */
static int shown_count(Launcher *l) {
    int left = l->match_count - l->top;
    return left < MAX_SHOW ? left : MAX_SHOW;
}

/* ── tile physics ────────────────────────────────────────────────────── */

static double tile_cx(Launcher *l) { return l->bar_w / 2.0; }

static double slot_cy(int i) {
    /* rest position of tile i's body center (body is TILE_H+TILE_GAP tall) */
    return BAR_H + BAR_GAP + (i + 0.5) * (TILE_H + TILE_GAP);
}

/* `scroll` is how far the window just moved: a row that scrolls into view
 * starts where it would have been a moment ago — just past the edge it comes
 * in at — and glides in with the rest, instead of flying up from below as a
 * fresh result does. */
static b2BodyId tile_body_create(Launcher *l, int rank, int scroll) {
    b2BodyDef bd = b2DefaultBodyDef();
    bd.type = b2_dynamicBody;
    b2_lock_rotation(&bd, true);
    double y = scroll ? slot_cy(rank + scroll)
                      : slot_cy(rank) + SPAWN_DROP + rank * SPAWN_STEP;
    bd.position = (b2Vec2){px2m(tile_cx(l)), px2m(y)};
    b2BodyId body = b2CreateBody(l->world, &bd);

    b2ShapeDef sd = b2DefaultShapeDef();
    sd.density = 1.0f;
    /* Tiles are driven by per-tile springs and may pass each other while
     * reordering — no tile-tile collisions. */
    sd.filter.categoryBits = 0;
    sd.filter.maskBits = 0;
    b2Polygon box = b2MakeBox(px2m(l->tile_w / 2.0),
                              px2m((TILE_H + TILE_GAP) / 2.0));
    b2CreatePolygonShape(body, &sd, &box);
    return body;
}

/* Diff the shown matches against the current tiles: surviving apps keep their
 * body (the slot spring glides it to its new rank), departed bodies die, and
 * only genuinely new results fly in from below. `scroll` as tile_body_create;
 * a jump of a whole window or more has nothing to glide next to and flies in
 * like a new query. */
static void tiles_rebuild(Launcher *l, int scroll) {
    int shown = shown_count(l);
    b2BodyId new_tiles[MAX_SHOW];
    int new_app[MAX_SHOW];
    bool reused[MAX_SHOW] = {0};
    if (abs(scroll) >= MAX_SHOW) scroll = 0;

    for (int i = 0; i < shown; i++) {
        int app = l->match[l->top + i];
        new_app[i] = app;
        new_tiles[i] = b2_nullBodyId;
        for (int j = 0; j < l->tile_count; j++) {
            if (!reused[j] && l->tile_app[j] == app) {
                new_tiles[i] = l->tiles[j];
                reused[j] = true;
                break;
            }
        }
        if (B2_IS_NULL(new_tiles[i])) {
            new_tiles[i] = tile_body_create(l, i, scroll);
        }
    }
    for (int j = 0; j < l->tile_count; j++) {
        if (!reused[j] && B2_IS_NON_NULL(l->tiles[j])) b2DestroyBody(l->tiles[j]);
    }
    memcpy(l->tiles, new_tiles, sizeof(b2BodyId) * shown);
    memcpy(l->tile_app, new_app, sizeof(int) * shown);
    l->tile_count = shown;
}

static void world_create(Launcher *l) {
    b2WorldDef wd = b2DefaultWorldDef();
    wd.gravity = (b2Vec2){0.0f, 0.0f}; /* motion comes from slot springs */
    l->world = b2CreateWorld(&wd);
    l->world_ok = true;
}

/* Damped spring pulling each tile to its rank's slot; SPRING_Z < 1 gives the
 * springy overshoot when a tile arrives or changes rank. */
static void tiles_apply_springs(Launcher *l) {
    for (int i = 0; i < l->tile_count; i++) {
        b2BodyId body = l->tiles[i];
        float mass = b2Body_GetMass(body);
        b2Vec2 pos = b2Body_GetPosition(body);
        b2Vec2 vel = b2Body_GetLinearVelocity(body);
        float dy = px2m(slot_cy(i)) - pos.y;
        float ay = (float)(SPRING_W * SPRING_W) * dy
                 - 2.0f * (float)(SPRING_Z * SPRING_W) * vel.y;
        b2Body_ApplyForceToCenter(body, (b2Vec2){0.0f, mass * ay}, true);
    }
}

/* ── drawing ─────────────────────────────────────────────────────────── */

/* Chevron-ended island, same silhouette as the tray pills. */
static void pill_path(cairo_t *cr, double x, double y, double w, double h) {
    double cut = h / 2.0;
    cairo_new_path(cr);
    cairo_move_to(cr, x + cut, y);
    cairo_line_to(cr, x + w - cut, y);
    cairo_line_to(cr, x + w, y + h / 2.0);
    cairo_line_to(cr, x + w - cut, y + h);
    cairo_line_to(cr, x + cut, y + h);
    cairo_line_to(cr, x, y + h / 2.0);
    cairo_close_path(cr);
}

static void draw_launcher(cairo_t *cr, int w, int h, void *data) {
    Launcher *l = data;
    (void)w; (void)h;

    const FwmTheme *thm = theme_get();

    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_from_string("sans 11");
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);

    double alpha = glass_fill(&l->server->config,
                              l->server->config.decor.launcher_opacity);

    /* ── bar ── */
    pill_path(cr, 0, 0, l->bar_w, BAR_H);
    cairo_set_source_rgba(cr, thm->pill[0], thm->pill[1], thm->pill[2], alpha);
    cairo_fill(cr);

    /* magnifier glyph */
    double gx = BAR_H / 2.0 + 4.0, gy = BAR_H / 2.0 - 2.0;
    cairo_set_source_rgb(cr, thm->muted[0], thm->muted[1], thm->muted[2]);
    cairo_set_line_width(cr, 1.8);
    cairo_new_path(cr);
    cairo_arc(cr, gx, gy, 6.0, 0, 6.2832);
    cairo_stroke(cr);
    cairo_move_to(cr, gx + 4.4, gy + 4.4);
    cairo_line_to(cr, gx + 9.0, gy + 9.0);
    cairo_stroke(cr);

    /* query / placeholder + caret */
    double tx = BAR_H / 2.0 + 22.0;
    int tw, th;
    if (l->query[0]) {
        pango_layout_set_text(layout, l->query, -1);
        cairo_set_source_rgb(cr, thm->text[0], thm->text[1], thm->text[2]);
    } else {
        pango_layout_set_text(layout,
            l->mode == LMODE_WALLPAPERS ? "Choose a wallpaper…" : "Search or run…", -1);
        cairo_set_source_rgb(cr, thm->muted[0], thm->muted[1], thm->muted[2]);
    }
    pango_layout_get_pixel_size(layout, &tw, &th);
    cairo_move_to(cr, tx, (BAR_H - th) / 2.0);
    pango_cairo_show_layout(cr, layout);

    double caret_x = l->query[0] ? tx + tw + 3.0 : tx;
    cairo_set_source_rgba(cr, thm->text[0], thm->text[1], thm->text[2], 0.8);
    cairo_rectangle(cr, caret_x, (BAR_H - th) / 2.0, 1.5, th);
    cairo_fill(cr);

    /* match count, right-aligned before the chevron point */
    if (l->query[0]) {
        char cnt[16];
        snprintf(cnt, sizeof(cnt), "%d", l->match_count);
        pango_layout_set_text(layout, cnt, -1);
        pango_layout_get_pixel_size(layout, &tw, &th);
        cairo_set_source_rgb(cr, thm->muted[0], thm->muted[1], thm->muted[2]);
        cairo_move_to(cr, l->bar_w - BAR_H / 2.0 - tw - 4.0, (BAR_H - th) / 2.0);
        pango_cairo_show_layout(cr, layout);
    }

    /* ── tiles ── */
    /* A row scrolling in from above starts behind the bar; cut it off there
     * rather than paint it over the query. */
    cairo_save(cr);
    cairo_rectangle(cr, 0, BAR_H + BAR_GAP / 2.0, l->panel_w, l->panel_h);
    cairo_clip(cr);
    for (int i = 0; i < l->tile_count; i++) {
        b2Vec2 c = b2Body_GetPosition(l->tiles[i]);
        double cx = m2px(c.x), cy = m2px(c.y);
        double x = cx - l->tile_w / 2.0;
        double y = cy - TILE_H / 2.0;
        if (y > l->panel_h) continue; /* still flying in from below */

        int selected = (l->top + i == l->sel);
        pill_path(cr, x, y, l->tile_w, TILE_H);
        if (selected) {
            double sa = alpha + 0.04 > 1.0 ? 1.0 : alpha + 0.04;
            cairo_set_source_rgba(cr, thm->sel[0], thm->sel[1], thm->sel[2], sa);
        } else {
            cairo_set_source_rgba(cr, thm->pill[0], thm->pill[1], thm->pill[2], alpha);
        }
        cairo_fill(cr);

        LApp *app = &items(l)[l->match[l->top + i]];
        double text_x = x + TILE_H / 2.0 + 4.0;
        double art_w = ICON_SZ;
        if (l->mode == LMODE_WALLPAPERS) {
            /* Distinct glyph in the tile's left chevron nose to tell motion
             * clips apart from static stills without cluttering the preview. */
            double bx = x + 13.0;
            double by = y + TILE_H / 2.0;
            if (selected) {
                cairo_set_source_rgb(cr, thm->text[0], thm->text[1], thm->text[2]);
            } else {
                cairo_set_source_rgb(cr, thm->muted[0], thm->muted[1], thm->muted[2]);
            }
            if (app->is_space) {
                /* Ringed planet: the solar system, live and not a file */
                cairo_set_line_width(cr, 1.2);
                cairo_arc(cr, bx, by, 2.8, 0, 2.0 * M_PI);
                cairo_fill(cr);
                cairo_save(cr);
                cairo_translate(cr, bx, by);
                cairo_rotate(cr, -0.4);
                cairo_scale(cr, 1.0, 0.35);
                cairo_arc(cr, 0, 0, 6.0, 0, 2.0 * M_PI);
                cairo_restore(cr);
                cairo_stroke(cr);
            } else if (app->is_video) {
                /* Play triangle (▶): motion video */
                cairo_new_path(cr);
                cairo_move_to(cr, bx - 3.5, by - 4.5);
                cairo_line_to(cr, bx + 4.5, by);
                cairo_line_to(cr, bx - 3.5, by + 4.5);
                cairo_close_path(cr);
                cairo_fill(cr);
            } else {
                /* Frame (▢): static still */
                cairo_set_line_width(cr, 1.3);
                cairo_rectangle(cr, bx - 4.5, by - 3.5, 9.0, 7.0);
                cairo_stroke(cr);
            }

            /* No decoding here — a wallpaper thumbnail costs 15-200ms and the
             * whole panel would freeze on its first frame. launcher_tick loads
             * them one per frame; until then the slot shows a placeholder. */
            art_w = THUMB_W;
            if (!app->icon_surf) {
                /* dim, not sel: sel is the selected row's own fill and the
                 * placeholder would vanish on exactly that row. */
                cairo_set_source_rgba(cr, thm->dim[0], thm->dim[1], thm->dim[2],
                                      alpha * 0.5);
                cairo_rectangle(cr, text_x, y + (TILE_H - THUMB_H) / 2.0,
                                THUMB_W, THUMB_H);
                cairo_fill(cr);
            }
        } else {
            ensure_icon(l, app);
        }
        if (app->icon_surf) {
            int iw = cairo_image_surface_get_width(app->icon_surf);
            int ih = cairo_image_surface_get_height(app->icon_surf);
            cairo_save(cr);
            cairo_set_source_surface(cr, app->icon_surf,
                                     text_x + (art_w - iw) / 2.0,
                                     y + (TILE_H - ih) / 2.0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
        text_x += art_w + 10.0; /* fixed text column, art or not */

        /* Names can be far wider than a tile (booru filenames carry their
         * whole tag list), so ellipsize to the space left after the art. */
        pango_layout_set_width(layout, (int)((x + l->tile_w - 12.0 - text_x) * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_text(layout, app->name, -1);
        pango_layout_get_pixel_size(layout, &tw, &th);
        if (selected) {
            cairo_set_source_rgb(cr, thm->text[0], thm->text[1], thm->text[2]);
        } else {
            cairo_set_source_rgb(cr, thm->muted[0], thm->muted[1], thm->muted[2]);
        }
        cairo_move_to(cr, text_x, y + (TILE_H - th) / 2.0);
        pango_cairo_show_layout(cr, layout);
    }
    cairo_restore(cr);

    /* Where the window is in a list longer than it: a thin bar in the margin
     * right of the tiles, only when there is anything to scroll. */
    if (l->match_count > MAX_SHOW) {
        double track_y = BAR_H + BAR_GAP;
        double track_h = MAX_SHOW * (TILE_H + TILE_GAP) - TILE_GAP;
        double thumb_h = track_h * MAX_SHOW / l->match_count;
        if (thumb_h < 16.0) thumb_h = 16.0;
        double t = (double)l->top / (l->match_count - MAX_SHOW);
        cairo_set_source_rgba(cr, thm->muted[0], thm->muted[1], thm->muted[2], 0.6);
        cairo_rectangle(cr, l->bar_w - 6.0, track_y + t * (track_h - thumb_h),
                        2.5, thumb_h);
        cairo_fill(cr);
    }

    /* Undo the per-tile ellipsis before anything else uses this layout. */
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);

    if (l->query[0] && l->match_count == 0) {
        pango_layout_set_text(layout, "nothing found", -1);
        pango_layout_get_pixel_size(layout, &tw, &th);
        cairo_set_source_rgb(cr, thm->muted[0], thm->muted[1], thm->muted[2]);
        cairo_move_to(cr, (l->bar_w - tw) / 2.0, BAR_H + BAR_GAP + 10.0);
        pango_cairo_show_layout(cr, layout);
    }

    g_object_unref(layout);
}

/* ── open / close ────────────────────────────────────────────────────── */

/* Appear/disappear of the panel itself. The tiles have always had their spring
 * fly-in, but the panel used to pop in and vanish instantly. */
#define PANEL_ANIM_MS 170.0
#define PANEL_RISE_PX 12.0

static void closing_done(void *data) {
    Launcher *l = data;
    l->closing = NULL;
}

/* Drop the outgoing panel this instant (reopen, or teardown: the callback must
 * not outlive the Launcher). */
static void closing_cancel(Launcher *l) {
    if (!l->closing) return;
    struct wlr_scene_buffer *buf = l->closing;
    l->closing = NULL;
    cairo_overlay_destroy(buf);
}

/* `animate` false tears the panel down synchronously — required from
 * launcher_destroy, where a pending callback would reference freed memory. */
static void launcher_close_ex(Launcher *l, bool animate) {
    if (!l->open) return;
    /* Input state goes back to the client NOW; only the pixels linger, so the
     * keyboard grab and pointer routing never wait on the animation. */
    l->open = false;
    if (l->overlay) {
        closing_cancel(l); /* at most one outgoing panel at a time */
        if (animate) {
            l->closing = l->overlay;
            cairo_overlay_animate_out(l->overlay, PANEL_ANIM_MS, PANEL_RISE_PX,
                                      closing_done, l);
        } else {
            cairo_overlay_destroy(l->overlay);
        }
        l->overlay = NULL;
    }
    if (l->world_ok) {
        /* Safe to drop while the panel is still fading: the last frame the
         * tiles drew is already in the buffer, and the fade only touches the
         * scene node. */
        b2DestroyWorld(l->world); /* frees tiles and walls */
        l->world_ok = false;
        l->tile_count = 0;
    }
    /* Already written to disk by the launch that changed it; this is only the
     * copy in memory, and the next open reads a fresh one. */
    ls_frec_free(l->frec);
    l->frec = NULL;
}

static void launcher_close(Launcher *l) {
    launcher_close_ex(l, true);
}

static void launcher_open(Launcher *l) {
    if (l->open) return;
    FwmServer *server = l->server;
    /* A mode switch closes then immediately reopens; without this the old
     * panel would fade out underneath the new one. */
    closing_cancel(l);
    if (l->mode == LMODE_WALLPAPERS) {
        /* Rescanned on every open: the folder's contents are expected to
         * change between openings, unlike the installed .desktop set. */
        scan_wallpapers(l);
    } else if (!l->scanned || app_dirs_stamp() != l->apps_stamp) {
        /* Not "once per session": a compositor stays up for days, and an
         * application installed this morning has to be launchable this
         * afternoon. Re-reading every .desktop file on every open would be
         * wasteful, so the full scan runs only when the directories say their
         * contents moved. */
        scan_apps(l);
    }

    /* A third of the screen it opens on — the monitor's, not the column's. */
    struct wlr_box screen;
    server_active_output_box(server, &screen);

    l->bar_w = screen.width / 3;
    if (l->bar_w < 420) l->bar_w = 420;
    if (l->bar_w > 640) l->bar_w = 640;
    l->tile_w = l->bar_w - 24;
    l->panel_w = l->bar_w;
    /* Height covers the bar + full stack + a short fly-in strip; new tiles
     * emerge from the bottom edge instead of the buffer holding the whole
     * spawn runway (which cost ~1.5 MB extra per frame buffer). */
    l->panel_h = (int)(BAR_H + BAR_GAP + MAX_SHOW * (TILE_H + TILE_GAP) + 120.0);
    /* Centred on the monitor the user is at, not at the layout origin — and on
     * that monitor's WIDTH, not the column's, or a smaller second screen gets
     * the launcher pushed off to the right of its middle. */
    l->px = screen.x + (screen.width - l->panel_w) / 2;
    l->py = screen.y + screen.height / 5;

    if (l->mode == LMODE_APPS) {
        /* Read on every open rather than held for the session: it is a few
         * hundred short lines, and a launch recorded by another fwm — a
         * nested one, or a session on another tty — should be visible here
         * rather than overwritten by whatever this instance last had. */
        ls_frec_free(l->frec);
        l->frec = ls_frec_load(l->frec_path);
        time_t now = time(NULL);
        for (int i = 0; i < l->app_count; i++)
            l->apps[i].frec = ls_frec_score(l->frec, l->apps[i].exec, now);
    }

    l->query[0] = '\0';
    l->wheel = 0.0;
    refilter(l);

    world_create(l);
    tiles_rebuild(l, 0);

    l->overlay = cairo_overlay_create(server->layer_overlay, l->panel_w, l->panel_h);
    if (!l->overlay) {
        launcher_close(l);
        return;
    }
    glass_attach(l->overlay);
    wlr_scene_node_set_position(&l->overlay->node, l->px, l->py);
    cairo_overlay_animate_in(l->overlay, PANEL_ANIM_MS, PANEL_RISE_PX);
    l->open = true;
    l->dirty = true;
}

/* The first open used to be the one that read every .desktop file, decoded
 * the icons off disk and laid out text in a face and size nothing else had
 * asked for yet — all on the frame the panel appears, and after a boot, with
 * a cold disk, long enough to watch. So all of it is done once, a moment after
 * the session comes up and while nobody is waiting: the apps the empty query
 * shows, their icons, and their names drawn once into a throwaway surface so
 * the glyphs are cached. The open itself then has only drawing left to do. */
static int launcher_prewarm(void *data) {
    Launcher *l = data;
    wl_event_source_remove(l->prewarm);
    l->prewarm = NULL;
    if (l->open || l->mode != LMODE_APPS) return 0;

    if (!l->scanned) scan_apps(l);

    /* Ranked the way the open will rank them, so the icons loaded are the
     * ones on the first screen. The history is dropped again after: an open
     * reads its own fresh copy. */
    LsFrec *frec = ls_frec_load(l->frec_path);
    time_t now = time(NULL);
    for (int i = 0; i < l->app_count; i++)
        l->apps[i].frec = ls_frec_score(frec, l->apps[i].exec, now);
    ls_frec_free(frec);
    l->query[0] = '\0';
    refilter(l);

    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(s);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_from_string("sans 11");
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    for (int i = 0; i < l->match_count && i < MAX_SHOW; i++) {
        LApp *app = &l->apps[l->match[i]];
        ensure_icon(l, app);
        pango_layout_set_text(layout, app->name, -1);
        pango_cairo_show_layout(cr, layout);
    }
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return 0;
}

/* ── public api ──────────────────────────────────────────────────────── */

Launcher *launcher_create(struct FwmServer *server) {
    Launcher *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    l->server = server;
    /* Shared by both modes, so it cannot live in scan_apps: the wallpaper
     * picker never runs that and refilter() would write through NULL. */
    l->match = calloc(MAX_APPS, sizeof(int));
    l->mtier = calloc(MAX_APPS, sizeof(int));
    l->mscore = calloc(MAX_APPS, sizeof(int));
    if (!l->match || !l->mtier || !l->mscore) {
        free(l->match); free(l->mtier); free(l->mscore);
        free(l);
        return NULL;
    }
    ls_frec_path(l->frec_path, sizeof(l->frec_path));
    /* Later rather than now: the config, and with it the icon theme, is read
     * after the launcher exists, and the first seconds of a session are busy
     * enough with everything starting up. */
    l->prewarm = wl_event_loop_add_timer(wl_display_get_event_loop(server->wl_display),
                                         launcher_prewarm, l);
    if (l->prewarm) wl_event_source_timer_update(l->prewarm, 3000);
    return l;
}

void launcher_destroy(Launcher *l) {
    if (!l) return;
    if (l->prewarm) wl_event_source_remove(l->prewarm);
    launcher_close_ex(l, false);
    closing_cancel(l);
    for (int i = 0; i < l->app_count; i++) {
        if (l->apps[i].icon_surf) cairo_surface_destroy(l->apps[i].icon_surf);
    }
    free(l->apps);
    for (int i = 0; i < l->wall_count; i++) {
        if (l->walls[i].icon_surf) cairo_surface_destroy(l->walls[i].icon_surf);
    }
    free(l->walls);
    free(l->match);
    free(l->mtier);
    free(l->mscore);
    /* launcher_close_ex above returns early when the panel was never open —
     * which is exactly the path an overlay that failed to allocate takes — so
     * the history is dropped here as well as there. */
    ls_frec_free(l->frec);
    free(l);
}

void launcher_toggle(Launcher *l) {
    launcher_toggle_mode(l, LMODE_APPS);
}

void launcher_toggle_wallpapers(Launcher *l) {
    launcher_toggle_mode(l, LMODE_WALLPAPERS);
}

/* Toggling while the other mode is open switches to it rather than closing:
 * hitting the wallpaper bind with the app launcher up should show wallpapers,
 * not nothing. */
void launcher_toggle_mode(Launcher *l, int mode) {
    if (!l) return;
    if (l->open && l->mode == mode) {
        launcher_close(l);
        return;
    }
    if (l->open) launcher_close(l);
    l->mode = mode;
    launcher_open(l);
}

bool launcher_is_open(Launcher *l) {
    return l && l->open;
}

static void launch_selected(Launcher *l) {
    if (l->match_count == 0) return;
    int sel = l->sel < l->match_count ? l->sel : 0;
    const LApp *app = &items(l)[l->match[sel]];

    if (l->mode == LMODE_WALLPAPERS) {
        server_set_wallpaper(l->server, app->exec);
        return;
    }

    /* Recorded against the command, not the display name: two entries can
     * carry the same Name, and the Name a session shows changes with its
     * locale — history that evaporated when you switched to a Russian desktop
     * would not be history. Written through now rather than at close, so a
     * compositor that dies before it shuts down cleanly still remembers. */
    if (l->frec) {
        time_t now = time(NULL);
        ls_frec_bump(l->frec, app->exec, now);
        ls_frec_save(l->frec, l->frec_path, now);
    }

    char cmd[600];
    if (app->terminal) {
        /* The same terminal the terminal bind opens, not one named here: a
         * hard-coded kitty did nothing at all on a machine without it. `-e`
         * is what nearly every terminal takes to run a command. */
        const char *term = server_terminal_command(l->server);
        if (!term) return;
        snprintf(cmd, sizeof(cmd), "%s -e %s", term, app->exec);
    } else {
        snprintf(cmd, sizeof(cmd), "%s", app->exec);
    }

    /* Started through the server's own spawn rather than a second copy of the
     * same double fork, so that the desktop this was launched from is recorded
     * the one way it is recorded everywhere — an application picked here takes
     * just as long to appear as one started from a keybind. */
    launched_note(l->server, server_spawn(cmd), server_active_desktop(l->server), cmd, true);
}

/* Put the selection on match `sel` and slide the window just far enough to
 * keep it in view. `wrap` lets a step off either end come round to the other;
 * a page step stops at the end instead, so holding it lands on the last row
 * rather than cycling past it. */
static void select_row(Launcher *l, int sel, bool wrap) {
    int n = l->match_count;
    if (n == 0) return;
    if (wrap) sel = ((sel % n) + n) % n;
    else if (sel < 0) sel = 0;
    else if (sel >= n) sel = n - 1;
    l->sel = sel;

    int top = l->top;
    if (sel < top) top = sel;
    else if (sel >= top + MAX_SHOW) top = sel - MAX_SHOW + 1;
    if (top != l->top) {
        int scroll = top - l->top;
        l->top = top;
        tiles_rebuild(l, scroll);
    }
    l->dirty = true;
}

bool launcher_handle_key(Launcher *l, xkb_keysym_t sym, const char *utf8) {
    if (!l || !l->open) return false;
    l->dirty = true;

    switch (sym) {
    case XKB_KEY_Escape:
        launcher_close(l);
        return true;
    /* A keyboard knob walks the list and its press runs the row, the same two
     * verbs it has in the radial menu and the desktop strip. Nothing has to be
     * done about the volume here: this panel is asked for its keys well before
     * the bind table is (see the launcher gate in server_input.c), so the
     * wpctl binds those three usually carry never come up. */
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_XF86AudioMute:
        launch_selected(l);
        launcher_close(l);
        return true;
    case XKB_KEY_Up:
    case XKB_KEY_ISO_Left_Tab:   /* what Shift+Tab arrives as */
    case XKB_KEY_XF86AudioLowerVolume: {
        /* Wraps to the last entry, mirroring Down. Clamping at 0 instead made
         * the two directions behave differently at the ends of the list.
         *
         * A spun knob steps further than a clicked one — this is the list
         * where that matters most, since it is the only one in the compositor
         * that can be hundreds of rows long. The arrows and Tab ask for the
         * same, and get 1: they arrive at the key-repeat rate, which is
         * already a rate, and doubling it would run away. */
        int step = sym == XKB_KEY_XF86AudioLowerVolume
                 ? server_knob_step(l->server, -1) : 1;
        select_row(l, l->sel - step, true);
        return true;
    }
    case XKB_KEY_Down:
    case XKB_KEY_Tab:
    case XKB_KEY_XF86AudioRaiseVolume: {
        int step = sym == XKB_KEY_XF86AudioRaiseVolume
                 ? server_knob_step(l->server, +1) : 1;
        select_row(l, l->sel + step, true);
        return true;
    }
    case XKB_KEY_Page_Up:
        select_row(l, l->sel - MAX_SHOW, false);
        return true;
    case XKB_KEY_Page_Down:
        select_row(l, l->sel + MAX_SHOW, false);
        return true;
    case XKB_KEY_BackSpace: {
        size_t len = strlen(l->query);
        /* strip one UTF-8 codepoint: continuation bytes, then the lead */
        while (len > 0 && (l->query[len - 1] & 0xC0) == 0x80) len--;
        if (len > 0) len--;
        l->query[len] = '\0';
        refilter(l);
        tiles_rebuild(l, 0);
        return true;
    }
    default:
        break;
    }

    if (utf8 && utf8[0] && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f
        && strlen(l->query) + strlen(utf8) <= QUERY_MAX) {
        strcat(l->query, utf8);
        refilter(l);
        tiles_rebuild(l, 0);
        return true;
    }
    return true; /* swallow everything else while open */
}

/* Tile index under panel-local point, or -1. Uses the live body positions so
 * hit-testing matches what is drawn, even mid-flight. */
static int tile_at(Launcher *l, double x, double y) {
    if (y < BAR_H + BAR_GAP / 2.0) return -1; /* clipped away under the bar */
    for (int i = 0; i < l->tile_count; i++) {
        b2Vec2 c = b2Body_GetPosition(l->tiles[i]);
        if (fabs(x - m2px(c.x)) <= l->tile_w / 2.0 &&
            fabs(y - m2px(c.y)) <= TILE_H / 2.0) {
            return i;
        }
    }
    return -1;
}

void launcher_handle_motion(Launcher *l, double lx, double ly) {
    if (!l || !l->open) return;
    int hit = tile_at(l, lx - l->px, ly - l->py);
    if (hit >= 0 && l->top + hit != l->sel) {
        l->sel = l->top + hit;
        l->dirty = true;
    }
}

bool launcher_handle_axis(Launcher *l, double delta) {
    if (!l || !l->open) return false;
    /* A wheel notch is 15; a touchpad sends the same distance in many small
     * pieces, and taking each piece as a row would fling the list. */
    l->wheel += delta;
    int rows = (int)(l->wheel / 15.0);
    if (rows != 0) {
        l->wheel -= rows * 15.0;
        select_row(l, l->sel + rows, true);
    }
    return true;
}

bool launcher_handle_button(Launcher *l, double lx, double ly, bool pressed) {
    if (!l || !l->open) return false;
    if (!pressed) return true; /* swallow releases too */

    double x = lx - l->px, y = ly - l->py;
    int hit = tile_at(l, x, y);
    if (hit >= 0) {
        l->sel = l->top + hit;
        launch_selected(l);
        launcher_close(l);
    } else if (!(x >= 0 && x <= l->bar_w && y >= 0 && y <= BAR_H)) {
        launcher_close(l); /* click-away dismiss; clicks on the bar keep it */
    }
    return true;
}

void launcher_tick(Launcher *l, double dt) {
    if (!l || !l->open) return;

    bool moving = false;
    for (int i = 0; i < l->tile_count && !moving; i++) {
        b2Vec2 p = b2Body_GetPosition(l->tiles[i]);
        b2Vec2 v = b2Body_GetLinearVelocity(l->tiles[i]);
        if (fabs(m2px(p.y) - slot_cy(i)) > 0.5 || fabs(m2px(v.y)) > 2.0) {
            moving = true;
        }
    }

    /* Wallpaper previews are decoded here rather than while drawing, one per
     * frame, and only once the tiles have stopped moving: a single decode runs
     * 15-200ms and would hitch the fly-in badly (the whole picker used to
     * freeze ~600ms on its first frame). So the panel animates smoothly first,
     * then previews fill in. */
    if (!moving && l->mode == LMODE_WALLPAPERS) {
        int shown = shown_count(l);
        for (int i = 0; i < shown; i++) {
            LApp *it = &items(l)[l->match[l->top + i]];
            if (it->icon_tried) continue;
            ensure_thumb(l, it);
            l->dirty = true;   /* redraw to show it */
            break;
        }
    }

    /* Fully settled and nothing changed -> skip the step and, above all, the
     * per-tick reallocation + upload of the panel buffer. */
    if (!moving && !l->dirty) return;
    l->dirty = false;

    tiles_apply_springs(l);
    b2World_Step(l->world, (float)dt, 4);
    cairo_overlay_update(l->overlay, draw_launcher, l);
}
