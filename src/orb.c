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

#include "orb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <pango/pangocairo.h>

#include "stats.h"
#include "theme.h"
#include "ui/cairo_overlay.h"
#include "ui/tray.h"

/* Room round the shape for the glow to fade out in. */
#define GLOW_PAD   28.0
#define FRAME_DT   (1.0 / 60.0)
#define SHAPE_PTS  180

/* What is on the slots, and what each is asked of the stats engine. Compared
 * by memcmp, so it is zeroed before it is filled. */
typedef struct {
    char        names[4][ORB_NAME_MAX];
    StatsCustom custom[STATS_MAX_ITEMS];
    int         custom_count;
} Sensors;

struct FwmOrb {
    struct wlr_scene_tree   *parent;
    struct wlr_scene_buffer *buf;
    int       buf_px;
    FwmStats *stats;
    Sensors   sensors;

    /* Top-left of the picture in layout px, and how it is moving. */
    double x, y, vx, vy, prev_vx;
    int    placed;
    struct wlr_box area;   /* the monitor it was last placed on */

    /* The liquid: tipped by knocks (a damped spring), and its surface phase. */
    double tilt, tilt_v, phase, rot;

    /* What the gauges show, easing toward what the sensors say. */
    double lvl, ringv, glowv;

    char     text[16];
    int      animating;
    bool     painted;
    OrbConfig drawn_cfg;
    char     drawn_text[16];
    unsigned drawn_theme;
    char     drawn_output[32];
};

/* ── sensors ─────────────────────────────────────────────────────────── */

static void sensors_of(const OrbConfig *cfg, Sensors *s) {
    memset(s, 0, sizeof(*s));
    snprintf(s->names[0], ORB_NAME_MAX, "%s", cfg->fill);
    snprintf(s->names[1], ORB_NAME_MAX, "%s", cfg->ring);
    snprintf(s->names[2], ORB_NAME_MAX, "%s", cfg->glow);
    snprintf(s->names[3], ORB_NAME_MAX, "%s", cfg->center);
    memcpy(s->custom, cfg->custom, sizeof(s->custom));
    s->custom_count = cfg->custom_count;
}

static void stats_config_of(const Sensors *s, StatsConfig *sc) {
    memset(sc, 0, sizeof(*sc));
    sc->interval = 2.0;
    memcpy(sc->custom, s->custom, sizeof(sc->custom));
    sc->custom_count = s->custom_count;
    for (int i = 0; i < 4; i++) {
        if (!s->names[i][0]) continue;
        int seen = 0;
        for (int j = 0; !seen && j < sc->item_count; j++)
            seen = strcmp(sc->items[j], s->names[i]) == 0;
        if (!seen && sc->item_count < STATS_MAX_ITEMS)
            snprintf(sc->items[sc->item_count++], STATS_NAME_MAX, "%s", s->names[i]);
    }
}

static const StatsItem *find_item(const FwmOrb *o, const char *name) {
    if (!name[0]) return NULL;
    for (int i = 0; i < stats_count(o->stats); i++) {
        const StatsItem *it = stats_item(o->stats, i);
        if (strcmp(it->name, name) == 0) return it->available ? it : NULL;
    }
    return NULL;
}

/* A slot's share 0..1, or -1 when it names nothing that has one. */
static double share_of(const FwmOrb *o, const char *name) {
    const StatsItem *it = find_item(o, name);
    return it && it->has_percent ? it->percent / 100.0 : -1.0;
}

FwmOrb *orb_create(struct wlr_scene_tree *parent, const OrbConfig *cfg) {
    if (!parent || !cfg) return NULL;
    FwmOrb *o = calloc(1, sizeof(*o));
    if (!o) return NULL;
    o->parent = parent;
    sensors_of(cfg, &o->sensors);
    StatsConfig sc;
    stats_config_of(&o->sensors, &sc);
    o->stats = stats_create(&sc);
    if (!o->stats) {
        free(o);
        return NULL;
    }
    return o;
}

void orb_destroy(FwmOrb *o) {
    if (!o) return;
    if (o->buf) cairo_overlay_destroy(o->buf);
    stats_destroy(o->stats);
    free(o);
}

