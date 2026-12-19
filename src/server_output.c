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

/* Outputs and the per-frame path: the animation step that runs immediately
 * before the scene is committed, plus output creation and teardown. Split out
 * of server.c; see server_internal.h. */
#include "bgkey.h"
#include "server.h"
#include "view.h"
#include "physics.h"
#include "bsp.h"
#include "theme.h"
#include "layer.h"
#include "lock.h"
#include "foreign.h"
#include "workspace.h"
#include "ipc.h"
#include "session.h"
#include <signal.h>
#include "ui/tray.h"
#include "ui/stats_menu.h"
#include "ui/hints.h"
#include "ui/errors.h"
#include "ui/welcome.h"
#include "ui/launcher.h"
#include "ui/cairo_overlay.h"
#include "wallpaper.h"
#include "grass.h"
#include "sidebar.h"
#include "orb.h"
#include "glass.h"
#include "star_draw.h"
#include "space_draw.h"
#include "wptrans.h"
#include "winfx.h"
#include "cava.h"
#include "expo.h"
#include "group.h"
#include "shadow.h"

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
#include <wlr/types/wlr_tearing_control_v1.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>
#include "server_internal.h"

static int test_action_cb(void *data) {
    FwmServer *server = data;
    if (server->test_action) {
        wlr_log(WLR_INFO, "FWM_TEST_ACTION: %s", server->test_action);
        /* The picker is the only way to set a wallpaper, and it takes a key. */
        if (strncmp(server->test_action, "set_wallpaper:", 14) == 0)
            server_set_wallpaper(server, server->test_action + 14);
        else
            server_dispatch_action(server, server->test_action);
        free(server->test_action);
        server->test_action = NULL;
    }
    return 0;
}

/* Purely visual animations advance HERE, immediately before the scene is
 * committed — NOT on the physics timer.
 *
 * The timer runs free at 60Hz while the output presents on its own vsync. Two
 * unsynchronised 60Hz clocks beat against each other: some presented frames
 * repeat the previous opacity step and others skip one, so a fade that is
 * perfectly even in the log arrives on screen visibly uneven ("the brightness
 * jumps"). Advancing from measured time at frame time gives every presented
 * frame a correctly timed value.
 *
 * Called once per output frame; a second output in the same instant sees
 * dt ~= 0 and changes nothing. */
/* How far a window rises into place as it opens. */
#define OPEN_RISE_PX 16.0

static void server_animate(FwmServer *server) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!server->last_anim.tv_sec && !server->last_anim.tv_nsec) {
        server->last_anim = now;
        return;
    }
    double dt = (double)(now.tv_sec - server->last_anim.tv_sec)
              + (double)(now.tv_nsec - server->last_anim.tv_nsec) / 1e9;
    if (dt <= 0.0) return;
    /* After a stall (VT switch, a big image decode) do not teleport every
     * animation to its end. */
    if (dt > 0.25) dt = 0.25;
    server->last_anim = now;

    /* The orb drifts, so it is driven by the frame clock; see the tick. */
    if (orb_busy(server->orb)) server_orb_sync(server, dt);

    /* ── effect frame diagnostics (FWM_DEBUG_EFFECTS) ──────────────────────
     * Counted here because this is the one place that knows how much real time
     * passed between the frames a viewer actually saw. Nothing below runs
     * unless the variable was set at startup. */
    if (server->fx_debug) {
        bool busy = false;
        FwmView *fv;
        wl_list_for_each(fv, &server->views, link) {
            if (view_is_spinning(fv) || fv->jelly) { busy = true; break; }
        }
        if (busy) {
            if (!server->fx_frames) {
                server->fx_since = now;
                server->fx_dt_min = 1e9;
                server->fx_dt_max = 0.0;
                server->fx_omega_jump = 0.0;
                server->fx_omega_have = 0;
            }
            server->fx_frames++;
            if (dt < server->fx_dt_min) server->fx_dt_min = dt;
            if (dt > server->fx_dt_max) server->fx_dt_max = dt;

            double span = (double)(now.tv_sec - server->fx_since.tv_sec)
                        + (double)(now.tv_nsec - server->fx_since.tv_nsec) / 1e9;
            if (span >= 1.0) {
                wlr_log(WLR_INFO,
                        "effects: %d frames in %.2fs (%.1f fps), dt %.1f..%.1f ms, "
                        "redraws %d, worst speed jump %.0f%%, "
                        "composited snaps %d (%.2f ms each), live=%.0f",
                        server->fx_frames, span, server->fx_frames / span,
                        server->fx_dt_min * 1000.0, server->fx_dt_max * 1000.0,
                        server->fx_moved, server->fx_omega_jump * 100.0,
                        server->fx_snaps,
                        server->fx_snaps ? server->fx_snap_us / server->fx_snaps / 1000.0 : 0.0,
                        server->config.effects.live);
                server->fx_frames = server->fx_snaps = server->fx_moved = 0;
                server->fx_snap_us = 0.0;
            }
        } else if (server->fx_frames) {
            server->fx_frames = server->fx_snaps = server->fx_moved = 0;
        }
    }

    /* Rate-limits itself to one write every few seconds, and only when the set
     * of running applications or their desktops actually changed. */
    session_maybe_save(server);

    /* A window being dragged by a corner while it spins is placed HERE as well
     * as on the physics tick: the hand moves it, and the hand is not on the
     * timer's clock. See server_drag_swing_place. */
    server_drag_swing_place(server);

    server_shake_tick(server, dt);

    /* The desktop strip rides frame time like every other visual ramp; while
     * it is up it is the only thing on screen that moves. */
    expo_tick(server, dt);

    /* Squash rides frame time with the other visual ramps. */
    if (server->config.effects.squash > 0.0) {
        FwmView *sv;
        wl_list_for_each(sv, &server->views, link) view_squash_tick(sv, dt);
    }

    /* The rubber a resize holds the window in. Nothing here animates — the
     * stretch is the scene graph's — but the client behind it has to be kept
     * drawing, and its new frames have to reach the picture. */
    {
        FwmView *rv;
        wl_list_for_each(rv, &server->views, link) view_rubber_tick(rv, dt);
    }

    /* The drag wobble ticks unconditionally, not under an `if (jelly > 0)` like
     * the squash above: turning the effect off in a config reload has to reach
     * a window that is wobbling right now, and view_jelly_tick is what puts its
     * live content back. Views without one return immediately. */
    {
        FwmView *jv;
        wl_list_for_each(jv, &server->views, link) {
            view_jelly_tick(jv, server->config.effects.jelly, dt);
        }
    }

    /* Free rotation. Also a frame-time ramp, and for a stronger reason than
     * the others: this one repaints a snapshot every frame, so running it on
     * the physics timer would render angles nobody ever sees. The body is the
     * authority — the view only shows the angle Box2D integrated. */
    {
        FwmView *rv;
        wl_list_for_each(rv, &server->views, link) {
            PhysicsBody *rb = physics_find_body(&server->physics, rv->id);
            if (rb && rb->spin && server_can_spin(rb) && server->config.effects.spin > 0.0) {
                view_spin_tick(rv, server_render_angle(server, rb), dt);
            } else {
                /* Also the path that lands a window turned off mid-spin by a
                 * config reload: the body stops rotating and the picture goes
                 * back to being the live window — as does one that was tiled
                 * or made fullscreen while it turned. */
                if (rb && rb->spin) physics_unspin_body(&server->physics, rv->id);
                if (view_is_spinning(rv)) view_stop_spin(rv);
            }
        }
    }

    /* An effect that has just handed a window back its live content changed
     * what the pointer is standing on, and no motion event will say so: the
     * hand that let go of a resize is not moving. Answered once, here, after
     * every effect has had its tick — server_pointer_resync refuses while a
     * button is down or a gesture owns the pointer, so this cannot cut across
     * one. Without it the resized window kept the cleared focus it was given
     * while it was hidden, and swallowed the next click. */
    if (server->pointer_resync_due) {
        server->pointer_resync_due = 0;
        server_pointer_resync(server);
    }

    // Window open animation. The client's surface is never blended: it is
    // hidden until it has content, then shown fully opaque while a cover rect
    // we draw ourselves fades out over it and the window rises into place —
    // or, with a [decor] window_open shader, while the shader draws a picture
    // of it over the hidden live content.
    {
        const DecorConfig *dc = &server->config.decor;
        FwmView *fv;
        wl_list_for_each(fv, &server->views, link) {
            if (!fv->open_anim || !fv->scene_tree) continue;

            /* Waiting for the client's first real frame. Capped, so a client
             * that draws once and never commits again still appears. */
            if (fv->open_hold > 0) {
                fv->open_hold_ms += dt * 1000.0;
                if (fv->open_hold_ms < 150.0) continue;
                fv->open_hold = 0;
            }

            /* First frame with content: the shader if there is one and it
             * will run here, the cover otherwise — and nothing at all when
             * the fade it falls back on is switched off too. */
            if (!fv->open_fx && !fv->open_cover) {
                if (fv->open_kind >= WINDOW_FX_FIRST_SHADER && !view_open_fx_begin(fv))
                    fv->open_kind = dc->fade_in_ms > 0.0 ? WINDOW_FX_FADE : WINDOW_FX_NONE;
                if (fv->open_kind == WINDOW_FX_NONE) {
                    fv->open_anim = 0;
                    wlr_scene_node_set_enabled(&fv->scene_tree->node, true);
                    view_dim_apply(fv);
                    continue;
                }
            }
            if (!fv->open_fx && !fv->open_cover) {
                const FwmTheme *thm = fv->drawn_on
                    ? theme_get_output(fv->drawn_on->wlr_output->name) : theme_get();
                float cover[4] = { (float)thm->pill[0], (float)thm->pill[1],
                                   (float)thm->pill[2], 1.0f };
                int cw = fv->width > 0 ? fv->width : 1;
                int ch = fv->height > 0 ? fv->height : 1;
                fv->open_cover = wlr_scene_rect_create(fv->scene_tree, cw, ch, cover);
                if (!fv->open_cover) {   /* no cover: just show the window */
                    fv->open_anim = 0;
                    wlr_scene_node_set_enabled(&fv->scene_tree->node, true);
                    view_dim_apply(fv);
                    continue;
                }
                wlr_scene_node_raise_to_top(&fv->open_cover->node);
                wlr_scene_node_set_enabled(&fv->scene_tree->node, true);
            }

            /* One 60 Hz frame at most, like every UI animation: the first
             * tick after an idle loop would otherwise carry the whole gap. */
            double fdt = dt > 1.0 / 60.0 ? 1.0 / 60.0 : dt;
            double ms = fv->open_fx ? dc->window_fx_ms : dc->fade_in_ms;
            fv->open_t += ms > 0.0 ? fdt * 1000.0 / ms : 1.0;
            int done = fv->open_t >= 1.0;
            if (done) fv->open_t = 1.0;

            double t = fv->open_t;
            double e = t * t * (3.0 - 2.0 * t);   /* smoothstep */

            if (fv->open_fx) {
                if (!view_open_fx_frame(fv, e)) done = 1;
            } else {
                /* Cover fades away. */
                const FwmTheme *thm = fv->drawn_on
                    ? theme_get_output(fv->drawn_on->wlr_output->name) : theme_get();
                float a = (float)(1.0 - e);
                float cover[4] = { (float)thm->pill[0] * a, (float)thm->pill[1] * a,
                                   (float)thm->pill[2] * a, a };
                wlr_scene_rect_set_size(fv->open_cover,
                                        fv->width > 0 ? fv->width : 1,
                                        fv->height > 0 ? fv->height : 1);
                wlr_scene_rect_set_color(fv->open_cover, cover);
            }
            /* The window rises the last few px into place. */
            server_place_view(server, fv, fv->x,
                              fv->y + OPEN_RISE_PX * (1.0 - e));

            if (done) {
                view_open_fx_end(fv);
                if (fv->open_cover) {
                    wlr_scene_node_destroy(&fv->open_cover->node);
                    fv->open_cover = NULL;
                }
                fv->open_anim = 0;
                server_place_view(server, fv, fv->x, fv->y);
                /* The dim held off while the window was opening (view_dim_apply
                 * refuses to blend a client's first frames). If it arrived at
                 * its target meanwhile, this is the only moment left to put it
                 * on screen. */
                view_dim_apply(fv);
            }
        }

        // Window close: ghosts of closed windows run 0 -> 1 over their own
        // length (the fade's, or the shader's), then die (node destroyed,
        // buffer released).
        double fdt = dt > 1.0 / 60.0 ? 1.0 / 60.0 : dt;
        FwmGhost *g, *g_tmp;
        wl_list_for_each_safe(g, g_tmp, &server->ghosts, link) {
            g->t += g->ms > 0.0 ? fdt * 1000.0 / g->ms : 1.0;
            if (g->t >= 1.0 || (g->fx && !winfx_draw(g->fx, g->t))) {
                if (g->fx) winfx_destroy(g->fx);   /* its node is scene_buffer */
                else wlr_scene_node_destroy(&g->scene_buffer->node);
                wlr_buffer_unlock(g->buffer);
                wl_list_remove(&g->link);
                free(g);
                continue;
            }
            if (g->kind == GHOST_SHADER) {
                server_place_node(server, &g->scene_buffer->node,
                                  g->x + g->draw_dx, g->y + g->draw_dy, g->w);
                continue;
            }
            // Mirror of the fade-in, so closing feels like the reverse of
            // opening rather than a different effect.
            double gt = g->t;
            double o = 1.0 - gt * gt * (3.0 - 2.0 * gt);
            double gx = g->x, gy = g->y;

            if (g->kind == GHOST_IMPLODE && g->w > 0 && g->h > 0) {
                // Cubic rather than the smoothstep above: a collapse should
                // leave quickly and finish slowly, so the eye catches which
                // window went. Smoothstep eases INTO the motion, which on a
                // shrink reads as a pause before anything happens.
                double k = 1.0 - gt;
                double s = k * k * k;
                int w = (int)(g->w * s);
                int h = (int)(g->h * s);
                // A zero-sized dest_size is not a scene buffer wlroots will
                // draw sensibly, and the last frame of the collapse is a point
                // nobody can see anyway.
                if (w < 1 || h < 1) {
                    wlr_scene_node_set_enabled(&g->scene_buffer->node, false);
                } else {
                    wlr_scene_buffer_set_dest_size(g->scene_buffer, w, h);
                    // Shrink about the centre: dest_size grows from the
                    // top-left, so the origin has to walk inward by half of
                    // what was lost or the window slides up-left as it dies.
                    g->draw_dx = (g->w - w) / 2.0;
                    g->draw_dy = (g->h - h) / 2.0;
                    gx += g->draw_dx;
                    gy += g->draw_dy;
                }
                // Held opaque until the very end. Fading a collapse as well
                // makes it vanish before it has visibly shrunk, and then the
                // two deaths look the same again.
                o = 1.0 - gt * gt * gt * gt;
            }

            wlr_scene_buffer_set_opacity(g->scene_buffer, (float)o);
            server_place_node(server, &g->scene_buffer->node, gx, gy, g->w);
        }
    }

    // Panel appear animations (hints, errors, welcome).
    cairo_overlay_tick(dt);

    // Video wallpaper: upload the next decoded frame if the fps cap allows. The
    // outgoing set is presented too so a video->video swap keeps moving under
    // the fade instead of freezing on its last frame.
    FwmOutput *wo;
    wl_list_for_each(wo, &server->outputs, link) {
        wallpaper_present(wo->wallpaper);
        wallpaper_present(wo->wallpaper_prev);

        // Shader transition: the effect draws both sets until it is over,
        // and then the new one is simply shown.
        if (wo->wallpaper_trans) {
            if (wptrans_frame(wo->wallpaper_trans, wo->wallpaper_prev,
                              wo->wallpaper, dt) != 1) {
                wlr_log(WLR_DEBUG, "wallpaper on %s: transition over", wo->wlr_output->name);
                server_wallpaper_settle(wo);
                server_reclaim_memory();
            }
        }
        // Wallpaper cross-fade: drop the outgoing set once the new one is opaque.
        else if (wo->wallpaper_prev && wallpaper_fade_tick(wo->wallpaper, dt)) {
            wallpaper_destroy(wo->wallpaper_prev);
            wo->wallpaper_prev = NULL;
            /* The fade is over and nothing is animating on the next frame
             * anyway, so this is the cheapest moment in the whole swap to give
             * the heap back — the outgoing set was only just released. */
            server_reclaim_memory();
        }
    }

}

