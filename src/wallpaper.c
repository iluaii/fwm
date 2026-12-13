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

#include "wallpaper.h"
#include "video.h"
#include "wpgen.h"
#include "ui/cairo_overlay.h"

#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <strings.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>

/* `fit = "pan"` with no explicit zoom pans ONLY images wide enough to stick
 * out past the screen on their own, at native scale with nothing cropped.
 *
 * Anything narrower can only be made to travel by zooming in, which pushes the
 * height past the screen and eats the composition — for an image near the
 * screen's own aspect that costs 25-40% of the height for a few hundred px of
 * movement, which reads as "the picture is barely there". That trade is the
 * user's to make per wallpaper, via [[wallpaper]] pan_crop (or zoom for exact
 * control), so the default budget is zero. */
/* Decode margin over the drawn size: FILTER_BEST does the final, high-quality
 * step, so the cheap in-decode scale never has to be the last word. */
#define WALLPAPER_OVERSAMPLE 2.0
#define PAN_MIN_TRAVEL  24    /* below this, movement is not worth any crop */

/* Runtime layer. `slack` (= buffer_width - screen_width) is how far the layer can
 * scroll left before its right edge would enter view; `wallpaper_update` clamps
 * the camera-driven shift to it so an edge is never exposed. Only "pan" layers
 * have non-zero factor/slack; "cover"/"contain" are static (screen-sized). */
struct WallpaperRT {
    struct wlr_scene_buffer *buffer;
    int slack;
    int shift;       /* how far into the slack the camera has it, px */

    /* The full picture on the GPU, for the transitions to draw from: the
     * buffer itself cannot be, its pixels are freed once the scene has them.
     * NULL for a video layer (its buffer is live) and after a GPU reset. */
    struct wlr_texture *tex;
    FwmVideo *video; /* non-NULL for a "video" layer; owns `buffer` */

    /* A downscaled duplicate of the layer, kept off-screen for the desktop
     * strip to draw its cards from. It exists because `buffer` cannot be
     * re-used as a picture: the scene drops its reference the moment it has
     * uploaded a texture, and cairo_overlay_make_static then frees the pixels,
     * so by the time anyone asks there is nothing left to draw from — which is
     * exactly how the strip ended up with ten grey cards.
     *
     * Never enabled and never made static: an overlay the scene has drawn is
     * an overlay whose buffer has been taken. A video layer needs none of this
     * — it is re-blitted every frame, so its own buffer is always live — and
     * points `card` straight at it with a scale of 1. */
    struct wlr_scene_buffer *card;
    double card_k;

    /* The card as a texture, kept between the callers that ask for one. See
     * wallpaper_layer_texture: the card is CPU-side, so every import is an
     * upload of the whole picture, and the lens asks for it every frame. The
     * buffer is locked for as long as we hold a texture of it, so the pointer
     * we compare against cannot become a different buffer at the same
     * address. */
    struct wlr_texture *card_tex;
    struct wlr_buffer  *card_tex_buf;
};

/* Resolution of that copy, as a fraction of the real layer. The strip never
 * shows a card larger than about half the screen, and the full-width pan buffer
 * it is copied from is tens of megabytes. */
#define WALLPAPER_CARD_SCALE 0.5

/* A video layer either declares fit = "video" or just points at a file with a
 * video extension, so the picker (which only sets a path) can hand us one too. */
static bool is_video_layer(const WallpaperLayer *layer) {
    if (layer->fit == WALLPAPER_FIT_VIDEO) return true;
    const char *dot = strrchr(layer->path, '.');
    if (!dot) return false;
    static const char *exts[] = { "mp4", "mkv", "webm", "mov", "m4v", "avi", NULL };
    for (int i = 0; exts[i]; i++)
        if (strcasecmp(dot + 1, exts[i]) == 0) return true;
    return false;
}

struct FwmWallpaper {
    struct WallpaperRT *layers;
    int count;
    int pan_range; /* camera_x span mapped to a full-slack traversal (all desktops) */
    /* The monitor this set belongs to. Kept because a panning layer's buffer is
     * WIDER than that, and the difference is what has to be cropped away rather
     * than left hanging over the neighbouring screen — see wallpaper_update. */
    int screen_w, screen_h;
    /* Where this set sits in layout coordinates. A wallpaper belongs to one
     * monitor, and the layers are built from 0,0 like everything screen-sized,
     * so the monitor's own position is added here on the way to the scene. */
    int origin_x, origin_y;

    /* Cross-fade in, used when the picker swaps wallpapers at runtime: the
     * outgoing set stays on screen underneath until this reaches 1. */
    int    fading;
    double fade_t, fade_ms;
};

struct DrawCtx {
    cairo_surface_t *img;
    int contain;  /* 1: fit whole image inside; 0: cover (fill+crop) */
    double scale; /* > 0: uniform aspect-true scale (pan layers); 0: cover/contain */
};

/* Load any gdk-pixbuf-supported format (PNG/JPEG/WebP/…) into a premultiplied
 * ARGB32 cairo surface. Returns NULL on failure. */
