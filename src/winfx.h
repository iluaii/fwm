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

#ifndef FWM_WINFX_H
#define FWM_WINFX_H

#include <stdbool.h>

struct FwmServer;
struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_texture;

/* A window appearing or going, drawn by a shader ([decor] window_open,
 * window_close).
 *
 * One picture of the window goes in; one node, the window plus a margin on
 * every side for whatever the effect throws past its edges, comes out. The
 * caller decides what the picture is (a composited snapshot when a window
 * opens, the client's last buffer when it closes) and where the node sits.
 *
 * GLES2 only. Where it cannot run, create answers NULL and the caller falls
 * back on the fade. */
typedef struct FwmWinFx FwmWinFx;

/* A configured WINDOW_FX_* to the effect to run: "random" draws one of the
 * shader effects, never the same twice in a row; "cycle" takes them in turn.
 * `closing` keeps the two settings' rotations apart, so "cycle" on both does
 * not hand open and close alternate effects of one shared turn. */
int winfx_resolve(int configured, bool closing);

/* A `w` x `h` window. `accent`: RGB 0..1, the palette of the monitor it is on.
 * Nothing is shown until the first winfx_draw. */
FwmWinFx *winfx_create(struct FwmServer *server, struct wlr_scene_tree *parent,
                       int w, int h, int effect, bool closing, const double accent[3]);

/* The window's picture, `w` x `h`, premultiplied: draw into it (a snapshot)
 * before the first winfx_draw, and again whenever the window changes. */
struct wlr_buffer *winfx_picture(FwmWinFx *fx);

/* Fill the picture from a texture of the window's own size — the close path,
 * where the client's buffer is all that is left of it. */
bool winfx_picture_from(FwmWinFx *fx, struct wlr_texture *tex);

/* The slack on every side; the node goes at (-margin, -margin) from the window. */
int winfx_margin(const FwmWinFx *fx);
struct wlr_scene_buffer *winfx_node(FwmWinFx *fx);
int winfx_width(const FwmWinFx *fx);
int winfx_height(const FwmWinFx *fx);

/* Draw the frame `progress` (0..1) of the way through. False if it could not
 * be drawn, which the caller treats as the effect being over. */
bool winfx_draw(FwmWinFx *fx, double progress);

/* Takes the node with it. */
void winfx_destroy(FwmWinFx *fx);

/* Forget the program: its context is gone (GPU reset, shutdown). */
void winfx_gl_finish(void);

#endif /* FWM_WINFX_H */