/* Whether this monitor's next frame may tear.
 *
 * Three things have to agree, and the order is the cheapest test first: the
 * screen was told it may (allow_tearing, off by default), there is a REAL
 * fullscreen window on the desktop it is showing, and that window's own surface
 * has asked for it through tearing-control-v1.
 *
 * Real fullscreen and not fake, because fake stops short of the tray and the
 * seam would run through fwm's own panel. And the window's own request rather
 * than the focused window's, because the hint belongs to a surface: a game
 * running without vsync says so itself through Mesa, and nothing else on the
 * desktop has agreed to be cut in half. */
static bool output_wants_tearing(FwmOutput *out) {
    FwmServer *server = out->server;
    if (!out->allow_tearing || !server->tearing_control) return false;

    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->fs_real) continue;
        PhysicsBody *b = physics_find_body(&server->physics, v->id);
        if (!b || !b->fullscreen || b->desktop_id != out->desktop) continue;

        struct wlr_surface *surface = view_surface(v);
        if (!surface) return false;
        return wlr_tearing_control_manager_v1_surface_hint_from_surface(
                   server->tearing_control, surface) ==
               WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;
    }
    return false;
}

static void handle_output_frame(struct wl_listener *listener, void *data) {
    FwmOutput *output = wl_container_of(listener, output, frame);
    struct wlr_scene_output *scene_output = wlr_scene_get_scene_output(output->server->scene, output->wlr_output);
    /* A monitor turned off loses its scene output with its layout output, and a
     * frame event can still be in flight when it does. */
    if (!scene_output) return;
    server_animate(output->server);
    /* And after it, unconditionally: every window cut to the screen drawing
     * it. Not inside server_animate, which returns early on a frame that
     * advanced no time — a second monitor presenting in the same instant does
     * exactly that, and it would then commit the one frame nothing had cut.
     * That is a window flashing onto the screen next door for a sixtieth of a
     * second, which is precisely long enough to see. */
    server_views_clip(output->server);
    /* The dim and [[rule]] opacity, which the scene puts back to opaque behind
     * our back; see view_dim_reassert. */
    {
        FwmView *v;
        wl_list_for_each(v, &output->server->views, link) {
            /* The background key first: it may hand a surface a new buffer,
             * and the dim is put on whatever is there. */
            bgkey_view_frame(v);
            view_dim_reassert(v);
        }
    }
    /* And the frost under fwm's own panels, last of all: it photographs the
     * desktop, so everything that moves this frame has to have moved. */
    glass_tick(output);

    if (!output_wants_tearing(output)) {
        wlr_scene_output_commit(scene_output, NULL);
    } else if (wlr_scene_output_needs_frame(scene_output)) {
        /* The scene's own commit has nowhere to put "and tear this one", so
         * for this case alone the state is built and committed by hand. The
         * guard above is what wlr_scene_output_commit does for itself: with
         * nothing to draw there is nothing to flip, torn or otherwise.
         *
         * The backend is allowed to say no — an atomic driver without async
         * flips, a commit carrying more than a buffer, a mode change in the
         * same breath — and it says so by failing the commit rather than by
         * asking first. So the fallback is the same frame everyone else gets,
         * one refresh later. */
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        if (wlr_scene_output_build_state(scene_output, &state, NULL)) {
            state.tearing_page_flip = true;
            if (!wlr_output_commit_state(output->wlr_output, &state)) {
                state.tearing_page_flip = false;
                wlr_output_commit_state(output->wlr_output, &state);
            }
        }
        wlr_output_state_finish(&state);
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(scene_output, &now);
}

static void handle_output_destroy(struct wl_listener *listener, void *data) {
    FwmOutput *output = wl_container_of(listener, output, destroy);
    /* Bars on this monitor go with it; they hold a pointer to it. */
    layer_output_gone(output->server, output->wlr_output);
    /* And the panels are told the windows left this screen while it still
     * exists to name — after this the pointer they cache is freed. */
    foreign_output_gone(output->server, output->wlr_output);
    /* This monitor's ext-workspace group is this monitor: it goes too, and the
     * desktop it was holding becomes one nobody is showing. */
    workspace_output_gone(output->server, output);
    /* So does the desktop strip, for the same reason: it is drawn on one
     * monitor and reads that monitor's camera and box every tick. Only a
     * change of SIZE tore it down before, so unplugging a second screen of
     * the same size as the first left it reading freed memory. */
    expo_output_gone(output->server, output);
    /* So do the things that were built for its size. The desktop it was showing
     * is simply free again: its windows park off-layout until some monitor
     * takes that desktop. */
    server_wrap_slide_stop(output->server, output);
    /* Nobody may be left holding this monitor: not the screen it was trading
     * desktops with, and not a window remembering that this is what drew it.
     * Both pointers are about to name freed memory. */
    {
        FwmOutput *so;
        wl_list_for_each(so, &output->server->outputs, link)
            if (so->swap_with == output) so->swap_with = NULL;
        FwmView *dv;
        wl_list_for_each(dv, &output->server->views, link)
            if (dv->drawn_on == output) dv->drawn_on = NULL;
    }
    /* A drag in progress remembers which monitor's camera it is following, and
     * compares that pointer every tick. Forget it here rather than leave it
     * dangling onto memory the next monitor may be handed. */
    if (output->server->interactive.cam_output == output) {
        output->server->interactive.cam_output = NULL;
        output->server->interactive.cam_have = 0;
    }
    server_wallpaper_cancel_job(output);
    server_wallpaper_settle(output);
    if (output->wallpaper) wallpaper_destroy(output->wallpaper);
    if (output->grass) grass_destroy(output->grass);
    sidebar_destroy(output->sidebar);
    star_draw_destroy(output->star_draw);
    output->star_draw = NULL;
    server_space_output_gone(output->server, output);
    server_liquid_output_gone(output->server, output);
    if (output->tray_buffer) cairo_overlay_destroy(output->tray_buffer);
    wl_list_remove(&output->frame.link);
    wl_list_remove(&output->destroy.link);
    wl_list_remove(&output->link);
    free(output);
    /* The layout fires its own change event for the rest (desktops, cameras). */
}

/* ── one world, one window onto it per monitor ────────────────────────────
 *
 * The world is a horizontal strip of FWM_DESKTOPS columns, each the size of the
 * LARGEST monitor (screen_width/height), so that no screen is ever bigger than
 * its column. Each monitor shows ONE column, the one
 * its `desktop` names, through its own camera. Two monitors are two independent
 * windows onto the same strip: they show different desktops, switch desktops
 * separately, and carry their own wallpaper and status strip.
 *
 * A desktop is never on two screens at once — asking for one that is already
 * up elsewhere trades the two (server_output_show_desktop).
 *
 * Windows keep WORLD coordinates. What turns those into pixels is
 * server_place_node, and it is the only place that knows about monitors: a
 * window whose desktop nobody is showing is parked far off the layout, where
 * no monitor covers it and nothing draws it. */

/* Far enough outside any sane layout that no monitor can ever cover it. Windows
 * on unshown desktops are parked here instead of being disabled, so this path
 * cannot fight with the enabled flag that the open animation, the desktop strip
 * and the lock screen each use for their own reasons. */
#define PARKED_X (-1000000)

static void server_output_first_layout(FwmServer *server);

FwmOutput *server_primary_output(FwmServer *server) {
    FwmOutput *o, *any = NULL;
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled || o->box.width <= 0) continue;
        if (o->box.x == 0 && o->box.y == 0) return o;
        if (!any) any = o;
    }
    return any;
}

FwmOutput *server_output_at(FwmServer *server, double lx, double ly) {
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled || o->box.width <= 0 || o->box.height <= 0) continue;
        if (lx >= o->box.x && lx < o->box.x + o->box.width
         && ly >= o->box.y && ly < o->box.y + o->box.height) return o;
    }
    return NULL;
}