/* Decode `path`, scaled down to fit max_w x max_h (aspect preserved). Pass 0
 * for either to decode at native size. Scaling during the decode is what keeps
 * a big wallpaper cheap: gdk-pixbuf hands JPEG a DCT-scale hint instead of
 * expanding every pixel just so cairo can throw most of them away. */
static cairo_surface_t *load_image(const char *path, int max_w, int max_h) {
    GError *err = NULL;
    GdkPixbuf *pb = (max_w > 0 && max_h > 0)
        ? gdk_pixbuf_new_from_file_at_scale(path, max_w, max_h, TRUE, &err)
        : gdk_pixbuf_new_from_file(path, &err);
    if (!pb) {
        fprintf(stderr, "fwm wallpaper: cannot load '%s': %s\n",
                path, err ? err->message : "unknown error");
        if (err) g_error_free(err);
        return NULL;
    }

    int w = gdk_pixbuf_get_width(pb);
    int h = gdk_pixbuf_get_height(pb);
    int nch = gdk_pixbuf_get_n_channels(pb);
    int sstride = gdk_pixbuf_get_rowstride(pb);
    int has_alpha = gdk_pixbuf_get_has_alpha(pb);
    const guchar *src = gdk_pixbuf_get_pixels(pb);

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        g_object_unref(pb);
        return NULL;
    }

    unsigned char *dst = cairo_image_surface_get_data(surf);
    int dstride = cairo_image_surface_get_stride(surf);

    // gdk-pixbuf is non-premultiplied R,G,B[,A]; cairo ARGB32 is premultiplied
    // native-endian 0xAARRGGBB. Convert per pixel.
    for (int y = 0; y < h; y++) {
        const guchar *s = src + (size_t)y * sstride;
        uint32_t *d = (uint32_t *)(dst + (size_t)y * dstride);
        for (int x = 0; x < w; x++) {
            uint32_t r = s[0], g = s[1], b = s[2];
            uint32_t a = has_alpha ? s[3] : 255;
            if (a != 255) {
                r = r * a / 255;
                g = g * a / 255;
                b = b * a / 255;
            }
            d[x] = (a << 24) | (r << 16) | (g << 8) | b;
            s += nch;
        }
    }

    cairo_surface_mark_dirty(surf);
    g_object_unref(pb);
    return surf;
}

static void draw_layer(cairo_t *cr, int w, int h, void *user) {
    struct DrawCtx *ctx = user;
    int iw = cairo_image_surface_get_width(ctx->img);
    int ih = cairo_image_surface_get_height(ctx->img);
    if (iw <= 0 || ih <= 0) return;

    double s, tx, ty;
    if (ctx->scale > 0.0) {
        // Pan layer: one aspect-true scale chosen so the image height exactly
        // matches the buffer height — never the cover math, which either
        // stretched short images or drew tall ones unscaled (1:1 crop band).
        s = ctx->scale;
        tx = 0.0;
        ty = 0.0;
    } else {
        double sx = (double)w / iw;
        double sy = (double)h / ih;
        // cover -> max (fill, crop); contain -> min (whole image fits, letterboxed)
        s = ctx->contain ? (sx < sy ? sx : sy) : (sx > sy ? sx : sy);
        tx = (w - iw * s) / 2.0;
        ty = (h - ih * s) / 2.0;
    }

    cairo_save(cr);
    cairo_translate(cr, tx, ty);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, ctx->img, 0, 0);
    // One-time render into a static buffer: spend on quality — but only where
    // quality is what is being bought, because BEST is expensive enough to be
    // felt at start.
    //
    // It earns its cost on a STRONG downscale, which is where bilinear samples
    // four pixels out of the sixteen it should and the image goes to gravel.
    // Halving does not: 2x2 is exactly what bilinear averages, so the strip's
    // cards come out the same and arrive sooner. Nor does magnifying, where it
    // is the wrong tool twice over — there is no detail in an upscale to
    // reconstruct, and it is ruinously slow.
    //
    // Measured on the generated set at 1080p, one scale for all six draws:
    // 560ms with BEST throughout against 130ms with this. The 4K path, which
    // magnifies, went from 1.4s to 0.2s.
    cairo_pattern_set_filter(cairo_get_source(cr),
                             s < 0.5 ? CAIRO_FILTER_BEST : CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
}

/* Mount one finished picture as a layer: the scene buffer the screen shows,
 * the small copy the desktop strip draws its cards from, and the slack that
 * makes it travel.
 *
 * Only the generator comes through here. The decoded-image path does the same
 * three things inline, because there the size of the buffer is an answer the
 * fit maths has just worked out from the file, and it needs every intermediate
 * of that answer — scale, contain, the crop it settled for — to draw with. */