bool orb_busy(const FwmOrb *o) { return o && o->animating; }

/* ── the shape ───────────────────────────────────────────────────────── */

/* Distance from the centre at angle `th`, as a share of the radius. Every
 * shape stays inside the circle of that radius (the squircle's corners are
 * pulled in to match) so one size means one footprint whatever the shape. */
static double shape_r(const OrbConfig *c, double th) {
    switch (c->shape) {
    case ORB_FLOWER:
        return (1.0 + c->depth * cos(c->petals * th)) / (1.0 + c->depth);
    case ORB_SQUIRCLE: {
        double q = pow(fabs(cos(th)), 4.0) + pow(fabs(sin(th)), 4.0);
        return pow(q, -0.25) / 1.1;
    }
    case ORB_POLYGON: {
        double a = M_PI / c->petals;
        double local = fmod(th + 8.0 * M_PI, 2.0 * a) - a;
        double edge = cos(a) / cos(local);
        /* A sharp corner on a desktop widget reads as a bug; rounded toward
         * the mean radius it reads as a shape. */
        double mean = (1.0 + cos(a)) / 2.0;
        return edge * 0.6 + mean * 0.4;
    }
    case ORB_STAR: {
        /* depth is spent four times over: the default 0.08 is a flower's
         * gentle lobe, and a star with a lobe that gentle is a circle. */
        double valley = 1.0 - fmin(c->depth * 4.0, 0.85);
        double t = fabs(cos(c->petals * th / 2.0));
        return valley + (1.0 - valley) * pow(t, 2.5);
    }
    default:
        return 1.0;
    }
}

/* The outline at `radius`, from the top and clockwise, as a path. Returns its
 * length, which the ring needs to know how much of it to draw. */
static double shape_path(cairo_t *cr, const OrbConfig *c, double rot,
                         double cx, double cy, double radius) {
    double len = 0.0, px = 0.0, py = 0.0;
    cairo_new_path(cr);
    for (int i = 0; i <= SHAPE_PTS; i++) {
        double th = -M_PI / 2.0 + 2.0 * M_PI * i / SHAPE_PTS;
        double r = radius * shape_r(c, th - rot);
        double x = cx + r * cos(th), y = cy + r * sin(th);
        if (i == 0) cairo_move_to(cr, x, y);
        else {
            cairo_line_to(cr, x, y);
            len += hypot(x - px, y - py);
        }
        px = x;
        py = y;
    }
    cairo_close_path(cr);
    return len;
}

/* ── painting ────────────────────────────────────────────────────────── */

static void straight(const float pm[4], double out[4]) {
    double a = pm[3];
    for (int i = 0; i < 3; i++) out[i] = a > 0.0 ? pm[i] / a : 0.0;
    out[3] = a;
}

/* The colour the config gave, else `def` with `alpha`. */
static void pick(const OrbColor *c, const double def[3], double alpha, double out[4]) {
    if (c->has) { straight(c->c, out); return; }
    out[0] = def[0]; out[1] = def[1]; out[2] = def[2]; out[3] = alpha;
}

typedef struct {
    const FwmOrb    *o;
    const OrbConfig *cfg;
    const FwmTheme  *thm;
    bool has_fill, has_ring, has_glow;
    double fx, fy;   /* the part of the position a whole pixel cannot hold */
} Paint;