/* The monitor a panel is standing on, asked of the scene rather than remembered.
 *
 * A panel that hangs off one monitor's tray — the modes menu, the stats menu —
 * has to be able to answer "whose pill am I under?" long after it was opened: a
 * fullscreen window arriving on ANOTHER screen must not take it away, and the
 * pill it belongs to has to be told apart from the identical pill on the screen
 * next door. Holding an FwmOutput * instead would be a pointer to remember to
 * clear on every unplug; its position is already the truth and cannot go
 * stale. */
FwmOutput *server_panel_output(FwmServer *server, struct wlr_scene_buffer *buf) {
    if (!buf) return NULL;
    int lx, ly;
    if (!wlr_scene_node_coords(&buf->node, &lx, &ly)) return NULL;
    /* One pixel in, because the node's own corner sits exactly on the edge and
     * a box test is half-open on that side. */
    return server_output_at(server, lx + 1, ly + 1);
}

const char *server_panel_output_name(FwmServer *server, struct wlr_scene_buffer *buf) {
    FwmOutput *o = server_panel_output(server, buf);
    return o ? o->wlr_output->name : NULL;
}

FwmOutput *server_active_output(FwmServer *server) {
    /* Debug: FWM_TEST_OUTPUT=<name> pins "the monitor the user is at". A nested
     * run cannot move the pointer onto the second screen, so without this there
     * is no way to exercise anything that opens on the active monitor. */
    const char *pin = getenv("FWM_TEST_OUTPUT");
    if (pin) {
        FwmOutput *p;
        wl_list_for_each(p, &server->outputs, link) {
            if (strcmp(p->wlr_output->name, pin) == 0) return p;
        }
    }
    FwmOutput *o = server->cursor
                 ? server_output_at(server, server->cursor->x, server->cursor->y)
                 : NULL;
    return o ? o : server_primary_output(server);
}

/* Which of two monitors comes first when a person counts them: left to right,
 * then top to bottom, and by name only so that two screens stacked exactly on
 * top of each other still have an order at all. */
static int output_before(const FwmOutput *a, const FwmOutput *b) {
    if (a->box.x != b->box.x) return a->box.x < b->box.x;
    if (a->box.y != b->box.y) return a->box.y < b->box.y;
    return strcmp(a->wlr_output->name, b->wlr_output->name) < 0;
}

/* The nth monitor in that order, one-based. The primary sits at the layout
 * origin, so it is always number 1.
 *
 * A number past the last monitor is the LAST monitor rather than nothing: on a
 * two-screen desk 3..9 all mean "the other one", and the day a third screen
 * arrives those keys start meaning it without a line of config changing. A key
 * that does nothing at all until you re-edit the file is the worse answer, and
 * the desks this is for grow a monitor more often than they shrink one. */
FwmOutput *server_output_nth(FwmServer *server, int n) {
    if (n < 1) n = 1;
    FwmOutput *cur = NULL;
    for (int i = 0; i < n; i++) {
        FwmOutput *next = NULL, *o;
        wl_list_for_each(o, &server->outputs, link) {
            if (!o->enabled || o->box.width <= 0 || o->box.height <= 0) continue;
            if (cur && !output_before(cur, o)) continue;   /* already counted */
            if (!next || output_before(o, next)) next = o;
        }
        if (!next) break;   /* ran off the end: keep the last one we had */
        cur = next;
    }
    return cur;
}

FwmOutput *server_output_showing(FwmServer *server, int d) {
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (o->enabled && o->desktop == d) return o;
    }
    return NULL;
}

int server_active_desktop(FwmServer *server) {
    FwmOutput *o = server_active_output(server);
    return o ? o->desktop : 0;
}

int server_desktop_at_x(FwmServer *server, double wx) {
    if (server->screen_width <= 0) return 0;
    int d = (int)(wx / server->screen_width);
    if (d < 0) d = 0;
    if (d >= FWM_DESKTOPS) d = FWM_DESKTOPS - 1;
    return d;
}

/* Which monitor draws a window whose desktop no monitor owns.
 *
 * `desktop` names where a monitor is HEADED — it is set the moment the switch
 * is asked for, while camera_x takes the whole slide to get there. So for those
 * few hundred milliseconds the camera is still standing over the desktop being
 * left, whose windows now belong to nobody: parking them there made them blink
 * out at the start of every switch instead of sliding away, and the same for a
 * held pan, which crosses into the next desktop at its halfway point.
 *
 * Only the columns the camera actually overlaps count — one screen to the left
 * is the furthest a window can start and still have any part of it on screen.
 * Anything beyond that is genuinely somewhere else and stays parked.
 *
 * A monitor with a neighbour used to be refused here, because a window hanging
 * off its edge would be drawn on the screen next door — which meant the desktop
 * you were leaving blinked out instead of sliding away on every screen but a
 * lone one. The overhang is cut off now instead (server_views_clip), so every
 * monitor slides its world the same way. */
/* How much of a body `span` wide at `wx` this screen has in view. */
static double output_sees(FwmOutput *o, double wx, double span) {
    double l = wx > o->camera_x ? wx : o->camera_x;
    double r = wx + span < o->camera_x + o->box.width
             ? wx + span : o->camera_x + o->box.width;
    return r - l;
}

static FwmOutput *output_passing_over(FwmServer *server, double wx, double span) {
    FwmOutput *o, *best = NULL;
    double best_seen = 0.0;
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled || o->hide_world || o->box.width <= 0) continue;
        /* A point has to stand inside a view to count for anything. */
        if (span <= 0.0) {
            if (wx >= o->camera_x && wx < o->camera_x + o->box.width) return o;
            continue;
        }
        /* A window is judged by its BODY, and goes to the screen showing most
         * of it. Measuring from its top-left corner instead is what made a
         * window flicker at the end of a switch: two monitors panning over the
         * same strip can both be within a column of the same corner, so the
         * claim jumped from one to the other and back — and the screen that
         * won might have none of the window inside its view at all. */
        double seen = output_sees(o, wx, span);
        if (seen <= 0.0) continue;
        if (!best || seen > best_seen) { best = o; best_seen = seen; }
    }
    return best;
}

/* Which monitor draws a piece of the world, if any. The one showing the desktop
 * it stands on; or, while no monitor owns that desktop, the one that is passing
 * over it — with `prefer` (the screen that drew it last frame) keeping the job
 * for as long as any of the thing is still on it, so a desktop being left
 * leaves by the screen it was on rather than hopping to the other one. */
static FwmOutput *world_output_near(FwmServer *server, double wx, double span,
                                    FwmOutput *prefer) {
    /* By the BODY's middle, which is the same question the physics asks when it
     * files a window under a desktop (physics_sync_body) and the resize asks
     * when it measures the room left in a column. Asked of the left EDGE, as it
     * used to be, the three disagreed for every window standing across a join:
     * a floating window nudged a few pixels past the boundary was still on this
     * desktop as far as everything else was concerned, and was suddenly drawn
     * by whichever monitor happened to be showing the NEXT one — which need not
     * be the screen next door, and generally is not. The window, its frame and
     * its shadow jumped to the other monitor while the hand stayed here, and a
     * resize measured against a column the window was not in. */
    FwmOutput *o = server_output_showing(server,
                       server_desktop_at_x(server, wx + span / 2.0));
    if (o) return o->hide_world ? NULL : o;
    if (prefer && prefer->enabled && !prefer->hide_world && prefer->box.width > 0
        && span > 0.0 && output_sees(prefer, wx, span) > 0.0) return prefer;
    return output_passing_over(server, wx, span);
}

static FwmOutput *world_output(FwmServer *server, double wx, double span) {
    return world_output_near(server, wx, span, NULL);
}

/* WHICH SCREEN DRAWS THIS WINDOW, and by how much that screen's own animations
 * shift it. The single answer everything that draws, cuts or measures a window
 * has to agree on: the placement (server_place_view), the crop that keeps it
 * inside its monitor (server_views_clip), and the drag, which needs it one step
 * early — a window is drawn by one screen and cut to it, so crossing a join
 * swaps the frame its position is read in, and on two monitors that are not
 * aligned along their top edges the two frames differ by the gap between them.
 * The drag cancels that by shifting the window through the world by the same
 * amount, which only works if both happen in ONE placement: half of it a frame
 * early is exactly the jerk it exists to prevent. See drag_place.
 *
 * Ordinarily the screen showing the column the window's middle stands in.
 *
 * A WINDOW IN THE HAND IS THE EXCEPTION: it is drawn by the screen the hand is
 * on, whatever became of the column underneath it.
 *
 * Because a column can change screens with the window standing still. Two
 * monitors trade desktops the moment one is asked for a desktop the other is
 * already showing — and a held window's column then belongs to the OTHER
 * screen while the hand is still here. Following the column meant the anchor
 * was re-framed against a camera on a different monitor sliding the other way:
 * a window held on the left screen and sent one desktop along was shoved two
 * columns forward in a single frame, into a column no screen shows, where it
 * stayed — gone from under the hand, still held, and beyond rescue, because a
 * window nothing draws gets no further corrections.
 *
 * Staying with the hand costs nothing and needs no arithmetic of its own: the
 * arriving camera carries the window into the new column by itself, exactly as
 * it does on one monitor. What it does change is WHEN the picture crosses a
 * bezel — when the hand crosses it, rather than when the window's left edge
 * reaches the next column. Which is the better of the two anyway: what you are
 * holding is on the screen you are holding it over. */
FwmOutput *server_view_frame(FwmServer *server, FwmView *v, double wx, double span,
                             double *shift_x, double *shift_y) {
    FwmOutput *o = NULL;
    bool carried = server->interactive.action == FWM_ACTION_MOVE
                && server->interactive.view == v
                && server->interactive.cam_output != NULL;
    /* A window being RESIZED is held too, and pinned to the screen it was
     * grabbed on for the length of it. Growing a window moves its middle, and
     * the middle is what decides its column — so a window straddling a join
     * changed monitors halfway through a drag of its own edge, to whichever
     * screen shows the column next door, which need not be the screen next to
     * it. Nothing about a resize says the window has gone anywhere. */
    bool held = carried
             || (server->interactive.action == FWM_ACTION_RESIZE
                 && server->interactive.view == v
                 && server->interactive.cam_output != NULL);
    if (held) {
        o = server->interactive.cam_output;
        if (!o->enabled || o->hide_world || o->box.width <= 0) {
            o = NULL; held = carried = false;
        }
    }
    if (!o) o = world_output_near(server, wx, span, v ? v->drawn_on : NULL);
    if (!o) return NULL;

    /* The swap offset carries a DESKTOP across the gap between two screens. A
     * window in the hand is not going with it — it stays where the hand is — so
     * it is not offset by it either. Without this the trade above would fling
     * the held window a screen sideways and ease it back, which is the same
     * flight by another road. */
    if (shift_x) *shift_x = o->render_dx + (carried ? 0.0 : o->swap_dx);
    if (shift_y) *shift_y = o->render_dy + (carried ? 0.0 : o->swap_dy);
    return o;
}

bool server_world_to_screen(FwmServer *server, double wx, double wy,
                            double span, double *sx, double *sy) {
    FwmOutput *o = world_output(server, wx, span);
    if (!o) return false;
    if (sx) *sx = wx - o->camera_x + o->box.x + o->render_dx + o->swap_dx;
    if (sy) *sy = wy + o->box.y + o->render_dy + o->swap_dy;
    return true;
}

bool server_screen_to_world(FwmServer *server, double lx, double ly,
                            double *wx, double *wy) {
    FwmOutput *o = server_output_at(server, lx, ly);
    if (!o) return false;
    if (wx) *wx = lx - o->box.x - o->render_dx - o->swap_dx + o->camera_x;
    if (wy) *wy = ly - o->box.y - o->render_dy - o->swap_dy;
    return true;
}