static void mount_layer(FwmWallpaper *wp, struct wlr_scene_tree *parent,
                        cairo_surface_t *img, double scale,
                        int buf_w, int screen_w, int screen_h,
                        struct wlr_renderer *renderer) {
    struct wlr_scene_buffer *buf = cairo_overlay_create(parent, buf_w, screen_h);
    if (!buf) return;

    /* One uniform scale, and on anything up to about 1080p it is 1: the
     * generator was asked for exactly this size, so unlike a photograph there
     * is nothing to fit and nothing to crop. Above the pixel budget it drew
     * smaller and this is the way back up (wpgen_render_scale). */
    struct DrawCtx ctx = { .img = img, .contain = 0, .scale = scale };
    cairo_overlay_update(buf, draw_layer, &ctx);
    struct wlr_texture *tex = renderer
        ? wlr_texture_from_buffer(renderer, cairo_overlay_buffer(buf)) : NULL;
    cairo_overlay_make_static(buf);

    /* The node covers exactly one screen however wide its buffer is; which
     * screenful is showing is the source box wallpaper_update sets. */
    if (buf_w > screen_w)
        wlr_scene_buffer_set_dest_size(buf, screen_w, screen_h);

    int idx = wp->count++;
    wp->layers[idx].buffer = buf;
    wp->layers[idx].slack  = buf_w - screen_w;
    wp->layers[idx].tex    = tex;

    int tw = (int)lround(buf_w * WALLPAPER_CARD_SCALE);
    int th = (int)lround(screen_h * WALLPAPER_CARD_SCALE);
    struct wlr_scene_buffer *card = cairo_overlay_create(parent, tw, th);
    if (card) {
        struct DrawCtx cctx = { .img = img, .contain = 0,
                                .scale = scale * WALLPAPER_CARD_SCALE };
        cairo_overlay_update(card, draw_layer, &cctx);
        wlr_scene_node_set_enabled(&card->node, false);
        wp->layers[idx].card   = card;
        wp->layers[idx].card_k = WALLPAPER_CARD_SCALE;
    }
    wlr_scene_node_set_position(&buf->node, 0, 0);
}

/* The wallpaper fwm draws when the config names none.
 *
 * Not a fallback in the apologetic sense: a compositor whose first frame is
 * black looks broken rather than empty, and this is a whole landscape, panning
 * over the desktops like any [[wallpaper]] set. What it is not is a DEFAULT
 * that overrides anything — one [[wallpaper]] block, or one image chosen in the
 * picker, and this never runs. See wpgen.h for why it is generated instead of
 * shipped, and why it is drawn on the CPU. */
static FwmWallpaper *build_generated(struct wlr_scene_tree *parent, const FwmConfig *cfg,
                                     int screen_w, int screen_h,
                                     struct wlr_renderer *renderer) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    WpgenWorld world;
    wpgen_world(cfg, &world);

    FwmWallpaper *wp = calloc(1, sizeof(*wp));
    if (!wp) return NULL;
    wp->layers = calloc(world.count, sizeof(struct WallpaperRT));
    if (!wp->layers) { free(wp); return NULL; }
    wp->pan_range = 9 * screen_w;
    wp->screen_w  = screen_w;
    wp->screen_h  = screen_h;

    /* One scale for every layer, or they would not line up: the ranges are all
     * measured against the same screen. */
    double k = wpgen_render_scale(screen_w, screen_h);
    int gen_h = (int)lround(screen_h * k);
    int gen_sw = (int)lround(screen_w * k);
    if (gen_h < 1) gen_h = 1;
    if (gen_sw < 1) gen_sw = 1;

    for (int i = 0; i < world.count; i++) {
        int buf_w = wpgen_layer_width(&world, i, screen_w);
        int gen_w = (int)lround(buf_w * k);
        if (gen_w < 1) gen_w = 1;
        cairo_surface_t *img = wpgen_layer(&world, i, gen_w, gen_h, gen_sw);
        if (!img) continue;
        /* The larger of the two ratios, never the nominal 1/k: rounding three
         * sizes independently can leave the scaled picture a pixel short of
         * the buffer, and a pixel short on a wallpaper is a transparent line
         * down the edge of the screen. Overdrawing is clipped and free. */
        double sx = (double)buf_w / gen_w, sy = (double)screen_h / gen_h;
        mount_layer(wp, parent, img, sx > sy ? sx : sy, buf_w, screen_w, screen_h,
                    renderer);
        cairo_surface_destroy(img);
    }

    if (wp->count == 0) {
        free(wp->layers);
        free(wp);
        return NULL;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);

    /* Said out loud, with the seed: it is the only record there is. Nothing
     * writes it down, so a landscape worth keeping can at least be read out of
     * the log before the next login draws another one. And with the cost,
     * because this is work done at start that a black background did not do —
     * if a machine ever makes it slow, this is the line that says so. */
    wlr_log(WLR_INFO, "wallpaper: generated horizon, seed %016llx, %d layers on "
            "%dx%d%s in %.0f ms", (unsigned long long)world.seed, wp->count,
            screen_w, screen_h,
            k < 1.0 ? " (drawn small and scaled up: over the pixel budget)" : "",
            (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
    return wp;
}

/* One layer of a set being built: what the fit maths decided, and the two
 * pictures drawn from it. Everything here is plain memory, so the whole of it
 * can be made on a worker and handed to the compositor's thread to mount. */
struct PrepLayer {
    WallpaperLayer layer;      /* a copy: the config may be reloaded meanwhile */
    int cfg_index;             /* for the log */
    bool video;                /* mounted by video_create, nothing drawn here */
    cairo_surface_t *pic;      /* buf_w x screen_h, ready to show */
    cairo_surface_t *card;     /* the strip's half-size copy */
    int buf_w;
    char note[200];            /* the log line, said on the compositor's thread */
};

struct WallpaperPrep {
    int screen_w, screen_h;
    int count;
    struct PrepLayer *layers;
};

WallpaperPrep *wallpaper_prep_new(const FwmConfig *cfg, const char *output,
                                  int screen_w, int screen_h) {
    if (!cfg || cfg->wallpaper_count <= 0 || screen_w <= 0 || screen_h <= 0)
        return NULL;
    WallpaperPrep *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->layers = calloc(cfg->wallpaper_count, sizeof(*p->layers));
    if (!p->layers) { free(p); return NULL; }
    p->screen_w = screen_w;
    p->screen_h = screen_h;
    for (int i = 0; i < cfg->wallpaper_count; i++) {
        const WallpaperLayer *layer = &cfg->wallpapers[i];
        // Somebody else's monitor. Each screen builds its own set out of the
        // layers that are for it, so a layer naming another output is simply
        // not part of this one — see config_wallpaper_on_output.
        if (!config_wallpaper_on_output(cfg, layer, output)) continue;
        wlr_log(WLR_DEBUG, "wallpaper %s: layer %d is '%s'",
                output ? output : "(unnamed)", i, layer->path);
        struct PrepLayer *pl = &p->layers[p->count++];
        pl->layer = *layer;
        pl->cfg_index = i;
        pl->video = is_video_layer(layer);
    }
    return p;
}

/* Blit a finished picture 1:1. SOURCE, not OVER: the overlay was just cleared,
 * and a copy is all this is. */
static void draw_surface(cairo_t *cr, int w, int h, void *user) {
    (void)w; (void)h;
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(cr, (cairo_surface_t *)user, 0, 0);
    cairo_paint(cr);
}

static cairo_surface_t *draw_picture(int w, int h, struct DrawCtx *ctx) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return NULL;
    }
    cairo_t *cr = cairo_create(s);
    draw_layer(cr, w, h, ctx);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