static void paint_orb(cairo_t *cr, int w, int h, void *data) {
    (void)h;
    const Paint *p = data;
    const FwmOrb *o = p->o;
    const OrbConfig *c = p->cfg;
    const FwmTheme *thm = p->thm;

    /* The scene places a node on whole pixels, and at 20 px/s that is a step
     * of one every three frames — it read as the orb crawling pixel by pixel.
     * The node takes the whole part and the rest is drawn inside the buffer,
     * which GLOW_PAD leaves room for. */
    double cx = w / 2.0 + p->fx, cy = w / 2.0 + p->fy, R = c->size / 2.0;
    double rot = o->rot;

    double fill[4], ring[4], back[4], border[4], text[4], hot[4];
    pick(&c->fill_color,   thm->accent, 0.9,  fill);
    pick(&c->ring_color,   thm->accent, 1.0,  ring);
    pick(&c->back_color,   thm->pill,   0.6,  back);
    pick(&c->border_color, thm->text,   0.35, border);
    pick(&c->text_color,   thm->text,   1.0,  text);
    static const double warm[3] = { 1.0, 0.42, 0.24 };
    pick(&c->glow_color,   warm,        1.0,  hot);

    /* 1. glow: a halo of widening, fainter strokes round the outline, calm
     * in the ring's colour and hot in the glow colour as the readout climbs. */
    if (p->has_glow && o->glowv > 0.01) {
        double g = o->glowv;
        for (int k = 4; k >= 1; k--) {
            shape_path(cr, c, rot, cx, cy, R);
            cairo_set_line_width(cr, c->border_width + 2.0 * (GLOW_PAD * k / 4.0));
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            cairo_set_source_rgba(cr,
                ring[0] + (hot[0] - ring[0]) * g, ring[1] + (hot[1] - ring[1]) * g,
                ring[2] + (hot[2] - ring[2]) * g,
                (0.05 + 0.30 * g) * (1.0 - (k - 1) / 4.0) * 0.6);
            cairo_stroke(cr);
        }
    }

    /* 2. the glass the liquid sits in. */
    shape_path(cr, c, rot, cx, cy, R);
    cairo_set_source_rgba(cr, back[0], back[1], back[2], back[3]);
    cairo_fill(cr);

    /* 3. the liquid, clipped to the shape, level in its own frame and tipped
     * by whatever knocked it last. */
    double rin = R - c->border_width - (p->has_ring ? c->ring_width + 3.0 : 3.0);
    if (p->has_fill && rin > 4.0) {
        cairo_save(cr);
        shape_path(cr, c, rot, cx, cy, rin);
        cairo_clip(cr);
        cairo_translate(cr, cx, cy);
        cairo_rotate(cr, o->tilt);

        double level = rin - 2.0 * rin * o->lvl;
        /* Nearly empty and nearly full are flat: a crest as tall as the
         * liquid left reads as spray, not as a surface. */
        double room = fmin(o->lvl, 1.0 - o->lvl) * 6.0 + 0.15;
        double amp = c->wave_amp * (room > 1.0 ? 1.0 : room);
        double wl = c->wave_len * c->size;
        for (int l = c->waves - 1; l >= 0; l--) {
            double ph = o->phase * (1.0 + 0.35 * l) * (l % 2 ? -1.0 : 1.0) + l * 1.9;
            double a = amp * (1.0 - 0.25 * l);
            cairo_new_path(cr);
            cairo_move_to(cr, -rin * 1.6, rin * 2.0);
            for (double x = -rin * 1.6; x <= rin * 1.6 + 3.0; x += 3.0)
                cairo_line_to(cr, x, level + a * sin(2.0 * M_PI * x / wl + ph));
            cairo_line_to(cr, rin * 1.6, rin * 2.0);
            cairo_close_path(cr);
            /* Back surfaces fainter, the front one the colour itself. */
            double alpha = l == 0 ? fill[3] : fill[3] * 0.38 / l;
            cairo_set_source_rgba(cr, fill[0], fill[1], fill[2], alpha);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }

    /* 4. the ring: a faint track the length of the outline and the share of it
     * the readout fills, from the top, clockwise. */
    if (p->has_ring && c->ring_width > 0.0) {
        double rr = R - c->border_width - c->ring_width / 2.0;
        double len = shape_path(cr, c, rot, cx, cy, rr);
        cairo_set_line_width(cr, c->ring_width);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_set_source_rgba(cr, ring[0], ring[1], ring[2], ring[3] * 0.2);
        cairo_stroke_preserve(cr);
        cairo_new_path(cr);
        if (o->ringv > 0.004) {
            shape_path(cr, c, rot, cx, cy, rr);
            double frac = o->ringv > 1.0 ? 1.0 : o->ringv;
            if (frac < 0.999) {
                double dash[2] = { len * frac, len * 2.0 };
                cairo_set_dash(cr, dash, 2, 0.0);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            }
            cairo_set_source_rgba(cr, ring[0], ring[1], ring[2], ring[3]);
            cairo_stroke(cr);
            cairo_set_dash(cr, NULL, 0, 0.0);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        }
    }

    /* 5. the rim. */
    if (c->border_width > 0.0) {
        shape_path(cr, c, rot, cx, cy, R - c->border_width / 2.0);
        cairo_set_line_width(cr, c->border_width);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_set_source_rgba(cr, border[0], border[1], border[2], border[3]);
        cairo_stroke(cr);
    }

    /* 6. the number. Sized to the orb, then shrunk if it would not fit — a
     * custom command can print more than "12%". */
    if (o->text[0]) {
        PangoLayout *lay = pango_cairo_create_layout(cr);
        PangoFontDescription *desc = pango_font_description_from_string(c->font);
        double px = c->size * 0.24;
        pango_font_description_set_absolute_size(desc, px * PANGO_SCALE);
        pango_layout_set_font_description(lay, desc);
        pango_layout_set_text(lay, o->text, -1);
        int tw, th;
        pango_layout_get_pixel_size(lay, &tw, &th);
        double room_w = rin * 1.5;
        if (tw > room_w && tw > 0) {
            px *= room_w / tw;
            pango_font_description_set_absolute_size(desc, px * PANGO_SCALE);
            pango_layout_set_font_description(lay, desc);
            pango_layout_get_pixel_size(lay, &tw, &th);
        }
        pango_font_description_free(desc);
        cairo_move_to(cr, cx - tw / 2.0, cy - th / 2.0);
        cairo_set_source_rgba(cr, text[0], text[1], text[2], text[3]);
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
    }
}

/* ── motion ──────────────────────────────────────────────────────────── */

static void move(FwmOrb *o, const OrbConfig *c, double dt, const struct wlr_box *area,
                 int total) {
    double minx = area->x, maxx = area->x + area->width - total;
    double miny = area->y + TRAY_BOTTOM, maxy = area->y + area->height - total;
    if (maxx < minx) maxx = minx;
    if (maxy < miny) maxy = miny;

    /* Moved to another monitor, or this one changed size: where it was is
     * meaningless there, and clamping would pin it to a corner. */
    if (o->placed && memcmp(&o->area, area, sizeof(*area)) != 0) o->placed = 0;
    o->area = *area;

    if (!o->placed) {
        o->x = minx + (maxx - minx) * 0.72;
        o->y = miny + (maxy - miny) * 0.30;
        o->vx = c->speed * cos(0.6);
        o->vy = c->speed * sin(0.6);
        o->placed = 1;
    }

    o->prev_vx = o->vx;
    if (c->drift) {
        o->vy += c->gravity * dt;
        o->x += o->vx * dt;
        o->y += o->vy * dt;
        /* Weightless it loses nothing to a wall: a drifting object that
         * slowed to a stop would be a still one, which is another option. */
        double rest = c->gravity != 0.0 ? c->bounce : 1.0;
        if (o->x < minx) { o->x = minx; o->vx =  fabs(o->vx) * rest; }
        if (o->x > maxx) { o->x = maxx; o->vx = -fabs(o->vx) * rest; }
        if (o->y < miny) { o->y = miny; o->vy =  fabs(o->vy) * rest; }
        if (o->y > maxy) { o->y = maxy; o->vy = -fabs(o->vy) * rest; }
        if (c->gravity == 0.0) {
            double m = hypot(o->vx, o->vy);
            if (c->speed <= 0.0) { o->vx = o->vy = 0.0; }
            else if (m < 1e-3)   { o->vx = c->speed; o->vy = 0.0; }
            else { o->vx *= c->speed / m; o->vy *= c->speed / m; }
        }
    } else {
        o->vx = o->vy = 0.0;
        if (o->x < minx) o->x = minx;
        if (o->x > maxx) o->x = maxx;
        if (o->y < miny) o->y = miny;
        if (o->y > maxy) o->y = maxy;
    }

    /* A knock tips the liquid: the sideways change of speed is an impulse on a
     * damped spring, so a bounce sloshes and a steady drift leaves it level. */
    const double w0 = 7.0, zeta = 0.25;
    o->tilt_v += -(o->vx - o->prev_vx) * 0.02 * c->slosh;
    o->tilt_v += (-w0 * w0 * o->tilt - 2.0 * zeta * w0 * o->tilt_v) * dt;
    o->tilt += o->tilt_v * dt;
    if (o->tilt >  0.6) o->tilt =  0.6;
    if (o->tilt < -0.6) o->tilt = -0.6;
}

static double ease(double v, double target, double dt, int *moving) {
    if (target < 0.0) target = 0.0;
    double nv = v + (target - v) * (1.0 - exp(-dt * 5.0));
    if (fabs(nv - target) < 0.002) nv = target;
    else *moving = 1;
    return nv;
}

void orb_tick(FwmOrb *o, const OrbConfig *cfg, double dt_raw, const struct wlr_box *area,
              const char *output) {
    if (!o || !cfg || !area) return;

    /* A reload that changed what the slots read: rewire the sensors. */
    Sensors now;
    sensors_of(cfg, &now);
    if (memcmp(&now, &o->sensors, sizeof(now)) != 0) {
        o->sensors = now;
        StatsConfig sc;
        stats_config_of(&now, &sc);
        stats_reconfigure(o->stats, &sc);
    }
    stats_tick(o->stats, dt_raw);

    /* A frame, never more: after the idle heartbeat the first tick carries
     * 200 ms and the orb would jump across the screen. */
    double dt = dt_raw > FRAME_DT ? FRAME_DT : dt_raw;
    if (dt < 0.0) dt = 0.0;

    int total = (int)ceil(cfg->size + 2.0 * GLOW_PAD);
    if (!o->buf || o->buf_px != total) {
        if (o->buf) cairo_overlay_destroy(o->buf);
        o->buf = cairo_overlay_create(o->parent, total, total);
        o->buf_px = total;
        o->painted = false;
        if (!o->buf) return;
    }

    move(o, cfg, dt, area, total);
    o->phase += cfg->wave_speed * 2.0 * M_PI * dt;
    o->rot += cfg->spin * M_PI / 180.0 * dt;

    Paint p = { o, cfg, theme_get_output(output),
                share_of(o, cfg->fill) >= 0.0, share_of(o, cfg->ring) >= 0.0,
                share_of(o, cfg->glow) >= 0.0,
                o->x - floor(o->x), o->y - floor(o->y) };

    int settling = 0;
    o->lvl   = ease(o->lvl,   share_of(o, cfg->fill),  dt, &settling);
    o->ringv = ease(o->ringv, share_of(o, cfg->ring),  dt, &settling);
    o->glowv = ease(o->glowv, share_of(o, cfg->glow),  dt, &settling);

    const StatsItem *ci = find_item(o, cfg->center);
    char text[16] = "";
    if (ci) {
        size_t n = 0;
        while (n < sizeof(text) - 1 && ci->value[n] && ci->value[n] != '\n') n++;
        memcpy(text, ci->value, n);
        text[n] = '\0';
    }
    snprintf(o->text, sizeof(o->text), "%s", text);

    wlr_scene_node_set_position(&o->buf->node, (int)floor(o->x), (int)floor(o->y));
    wlr_scene_buffer_set_opacity(o->buf, (float)cfg->opacity);

    int tipped = fabs(o->tilt) > 0.002 || fabs(o->tilt_v) > 0.01;
    int waving = p.has_fill && cfg->wave_speed > 0.0;
    int travelling = cfg->drift && (cfg->speed > 0.0 || cfg->gravity != 0.0);
    o->animating = settling || tipped || waving || travelling || cfg->spin != 0.0;

    unsigned gen = theme_generation();
    bool same = o->painted && memcmp(&o->drawn_cfg, cfg, sizeof(*cfg)) == 0 &&
                strcmp(o->drawn_text, o->text) == 0 && o->drawn_theme == gen &&
                strcmp(o->drawn_output, output ? output : "") == 0;
    if (same && !o->animating) return;

    cairo_overlay_update(o->buf, paint_orb, &p);
    memcpy(&o->drawn_cfg, cfg, sizeof(*cfg));
    snprintf(o->drawn_text, sizeof(o->drawn_text), "%s", o->text);
    o->drawn_theme = gen;
    snprintf(o->drawn_output, sizeof(o->drawn_output), "%s", output ? output : "");
    o->painted = true;
}