void server_cursor_world(FwmServer *server, double *wx, double *wy) {
    double cx = server->cursor ? server->cursor->x : 0;
    double cy = server->cursor ? server->cursor->y : 0;
    if (server_screen_to_world(server, cx, cy, wx, wy)) return;
    /* Off every monitor (a cursor warped mid-unplug): answer as if it were on
     * the active one, which is where the next click would land anyway. */
    FwmOutput *o = server_active_output(server);
    if (wx) *wx = cx - (o ? o->box.x : 0) + (o ? o->camera_x : 0);
    if (wy) *wy = cy - (o ? o->box.y : 0);
}

/* The screen a panel centres itself in: the monitor the user is at, in layout
 * coordinates.
 *
 * NOT the column. A column is the largest monitor's size, so centring a
 * launcher in one and then shifting it onto a 1366-wide screen puts it 277px
 * right of that screen's middle — centred on a screen that is somewhere else.
 * With no monitor at all (the first layout, a headless start) the column is
 * the only size there is. */
void server_active_output_box(FwmServer *server, struct wlr_box *box) {
    if (!box) return;
    FwmOutput *o = server_active_output(server);
    if (o && o->box.width > 0 && o->box.height > 0) {
        *box = o->box;
        return;
    }
    *box = (struct wlr_box){ 0, 0, server->screen_width, server->screen_height };
}

/* A centred panel is built as if the screen started at 0,0, so this moves one
 * onto the monitor the user is actually at. Panels do not belong to a desktop
 * — they are not placed by server_place_node — so they are shifted once, when
 * they open. The size they centred against must be that monitor's too
 * (server_active_output_box), or this shift merely moves the mistake. */
void server_panel_to_active_output(FwmServer *server, struct wlr_scene_buffer *panel) {
    if (!panel) return;
    FwmOutput *o = server_active_output(server);
    if (!o) return;
    wlr_scene_node_set_position(&panel->node,
                                panel->node.x + o->box.x, panel->node.y + o->box.y);
}

/* A window, put where this frame draws it — and the record of which screen did
 * it, which is what keeps a desktop being left from hopping screens mid-flight
 * (see FwmView.drawn_on). Everything with a view goes through here; ghosts and
 * override-redirect surfaces use the plain node version below. */
void server_place_view(FwmServer *server, FwmView *v, double wx, double wy) {
    if (!v || !v->scene_tree) return;
    /* An X window standing off the root (view_set_size) comes back the moment
     * there is a screen position to come back to. Asked here because this runs
     * for every window every time anything moves, and asked of the same
     * mapping view_set_size uses rather than of the frame below: a test that
     * could say yes while that one still says no would send an X configure per
     * frame for as long as the two disagreed. Arithmetic only — the X request
     * happens on the one placement that finds the window a screen again.
     *
     * server_camera_settled sweeps every view for the same reason, but only
     * when a camera stops; a desktop can arrive on a monitor without one
     * moving at all (a screen plugged in, two monitors trading desktops), and
     * a ghost that nothing ever unparked would be a window that had gone. */
    if (v->type == FWM_VIEW_XWAYLAND && v->xwl_parked) {
        double tx, ty;
        if (server_world_to_screen(server, v->x, v->y, v->width, &tx, &ty))
            view_sync_position(v);
    }
    double shift_x, shift_y;
    FwmOutput *o = server_view_frame(server, v, wx, v->width, &shift_x, &shift_y);
    v->drawn_on = o;
    if (!o) {
        wlr_scene_node_set_position(&v->scene_tree->node, PARKED_X, (int)lround(wy));
        return;
    }
    wlr_scene_node_set_position(&v->scene_tree->node,
        (int)lround(wx - o->camera_x + o->box.x + shift_x),
        (int)lround(wy + o->box.y + shift_y));
}

void server_place_node(FwmServer *server, struct wlr_scene_node *node,
                       double wx, double wy, double span) {
    if (!node) return;
    double sx, sy;
    if (!server_world_to_screen(server, wx, wy, span, &sx, &sy)) {
        wlr_scene_node_set_position(node, PARKED_X, (int)lround(wy));
        return;
    }
    wlr_scene_node_set_position(node, (int)lround(sx), (int)lround(sy));
}

/* ── cutting a window to the screen it is drawn on ────────────────────────
 *
 * Nothing in wlr_scene clips at a monitor's border: the scene is one layout and
 * every output draws whatever lands inside its box, so a window hanging off the
 * edge of one screen is drawn on whichever screen the layout has next to it.
 * That is the whole reason a desktop switch used to be a cut rather than a
 * slide on any monitor with a neighbour — the only way to keep a travelling
 * window off the screen next door was not to draw it at all.
 *
 * Cut it instead, and let every monitor pan its camera like a lone one does.
 * The window's own content is a surface tree, which wlr_scene can crop. The
 * focus border and the shadow are separate nodes that it cannot, so they stand
 * down while the window is being cut: an outline missing from a window in the
 * middle of a 350ms slide is not a thing anyone has ever noticed, and a window
 * painting itself onto the other screen is a thing everyone does. */

/* The offset from the window's top-left to the SURFACE's, which is the space a
 * crop is measured in. An xdg client draws its shadows and resize handles
 * outside the geometry it calls the window, and the tree is placed by that
 * geometry — so on a GTK window the two differ by tens of pixels. */
static void view_surface_offset(FwmView *v, int *gx, int *gy) {
    *gx = *gy = 0;
    if (v->type == FWM_VIEW_XDG && v->xdg_toplevel) {
        *gx = v->xdg_toplevel->base->current.geometry.x;
        *gy = v->xdg_toplevel->base->current.geometry.y;
    }
}

/* Put a window back the way it is entitled to be, whole. */
static void view_uncut(FwmServer *server, FwmView *v) {
    if (!v->cut || !v->scene_tree) return;
    v->cut = 0;
    v->cut_box = (struct wlr_box){0};
    wlr_scene_subsurface_tree_set_clip(&v->scene_tree->node, NULL);

    /* The border comes back unless something else is holding it down: a real
     * fullscreen window is borderless by right, and the effects that replace
     * the window with a picture of itself put it out for their own duration
     * and restore it themselves. */
    PhysicsBody *b = physics_find_body(&server->physics, v->id);
    if (!(b && b->fullscreen) && !v->spin_buf && !v->jelly && !v->squash_buf)
        view_set_border_enabled(v, 1);
    /* And the shadow goes back to whatever the light says, which is the only
     * thing entitled to an opinion about it. */
    view_shadow_update(v);
}

/* Would any of this box be drawn on a screen other than `o`? The only reason to
 * cut anything: an overhang that falls off the layout, where no monitor covers
 * it, harms nobody, and a window standing half off the edge of a lone screen
 * keeps its border and its shadow exactly as it always has. */
static bool rect_reaches_other_output(FwmServer *server, FwmOutput *o,
                                      int x, int y, int w, int h) {
    FwmOutput *p;
    wl_list_for_each(p, &server->outputs, link) {
        if (p == o || !p->enabled || p->box.width <= 0 || p->box.height <= 0) continue;
        /* Except the screen this one is trading desktops with: a window over
         * THAT box is a window on its way there, and cutting it would hide the
         * whole crossing — which is the entire animation of a trade. */
        if (o->swap_with == p || p->swap_with == o) continue;
        if (x < p->box.x + p->box.width && x + w > p->box.x
         && y < p->box.y + p->box.height && y + h > p->box.y) return true;
    }
    return false;
}

void server_views_clip(FwmServer *server) {
    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        /* Every frame, before the cut: the frame's colours come from the screen
         * the window is standing on, and a window in the hand crosses the join
         * mid-drag. It costs a lookup unless the screen or the focus changed. */
        view_refresh_border_color(v);
        if (!v->scene_tree || v->width <= 0 || v->height <= 0) continue;
        /* A crop is applied to the surfaces under the tree, and wlroots
         * ASSERTS that it found at least one — an assert takes the compositor
         * with it, so this is checked rather than assumed. A window whose
         * surface has gone (an X11 window between its frame and its
         * association, a client that died a moment ago) has nothing to cut. */
        if (!view_surface(v) || wl_list_empty(&v->scene_tree->children)) {
            view_uncut(server, v);
            continue;
        }

        double shift_x, shift_y;
        FwmOutput *o = server_view_frame(server, v, v->x, v->width, &shift_x, &shift_y);
        if (!o) {
            view_uncut(server, v);   /* parked: nothing is drawn to cut */
            continue;
        }
        /* The arithmetic server_place_view just used, against the screen it
         * used it against. Asking server_world_to_screen instead would look
         * the screen up a second time and get a different one for a window in
         * the hand — and then the window would be cut to a monitor it is not
         * being drawn on, which is a window cut away to nothing. */
        double sx = v->x - o->camera_x + o->box.x + shift_x;
        double sy = v->y + o->box.y + shift_y;

        int x = (int)lround(sx), y = (int)lround(sy);
        if (!rect_reaches_other_output(server, o, x, y, v->width, v->height)) {
            view_uncut(server, v);
            continue;
        }
        int x0 = x > o->box.x ? x : o->box.x;
        int y0 = y > o->box.y ? y : o->box.y;
        int x1 = x + v->width  < o->box.x + o->box.width
               ? x + v->width  : o->box.x + o->box.width;
        int y1 = y + v->height < o->box.y + o->box.height
               ? y + v->height : o->box.y + o->box.height;

        if (x1 <= x0 || y1 <= y0) {
            /* Gone past the screen entirely — the far side of a slide. Park it
             * where a window on a desktop nobody is showing goes; a crop cannot
             * express "none of it", and an empty one means "no crop at all". */
            wlr_scene_node_set_position(&v->scene_tree->node, PARKED_X, y);
            view_uncut(server, v);
            continue;
        }
        if (x0 == x && y0 == y && x1 == x + v->width && y1 == y + v->height) {
            view_uncut(server, v);   /* all of it is on the screen */
            continue;
        }

        int gx, gy;
        view_surface_offset(v, &gx, &gy);
        struct wlr_box cut = { x0 - x + gx, y0 - y + gy, x1 - x0, y1 - y0 };
        if (!v->cut || memcmp(&cut, &v->cut_box, sizeof(cut)) != 0) {
            wlr_scene_subsurface_tree_set_clip(&v->scene_tree->node, &cut);
            v->cut_box = cut;
        }
        if (!v->cut) {
            v->cut = 1;
            view_set_border_enabled(v, 0);
            if (v->shadow) shadow_set_enabled(v->shadow, false);
        }
    }
}

/* A desktop just changed which monitor is showing it, so everything that was
 * sized against a screen is now sized against the wrong one. A fullscreen
 * window is the loud case: it was made 1920x1080 on one monitor, and
 * bringing its desktop up on a 1366x768 one left it fullscreen at the old
 * size — a screen's worth of window on a screen that cannot hold it.
 *
 * Only the size is recomputed; the fullscreen state and the geometry saved for
 * leaving it are untouched, so a window that travels to the small screen and
 * back ends up exactly where it started. */
static void desktop_refit_fullscreen(FwmServer *server, int d) {
    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        PhysicsBody *b = physics_find_body(&server->physics, v->id);
        if (!b || !b->fullscreen || b->desktop_id != d) continue;

        int x, y, w, h;
        server_fullscreen_box(server, d, v->fs_real != 0, &x, &y, &w, &h);
        if (x == v->x && y == v->y && w == v->width && h == v->height) continue;

        v->x = x; v->y = y; v->width = w; v->height = h;
        /* The body too, or the next physics tick syncs the scene node back to
         * the old box and the window snaps out of fullscreen. */
        b->x = x; b->y = y; b->width = w; b->height = h;
        view_set_size(v, w, h);
        server_place_view(server, v, x, y);
    }
}

/* And the ordinary windows, which are not sized against a screen but do have to
 * BE on one.
 *
 * A column is the largest monitor's size, so on any smaller screen the right
 * and bottom of every desktop is a strip of world the glass does not reach: a window standing there is still alive, still focusable, still in the
 * alt-tab — simply nowhere on the monitor. Windows out there are brought back
 * onto the glass.
 *
 * The move is one-way and not remembered: a desktop that goes back to the wide
 * screen finds its windows where the small screen left them, not where they
 * were before. Keeping a shadow position per window to undo this would mean a
 * window that the user then moved BY HAND on the small screen still jumping
 * somewhere else on the way back, which is the worse surprise of the two. */