/* The decode and the draw: everything slow about a wallpaper, and nothing that
 * touches the compositor. Measured on 3500x2300 PNGs: ~190 ms of decode and as
 * much again of FILTER_BEST per layer — on the compositor's own thread that
 * was a second or two of frozen session every time a wallpaper was picked. */
static void prep_layer(struct PrepLayer *pl, int screen_w, int screen_h) {
    const WallpaperLayer *layer = &pl->layer;
    int i = pl->cfg_index;

    // Header only. The fit maths below needs the dimensions, but decoding
    // at native size just to discard most of the pixels is what made
    // applying a large wallpaper take seconds on a slow machine.
    int iw = 0, ih = 0;
    if (!gdk_pixbuf_get_file_info(layer->path, &iw, &ih) || iw <= 0 || ih <= 0) {
        fprintf(stderr, "fwm wallpaper: cannot read '%s'\n", layer->path);
        return;
    }

    int buf_w = screen_w;   // buffer width (>= screen_w); slack = buf_w - screen_w
    int contain = 0;        // draw mode passed to draw_layer
    double scale = 0.0;     // > 0: uniform pan scale for draw_layer

    switch (layer->fit) {
    case WALLPAPER_FIT_CONTAIN:
        contain = 1;                 // whole image, letterboxed, no pan
        break;
    case WALLPAPER_FIT_PAN:
        // Walkable background. The buffer is wider than the screen and the
        // overhang is the pan travel.
        if (layer->zoom > 0.0) {
            // Explicit zoom always wins: the user asked for exactly this
            // much travel and accepted the upscale that comes with it.
            buf_w = (int)lround(screen_w * layer->zoom);
            if (buf_w < screen_w) buf_w = screen_w;
        } else if (ih > 0) {
            // Auto. Fitting to screen height keeps the image at native
            // scale, which is sharpest — but only wide images stick out
            // past the screen that way. A 4:3-ish image fitted to a 16:9
            // screen ends up NARROWER than the screen, and panning it was
            // silently dropped, which just reads as "parallax is broken".
            // So: pan at native scale when the image is wide enough,
            // otherwise zoom in just enough to buy some travel, capped by
            // an upscale budget so it never turns to mush.
            double fit_scale = (double)screen_h / ih;
            int fitted_w = (int)lround(iw * fit_scale);

            if (fitted_w >= screen_w + PAN_MIN_TRAVEL) {
                buf_w = fitted_w;
                scale = fit_scale;   // native size, nothing cropped
            } else if (layer->pan_crop > 0.0) {
                // Opted in: spend exactly the configured slice of height
                // and take whatever travel it buys.
                double max_scale = fit_scale / (1.0 - layer->pan_crop);
                buf_w = (int)lround(iw * max_scale);
                scale = 0.0;         // cover semantics fill the wider buffer
                if (buf_w < screen_w + PAN_MIN_TRAVEL) {
                    buf_w = screen_w;
                    snprintf(pl->note, sizeof(pl->note),
                             "wallpaper layer %d: pan_crop %.2f still buys no "
                             "travel for %dx%d on %dx%d — static fill",
                             i + 1, layer->pan_crop, iw, ih, screen_w, screen_h);
                }
            } else {
                // Not wide enough to pan and no crop allowed: show it whole
                // and still. Cropping it uninvited is what made the last
                // version unusable.
                buf_w = screen_w;
                scale = 0.0;
                snprintf(pl->note, sizeof(pl->note),
                         "wallpaper layer %d: %dx%d is not wide enough to pan "
                         "on %dx%d — static fill (set pan_crop or zoom to trade "
                         "height for travel)", i + 1, iw, ih, screen_w, screen_h);
            }
        }
        break;
    case WALLPAPER_FIT_COVER:
    default:
        break;                       // fill screen, crop overflow, static
    }

    // Decode only what the buffer will actually show, with an oversample
    // margin so draw_layer's FILTER_BEST still has detail to resample from.
    // Clamped to native: upscaling here would just burn memory.
    double sx = (double)buf_w / iw, sy = (double)screen_h / ih;
    double draw_s = scale > 0.0 ? scale
                  : contain    ? (sx < sy ? sx : sy)
                               : (sx > sy ? sx : sy);
    int dec_w = (int)lround(iw * draw_s * WALLPAPER_OVERSAMPLE);
    int dec_h = (int)lround(ih * draw_s * WALLPAPER_OVERSAMPLE);
    if (dec_w >= iw || dec_h >= ih) { dec_w = 0; dec_h = 0; }  /* native */

    cairo_surface_t *img = load_image(layer->path, dec_w, dec_h);
    if (!img) return;

    // The pan scale was derived from the file's native height; rebase it on
    // what we actually decoded, or the layer draws at a fraction of size.
    int ah = cairo_image_surface_get_height(img);
    if (scale > 0.0 && ah > 0) scale = (double)screen_h / ah;

    struct DrawCtx ctx = { .img = img, .contain = contain, .scale = scale };
    pl->pic = draw_picture(buf_w, screen_h, &ctx);
    pl->buf_w = buf_w;

    /* The strip's copy, drawn from the image still in hand — decoding it again
     * later would cost a stall on the frame the strip opens. */
    int tw = (int)lround(buf_w * WALLPAPER_CARD_SCALE);
    int th = (int)lround(screen_h * WALLPAPER_CARD_SCALE);
    struct DrawCtx cctx = { .img = img, .contain = contain,
                            .scale = scale > 0.0 ? scale * WALLPAPER_CARD_SCALE : 0.0 };
    if (pl->pic && tw > 0 && th > 0) pl->card = draw_picture(tw, th, &cctx);

    if (pl->pic && !pl->note[0])
        snprintf(pl->note, sizeof(pl->note),
                 "wallpaper layer %d: buffer %dpx, pan travel %dpx, height cropped %.0f%%",
                 i + 1, buf_w, buf_w - screen_w,
                 100.0 * (scale > 0.0 ? 0.0
                          : 1.0 - (double)screen_h / ((double)ih * buf_w / iw)));
    cairo_surface_destroy(img);
}

