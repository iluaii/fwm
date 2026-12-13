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

#ifndef FWM_WPTRANS_H
#define FWM_WPTRANS_H

#include <stdbool.h>

#include "config.h"

struct FwmServer;
struct FwmWallpaper;
struct wlr_scene_tree;

/* The change from one wallpaper to the next, drawn by a shader.
 *
 * Both sets are composited into pictures of their own (wallpaper_compose) and
 * one screen-sized node over them shows the shader's mix of the two until it
 * is over; the sets themselves are hidden meanwhile. Every effect takes the
 * new palette's accent and reads the pictures themselves, so the same effect
 * looks different on every pair of images.
 *
 * GLES2 only. Where it cannot run — another renderer, a shader that would not
 * build, a set without its GPU copy after a reset — create answers NULL and
 * the caller falls back on the plain cross-fade. */
typedef struct FwmWpTrans FwmWpTrans;

/* A configured WALLPAPER_TRANSITION_* to the effect to run: "random" draws one
 * of the shader effects, never the same twice in a row. */
int wptrans_resolve(int configured);

/* `ox, oy`: where the effect starts from, in the screen's own pixels (the
 * pointer, or the middle). `accent`: the new palette's, RGB 0..1. */
FwmWpTrans *wptrans_create(struct FwmServer *server, struct wlr_scene_tree *parent,
                           int w, int h, int effect, double ms,
                           double ox, double oy, const double accent[3]);

/* Where the screen is in the layout. */
void wptrans_place(FwmWpTrans *t, int x, int y);

/* Advance by `dt` seconds and draw a frame of `from` turning into `to`.
 * 1: still running. 0: over — the caller shows `to` and destroys this.
 * -1: could not draw; the caller treats it as over. */
int wptrans_frame(FwmWpTrans *t, struct FwmWallpaper *from, struct FwmWallpaper *to,
                  double dt);

void wptrans_destroy(FwmWpTrans *t);

/* Forget the program: its context is gone (GPU reset, shutdown). */
void wptrans_gl_finish(void);

#endif /* FWM_WPTRANS_H */