static void desktop_refit_clamp(FwmServer *server, int d) {
    FwmOutput *mon = server_output_showing(server, d);
    if (!mon || mon->box.width <= 0 || mon->box.height <= 0) return;
    /* A screen at least as big as the column has no dead strip to rescue from. */
    if (mon->box.width >= server->screen_width
     && mon->box.height >= server->screen_height) return;

    double min_x = (double)d * server->screen_width;

    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        /* Not the one in the user's hand: it goes where the pointer goes, and
         * moving it out from under the grab point is worse than a window
         * briefly held off the edge of a screen. */
        if (v == server->interactive.view) continue;
        PhysicsBody *b = physics_find_body(&server->physics, v->id);
        if (!b || b->desktop_id != d) continue;
        /* Both of those own the whole screen already and are placed above. */
        if (b->fullscreen || b->tiled) continue;

        double x = b->x, y = b->y;
        /* Order matters: a window bigger than the screen pins to the left and
         * top edges rather than hanging off the right and bottom ones — the
         * same choice world_reflow makes when the screen itself resizes. */
        if (x > min_x + mon->box.width - v->width) x = min_x + mon->box.width - v->width;
        if (x < min_x) x = min_x;
        if (y > mon->box.height - v->height) y = mon->box.height - v->height;
        if (y < 0) y = 0;
        if (x == b->x && y == b->y) continue;

        /* A throw still in the air would carry it straight back out into the
         * strip it was just rescued from. */
        b->vx = 0; b->vy = 0;
        /* Glided rather than moved. This runs the moment a desktop changes
         * screens, which is also the moment its windows start travelling
         * there — and a window that jumps first and travels afterwards reads
         * as a glitch followed by an animation, not as one move. The tiling
         * glide is the same easing every other window in the compositor gets
         * for being put somewhere it did not walk to. */
        v->tile_tx = x;
        v->tile_ty = y;
        v->tile_anim = TILE_ANIM_GLIDE;
    }
}

/* Everything on `d` that was cut to a screen's measurements, re-cut to the
 * measurements of whichever screen is showing it now. */
void server_desktop_refit(FwmServer *server, int d) {
    if (d < 0 || d >= FWM_DESKTOPS) return;
    desktop_refit_clamp(server, d);
    desktop_refit_fullscreen(server, d);
    /* Tiles are the other thing built from the work area: the splits are
     * fractions, but the box they divide is the monitor's. */
    if (server->desktop_mode[d] == DESKTOP_MODE_TILING) server_apply_tiling(server, d);
}

void server_output_show_desktop(FwmServer *server, FwmOutput *out, int d, int seam) {
    if (!out || d < 0 || d >= FWM_DESKTOPS || server->screen_width <= 0) return;
    if (out->desktop == d) return;

    /* Already up on the other screen: the two trade, which is the only answer
     * that keeps "one desktop, one monitor" true and never leaves a monitor
     * showing nothing. */
    FwmOutput *other = server_output_showing(server, d);
    /* The two desktops are about to cross the gap between the screens; both
     * sides have to know, or the clip would cut each of them off at the edge it
     * is leaving and the trade would look like both desktops blinking out.
     * Cleared as each camera arrives (physics_tick_cb). */
    out->swap_with = other;
    if (other) other->swap_with = out;
    if (other) {
        /* Where each of the two screens is drawing the world RIGHT NOW. The
         * desktops are about to change frames with each other, and the
         * difference between these is exactly the jump that has to be eased
         * away rather than taken in one frame. Read before anything moves. */
        /* Whatever a previous crossing has not finished paying off counts as
         * part of where the world is drawn now, or a trade asked for during one
         * would start from a frame nobody is looking at. */
        double ox = out->box.x - out->camera_x + out->swap_dx;
        double px = other->box.x - other->camera_x + other->swap_dx;
        double oy = out->box.y + out->swap_dy, py = other->box.y + other->swap_dy;
        out->swap_dx0   = (int)lround(px - ox);
        out->swap_dy0   = (int)lround(py - oy);
        other->swap_dx0 = (int)lround(ox - px);
        other->swap_dy0 = (int)lround(oy - py);
        out->swap_dx   = out->swap_dx0;
        out->swap_dy   = out->swap_dy0;
        other->swap_dx = other->swap_dx0;
        other->swap_dy = other->swap_dy0;

        int back = out->desktop;
        /* The trade moves both screens, so both gain a desktop to come back
         * to: each remembers the one it is handing over. */
        other->prev_desktop = other->desktop;
        other->desktop = back;
        /* Only the target moves: the monitor being traded with slides to its
         * new desktop exactly like the one that asked. Writing camera_x here
         * as well teleported it, so half of a swap cut and half of it slid. */
        other->target_camera_x = back * server->screen_width;
        other->cam_free = 0;
    }

    out->prev_desktop = out->desktop;
    out->desktop = d;
    out->target_camera_x = d * server->screen_width;
    if (seam) {
        /* The join is never drawn: jump it, and let the slide animation tell
         * the story instead. */
        out->camera_x = out->target_camera_x;
        out->cam_anim = 0;
    }
    /* Both sides of a trade are now on a different screen than they were, and
     * the two screens need not be the same shape. The desktop `out` left with
     * nobody to trade with is deliberately not refitted: it is on no monitor
     * now, and resizing its windows to the column would be a round of client
     * configures for a screen nobody is looking at — it gets its fitting when
     * some monitor picks it up. */
    server_desktop_refit(server, out->desktop);
    if (other) server_desktop_refit(server, other->desktop);

    server_views_place(server);
    server_request_tray_redraw(server);
}

/* Every window (and every ghost) put back where it belongs on screen. Called
 * whenever a monitor changes which desktop it shows, or the layout changes
 * under them. */
void server_views_place(FwmServer *server) {
    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        server_place_view(server, v, v->x, v->y);
    }
    FwmGhost *g;
    wl_list_for_each(g, &server->ghosts, link) {
        if (g->scene_buffer)
            server_place_node(server, &g->scene_buffer->node,
                              g->x + g->draw_dx, g->y + g->draw_dy, g->w);
    }
    /* Override-redirect X11 surfaces are not views, but they sit on a desktop
     * like everything else and have to travel with it. */
    server_xwl_unmanaged_place(server);
}

/* A world whose columns just changed size keeps every window where it was ON
 * ITS DESKTOP: desktops are one screen apart, so without this a hotplug that
 * changes the size of the largest monitor would deal the windows out to other
 * desktops. */
static void world_reflow(FwmServer *server, int old_w, int old_h) {
    if (old_w <= 0) return;
    int new_w = server->screen_width, new_h = server->screen_height;
    if (new_w == old_w && new_h == old_h) return;

    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        PhysicsBody *b = physics_find_body(&server->physics, v->id);
        int d = b ? b->desktop_id : (int)(v->x / old_w);
        if (d < 0) d = 0;
        if (d >= FWM_DESKTOPS) d = FWM_DESKTOPS - 1;

        double lx = (b ? b->x : (double)v->x) - (double)d * old_w;
        double ly = b ? b->y : (double)v->y;
        /* Order matters: a window wider than the new screen clamps to the left
         * edge rather than off the right one. */
        if (lx > new_w - v->width) lx = new_w - v->width;
        if (lx < 0) lx = 0;
        if (ly > new_h - v->height) ly = new_h - v->height;
        if (ly < 0) ly = 0;

        if (b) {
            b->x = (double)d * new_w + lx;
            b->y = ly;
            v->x = (int)lround(b->x);
            v->y = (int)lround(b->y);
        } else {
            v->x = d * new_w + (int)lround(lx);
            v->y = (int)lround(ly);
        }
        view_sync_position(v);
    }
}

/* This monitor's wallpaper, built for its size and panned by its camera. */
static void output_build_wallpaper(FwmOutput *out) {
    FwmServer *server = out->server;
    server_wallpaper_cancel_job(out);
    server_wallpaper_settle(out);
    if (out->wallpaper) {
        wallpaper_destroy(out->wallpaper);
        out->wallpaper = NULL;
    }
    /* No early return on an empty [[wallpaper]] list any more: that is exactly
     * the case wallpaper_create draws a landscape for. It answers NULL when
     * the generator is off too, so there is still nothing to check here. */
    out->wallpaper = wallpaper_create(server->layer_background, &server->config,
                                      out->wlr_output->name,
                                      out->box.width, out->box.height,
                                      server->wlr_renderer);
    if (!out->wallpaper) return;
    /* Its own strip of the scene, moved onto this monitor. The layers are laid
     * out from 0,0 like every other screen-sized thing. */
    wallpaper_set_origin(out->wallpaper, out->box.x, out->box.y);
    wallpaper_update(out->wallpaper, out->camera_x);
    /* Grass stands in the same tree and must stay above the wallpaper, which
     * has just been added on top of it; the solar system goes back over the
     * wallpaper first. */
    if (out->space_draw) space_draw_raise(out->space_draw);
    if (out->grass) grass_raise(out->grass);
    if (out->star_draw) star_draw_raise(out->star_draw);
    if (server->cava) cava_raise(server->cava);
}

/* This monitor's grass, along the bottom of it. */
static void output_build_grass(FwmOutput *out) {
    FwmServer *server = out->server;
    if (out->grass) {
        grass_destroy(out->grass);
        star_draw_destroy(out->star_draw);
        out->star_draw = NULL;
        out->grass = NULL;
    }
    if (out->box.width <= 0 || out->box.height <= 0) return;
    out->grass = grass_create(server->layer_background, &server->config.grass,
                              out->box.width, out->box.height);
    if (!out->grass) return;
    /* Rooted on the bottom edge of this monitor, which is where the floor of
     * the desktop it shows is (physics.c, floor_y_for). */
    grass_set_origin(out->grass, out->box.x, out->box.y + out->box.height);
}

void server_grass_sync(FwmServer *server) {
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled) continue;
        bool want = server->config.grass.enabled != 0;
        /* Three cases, one rebuild: nothing there and wanted, something there
         * and not, and something there that no longer matches the config. The
         * strip is a picture with no state worth preserving, so regrowing it is
         * the whole of "apply the change". */
        if (want != (o->grass != NULL) || grass_stale(o->grass, &server->config.grass))
            output_build_grass(o);
    }
}

void server_sidebar_sync(FwmServer *server, double dt) {
    const SidebarConfig *cfg = &server->config.sidebar;
    bool want = cfg->enabled != 0;

    /* The feed lives exactly as long as the sidebar is on: off, no command
     * of its runs and no sensor of its is read. */
    if (want && !server->sidebar_feed)
        server->sidebar_feed = sidebar_feed_create(cfg);
    else if (!want && server->sidebar_feed) {
        sidebar_feed_destroy(server->sidebar_feed);
        server->sidebar_feed = NULL;
    }
    sidebar_feed_tick(server->sidebar_feed, dt);

    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        bool here = want && server->sidebar_feed && o->enabled &&
                    o->box.width > 0 && o->box.height > 0;
        if (o->sidebar && (!here || sidebar_stale(o->sidebar, cfg, o->box.width,
                                                  o->box.height))) {
            sidebar_destroy(o->sidebar);
            o->sidebar = NULL;
        }
        if (!here) continue;
        if (!o->sidebar)
            o->sidebar = sidebar_create(server->layer_sidebar, cfg,
                                        o->box.width, o->box.height);
        if (!o->sidebar) continue;
        /* Every tick rather than on the layout change: a screen moved by
         * `fwmctl output position=` keeps its size, so nothing above notices. */
        sidebar_set_origin(o->sidebar, o->box.x, o->box.y);
        sidebar_draw(o->sidebar, cfg, server->sidebar_feed, o->wlr_output->name);
    }
}