void wallpaper_prep_run(WallpaperPrep *p) {
    if (!p) return;
    for (int i = 0; i < p->count; i++)
        if (!p->layers[i].video) prep_layer(&p->layers[i], p->screen_w, p->screen_h);
}

void wallpaper_prep_free(WallpaperPrep *p) {
    if (!p) return;
    for (int i = 0; i < p->count; i++) {
        if (p->layers[i].pic)  cairo_surface_destroy(p->layers[i].pic);
        if (p->layers[i].card) cairo_surface_destroy(p->layers[i].card);
    }
    free(p->layers);
    free(p);
}

FwmWallpaper *wallpaper_prep_mount(WallpaperPrep *p, struct wlr_scene_tree *parent,
                                   struct wlr_renderer *renderer) {
    if (!p || !parent || p->count <= 0) return NULL;
    int screen_w = p->screen_w, screen_h = p->screen_h;

    FwmWallpaper *wp = calloc(1, sizeof(*wp));
    if (!wp) return NULL;
    wp->layers = calloc(p->count, sizeof(struct WallpaperRT));
    if (!wp->layers) { free(wp); return NULL; }
    // The compositor has 10 desktops (camera 0 .. 9*screen_w); map that whole
    // span to a full-slack pan so a pan layer scrolls from its left edge on
    // desktop 0 to its right edge on the last desktop.
    wp->pan_range = 9 * screen_w;
    wp->screen_w  = screen_w;
    wp->screen_h  = screen_h;

    for (int i = 0; i < p->count; i++) {
        struct PrepLayer *pl = &p->layers[i];

        // Video layer: its own module owns the scene buffer and the decode
        // thread. It never pans (slack 0), so wallpaper_update leaves it put.
        if (pl->video) {
            FwmVideo *vid = video_create(parent, pl->layer.path, screen_w, screen_h,
                                         pl->layer.fps);
            if (!vid) continue;   // fell back: bad file, no stream — skip the layer
            int idx = wp->count++;
            wp->layers[idx].video  = vid;
            wp->layers[idx].buffer = video_scene_buffer(vid);
            wp->layers[idx].slack  = 0;
            wp->layers[idx].card   = wp->layers[idx].buffer;
            wp->layers[idx].card_k = 1.0;
            continue;
        }
        if (!pl->pic) continue;

        struct wlr_scene_buffer *buf = cairo_overlay_create(parent, pl->buf_w, screen_h);
        if (!buf) continue;
        cairo_overlay_update(buf, draw_surface, pl->pic);
        int idx = wp->count++;
        wp->layers[idx].buffer = buf;
        wp->layers[idx].slack  = pl->buf_w - screen_w;
        /* Our own copy on the GPU, before the pixels go: the transitions draw
         * the outgoing and the incoming picture themselves (wptrans.c). */
        if (renderer)
            wp->layers[idx].tex = wlr_texture_from_buffer(renderer, cairo_overlay_buffer(buf));
        // Layers never redraw (panning just moves the node): drop the
        // CPU-side pixels — a native-width pan buffer is tens of MB.
        cairo_overlay_make_static(buf);
        if (pl->buf_w > screen_w)
            wlr_scene_buffer_set_dest_size(buf, screen_w, screen_h);

        if (pl->card) {
            struct wlr_scene_buffer *card = cairo_overlay_create(
                parent, cairo_image_surface_get_width(pl->card),
                cairo_image_surface_get_height(pl->card));
            if (card) {
                cairo_overlay_update(card, draw_surface, pl->card);
                wlr_scene_node_set_enabled(&card->node, false);
                wp->layers[idx].card   = card;
                wp->layers[idx].card_k = WALLPAPER_CARD_SCALE;
            }
        }
        if (pl->note[0]) wlr_log(WLR_INFO, "%s", pl->note);
        wlr_scene_node_set_position(&buf->node, 0, 0);
    }

    if (wp->count == 0) {
        free(wp->layers);
        free(wp);
        return NULL;
    }
    return wp;
}