void server_orb_sync(FwmServer *server, double dt) {
    const OrbConfig *cfg = &server->config.orb;
    if (!cfg->enabled) {
        if (server->orb) {
            orb_destroy(server->orb);
            server->orb = NULL;
        }
        return;
    }
    /* The monitor it was told to live on, else the primary: a name that is not
     * plugged in must not leave the orb nowhere, so it falls back too. */
    FwmOutput *o = NULL, *it;
    if (cfg->output[0]) {
        wl_list_for_each(it, &server->outputs, link) {
            if (it->enabled && it->box.width > 0 && it->box.height > 0 &&
                strcmp(it->wlr_output->name, cfg->output) == 0) { o = it; break; }
        }
    }
    if (!o) o = server_primary_output(server);
    if (!o) return;
    if (!server->orb)
        server->orb = orb_create(server->layer_sidebar, cfg);
    if (!server->orb) return;
    orb_tick(server->orb, cfg, dt, &o->box, o->wlr_output->name);
}

/* This monitor's status strip, at the top of it. */
static void output_build_tray(FwmOutput *out) {
    FwmServer *server = out->server;
    if (out->tray_buffer) {
        cairo_overlay_destroy(out->tray_buffer);
        out->tray_buffer = NULL;
    }
    /* A fresh buffer has nothing in it, so the record of what was last drawn
     * has to go with the old one. Kept, it says "this strip already shows
     * exactly that" and tray_redraw skips the paint — the new buffer then stays
     * blank until something in it happens to change, which for an idle strip
     * means until the clock rolls over to the next minute. Every rebuild hits
     * this: a second monitor arriving, a mode change, a screen coming back. */
    out->tray_strip = (TrayStrip){0};
    out->tray_buffer = tray_init(server->layer_overlay, out->box.width);
    glass_attach(out->tray_buffer);
    if (!out->tray_buffer) return;
    wlr_scene_node_set_position(&out->tray_buffer->node,
                                out->tray_buffer->node.x + out->box.x,
                                out->tray_buffer->node.y + out->box.y);
    if (server->tray_hidden)
        wlr_scene_node_set_enabled(&out->tray_buffer->node, false);
}

/* Everything sized to a monitor, rebuilt. Called for the first monitor and on
 * every later layout change (hotplug, unplug, mode change) — one path, so a
 * monitor arriving an hour in lands in exactly the state one present at startup
 * would have. */
static void server_output_layout_update(FwmServer *server) {
    /* Fresh boxes first: everything below reads them. */
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        wlr_output_layout_get_box(server->output_layout, o->wlr_output, &o->box);
    }

    FwmOutput *primary = server_primary_output(server);
    /* The last monitor going away leaves nothing to size a desktop against.
     * Keep the world as it was: its windows are still alive, and a size of zero
     * would divide by zero in half the compositor. */
    if (!primary || primary->box.width <= 0 || primary->box.height <= 0) return;

    /* THE STRIDE OF THE STRIP IS THE LARGEST MONITOR, not the primary one.
     *
     * A column has to be at least as big as every screen that will show one. It
     * used to be the primary's size, and a monitor bigger than the primary then
     * had a band of glass along its right and its bottom that was not part of
     * any desktop: tiling stopped short of it (server_work_area cuts the work
     * area to the column), a window could not be moved into it, and nothing
     * could be resting there to be seen. That was the second half of #20.
     *
     * Sized off the biggest instead, no screen is ever bigger than its column
     * and every screen shows a whole desktop. The cost falls the other way and
     * is much cheaper: a screen SMALLER than the stride keeps a dead band, and
     * that band already has answers — the floor is its own monitor's
     * (physics.h, desktop_h), the fence is too (desktop_w), the work area is
     * the monitor's, and anything left standing out there is brought back in by
     * desktop_refit_clamp. */
    int first = server->screen_width == 0;
    int old_w = server->screen_width, old_h = server->screen_height;

    int strip_w = 0, strip_h = 0;
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled || o->box.width <= 0 || o->box.height <= 0) continue;
        if (o->box.width  > strip_w) strip_w = o->box.width;
        if (o->box.height > strip_h) strip_h = o->box.height;
    }
    /* Every monitor disabled but the primary still measurable: keep the world
     * on the one screen we do have rather than collapsing it to nothing. */
    if (strip_w <= 0 || strip_h <= 0) {
        strip_w = primary->box.width;
        strip_h = primary->box.height;
    }

    int resized = strip_w != old_w || strip_h != old_h;

    server->screen_width = strip_w;
    server->screen_height = strip_h;

    if (first) {
        const ConfigOutput *pc = config_find_output(&server->config,
                                                    primary->wlr_output->name);
        primary->desktop = (pc && pc->desktop >= 0) ? pc->desktop : 0;
        wlr_log(WLR_INFO, "desktop is %dx%d (the largest of %d monitor(s))",
                server->screen_width, server->screen_height,
                wl_list_length(&server->outputs));
    }

    if (resized && !first) {
        wlr_log(WLR_INFO, "desktop is now %dx%d", server->screen_width, server->screen_height);
        /* The strip is a frozen photograph of a world that no longer has that
         * shape, and re-photographing every desktop costs more than dropping
         * it. */
        expo_destroy(server);
        world_reflow(server, old_w, old_h);
    }

    /* A monitor that just arrived takes the lowest desktop nobody else has, so
     * plugging one in gives you a fresh screen rather than a copy of one you
     * are already looking at. One that is showing a desktop it lost to another
     * monitor is moved along the same way. */
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled) { o->desktop = -1; continue; }
        FwmOutput *clash = server_output_showing(server, o->desktop);
        if (o->desktop >= 0 && o->desktop < FWM_DESKTOPS && clash == o) continue;

        /* What [[output]] asked for, if nobody else has it. */
        const ConfigOutput *oc = config_find_output(&server->config, o->wlr_output->name);
        if (oc && oc->desktop >= 0 && !server_output_showing(server, oc->desktop)) {
            o->desktop = oc->desktop;
            continue;
        }
        for (int d = 0; d < FWM_DESKTOPS; d++) {
            if (!server_output_showing(server, d)) { o->desktop = d; break; }
        }
    }

    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled) continue;
        o->camera_x = o->target_camera_x = o->desktop * server->screen_width;
        o->cam_anim = 0;
        output_build_wallpaper(o);
        output_build_grass(o);
        output_build_tray(o);
    }

    server_views_place(server);

    /* The bars are built per monitor. Update the strips in place when the
     * instance is already running the right mode, and keep them above the
     * wallpapers just built. */
    if (server->cava && cava_mode(server->cava) == server->config.cava.mode) {
        server_cava_update_strips(server);
        cava_raise(server->cava);
    } else {
        server->cava_applied = -1;
        server_cava_sync(server);
    }

    server_request_tray_redraw(server);

    /* Bars and docks get their screen; tiled desktops get the new splits. */
    layer_arrange(server);
    /* And the lock screen, if one is up: it is sized to a monitor exactly as a
     * bar is, and a monitor that changed shape under it must not be left
     * showing anything but the locker. */
    lock_arrange(server);
    for (int d = 0; d < FWM_DESKTOPS; d++) {
        /* A hotplug deals the desktops out again: one that changed hands, or
         * whose monitor changed mode, is fullscreen — and tiled — at the old
         * screen's size until this. Cheap when nothing moved — the box comes
         * out identical and nothing is sent.
         *
         * The tiles used to wait for the COLUMN to change size, which a
         * monitor smaller than the largest never does. Windows that mapped
         * before it came up (a session restored at login, the second screen
         * slower to wake than the first) stayed cut for the big screen until
         * the first desktop switch refitted them — sometimes, depending only
         * on which got there first. */
        server_desktop_refit(server, d);
    }

    /* The panels and the debug hooks that exist once, now that there is a
     * screen to size them against. */
    if (first) server_output_first_layout(server);

    /* And the palette. The theme was built before any monitor existed — with
     * nothing to be the active screen, it answered from the first [[wallpaper]]
     * layer, which is the OTHER monitor's image as often as not. This is the
     * moment there is a screen to ask. */
    server_palette_sync(server);

    server_reclaim_memory();
}

static void handle_output_layout_change(struct wl_listener *listener, void *data) {
    FwmServer *server = wl_container_of(listener, server, output_layout_change);
    server_output_layout_update(server);
}

/* Defined with the rest of the mode handling below; a screen coming back on
 * needs it, and that path is above it. */
static void output_apply_mode_config(FwmServer *server, FwmOutput *out);

/* ── turning a monitor off and on ─────────────────────────────────────────
 *
 * Three things have to move together, and every path below goes through these
 * two helpers so they cannot drift apart:
 *
 *   the OUTPUT itself   — the panel's backlight, via a commit;
 *   the LAYOUT          — a dark monitor must not be in it, or it still holds a
 *                         desktop and windows can be placed on a screen nobody
 *                         can see;
 *   the SCENE OUTPUT    — destroyed with the layout output, so re-lighting a
 *                         monitor has to build a new one or it stays black
 *                         while claiming to be on.
 *
 * Everything sized to the monitor (wallpaper, status strip) goes too: it is
 * rebuilt from the layout-change event when the screen comes back, and left in
 * place it would sit at coordinates the remaining monitors have since moved
 * into. */
static void output_leave_layout(FwmServer *server, FwmOutput *out) {
    /* Bars and docks anchored to this screen go with it — the same thing that
     * happens when a monitor is unplugged, and for the same reason: they hold a
     * pointer to it and are laid out against a box that is about to be zero. */
    layer_output_gone(server, out->wlr_output);
    server_wrap_slide_stop(server, out);
    server_wallpaper_cancel_job(out);
    server_wallpaper_settle(out);
    if (out->wallpaper) {
        wallpaper_destroy(out->wallpaper);
        out->wallpaper = NULL;
    }
    if (out->grass) {
        grass_destroy(out->grass);
        out->grass = NULL;
    }
    server_space_output_gone(server, out);
    sidebar_destroy(out->sidebar);
    out->sidebar = NULL;
    if (out->tray_buffer) {
        cairo_overlay_destroy(out->tray_buffer);
        out->tray_buffer = NULL;
        out->tray_strip = (TrayStrip){0};
    }
    wlr_output_layout_remove(server->output_layout, out->wlr_output);
    out->box = (struct wlr_box){0};
    out->desktop = -1;
    out->prev_desktop = -1;
}

static void output_join_layout(FwmServer *server, FwmOutput *out) {
    const ConfigOutput *cfg = config_find_output(&server->config, out->wlr_output->name);
    /* Re-adding a monitor where it already stands still fires the layout's
     * change event, and that rebuilds every monitor's wallpaper, grass and tray
     * on this thread. A reload goes through here for every screen. */
    struct wlr_output_layout_output *cur =
        wlr_output_layout_get(server->output_layout, out->wlr_output);
    bool in_place = false;
    if (cur && cfg && cfg->have_pos)
        in_place = !cur->auto_configured && cur->x == cfg->x && cur->y == cfg->y;
    else if (cur && out->manual_pos)
        in_place = !cur->auto_configured && cur->x == out->manual_x && cur->y == out->manual_y;
    else if (cur)
        in_place = cur->auto_configured;

    if (in_place)
        ;
    else if (cfg && cfg->have_pos)
        wlr_output_layout_add(server->output_layout, out->wlr_output, cfg->x, cfg->y);
    else if (out->manual_pos)
        wlr_output_layout_add(server->output_layout, out->wlr_output,
                              out->manual_x, out->manual_y);
    else
        wlr_output_layout_add_auto(server->output_layout, out->wlr_output);

    /* A monitor that has never been in the layout, or that left it while it was
     * dark, has no scene output — nothing would ever be composited onto it. */
    if (!wlr_scene_get_scene_output(server->scene, out->wlr_output)) {
        struct wlr_output_layout_output *l_output =
            wlr_output_layout_get(server->output_layout, out->wlr_output);
        struct wlr_scene_output *scene_output =
            wlr_scene_output_create(server->scene, out->wlr_output);
        if (l_output && scene_output)
            wlr_scene_output_layout_add_output(server->scene_layout, l_output, scene_output);
    }
}

/* The cursor is standing on a screen that just went dark, so it is nowhere.
 * Put it in the middle of a monitor that still exists — a pointer off every
 * output means the next click and every "which monitor am I at" question fall
 * back to guesses. */
static void cursor_to_output(FwmServer *server, FwmOutput *out) {
    if (!server->cursor || !out || out->box.width <= 0) return;
    wlr_cursor_warp(server->cursor, NULL,
                    out->box.x + out->box.width / 2.0,
                    out->box.y + out->box.height / 2.0);
}

/* Work on that monitor from now on.
 *
 * "Which monitor am I at" is answered by where the pointer stands
 * (server_active_output), so moving there IS moving the pointer — a bind that
 * only shuffled the keyboard focus would leave the next super+1 switching the
 * desktop on the screen the hand left behind. The keyboard follows: whatever is
 * under the pointer once it lands, else the newest window on that screen's
 * desktop, which is server_refocus's whole job. */
void server_focus_output(FwmServer *server, FwmOutput *out) {
    if (!out || !out->enabled || out->box.width <= 0) return;
    if (server->cursor
     && server_output_at(server, server->cursor->x, server->cursor->y) == out)
        return;   /* already standing there */
    cursor_to_output(server, out);
    server_refocus(server, out->desktop, NULL);
    /* wlr_cursor_warp raises no motion event, so without this the seat's
     * pointer focus stays on the monitor the hand just left and the first
     * click after the bind lands there. */
    server_pointer_resync(server);
    /* And the same for the palette the un-tied panels use: the warp moved the
     * hand to another screen without a motion event to notice it. */
    server_palette_sync(server);
}

/* Light one monitor or put it out, with nothing standing in the way. Returns 1
 * if anything changed. */
static int output_set_enabled(FwmServer *server, FwmOutput *out, int on) {
    if (!out || out->enabled == !!on) return 0;

    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, on);
    if (on) {
        struct wlr_output_mode *mode = wlr_output_preferred_mode(out->wlr_output);
        if (mode) wlr_output_state_set_mode(&state, mode);
    }
    wlr_output_commit_state(out->wlr_output, &state);
    wlr_output_state_finish(&state);
    out->enabled = on;

    /* Whichever way this went, the screen is no longer the idle timer's: one
     * turned off as a screen stays off until something turns it back on, and
     * one turned on has been lit by a hand rather than by a keystroke. */
    server_idle_set_blanked(server, out, 0);

    if (on) {
        /* Lit with the preferred mode above, which is only a starting point:
         * a screen coming back has to come back the shape the file asked for,
         * or the lid closing and opening would silently undo it. */
        output_apply_mode_config(server, out);
        output_join_layout(server, out);
    } else {
        /* Anchored to the strip on a screen that is going dark. */
        if (server->modes_buffer) server_kill_modes_menu(server);
        if (server->stats_buffer) server_kill_stats_menu(server);
        output_leave_layout(server, out);
    }
    wlr_log(WLR_INFO, "output %s: %s", out->wlr_output->name, on ? "on" : "off");

    /* Both branches above fired the layout's change event, which rebuilds the
     * world; all that is left is the pointer, which may be standing on a screen
     * that no longer exists. */
    if (!on) cursor_to_output(server, server_primary_output(server));
    return 1;
}

/* The same thing asked for by a person: a keybind, `fwmctl dispatch`, or the
 * lid coming down. Refuses to put out the last lit screen — a session with no
 * output has nowhere left to show the bind that would bring one back, and the
 * config's own `enabled = false` is not routed through here precisely so a file
 * that turns a monitor off before its neighbour has arrived still works. */
int server_output_set_enabled(FwmServer *server, FwmOutput *out, int on) {
    if (!out || out->enabled == !!on) return 0;
    if (!on) {
        int others = 0;
        FwmOutput *o;
        wl_list_for_each(o, &server->outputs, link)
            if (o != out && o->enabled) others++;
        if (!others) {
            wlr_log(WLR_INFO, "output %s: refusing to turn off the last screen",
                    out->wlr_output->name);
            return 0;
        }
    }
    if (!output_set_enabled(server, out, on)) return 0;
    /* Remembered so the next config reload does not undo it. Cleared by
     * turning the screen back on, whoever asks. */
    out->forced_off = !on;
    return 1;
}

/* ── resolution, scale and rotation ───────────────────────────────────────
 *
 * One entry point, used by both `[[output]]` and `fwmctl output`, so a
 * resolution set from the socket goes through exactly the code a reload does.
 * Everything it changes lands in ONE commit that is tested first: a monitor
 * that cannot do what was asked is left running what it was running, which
 * matters more here than anywhere else in fwm — the failure mode of getting
 * this wrong is a black screen with no way left to type the undo. */

FwmOutput *server_output_for(FwmServer *server, struct wlr_output *wlr_output) {
    if (!wlr_output) return NULL;
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (o->wlr_output == wlr_output) return o;
    }
    return NULL;
}

FwmOutput *server_output_find(FwmServer *server, const char *name) {
    if (!name) return NULL;
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (o->wlr_output->name && strcmp(o->wlr_output->name, name) == 0) return o;
    }
    return NULL;
}

/* The advertised mode that best answers width×height[@refresh], or NULL if the
 * monitor advertises none that fits.
 *
 * With no refresh asked for, the highest one at that size wins: a screen that
 * can do 144Hz should not be driven at 60 because 60 happened to be listed
 * first. With one asked for, it has to be within a hertz — near enough to
 * cover 59.94 written as 60, far enough from handing someone 144 when they
 * asked for 60. */
static struct wlr_output_mode *output_pick_mode(struct wlr_output *wlr_output,
                                                int w, int h, int refresh) {
    struct wlr_output_mode *mode, *best = NULL;
    wl_list_for_each(mode, &wlr_output->modes, link) {
        if (mode->width != w || mode->height != h) continue;
        if (refresh > 0) {
            if (abs(mode->refresh - refresh) > 1000) continue;
            if (!best || abs(mode->refresh - refresh) < abs(best->refresh - refresh))
                best = mode;
        } else if (!best || mode->refresh > best->refresh) {
            best = mode;
        }
    }
    return best;
}

/* Tacked onto a failure message: what the monitor would have accepted. A
 * rejected mode is nearly always a typo or a guess, and the list is the answer
 * to the question the error otherwise leaves the user holding. */
static void output_append_modes(struct wlr_output *wlr_output, char *err, size_t err_len) {
    size_t len = strlen(err);
    if (wl_list_empty(&wlr_output->modes) || len + 16 >= err_len) return;

    len += (size_t)snprintf(err + len, err_len - len, " — available:");
    struct wlr_output_mode *mode;
    wl_list_for_each(mode, &wlr_output->modes, link) {
        int n = snprintf(err + len, err_len - len, " %dx%d@%.2f",
                         mode->width, mode->height, mode->refresh / 1000.0);
        if (n < 0 || len + (size_t)n >= err_len) {
            /* Out of room: say so rather than end on a half-written mode. */
            snprintf(err + len, err_len - len, " ...");
            return;
        }
        len += (size_t)n;
    }
}

FwmOutputSetup server_output_setup_from_config(const ConfigOutput *cfg) {
    FwmOutputSetup s = {0};
    if (!cfg) return s;
    if (cfg->have_mode) {
        s.have_mode = 1;
        s.mode_w = cfg->mode_w;
        s.mode_h = cfg->mode_h;
        s.mode_refresh = cfg->mode_refresh;
    }
    if (cfg->scale > 0.0)    { s.have_scale = 1;     s.scale = cfg->scale; }
    if (cfg->transform >= 0) { s.have_transform = 1; s.transform = cfg->transform; }
    if (cfg->have_pos)       { s.have_pos = 1;       s.x = cfg->x; s.y = cfg->y; }
    if (cfg->adaptive_sync >= 0) {
        s.have_adaptive_sync = 1;
        s.adaptive_sync = cfg->adaptive_sync;
    }
    if (cfg->allow_tearing >= 0) {
        s.have_allow_tearing = 1;
        s.allow_tearing = cfg->allow_tearing;
    }
    return s;
}

bool server_output_apply_setup(FwmServer *server, FwmOutput *out,
                               const FwmOutputSetup *s, char *err, size_t err_len) {
    #define FAIL(...) do { if (err && err_len) snprintf(err, err_len, __VA_ARGS__); \
                           return false; } while (0)

    if (err && err_len) err[0] = '\0';
    if (!out || !s) FAIL("no such monitor");

    struct wlr_output *wlr_output = out->wlr_output;
    bool commit = s->have_mode || s->have_scale || s->have_transform ||
                  s->have_adaptive_sync;

    /* A dark monitor is out of the layout and running no mode at all; the
     * commit below would either fail or quietly light it back up, and neither
     * is what the caller asked for. */
    if (commit && !out->enabled)
        FAIL("%s is off — turn it on first", wlr_output->name);

    /* Adaptive sync is asked of the driver and the panel, and a screen without
     * it should say so in those words. Left to the commit it would come back as
     * the generic "rejected the change", which reads like a bad value rather
     * than hardware that simply cannot. Only turning it ON can fail this way:
     * off is what a screen that has never heard of it is already doing. */
    if (s->have_adaptive_sync && s->adaptive_sync && !wlr_output->adaptive_sync_supported)
        FAIL("%s does not support adaptive sync", wlr_output->name);

    if (commit) {
        struct wlr_output_state state;
        wlr_output_state_init(&state);

        bool custom = false;
        if (s->have_mode) {
            struct wlr_output_mode *mode =
                output_pick_mode(wlr_output, s->mode_w, s->mode_h, s->mode_refresh);
            if (mode) {
                wlr_output_state_set_mode(&state, mode);
            } else {
                /* Either the monitor lists no modes at all (the nested and
                 * headless backends are simply resizable) or it lists none
                 * that fit and the user means it. The test below is what
                 * decides whether the hardware agrees. */
                wlr_output_state_set_custom_mode(&state, s->mode_w, s->mode_h,
                                                 s->mode_refresh);
                custom = true;
            }
        }
        if (s->have_scale)     wlr_output_state_set_scale(&state, (float)s->scale);
        if (s->have_transform) wlr_output_state_set_transform(&state,
                                   (enum wl_output_transform)s->transform);
        if (s->have_adaptive_sync)
            wlr_output_state_set_adaptive_sync_enabled(&state, s->adaptive_sync != 0);

        bool ok = wlr_output_test_state(wlr_output, &state) &&
                  wlr_output_commit_state(wlr_output, &state);
        wlr_output_state_finish(&state);

        if (!ok) {
            if (err && err_len) {
                snprintf(err, err_len, "%s rejected the change", wlr_output->name);
                if (s->have_mode) output_append_modes(wlr_output, err, err_len);
            }
            return false;
        }

        wlr_log(WLR_INFO, "output %s: now %dx%d@%.2f%s, scale %.2f, transform %s, "
                          "adaptive sync %s",
                wlr_output->name, wlr_output->width, wlr_output->height,
                wlr_output->refresh / 1000.0, custom ? " (custom mode)" : "",
                wlr_output->scale, config_transform_name(wlr_output->transform),
                wlr_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED
                    ? "on" : "off");
    }

    /* Not a commit and not the hardware's business: fwm keeps this one and
     * reads it when it builds a frame. A monitor that is off can still be told
     * it, which is why it sits outside the block above — the answer is the same
     * whenever it comes back on. */
    if (s->have_allow_tearing) out->allow_tearing = s->allow_tearing;

    /* Moving a screen is layout work, not a commit: the monitor draws exactly
     * what it drew, it is the world around it that shifts. */
    if (s->have_pos) {
        out->manual_pos = 1;
        out->manual_x = s->x;
        out->manual_y = s->y;
        if (out->enabled)
            wlr_output_layout_add(server->output_layout, wlr_output, s->x, s->y);
    }

    return true;
    #undef FAIL
}

/* What `[[output]]` asks for, applied to a monitor that is on. Called from the
 * config paths only; a mode the hardware refuses is logged and the screen goes
 * on running what it was running. */