FwmWallpaper *wallpaper_create(struct wlr_scene_tree *parent, const FwmConfig *cfg,
                               const char *output, int screen_w, int screen_h,
                               struct wlr_renderer *renderer) {
    if (!parent || screen_w <= 0 || screen_h <= 0) return NULL;

    /* Nothing configured: draw one. Every monitor generates from the same
     * process seed, so two screens standing side by side show one landscape
     * and not two — and a hotplug rebuild redraws the same one, which is what
     * the world's screen-relative units in wpgen.h are for. */
    if (cfg->wallpaper_count <= 0) {
        if (!cfg->wallpaper_gen) return NULL;
        return build_generated(parent, cfg, screen_w, screen_h, renderer);
    }

    WallpaperPrep *p = wallpaper_prep_new(cfg, output, screen_w, screen_h);
    if (!p) return NULL;
    wallpaper_prep_run(p);
    FwmWallpaper *wp = wallpaper_prep_mount(p, parent, renderer);
    wallpaper_prep_free(p);
    return wp;
}

void wallpaper_set_origin(FwmWallpaper *wp, int x, int y) {
    if (!wp) return;
    wp->origin_x = x;
    wp->origin_y = y;
    for (int i = 0; i < wp->count; i++)
        wlr_scene_node_set_position(&wp->layers[i].buffer->node, x, y);
}

void wallpaper_update(FwmWallpaper *wp, int camera_x) {
    if (!wp || wp->pan_range <= 0) return;
    // Map the camera position across the whole desktop range to [0,1], so each
    // pan layer traverses its full slack evenly and reaches its right edge only
    // on the last desktop (no early, abrupt stop).
    double t = (double)camera_x / wp->pan_range;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;

    for (int i = 0; i < wp->count; i++) {
        struct WallpaperRT *l = &wp->layers[i];
        int shift = (int)lround(l->slack * t);
        l->shift = shift;

        /* Panned by CROPPING, not by sliding the node left.
         *
         * Sliding was right on one monitor and quietly wrong on two. A pan
         * layer's buffer is wider than the screen by its slack, the scene
         * clips a node to nothing but the layout, and a monitor draws whatever
         * overlaps its box — so the left screen's layers reached across the
         * seam and were painted on the right screen too, over the top of the
         * wallpaper that screen had built for itself. It was invisible for as
         * long as every layer happened to be screen-width: `cover` and
         * `contain` have no slack, and an image picked for a monitor with no
         * [[wallpaper]] block of its own is created as `cover`. The generated
         * horizon pans on every layer by construction, so it showed up at
         * once, and on the second monitor rather than the first because the
         * later-built set is the one on top.
         *
         * The node now stays on its own screen at its own size (dest_size, set
         * when the layer was built) and this picks which screenful of the
         * buffer is sampled. Same picture, same travel, nothing over the
         * seam — and less overdraw, since each output samples one screen
         * instead of the whole width. */
        if (l->slack > 0 && wp->screen_w > 0 && wp->screen_h > 0) {
            struct wlr_fbox src = {
                .x = shift, .y = 0,
                .width = wp->screen_w, .height = wp->screen_h,
            };
            wlr_scene_buffer_set_source_box(l->buffer, &src);
        }
        wlr_scene_node_set_position(&l->buffer->node, wp->origin_x, wp->origin_y);
    }
}

int wallpaper_layer_count(FwmWallpaper *wp) {
    return wp ? wp->count : 0;
}

struct wlr_buffer *wallpaper_layer_buffer(FwmWallpaper *wp, int i) {
    if (!wp || i < 0 || i >= wp->count) return NULL;
    return cairo_overlay_buffer(wp->layers[i].card);
}

struct wlr_texture *wallpaper_layer_texture(FwmWallpaper *wp, int i,
                                            struct wlr_renderer *renderer,
                                            bool *borrowed) {
    if (borrowed) *borrowed = false;
    if (!wp || i < 0 || i >= wp->count || !renderer) return NULL;
    struct wlr_buffer *src = cairo_overlay_buffer(wp->layers[i].card);
    if (!src) return NULL;

    /* A video layer's card changes under us; nothing to cache. */
    if (wp->layers[i].video) return wlr_texture_from_buffer(renderer, src);

    struct WallpaperRT *rt = &wp->layers[i];
    if (rt->card_tex && rt->card_tex_buf == src) {
        if (borrowed) *borrowed = true;
        return rt->card_tex;
    }
    if (rt->card_tex) {
        wlr_texture_destroy(rt->card_tex);
        rt->card_tex = NULL;
    }
    if (rt->card_tex_buf) {
        wlr_buffer_unlock(rt->card_tex_buf);
        rt->card_tex_buf = NULL;
    }
    struct wlr_texture *tex = wlr_texture_from_buffer(renderer, src);
    if (!tex) return NULL;
    rt->card_tex = tex;
    rt->card_tex_buf = src;
    wlr_buffer_lock(src);
    if (borrowed) *borrowed = true;
    return tex;
}

void wallpaper_layer_crop(FwmWallpaper *wp, int i, int camera_x,
                          int screen_w, int screen_h, struct wlr_fbox *out) {
    double k = 1.0;
    int shift = 0;
    if (wp && i >= 0 && i < wp->count) {
        k = wp->layers[i].card_k > 0.0 ? wp->layers[i].card_k : 1.0;
        if (wp->pan_range > 0) {
            double t = (double)camera_x / wp->pan_range;
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
            shift = (int)lround(wp->layers[i].slack * t);
        }
    }
    *out = (struct wlr_fbox){
        .x = shift * k, .y = 0,
        .width = screen_w * k, .height = screen_h * k,
    };

    /* Held inside the card, always.
     *
     * The screen this box is measured in is the CALLER's, and the card was
     * copied at the size of the monitor the wallpaper belongs to. The strip
     * asks in the size of the world — the largest monitor — so on any smaller
     * screen it asks for more card than there is, and a source box past the
     * end of a texture is an assertion inside wlroots, which is the session.
     * Two monitors of different sizes with a wallpaper on the smaller one was
     * enough: opening the strip there took the compositor down.
     *
     * Clamping is not a patch over the arithmetic, it IS the answer: the card
     * holds exactly one screen of that monitor's wallpaper, so "all of it" is
     * precisely what a card of that desktop should show. Where the two sizes
     * agree — one monitor, or the largest one — nothing changes. */
    struct wlr_buffer *b = wallpaper_layer_buffer(wp, i);
    if (b && b->width > 0 && b->height > 0) {
        if (out->width  > b->width)  out->width  = b->width;
        if (out->height > b->height) out->height = b->height;
        if (out->x + out->width  > b->width)  out->x = b->width  - out->width;
        if (out->y + out->height > b->height) out->y = b->height - out->height;
        if (out->x < 0) out->x = 0;
        if (out->y < 0) out->y = 0;
    }
}

void wallpaper_fade_in(FwmWallpaper *wp, double duration_ms) {
    if (!wp || duration_ms <= 0.0) return;
    wp->fading = 1;
    wp->fade_t = 0.0;
    wp->fade_ms = duration_ms;
    for (int i = 0; i < wp->count; i++) {
        wlr_scene_buffer_set_opacity(wp->layers[i].buffer, 0.0f);
    }
}

bool wallpaper_fade_tick(FwmWallpaper *wp, double dt) {
    if (!wp || !wp->fading) return false;
    wp->fade_t += dt * 1000.0 / wp->fade_ms;
    int done = wp->fade_t >= 1.0;
    if (done) wp->fade_t = 1.0;

    /* Smoothstep: no hard start or stop, which is what made the instant swap
     * feel like a cut. */
    double t = wp->fade_t;
    double e = t * t * (3.0 - 2.0 * t);
    for (int i = 0; i < wp->count; i++) {
        wlr_scene_buffer_set_opacity(wp->layers[i].buffer, (float)e);
    }
    if (done) wp->fading = 0;
    return done;
}

void wallpaper_present(FwmWallpaper *wp) {
    if (!wp) return;
    for (int i = 0; i < wp->count; i++) {
        if (wp->layers[i].video) video_present(wp->layers[i].video);
    }
}