static void output_apply_mode_config(FwmServer *server, FwmOutput *out) {
    const ConfigOutput *cfg = config_find_output(&server->config, out->wlr_output->name);
    if (!cfg) return;
    FwmOutputSetup setup = server_output_setup_from_config(cfg);

    /* A file is written once and carried between machines, so an entry asking
     * for VRR must not take the rest of itself down on a screen that has none:
     * apply_setup is all-or-nothing by design, and without this the laptop
     * panel would silently lose the mode, the scale and the position too, for
     * a line about adaptive sync. Dropped and reported, the way load_outputs
     * treats every other value it cannot use. `fwmctl` keeps the strict
     * behaviour — a command typed at a screen that is right there should
     * refuse rather than half-obey. */
    if (setup.have_adaptive_sync && setup.adaptive_sync &&
        !out->wlr_output->adaptive_sync_supported) {
        wlr_log(WLR_INFO, "[[output]] %s: adaptive_sync ignored — this screen does not "
                          "support it", cfg->name);
        setup.have_adaptive_sync = 0;
    }

    /* What the screen is already running is not asked for again. Every reload
     * used to re-commit the same 1920x1080@180 and scale to DP-2: a modeset on
     * the hardware, and a layout change that rebuilt every monitor's wallpaper
     * on the compositor's thread — the stall super+shift+r was known for. */
    struct wlr_output *wo = out->wlr_output;
    if (setup.have_mode) {
        struct wlr_output_mode *m =
            output_pick_mode(wo, setup.mode_w, setup.mode_h, setup.mode_refresh);
        if (m ? m == wo->current_mode
              : (wo->width == setup.mode_w && wo->height == setup.mode_h &&
                 (setup.mode_refresh <= 0 || abs(wo->refresh - setup.mode_refresh) <= 1000)))
            setup.have_mode = 0;
    }
    if (setup.have_scale && fabs(wo->scale - setup.scale) < 1e-4) setup.have_scale = 0;
    if (setup.have_transform && (int)wo->transform == setup.transform) setup.have_transform = 0;
    if (setup.have_adaptive_sync &&
        (wo->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) == (setup.adaptive_sync != 0))
        setup.have_adaptive_sync = 0;

    if (!setup.have_mode && !setup.have_scale && !setup.have_transform &&
        !setup.have_adaptive_sync && !setup.have_allow_tearing) return;
    /* Position is output_join_layout's job on this path — it runs for monitors
     * with no mode to set too, so letting it own x/y keeps one answer. */
    setup.have_pos = 0;

    char err[512];
    if (!server_output_apply_setup(server, out, &setup, err, sizeof err))
        wlr_log(WLR_ERROR, "[[output]] %s: %s", cfg->name, err);
}

/* ── the laptop lid ───────────────────────────────────────────────────────
 *
 * Which monitor is the built-in panel is not something the kernel tells us in
 * any usable way, so it is read off the connector name — eDP, LVDS and DSI are
 * the three that mean "soldered to the machine". Every other compositor draws
 * the line in the same place. */
FwmOutput *server_internal_output(FwmServer *server) {
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        const char *n = o->wlr_output->name;
        if (!n) continue;
        if (strncmp(n, "eDP", 3) == 0 || strncmp(n, "LVDS", 4) == 0 ||
            strncmp(n, "DSI", 3) == 0) return o;
    }
    return NULL;
}

/* Closing the lid puts the panel out, opening it brings it back.
 *
 * server_output_set_enabled refuses to turn off the last screen, which is
 * exactly the right answer for a laptop with nothing plugged in: shutting the
 * lid there is a suspend for logind to handle, not a request to leave the
 * session running on no display at all. */
void server_lid_changed(FwmServer *server, int closed) {
    FwmOutput *panel = server_internal_output(server);
    if (!panel) return;
    if (closed) server_output_set_enabled(server, panel, 0);
    else        server_output_set_enabled(server, panel, 1);
}

/* Put one monitor where [[output]] says, in the mode it says, or leave it as
 * the backend brought it up. Called when a monitor arrives and again on every
 * config reload, so moving or resizing a screen in config.toml takes effect
 * without a restart — and so a `fwmctl output` experiment is undone by the
 * same reload that undoes a `fwmctl set`.
 *
 * `enabled = false` in the file is honoured; a monitor turned off at RUNTIME
 * (the lid, the keybind) is left alone — the file did not ask for it, and a
 * reload must not light up the panel of a closed laptop. */
static void output_apply_config(FwmServer *server, FwmOutput *out) {
    const ConfigOutput *cfg = config_find_output(&server->config, out->wlr_output->name);
    int want_on = !cfg || cfg->enabled;

    if (!want_on) {
        output_set_enabled(server, out, 0);
        return;
    }
    /* The file says on. A monitor the FILE turned off comes back — that is the
     * reload doing its job — but one a person turned off stays off. */
    if (!out->enabled) {
        if (out->forced_off) return;
        output_set_enabled(server, out, 1);   /* which applies the mode too */
        return;
    }

    output_apply_mode_config(server, out);
    output_join_layout(server, out);
}

/* Every monitor re-placed from the current config. */
void server_outputs_apply_config(FwmServer *server) {
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) output_apply_config(server, o);
    /* Each add/remove above already fired the layout's change event, which is
     * what resizes the world and rebuilds what hangs off it. */

    /* A reload is the file having the last word, so a `desktop =` that changed
     * moves the monitor now — unlike at startup, where it is only a preference
     * among the free ones. Anything already showing that desktop trades, the
     * same as a desktop bind. */
    wl_list_for_each(o, &server->outputs, link) {
        if (!o->enabled) continue;
        const ConfigOutput *oc = config_find_output(&server->config, o->wlr_output->name);
        if (oc && oc->desktop >= 0) server_output_show_desktop(server, o, oc->desktop, 0);
    }
}

static void handle_new_output(struct wl_listener *listener, void *data) {
    FwmServer *server = wl_container_of(listener, server, new_output);
    struct wlr_output *wlr_output = data;

    wlr_output_init_render(wlr_output, server->wlr_allocator, server->wlr_renderer);

    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);

    struct wlr_output_mode *mode = wlr_output_preferred_mode(wlr_output);
    if (mode) {
        wlr_output_state_set_mode(&state, mode);
    }
    wlr_output_commit_state(wlr_output, &state);
    wlr_output_state_finish(&state);

    FwmOutput *output = calloc(1, sizeof(FwmOutput));
    if (!output) return;
    output->server = server;
    output->wlr_output = wlr_output;
    output->enabled = 1;
    /* -1 is "no desktop yet": the layout update below hands it the one
     * [[output]] asks for, or the lowest no other monitor is showing. */
    output->desktop = -1;
    output->prev_desktop = -1;

    const ConfigOutput *cfg = config_find_output(&server->config, wlr_output->name);
    wlr_log(WLR_INFO, "output %s: %dx%d, scale %.2f%s", wlr_output->name,
            wlr_output->width, wlr_output->height, wlr_output->scale,
            cfg ? " ([[output]] entry found)" : "");

    output->frame.notify = handle_output_frame;
    output->destroy.notify = handle_output_destroy;
    wl_signal_add(&wlr_output->events.frame, &output->frame);
    wl_signal_add(&wlr_output->events.destroy, &output->destroy);
    wl_list_insert(&server->outputs, &output->link);

    /* Its ext-workspace group, before the layout hands it a desktop: the next
     * sync has to have somewhere to put that desktop. */
    workspace_output_added(server, output);

    /* In the list BEFORE it joins the layout: adding fires the layout's change
     * event, and the handler walks server->outputs to find the primary. The
     * scene output is built by output_join_layout, the one path that knows a
     * monitor is only really on when it has all three of output, layout entry
     * and scene output. */
    output_apply_config(server, output);
}

/* The first output in the layout: everything below exists once and needs a
 * world to be sized against, so it cannot run before one arrives. */
static void server_output_first_layout(FwmServer *server) {
    server_video_sync(server); // begin driving frames if the wallpaper is a video

    server->welcome_buffer = welcome_show(server->layer_overlay, server->screen_width, server->screen_height, &server->config);

    // A config so broken that the built-in binds had to stand in is worth
    // explaining up front — the user's own keys will not work. Lesser
    // problems only light up the tray pill.
    if (server->config.fallback_binds && server->config.error_count > 0) {
        server->errors_buffer = errors_show(server->layer_overlay, server->screen_width,
                                            server->screen_height, &server->config);
        server_request_tray_redraw(server);
    }

    // Debug: FWM_TEST_CAMERA=N parks the camera on desktop N at startup.
    // Wallpaper panning and the desktop slide are otherwise only reachable
    // through keybinds, which a nested test run cannot press.
    const char *tc = getenv("FWM_TEST_CAMERA");
    if (tc) {
        int d = atoi(tc);
        if (d < 0) d = 0;
        if (d > FWM_DESKTOPS - 1) d = FWM_DESKTOPS - 1;
        FwmOutput *po = server_primary_output(server);
        if (po) {
            po->desktop = d;
            po->camera_x = po->target_camera_x = d * server->screen_width;
            wallpaper_update(po->wallpaper, po->camera_x);
        }
    }

    // Debug: FWM_TEST_ACTION=<action> dispatches one action a second after
    // startup. Key injection into a nested run is impossible, so this is
    // the only way to exercise a bind's code path in a test.
    const char *ta = getenv("FWM_TEST_ACTION");
    if (ta) {
        struct wl_event_loop *el = wl_display_get_event_loop(server->wl_display);
        server->test_action = strdup(ta);
        server->test_action_timer =
            wl_event_loop_add_timer(el, test_action_cb, server);
        if (server->test_action_timer) {
            wl_event_source_timer_update(server->test_action_timer, 1500);
        }
    }

    // Debug: FWM_TEST_GRAVITY=<scale> starts with gravity on. fwm boots in
    // zero-g and gravity is only reachable through cycle_gravity, so a
    // nested run can otherwise never make a window fall — which means the
    // impact effects (shake, squash) cannot be exercised at all.
    const char *tg = getenv("FWM_TEST_GRAVITY");
    if (tg) {
        double g = atof(tg);
        if (g < 0.0) g = 0.0;
        if (g > 2.0) g = 2.0;
        server->physics.gravity_scale = g;
    }

    // Debug: FWM_OPEN_PICKER=1 opens the wallpaper picker at startup —
    // same purpose as FWM_SHOW_HINTS, since a nested run has no way to
    // press the bind.
    if (getenv("FWM_OPEN_PICKER")) {
        launcher_toggle_wallpapers(server->launcher);
    }

    // Debug: FWM_SHOW_HINTS=1 opens the bind help at startup, so the
    // overlay can be checked in a nested run without a keyboard.
    if (getenv("FWM_SHOW_HINTS") && !server->hints_buffer) {
        server->hints_buffer = hints_show(server->layer_overlay, server->screen_width, server->screen_height, &server->config);
    }
}

/* swayidle and friends turning the display off.
 *
 * fwm now blanks on its own timer as well ([idle], src/server_idle.c), and this
 * stays for the sessions that would rather drive it from outside: an external
 * daemon can do more than two numbers can — dim first, blank later, a different
 * timeout on battery — and the way it reaches the monitor is this protocol.
 * Setting [idle] blank_after = 0 leaves the whole question to whatever is
 * listening here. */
static void handle_output_power_set_mode(struct wl_listener *listener, void *data) {
    FwmServer *server = wl_container_of(listener, server, output_power_set_mode);
    const struct wlr_output_power_v1_set_mode_event *event = data;
    if (!event->output || !event->output->allocator) return;

    int on = event->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON;

    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, on);
    wlr_output_commit_state(event->output, &state);
    wlr_output_state_finish(&state);

    /* Tell the idle timer what was done behind its back, so the two agree on
     * which screens are dark. This one path DOES hand a screen to it: a daemon
     * blanking on idle means the same thing fwm's own timer means, and the next
     * keystroke should light it. */
    server_idle_set_blanked(server, server_output_for(server, event->output), !on);
}


/* Called once from server_init(). */
void server_output_register(FwmServer *server) {
    server->new_output.notify = handle_new_output;
    wl_signal_add(&server->wlr_backend->events.new_output, &server->new_output);

    /* Every monitor arriving, leaving or changing mode ends here — including
     * the destroy path, which the layout handles for us. */
    server->output_layout_change.notify = handle_output_layout_change;
    wl_signal_add(&server->output_layout->events.change, &server->output_layout_change);

    if (server->output_power) {
        server->output_power_set_mode.notify = handle_output_power_set_mode;
        wl_signal_add(&server->output_power->events.set_mode, &server->output_power_set_mode);
    }
}