void wallpaper_set_paused(FwmWallpaper *wp, bool paused) {
    if (!wp) return;
    for (int i = 0; i < wp->count; i++) {
        if (wp->layers[i].video) video_set_paused(wp->layers[i].video, paused);
    }
}

bool wallpaper_playing(FwmWallpaper *wp) {
    if (!wp) return false;
    for (int i = 0; i < wp->count; i++) {
        if (video_playing(wp->layers[i].video)) return true;
    }
    return false;
}

int wallpaper_video_interval_ms(FwmWallpaper *wp) {
    if (!wp) return 0;
    int best = 0; /* smallest interval (fastest layer) drives the timer */
    for (int i = 0; i < wp->count; i++) {
        int ms = video_interval_ms(wp->layers[i].video);
        if (ms > 0 && (best == 0 || ms < best)) best = ms;
    }
    return best;
}

void wallpaper_destroy(FwmWallpaper *wp) {
    if (!wp) return;
    for (int i = 0; i < wp->count; i++) {
        if (wp->layers[i].video) {
            /* Owns its scene buffer: tears the thread down and destroys it. */
            video_destroy(wp->layers[i].video);
        } else if (wp->layers[i].buffer) {
            cairo_overlay_destroy(wp->layers[i].buffer);
        }
        /* A video layer's card IS its buffer, and video_destroy took it. */
        if (wp->layers[i].card && !wp->layers[i].video)
            cairo_overlay_destroy(wp->layers[i].card);
        if (wp->layers[i].card_tex) wlr_texture_destroy(wp->layers[i].card_tex);
        if (wp->layers[i].card_tex_buf) wlr_buffer_unlock(wp->layers[i].card_tex_buf);
        if (wp->layers[i].tex) wlr_texture_destroy(wp->layers[i].tex);
    }
    free(wp->layers);
    free(wp);
}

/* Let go of the cached card textures because the renderer that owns them is
 * being replaced after a GPU reset (server_lifecycle.c).
 *
 * Only the GPU half goes. The cards themselves are cairo surfaces in ordinary
 * memory and survive untouched, so there is nothing to rebuild: the next
 * caller of wallpaper_layer_texture finds a NULL cache and uploads again, on
 * the new renderer, exactly as it does for a layer it has never drawn. */
void wallpaper_gpu_release(FwmWallpaper *wp) {
    if (!wp) return;
    for (int i = 0; i < wp->count; i++) {
        /* Not re-made: the pixels it came from are gone. A set without it
         * changes by a plain fade instead (wallpaper_compose says no). */
        if (wp->layers[i].tex) {
            wlr_texture_destroy(wp->layers[i].tex);
            wp->layers[i].tex = NULL;
        }
        if (wp->layers[i].card_tex) {
            wlr_texture_destroy(wp->layers[i].card_tex);
            wp->layers[i].card_tex = NULL;
        }
        if (wp->layers[i].card_tex_buf) {
            wlr_buffer_unlock(wp->layers[i].card_tex_buf);
            wp->layers[i].card_tex_buf = NULL;
        }
    }
}

void wallpaper_set_visible(FwmWallpaper *wp, bool visible) {
    if (!wp) return;
    for (int i = 0; i < wp->count; i++) {
        wlr_scene_node_set_enabled(&wp->layers[i].buffer->node, visible);
        /* A fade may have left it anywhere; shown means shown. */
        if (visible) wlr_scene_buffer_set_opacity(wp->layers[i].buffer, 1.0f);
    }
    if (visible) wp->fading = 0;
}

bool wallpaper_compose(FwmWallpaper *wp, struct wlr_renderer *renderer,
                       struct wlr_buffer *dst) {
    if (!wp || !renderer || !dst) return false;
    for (int i = 0; i < wp->count; i++)
        if (!wp->layers[i].video && !wp->layers[i].tex) return false;

    struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, dst, NULL);
    if (!pass) return false;
    /* Black under everything, as the screen is: a "contain" layer leaves bars. */
    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
        .box = { .x = 0, .y = 0, .width = dst->width, .height = dst->height },
        .color = { .r = 0, .g = 0, .b = 0, .a = 1 },
        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
    });
    for (int i = 0; i < wp->count; i++) {
        struct WallpaperRT *l = &wp->layers[i];
        struct wlr_texture *tex = l->tex;
        bool own = false;
        if (l->video) {
            struct wlr_buffer *b = cairo_overlay_buffer(l->buffer);
            tex = b ? wlr_texture_from_buffer(renderer, b) : NULL;
            own = true;
        }
        if (!tex) continue;
        struct wlr_fbox src = { 0 };
        if (l->slack > 0) {
            src = (struct wlr_fbox){ .x = l->shift, .y = 0,
                                     .width = wp->screen_w, .height = wp->screen_h };
            if (src.x + src.width > tex->width) src.x = tex->width - src.width;
            if (src.x < 0) src.x = 0;
        }
        wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
            .texture = tex,
            .src_box = src,
            .dst_box = { .x = 0, .y = 0, .width = dst->width, .height = dst->height },
            .filter_mode = WLR_SCALE_FILTER_BILINEAR,
            .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
        });
        if (own) wlr_texture_destroy(tex);
    }
    return wlr_render_pass_submit(pass);
}
