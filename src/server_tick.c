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

/* The heartbeat: the fixed-step simulation tick, everything it drives (impact
 * squash and camera shake, the drag pendulum, the free-rotation angle the
 * renderer draws), and the two timers that pace the compositor when nothing
 * else is damaging the scene. Split out of server.c; see server_internal.h. */
#include "server.h"
#include "server_journal.h"
#include "ui/toast.h"
#include "view.h"
#include "physics.h"
#include "layer.h"
#include "lock.h"
#include "foreign.h"
#include "workspace.h"
#include "urgent.h"
#include "ipc.h"
#include <signal.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include "ui/tray.h"
#include "ui/modes.h"
#include "ui/stats_menu.h"
#include "ui/welcome.h"
#include "ui/launcher.h"
#include "ui/osd.h"
#include "volume.h"
#include "ui/radial.h"
#include "ui/mixer.h"
#include "ui/cairo_overlay.h"
#include "wallpaper.h"
#include "cava.h"
#include "orb.h"
#include "grass.h"
#include "star_draw.h"
#include "sound.h"
#include "ram.h"
#include "group.h"
#include "expo.h"
#include "shadow.h"
#include "snapshot.h"
#include "server_internal.h"
#include "glass.h"
#include "theme.h"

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
#include <wlr/types/wlr_pointer_gestures_v1.h>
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

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
/* Impacts only matter if the user can see them: a window landing on desktop 7
 * must not shake the view of someone working on desktop 0. */
#define SHAKE_MAX_PX      14.0
#define SHAKE_FULL_SPEED  2000.0  /* px/s that produces a full-strength shake */
#define SHAKE_DECAY       9.0     /* 1/s; ~0.3s until it dies out */

/* Peak deformation for a window taking `speed`. The shake wants gentle impacts
 * damped because it is intrusive; the squash wants them SEEN, so the curve
 * bends the other way — squaring it (measured) turned an ordinary landing at
 * ~600 px/s into a 3.7% dent.
 *
 * Linear was still too flat at the low end: window-on-window contacts in real
 * use land around 200-300 px/s (measured in a nested run: 0.053 and 0.067,
 * i.e. 5-7%, which reads as "there is no animation between windows"), while
 * only a long fall onto the floor reaches four figures. sqrt lifts the gentle
 * half of the range without touching the cap: 200 px/s -> 14%, 500 -> 22%,
 * 900+ -> the full 30%. */
#define SQUASH_FULL_SPEED 900.0
#define SQUASH_MAX_AMOUNT 0.24

static void server_squash_from_impact(FwmServer *server, uint32_t id,
                                      double nx, double ny, double speed) {
    double strength = server->config.effects.squash;
    if (strength <= 0.0 || id == 0) return;  /* id 0 is a wall, nothing to squash */
    FwmView *v = server_find_view(server, id);
    if (!v) return;

    double f = speed / SQUASH_FULL_SPEED;
    if (f > 1.0) f = 1.0;
    view_start_squash(v, nx, ny, strength * SQUASH_MAX_AMOUNT * sqrt(f));
}

/* How heavy a window has to be for the knock to sound its natural pitch — the
 * same middling window MASS_REF_AREA describes, at the default density. */
#define SOUND_REF_MASS 46.0

/* Play one impact. The two numbers are the whole of the sound design: how hard
 * it was hit, and how big the thing that was hit is. */
static void server_sound_from_impact(FwmServer *server, const PhysicsImpact *im) {
    const SoundConfig *sc = &server->config.sound;

    double span = sc->max_speed - sc->min_speed;
    if (span <= 0.0) return;
    double gain = (im->speed - sc->min_speed) / span;
    if (gain <= 0.0) return;      /* a nudge, not a knock */
    if (gain > 1.0) gain = 1.0;

    /* Heavier windows knock deeper: the same sample played slower IS a bigger
     * object, which is why this is a pitch and not a second file. Taken from the
     * heavier of the two bodies, since that is the one whose voice you would
     * hear; a wall (id 0) has no body and simply does not vote. */
    double mass = 0.0;
    PhysicsBody *a = im->id_a ? physics_find_body(&server->physics, im->id_a) : NULL;
    PhysicsBody *b = im->id_b ? physics_find_body(&server->physics, im->id_b) : NULL;
    if (a && a->mass > mass) mass = a->mass;
    if (b && b->mass > mass) mass = b->mass;

    double pitch = 1.0;
    if (mass > 1.0) pitch = pow(SOUND_REF_MASS / mass, 0.15);

    /* A few percent of scatter, taken from where the hit happened rather than
     * from a random number: two windows resting against each other can bump
     * repeatedly, and identical clicks in a row sound like a stuck machine
     * rather than like objects. */
    int jig = ((int)(fabs(im->x) + fabs(im->y) * 7.0)) % 21 - 10;
    pitch *= 1.0 + 0.04 * (jig / 10.0);

    sound_play(server->sound, gain, pitch);
}

/* ── hit points ──────────────────────────────────────────────────────── */

static double server_now_s(void);

/* One side of a collision, worked out against the other. See [physics] hp in
 * config.h for the formula and why it is shaped that way; in short, damage is
 * the attacker's mass scaled by the square of how far past the break speed the
 * blow landed, and it is compared against the defender's mass ONCE. Nothing is
 * accumulated, so surviving a hit leaves a window in perfect health.
 *
 * `attacker` NULL means a wall hit: walls are scenery and deal no damage at
 * all, or a window dropped from the top of the screen would shatter on the
 * floor every time it was thrown. */
static void server_damage_one(FwmServer *server, const PhysicsBody *attacker,
                              const PhysicsBody *victim, double speed) {
    if (!attacker || !victim) return;

    const PhysicsConfig *pc = &server->config.physics;
    double v_break = pc->hp_break_speed > 0.0 ? pc->hp_break_speed : pc->max_throw_speed;
    if (v_break <= 0.0) return;

    double r = speed / v_break;
    double damage = attacker->mass * r * r * physics_body_hardness(attacker);
    double hp = physics_body_hp(victim);
    if (damage <= hp) return;

    FwmView *v = server_find_view(server, victim->id);
    if (!v) return;
    /* Once is enough: a window caught between two others takes both blows in
     * the same frame, and the second must not queue a second close. Past the
     * grace period the client has visibly declined, and the next hard enough
     * hit asks again — see FwmView.dying_at. */
    double now = server_now_s();
    if (v->dying && now - v->dying_at < HP_CLOSE_GRACE_S) return;
    v->dying = 1;
    v->dying_at = now;

    wlr_log(WLR_DEBUG, "window %u destroyed: %.1f damage vs %.1f hp at %.0f px/s",
            victim->id, damage, hp, speed);
    view_send_close(v);
}

static void server_damage_from_impact(FwmServer *server, const PhysicsImpact *im) {
    PhysicsBody *a = im->id_a ? physics_find_body(&server->physics, im->id_a) : NULL;
    PhysicsBody *b = im->id_b ? physics_find_body(&server->physics, im->id_b) : NULL;
    /* Both directions from the one approach speed: two equal windows meeting
     * fast enough destroy each other, which is the honest reading of a
     * collision and the one the asymmetry of mass already softens. */
    server_damage_one(server, a, b, im->speed);
    server_damage_one(server, b, a, im->speed);
}

static void server_consume_impacts(FwmServer *server) {
    double shake = server->config.effects.camera_shake;
    double squash = server->config.effects.squash;
    int hp = server->config.physics.hp;
    if (shake <= 0.0 && squash <= 0.0 && !server->sound && !hp) {
        server->physics.impact_count = 0;
        return;
    }

    /* An impact shakes the monitor SHOWING the desktop it happened on — and
     * only that one. A window landing on desktop 3 must not jolt the screen
     * next to it that is showing desktop 7. */
    for (int i = 0; i < server->physics.impact_count; i++) {
        const PhysicsImpact *im = &server->physics.impacts[i];
        /* A contact point sits ON the surface it hit, so a wall impact lands
         * just OUTSIDE the play area: the right wall's inner face is at
         * the far end of the world, which divides to one desktop past the
         * last — a desktop that does not exist — and every hit against it was
         * silently dropped. (The left wall only escaped because C truncates
         * -2/1920 toward zero.) Clamp into the real range instead of trusting
         * the division. */
        int impact_d = (int)(im->x / server->screen_width);
        if (impact_d < 0) impact_d = 0;
        if (impact_d > FWM_DESKTOPS - 1) impact_d = FWM_DESKTOPS - 1;

        /* Before the "is anyone watching" test below, and deliberately: the
         * shake and the knock are presentation and there is no point spending
         * them on a desktop nobody can see, but a window crushed on desktop 7
         * is crushed whether or not you were there to watch it happen. */
        if (hp) server_damage_from_impact(server, im);

        FwmOutput *out = server_output_showing(server, impact_d);
        if (!out) continue;   /* nobody is watching that desktop */

        /* The normal points from A to B, so it faces the contact for A and
         * away from it for B — flip it for B. */
        server_squash_from_impact(server, im->id_a,  im->nx,  im->ny, im->speed);
        server_squash_from_impact(server, im->id_b, -im->nx, -im->ny, im->speed);

        /* Only for a desktop somebody is looking at, like the shake above: a
         * window landing on desktop 7 while you work on desktop 0 is not an
         * event you asked to hear. */
        if (server->sound) server_sound_from_impact(server, im);

        if (shake <= 0.0) continue;
        double f = im->speed / SHAKE_FULL_SPEED;
        if (f > 1.0) f = 1.0;
        /* Squared so gentle bumps stay subtle and only real slams shake hard. */
        double mag = shake * SHAKE_MAX_PX * f * f;
        /* Take the strongest impact of the frame rather than summing: three
         * windows landing together should not triple the shake. */
        if (mag > out->shake_mag) {
            out->shake_mag = mag;
            out->shake_t = 0.0;
        }
    }
}

/* Advanced at FRAME time, like the other purely visual ramps (see
 * server_animate) — on the physics timer it would beat against vsync. */
/* Both the shake and the seam slide move what one monitor draws without moving
 * its camera, so they have to agree on where things end up rather than each
 * writing its own answer over the other's. The sum lands in render_dx/dy, which
 * server_place_node adds to every window on that monitor's desktop.
 *
 * It used to be an offset on the shared layer trees; with independent screens
 * that shook both of them at once. */
static void output_render_offset(FwmServer *server, FwmOutput *out, int ox, int oy) {
    if (out->wrap_slide > 0.0)
        ox += (int)lround(out->wrap_dir * out->wrap_slide);
    out->render_dx = ox;
    out->render_dy = oy;

    /* The wallpaper travels with the world it belongs to. */
    if (out->wallpaper) {
        wallpaper_set_origin(out->wallpaper, out->box.x + ox, out->box.y + oy);
        wallpaper_update(out->wallpaper, out->camera_x);
    }
    if (out->wrap_ghost) {
        /* A screen behind the world, in the direction it came from. */
        wlr_scene_node_set_position(&out->wrap_ghost->node,
                                    out->box.x + ox - out->wrap_dir * server->screen_width,
                                    out->box.y + oy);
    }
}

/* Start the slide. The caller has already put this monitor's camera on the far
 * side of the join; this is what stops that being a cut. */
void server_wrap_slide_start(FwmServer *server, FwmOutput *out, int dir) {
    if (!out || server->screen_width <= 0 || dir == 0) return;
    server_wrap_slide_stop(server, out);

    /* Photograph what this screen showed a moment ago — before the camera
     * jumped, this was called; see server_goto_desktop. */
    struct wlr_buffer *buf = snapshot_alloc(server, server->screen_width,
                                            server->screen_height);
    if (!buf) return;
    if (!snapshot_world(server, out, buf)) { wlr_buffer_drop(buf); return; }

    /* In the scene root rather than inside the window tree: the ghost travels
     * the opposite way to the world, and it sits one place above the windows,
     * being in front of the desktop arriving until it has left. */
    out->wrap_ghost = wlr_scene_buffer_create(&server->scene->tree, buf);
    if (!out->wrap_ghost) { wlr_buffer_drop(buf); return; }
    out->wrap_ghost_buf = wlr_buffer_lock(buf);
    wlr_buffer_drop(buf);
    wlr_scene_node_place_above(&out->wrap_ghost->node,
                               &server->layer_front->node);

    out->wrap_dir = dir;
    out->wrap_slide = server->screen_width;
}

void server_wrap_slide_stop(FwmServer *server, FwmOutput *out) {
    (void)server;
    if (!out) return;
    if (out->wrap_ghost) {
        wlr_scene_node_destroy(&out->wrap_ghost->node);
        out->wrap_ghost = NULL;
    }
    if (out->wrap_ghost_buf) {
        wlr_buffer_unlock(out->wrap_ghost_buf);
        out->wrap_ghost_buf = NULL;
    }
    out->wrap_slide = 0.0;
}

void server_shake_tick(FwmServer *server, double dt) {
    FwmOutput *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (out->wrap_slide > 0.0) {
            double per_ms = server->screen_width / WRAP_SLIDE_MS;
            out->wrap_slide -= per_ms * dt * 1000.0;
            if (out->wrap_slide <= 1.0) server_wrap_slide_stop(server, out);
        }

        if (out->shake_mag <= 0.01) {
            if (out->shake_mag != 0.0) out->shake_mag = 0.0;
            if (out->render_dx || out->render_dy || out->wrap_slide > 0.0)
                output_render_offset(server, out, 0, 0);
            continue;
        }
        out->shake_t += dt;
        out->shake_mag *= exp(-SHAKE_DECAY * dt);

        /* Two different frequencies, or the offset would travel a straight
         * diagonal instead of reading as a shake. */
        int ox = (int)lround(out->shake_mag * sin(out->shake_t * 38.0));
        int oy = (int)lround(out->shake_mag * sin(out->shake_t * 47.0 + 1.3));

        /* Only the world shakes. The tray and panels stay put: UI jittering
         * under the cursor reads as a glitch, not as impact. */
        output_render_offset(server, out, ox, oy);
    }
    /* The windows follow the offsets that just changed. */
    server_views_place(server);
}

/* How long the compositor may sit without driving a frame itself. Not a
 * refresh rate: client redraws and scene node moves damage the scene and
 * wlr_scene schedules a frame off that damage, so this is only a heartbeat. */
#define TICK_IDLE_MS 200

/* Hand one monitor's grass the windows standing in it.
 *
 * Strip-local pixels: the camera, the monitor's own offset and the shake are
 * all resolved here, so grass.c never has to learn what a desktop is or which
 * screen it is drawn on. `bottom` is measured up from the line the blades are
 * rooted on, which is the bottom of this monitor — the same line the floor of
 * the desktop it shows stands at. */
static void server_grass_windows(FwmServer *server, FwmOutput *out) {
    GrassWindow win[32];
    int n = 0;
    double tallest = server->config.grass.height;

    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        if (n >= (int)(sizeof(win) / sizeof(win[0]))) break;
        PhysicsBody *b = physics_find_body(&server->physics, v->id);
        if (!b || !b->active || b->desktop_id != out->desktop) continue;
        /* A fullscreen window has the grass paused behind it anyway, and its
         * edges are the screen's — every blade would be pinned by it. */
        if (b->fullscreen) continue;

        double bottom = out->box.height - (v->y + out->render_dy) - v->height;
        if (bottom >= tallest) continue;   /* clear of even the tallest blade */

        double x0 = v->x - out->camera_x + out->render_dx;
        win[n++] = (GrassWindow){
            .x0 = (float)x0, .x1 = (float)(x0 + v->width),
            .bottom = (float)bottom, .vx = (float)b->vx,
        };
    }
    grass_set_windows(out->grass, win, n);
}

/* Is anything actually moving? Everything listed here is driven by our timers
 * rather than by client damage, so the frame loop must keep running for it.
 * Err on the side of "yes": a false busy costs some idle wakeups, a false idle
 * freezes an animation halfway. */
static int server_is_busy(FwmServer *server) {
    if (server->interactive.action != FWM_ACTION_NONE) return 1;
    if (expo_animating(server)) return 1;             /* the strip zooming */
    if (expo_live_active(server)) return 1;           /* front desktop kept live */
    FwmOutput *bo;
    wl_list_for_each(bo, &server->outputs, link) {
        if (bo->camera_x != bo->target_camera_x || bo->cam_anim) return 1;
        if (bo->wallpaper_prev) return 1;              /* wallpaper cross-fade */
        if (bo->shake_mag > 0.0) return 1;
        if (bo->wrap_slide > 0.0) return 1;            /* sliding across the join */
    }

    if (!wl_list_empty(&server->ghosts)) return 1;     /* close animations */
    if (launcher_is_open(server->launcher)) return 1;  /* spring tiles */
    if (radial_is_open(server->radial)) return 1;      /* blooming petals */
    if (mixer_busy(server->mixer)) return 1;           /* the sound panel, or its reader */
    if (osd_busy(server->osd)) return 1;               /* a dial reading, timing out */
    if (volume_busy(server->volume)) return 1;         /* waiting on the mixer */
    if (cairo_overlay_animating()) return 1;
    /* A star, if one is on a desktop somebody is looking at.
     *
     * It is driven entirely by our own clock — the surface boils, the loops
     * rise, the collapse falls, the beam turns — and it damages nothing a
     * client would schedule a frame for, so without this the loop dropped to
     * the 200ms heartbeat and the whole thing advanced five times a second.
     * Moving the pointer made it run properly, which is the tell: the frames
     * were coming from the cursor, not from the star.
     *
     * Only while it is VISIBLE, and never for a hole: a star on a desktop you
     * are not looking at, or one that has finished collapsing, has nothing to
     * draw and must not hold the compositor awake. */
    /* Including a hole. When this was written a hole was a still picture and
     * excluding it was right; it is now the busiest thing on the desktop — an
     * orbiting disc, a sheared far image, a flickering ring — and leaving it
     * out meant all of that animated at the heartbeat. Same fault as before,
     * one phase along. */
    if (server->star_running) {
        FwmOutput *so;
        wl_list_for_each(so, &server->outputs, link)
            if (so->enabled && so->desktop == server->config.star.desktop) return 1;
    }
    if (server_liquid_busy(server)) return 1;
    if (server->modes_buffer && modes_menu_animating()) return 1;
    if (server->stats_buffer && stats_menu_animating()) return 1;
    /* Bars that are up must keep the tick at full rate: on the heartbeat they
     * would fall four times a second, and the windows standing on them would
     * be shoved by a bar that teleported rather than rose. Silence lets it go
     * idle again, so a configured visualiser costs nothing while nothing plays. */
    if (cava_busy(server->cava)) return 1;
    if (orb_busy(server->orb)) return 1;               /* drifting, sloshing */
    /* A dim on its way in or out. Nothing else on this list covers it: clicking
     * from one window to another moves no window and damages nothing the scene
     * would schedule a frame for, so the loop dropped to the 200ms heartbeat
     * with the fade still owed — and one 200ms step of a 140ms chase is 99% of
     * the travel. The fade existed and was never once drawn. */
    FwmView *dv;
    wl_list_for_each(dv, &server->views, link)
        if (dv->dim != dv->dim_target) return 1;

    for (int i = 0; i < server->physics.body_count; i++) {
        const PhysicsBody *b = &server->physics.bodies[i];
        if (b->active && b->flying) return 1;
        /* A window can spin in place with no linear motion at all: `flying`
         * would say idle and the frame loop would drop to the heartbeat,
         * leaving the rotation to advance four times a second. Once the spin
         * has bled off, the window keeps the angle it came to rest at — that
         * is the point of the effect — but nothing is moving any more, so it
         * stops counting as busy and the snapshot refresh rides the heartbeat
         * from there. */
        if (b->active && b->spin && fabs(b->angvel) > 0.01) return 1;
    }
    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->open_anim || v->tile_anim || v->squash_buf) return 1;
        if (v->dim != v->dim_target) return 1;         /* focus fading over */
    }
    return 0;
}

void server_schedule_frames(FwmServer *server) {
    struct FwmOutput *output;
    wl_list_for_each(output, &server->outputs, link) {
        /* A screen the idle timer put out has nothing to present and no vblank
         * to present it on; asking it for a frame every beat would be the
         * compositor talking to a monitor that is switched off. It gets one
         * asked for by hand the moment it comes back (server_idle.c). */
        if (output->idle_blanked) continue;
        wlr_output_schedule_frame(output->wlr_output);
    }
}

/* Wake-up period for the frame timer: HALF the video's frame interval.
 *
 * On an otherwise idle desktop this timer is the only thing scheduling output
 * frames, so its ticks are the only moments at which a video frame can reach
 * the screen. Waking exactly once per frame interval makes that a knife-edge:
 * the timer has millisecond granularity, re-arms only after the blit, and its
 * phase drifts freely against the refresh clock — so a tick that lands just
 * after a vblank pushes its frame a whole refresh late and the wallpaper
 * hitches, no matter how exact the pacing in video.c is.
 *
 * Waking twice per interval gives every deadline a second chance. The extra
 * tick is nearly free: presenting nothing leaves the scene undamaged, and
 * wlr_scene_output_commit returns immediately when nothing needs a frame. */
static int video_wake_ms(FwmServer *server) {
    /* The fastest of the monitors' wallpapers: one timer serves them all, so
     * it has to keep up with whichever is playing at the highest rate. */
    int ms = 0;
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        int m = wallpaper_video_interval_ms(o->wallpaper);
        if (m > 0 && (ms == 0 || m < ms)) ms = m;
    }
    if (ms <= 0) return 0;
    return ms > 1 ? ms / 2 : 1;
}

/* Any monitor's wallpaper still playing video. */
static bool any_wallpaper_playing(FwmServer *server) {
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (wallpaper_playing(o->wallpaper)) return true;
    }
    return false;
}

/* Fires at twice the playing video wallpaper's own fps. Uploading the next
 * frame here (when it is due) and scheduling one output frame is what lets the
 * compositor render at, say, 24 Hz for a 24 fps clip instead of the 60 Hz the
 * physics heartbeat would otherwise impose — the biggest single CPU saving for
 * video wallpaper. */
static int video_timer_cb(void *data) {
    FwmServer *server = data;
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        wallpaper_present(o->wallpaper);
        wallpaper_present(o->wallpaper_prev);
    }
    server_schedule_frames(server);

    int ms = video_wake_ms(server);
    if (any_wallpaper_playing(server) && ms > 0) {
        wl_event_source_timer_update(server->video_timer, ms);
    } else {
        server->video_timer_on = 0; /* paused/gone: stop until re-armed */
    }
    return 0;
}

/* Hand freed heap back to the kernel after a wallpaper set is torn down.
 *
 * Tearing one down releases tens to hundreds of MB in a handful of very large
 * chunks. main() pins the mmap threshold so most of that is munmapped on the
 * spot, but the decode threads also leave whole arenas dirty, and free() alone
 * only trims what happens to sit at the top of a heap. malloc_trim walks every
 * arena (glibc >= 2.26), which is exactly what is wanted here: it costs a few
 * ms and runs only on a wallpaper change, never in the frame loop. */
void server_reclaim_memory(void) {
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}

/* Arm or disarm the video-frame timer to match the current state. Cheap and
 * idempotent, so it is safe to call every physics tick and on every wallpaper
 * change. */
void server_video_sync(FwmServer *server) {
    if (!server->video_timer) return;
    int ms = video_wake_ms(server);
    int want = any_wallpaper_playing(server) && ms > 0;
    if (want && !server->video_timer_on) {
        server->video_timer_on = 1;
        wl_event_source_timer_update(server->video_timer, ms);
    } else if (!want && server->video_timer_on) {
        server->video_timer_on = 0;
        wl_event_source_timer_update(server->video_timer, 0); /* disarm */
    }
}

/* How long to wait between looks for a sound server that is not there yet.
 * Two stats, so the cost is nothing; the delay is only so the log line and the
 * work stay out of the way of a machine that will never have one. */
#define CAVA_RETRY_S 3.0

static double server_now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ── mass from memory use ────────────────────────────────────────────── */

/* How often /proc is walked while mass = "ram". A window's memory footprint is
 * not a thing that moves at 60Hz, and the walk costs a few ms — but a browser
 * opening a heavy page should be visibly heavier before the user has finished
 * looking at it, so this is seconds and not tens of seconds. */
#define MASS_SAMPLE_S 1.5

/* The window a memory footprint is measured against: mass = "ram" means the
 * SIZE of a window says nothing about its weight, so the area term has to be
 * replaced by a constant rather than kept alongside. A middling window, so a
 * desktop switched into this mode does not suddenly weigh ten times what it
 * did — only the hogs do. */
/* ── the sun ──────────────────────────────────────────────────────────────
 *
 * How often the wall clock is worth re-reading in clock mode. The sun crosses
 * the sky in a working day; a quarter of a second is already four times finer
 * than anything the eye can follow it at, and it keeps the cost of the whole
 * feature at four trigonometric functions a second. */
#define SUN_CLOCK_INTERVAL_S 0.25

void server_sun_apply(FwmServer *server) {
    const SunConfig *cfg = &server->config.sun;
    sun_light(cfg, sun_hour_local(time(NULL)), &server->sun_light);

    FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        /* A window mapped while [sun] was off has no nodes to put a shadow in;
         * one mapped while it was on keeps them, hidden, for nothing. Both are
         * settled here, so turning the sun on and off at runtime works without
         * anyone having to remap a window. */
        if (cfg->enabled && !view->shadow && view->scene_tree)
            view->shadow = shadow_create(view->scene_tree);
        else if (!cfg->enabled && view->shadow) {
            shadow_destroy(view->shadow);
            view->shadow = NULL;
        }
        view_shadow_update(view);
    }
}

/* ── the star ─────────────────────────────────────────────────────────── */

/* Ignite, or put out, to match [star]. Returns true when there is a star to
 * run this tick. */
static bool star_settle(FwmServer *server) {
    const StarConfig *cfg = &server->config.star;

    if (!cfg->enabled) {
        if (server->star_running) {
            FwmOutput *o;
            wl_list_for_each(o, &server->outputs, link) {
                star_draw_destroy(o->star_draw);
                o->star_draw = NULL;
            }
            server->star_running = false;
            /* The shadows it was throwing are not its to keep: hand every
             * window back to whatever the sun says. */
            server_sun_apply(server);
        }
        return false;
    }

    if (!server->star_running) {
        if (server->screen_width <= 0) return false; /* no world to stand in yet */
        star_init(&server->star, cfg);
        /* Its place in the world: the desktop it was given, plus where on that
         * desktop it was put. Desktops are one strip in world coordinates, so
         * this is the whole of "which desktop". */
        int d = cfg->desktop;
        if (d < 0) d = 0;
        if (d >= FWM_DESKTOPS) d = FWM_DESKTOPS - 1;
        server->star.wx = (double)d * server->screen_width + cfg->x;
        server->star.wy = cfg->y;
        server->star_running = true;
        wlr_log(WLR_INFO, "star: ignited on desktop %d at %.0f,%.0f, %.2f solar masses",
                d, cfg->x, cfg->y, server->star.mass);
    }
    return true;
}

void server_star_spawn(FwmServer *server) {
    StarConfig *cfg = &server->config.star;

    /* Under the pointer, on the desktop being looked at: a star is a thing
     * with a place, and pointing at the place is the shortest way to say
     * where. Firing it again moves it — and re-ignites it, so a session that
     * has already watched one collapse can have another. */
    FwmOutput *out = server_output_at(server, server->cursor->x, server->cursor->y);
    if (!out) out = server_active_output(server);
    if (!out || server->screen_width <= 0) return;

    cfg->enabled = 1;
    cfg->desktop = out->desktop;
    cfg->x = server->cursor->x - out->box.x + out->camera_x
             - (double)out->desktop * server->screen_width;
    cfg->y = server->cursor->y - out->box.y;

    /* Whatever was burning is gone, nodes and all: the next tick lights a new
     * one where the pointer is. */
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        star_draw_destroy(o->star_draw);
        o->star_draw = NULL;
    }
    server->star_running = false;
    wlr_log(WLR_INFO, "star: spawning on desktop %d at %.0f,%.0f",
            cfg->desktop, cfg->x, cfg->y);
}

void server_star_extinguish(FwmServer *server) {
    server->config.star.enabled = 0; /* star_settle tears it down next tick */
}

/* What the star does to the windows around it.
 *
 * Not a Box2D body: a star is not a window, and giving the solver a fixture it
 * must never move, resize or destroy would be a special case in every loop
 * that walks the bodies. It is a FIELD instead — an acceleration added to the
 * velocities before the step — which is both what gravity actually is and the
 * only version of this that a tiled window can safely ignore.
 *
 * The surface is the exception, and it has to be handled here rather than left
 * to the solver: a window that reaches the star with nothing in the way would
 * pass straight through the middle of it, where the inverse square is at its
 * most absurd, and come out the far side at a speed nothing else on the
 * desktop can survive. So the surface pushes back — as a spring, never as a
 * correction to the position. Writing the position while also pulling on it is
 * how the first version of this made a window sit in the star and shake. */
static void star_pull(FwmServer *server, double dt) {
    const StarConfig *cfg = &server->config.star;
    if (cfg->pull <= 0.0) return;

    double r_surface = star_radius(&server->star, cfg);

    FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        PhysicsBody *b = physics_find_body(&server->physics, view->id);
        if (!b || b->desktop_id != cfg->desktop) continue;
        /* A tiled window is the layout's, not the star's; pinned and floating
         * mean the same thing here they mean everywhere else. */
        if (b->tiled || b->pinned || b->floating || b->fullscreen) continue;

        double cx = b->x + b->width / 2.0, cy = b->y + b->height / 2.0;
        double dx = server->star.wx - cx, dy = server->star.wy - cy;
        double r2 = dx * dx + dy * dy;
        double r  = sqrt(r2);
        if (r < 1e-6) continue;

        double in_x = dx / r, in_y = dy / r;       /* unit vector, inwards */
        double closing = b->vx * in_x + b->vy * in_y; /* > 0 while arriving */
        double vx = b->vx, vy = b->vy;

        /* Where the surface starts, as far as a window is concerned. */
        double clearance = r_surface + 0.25 * (b->width < b->height ? b->width : b->height);

        /* Swallowed.
         *
         * A hole has no surface to rest on: what reaches it goes in. The
         * window is asked to close and the hole gets heavier for it, which
         * makes it visibly bigger — its radius IS its mass.
         *
         * Gated on [physics] hp, the same switch that already decides whether
         * a window can be destroyed by being thrown at another one. With
         * breakable windows off, nothing on this desktop can be lost by
         * accident, so the hole simply cannot eat: a black hole is a lovely
         * thing to watch and a terrible thing to lose an unsaved editor to.
         * The dying flag and its grace period are the ones server_damage_one
         * uses, so a window already on its way out is not asked twice. */
        /* Inside the shadow — which is what is drawn, and therefore what a
         * window looks like it has fallen into. */
        if (server->star.phase == STAR_HOLE && r < r_surface * 2.6) {
            if (server->config.physics.hp) {
                double now = server_now_s();
                if (!view->dying || now - view->dying_at >= HP_CLOSE_GRACE_S) {
                    view->dying = 1;
                    view->dying_at = now;
                    star_feed(&server->star, cfg, cfg->throw_speed * 3.0);
                    wlr_log(WLR_DEBUG, "star: hole swallowed window %u, now %.2f masses",
                            view->id, server->star.mass);
                    view_send_close(view);
                }
            }
            /* Either way it keeps falling; there is nothing to bounce off. */
            physics_set_velocity(&server->physics, view->id, vx, vy);
            continue;
        }

        if (r_surface > 0.0 && r < clearance) {
            /* Touching. NOT a teleport and not a bounce: the first version set
             * the body's position back onto the surface every frame while
             * still pulling it in, so the window was dragged inwards and
             * shoved out again sixty times a second — it sat in the star and
             * shook.
             *
             * A spring instead. Push grows with how far in it has got and the
             * inward motion is damped away, so a window arrives, sinks a
             * little, and settles against the surface the way it settles
             * against the floor. Nothing is written to the position at all;
             * the solver keeps ownership of where the window is. */
            /* Newton's third law, with a means test. The window is being
             * pushed out of the star; the star takes the other half of that
             * — but only from something heavier than itself, so a terminal
             * bounces off and a star does not drift every time a window
             * brushes it. */
            if (closing > 0.0)
                star_push(&server->star, cfg, b->mass, in_x, in_y, closing);

            double pen = (clearance - r) / clearance;      /* 0 at the surface */
            double push = cfg->pull * server->star.mass * 2.0 * pen;
            vx -= in_x * push * dt;
            vy -= in_y * push * dt;
            if (closing > 0.0) {
                double damp = 6.0 * dt;
                if (damp > 1.0) damp = 1.0;
                vx -= in_x * closing * damp;
                vy -= in_y * closing * damp;
            }
        } else {
            /* Falling towards it. `pull` is the acceleration one `height`
             * away, so the number that sets the light and the shadows sets the
             * gravity too. */
            double a = cfg->pull * server->star.mass * (cfg->height * cfg->height) / r2;
            /* Terminal speed, or a window that fell from the far side of the
             * desktop arrives faster than the solver can resolve and tunnels
             * straight through the star. */
            double amax = cfg->pull * 24.0;
            if (a > amax) a = amax;
            vx += in_x * a * dt;
            vy += in_y * a * dt;
        }

        physics_set_velocity(&server->physics, view->id, vx, vy);
    }
}

void server_star_sync(FwmServer *server, double dt) {
    if (!star_settle(server)) return;

    const StarConfig *cfg = &server->config.star;
    FwmStarPhase was = server->star.phase;
    star_tick(&server->star, cfg, dt);
    if (server->star.phase != was)
        wlr_log(WLR_INFO, "star: %s -> %s (%.2f solar masses)",
                star_phase_name(was), star_phase_name(server->star.phase),
                server->star.mass);

    /* The picture, on each monitor that can see the desktop it stands on. */
    double now = server_now_s();
    int star_desktop = cfg->desktop;
    FwmOutput *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (!out->enabled) continue;
        /* Not while the strip is up: expo hides the world it is showing cards
         * of, and a star left running over the top of it sat on the screen
         * through everything — including its own picture in the orrery. */
        bool visible = (out->desktop == star_desktop) && !expo_active(server);
        if (visible && !out->star_draw)
            out->star_draw = star_draw_create(server, out, server->layer_background,
                                             server->layer_overlay, cfg);
        if (!out->star_draw) continue;
        star_draw_set_visible(out->star_draw, visible);
        if (visible)
            star_draw_update(out->star_draw, &server->star, cfg, now,
                             out->camera_x, out->box.x, out->box.y);
    }

    /* And what it does to them: the field it stands in the middle of. */
    star_pull(server, dt);

    /* What the windows are giving it. A throw that passes close enough hands
     * over mass in proportion to how hard it was thrown, once per pass — which
     * is what makes the ending an account of how the desktop was used rather
     * than a number in the config. */
    FwmView *fv;
    wl_list_for_each(fv, &server->views, link) {
        PhysicsBody *b = physics_find_body(&server->physics, fv->id);
        if (!b || b->desktop_id != star_desktop) { fv->star_near = false; continue; }
        double dx = b->x - server->star.wx, dy = b->y - server->star.wy;
        bool near = dx * dx + dy * dy <= cfg->height * cfg->height;
        if (near && !fv->star_near)
            star_feed(&server->star, cfg, sqrt(b->vx * b->vx + b->vy * b->vy));
        fv->star_near = near;
    }

    /* Its own motion, inside the desktop it stands on: desktops are one strip
     * in world coordinates, so this desktop is one screen width along it. A
     * margin keeps the whole body on screen rather than half off the edge. */
    if (server->screen_width > 0) {
        double margin = star_radius(&server->star, cfg) * 1.6;
        double left = (double)star_desktop * server->screen_width;
        star_move(&server->star, cfg, dt,
                  left + margin, left + server->screen_width - margin,
                  margin, (double)server->screen_height - margin);
    }

    /* And the shadows. Unlike the sun there is nothing to skip on a quiet
     * tick: the light depends on where each window IS, so a window that moved
     * needs a new answer from a star that did not. Only the windows on its own
     * desktop are walked, and the work for each is star_light's arithmetic —
     * shadow_update itself is the same nine nodes the sun already moves. */
    FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        PhysicsBody *b = physics_find_body(&server->physics, view->id);
        if (b && b->desktop_id == star_desktop) view_shadow_update(view);
    }
}

void server_star_collapse(FwmServer *server) {
    if (!server->config.star.enabled || !server->star_running) {
        wlr_log(WLR_INFO, "star_collapse: no star ([star] enabled = false, "
                          "or nothing spawned yet)");
        return;
    }
    if (!star_collapse_now(&server->star))
        wlr_log(WLR_INFO, "star_collapse: it is already a black hole");
}


void server_sun_sync(FwmServer *server) {
    const SunConfig *cfg = &server->config.sun;
    double now = server_now_s();

    /* Manual mode has no clock to watch: the light only moves when something
     * moved it, and those paths call server_sun_apply themselves. All that is
     * left here is noticing `fwmctl set sun.azimuth`, which writes the config
     * behind everyone's back — cheap enough to check against the light we are
     * already drawing. */
    if (cfg->mode != SUN_MODE_CLOCK) {
        FwmSunLight want;
        sun_light(cfg, 0.0, &want);
        if (sun_light_differs(&want, &server->sun_light)) server_sun_apply(server);
        return;
    }

    if (now - server->sun_checked_at < SUN_CLOCK_INTERVAL_S) return;
    server->sun_checked_at = now;

    FwmSunLight want;
    sun_light(cfg, sun_hour_local(time(NULL)), &want);
    if (sun_light_differs(&want, &server->sun_light)) server_sun_apply(server);
}

#define MASS_REF_AREA (1280.0 * 720.0)

/* Reset every body to the weight its area gives it. */
static void server_mass_clear(FwmServer *server) {
    for (int i = 0; i < server->physics.body_count; i++)
        server->physics.bodies[i].mass_scale = 1.0;
}

void server_mass_sync(FwmServer *server) {
    const PhysicsConfig *pc = &server->config.physics;
    int mode = pc->mass_mode;

    if (mode != PHYSICS_MASS_RAM) {
        /* Only on the way out of the mode, not every tick: bodies carry a
         * scale of 1.0 from birth, so a compositor that never turns this on has
         * nothing to undo. */
        if (server->mass_applied != mode) {
            server_mass_clear(server);
            server->mass_applied = mode;
            /* Back on the area rule, where mass only changes when the window
             * is resized: hit points can follow it again. Releasing needs no
             * deferral, unlike the freeze below. */
            physics_freeze_hp(&server->physics, 0);
            server->hp_freeze_pending = 0;
        }
        return;
    }

    double now = server_now_s();
    /* A mode that has only just been switched on samples immediately; after
     * that it is on the timer. */
    if (server->mass_applied == mode && now < server->mass_sample_at) return;
    /* First sample of this mode: the weights below are the ones hit points are
     * pinned to, once physics_step has turned them into masses. */
    /* Every sample, not just the first: physics_freeze_hp only fills in bodies
     * that have none, so this is what gives a window opened halfway through the
     * mode its hit points. */
    server->hp_freeze_pending = 1;
    server->mass_applied = mode;
    server->mass_sample_at = now + MASS_SAMPLE_S;

    ram_snapshot();

    double hi = pc->mass_ram_max > 1.0 ? pc->mass_ram_max : 1.0;
    double ref = pc->mass_ram_ref > 1.0 ? pc->mass_ram_ref : 1.0;

    FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        PhysicsBody *b = physics_find_body(&server->physics, view->id);
        if (!b) continue;

        double mb = ram_tree_mb(view_pid(view));
        /* Nothing to read — an X11 surface with no pid, a client on another
         * machine, a process that vanished mid-walk. Weighing it nothing would
         * fling it off the screen on the next collision; leave it as its area
         * says instead. */
        if (mb <= 0.0) { b->mass_scale = 1.0; continue; }

        double area = (double)b->width * (double)b->height;
        if (area < 1.0) area = 1.0;
        /* Area out, memory in: what a "size" window of MASS_REF_AREA using
         * `ref` MB would weigh, scaled by how far past that this one is. */
        double scale = (MASS_REF_AREA / area) * (mb / ref);
        if (scale > hi)       scale = hi;
        if (scale < 1.0 / hi) scale = 1.0 / hi;
        b->mass_scale = scale;
    }
}

/* ── collision sound ─────────────────────────────────────────────────── */

/* Bring the mixer in line with [sound] collisions: start it, stop it, or leave
 * it be. Cheap and idempotent, so the tick calls it unconditionally and the
 * menu, `fwmctl set` and a reload all land here.
 *
 * A changed sample path is a rebuild rather than a live update — the sample is
 * loaded once and read by the mixer without a lock — so server_reload_config
 * drops the mixer and the next call here starts it again with the new file. */
void server_sound_sync(FwmServer *server) {
    int want = server->config.sound.collisions ? 1 : 0;

    if (want == server->sound_applied) {
        /* Volume is the one knob that can change under a running mixer. */
        if (server->sound) sound_set_config(server->sound, &server->config.sound);
        return;
    }
    server->sound_applied = want;

    if (!want) {
        if (server->sound) {
            sound_destroy(server->sound);
            server->sound = NULL;
        }
        return;
    }

    if (!sound_supported()) {
        /* Once, not once per toggle: the build cannot grow a backend while it
         * runs, and the switch still reads as on so the user can see what they
         * asked for. */
        static int told = 0;
        if (!told) {
            wlr_log(WLR_INFO, "sound: built without libpulse-simple — collisions stay silent");
            told = 1;
        }
        return;
    }

    server->sound = sound_create(&server->config.sound);
    if (!server->sound)
        wlr_log(WLR_ERROR, "sound: could not start the mixer thread");
}

/* Where the bars of the desktop on `mon` stand, in that monitor's own px: its
 * physics floor, so a dock that [physics] solid_bars stands windows on top of
 * has the drawn bars and the pushing ones rise from the same line. */
static int cava_floor(FwmServer *server, FwmOutput *mon) {
    int d = mon->desktop;
    if (d < 0 || d >= FWM_DESKTOPS) return mon->box.height;
    return (int)lround(physics_floor_y(&server->physics, d, mon->box.height));
}

void server_cava_update_strips(FwmServer *server) {
    if (!server || !server->cava) return;
    CavaStripSpec specs[CAVA_MAX_STRIPS];
    int n = 0;
    FwmOutput *o;
    wl_list_for_each(o, &server->outputs, link) {
        if (n >= CAVA_MAX_STRIPS) break;
        if (!o->enabled || o->box.width <= 0 || o->box.height <= 0) continue;
        specs[n].output = o->wlr_output->name;
        specs[n].x      = o->box.x;
        specs[n].top    = o->box.y;
        specs[n].bottom = o->box.y + cava_floor(server, o);
        specs[n].w      = o->box.width;
        n++;
    }
    cava_set_strips(server->cava, specs, n, server->config.cava.height);
}

void server_cava_sync(FwmServer *server) {
    int want = server->config.cava.mode;
    int want_bars = server->config.cava.bars;
    if (want_bars < 2) want_bars = 2;
    if (want_bars > CONFIG_MAX_BARS) want_bars = CONFIG_MAX_BARS;

    /* Debug: FWM_TEST_CAVA_MODE forces the mode on for a nested run, whose
     * config.toml is the user's real one and almost certainly has no [cava].
     * Cached because this runs every tick and getenv walks the environment.
     * It overrides a reload too — that is the point of a test hook. */
    static int test_mode = -2;
    if (test_mode == -2) {
        const char *tm = getenv("FWM_TEST_CAVA_MODE");
        if      (!tm)                        test_mode = -1;
        else if (strcmp(tm, "visual")   == 0) test_mode = CAVA_MODE_VISUAL;
        else if (strcmp(tm, "physical") == 0) test_mode = CAVA_MODE_PHYSICAL;
        else if (strcmp(tm, "both")     == 0) test_mode = CAVA_MODE_BOTH;
        else if (strcmp(tm, "off")      == 0) test_mode = CAVA_MODE_OFF;
        else                                  test_mode = -1;
    }
    if (test_mode >= 0) want = test_mode;

    /* The capture thread reports failure asynchronously — it cannot be waited
     * on (see audio.h) — so a row built optimistically at startup is retired
     * here, the moment the answer comes back. Retired, not abandoned: the sound
     * server it could not find may well turn up later, and the retry below is
     * what brings the bars back when it does. */
    if (server->cava && cava_dead(server->cava)) {
        if (!server->cava_reported) {
            wlr_log(WLR_INFO, "cava: no audio capture available — waiting for a sound server");
            server->cava_reported = 1;
        }
        physics_clear_bars(&server->physics);
        cava_destroy(server->cava);
        server->cava = NULL;
        server->cava_retry_at = server_now_s() + CAVA_RETRY_S;
        return;
    }

    /* A new bar count re-cuts the bands and the rects but keeps the capture:
     * restarting it would leave the row flat while the thread starts again. */
    if (server->cava && cava_bars(server->cava) != want_bars) {
        physics_clear_bars(&server->physics);
        cava_set_bars(server->cava, want_bars);
        server_cava_update_strips(server);
    }

    /* Compared against the attempt, not against the live instance: cava is NULL
     * both when the mode is off and when the build failed, and only this tells
     * those apart. */
    if (server->cava_applied != want) {
        /* A mode change is a rebuild, not a toggle: the visual half owns a scene
         * subtree that only exists when it is on, and the physical half owns
         * bodies in the world. Tear the row out of the world first —
         * cava_destroy takes the levels with it, and physics_set_bars_desktop
         * would otherwise keep stepping bodies against numbers that no longer
         * exist. */
        if (server->cava) {
            physics_clear_bars(&server->physics);
            cava_destroy(server->cava);
            server->cava = NULL;
        }
        /* Only once the screen exists: cava_create needs its size, and the
         * output handler calls straight back here as soon as it does. */
        if (server->screen_width == 0) return;
        server->cava_applied = want;
        server->cava_retry_at = 0.0;   /* a fresh mode tries at once */
        server->cava_reported = 0;
    }

    if (want == CAVA_MODE_OFF || server->cava) return;
    if (server->screen_width == 0) return;

    /* The mode is on and nothing is capturing. That is the ordinary state of a
     * machine whose sound daemon is autospawned by the first client that wants
     * sound: fwm starts before any of them, so at login there is no server and
     * ten minutes later there is one. Looking exactly once — which is what this
     * used to do — left the bars off for the whole session, and no reload
     * brought them back, because the configured mode had not changed. So keep
     * asking, slowly. cava_create answers with a pair of stats when there is
     * still nothing there, which is cheap enough to do every few seconds. */
    double now = server_now_s();
    if (now < server->cava_retry_at) return;
    server->cava_retry_at = now + CAVA_RETRY_S;

    /* The test hook forces the mode without touching the file, so hand
     * cava_create the mode we actually resolved rather than the configured one
     * it would otherwise read straight back out and refuse. */
    CavaConfig cfg = server->config.cava;
    cfg.mode = want;

    server->cava = cava_create(server->layer_background, &cfg,
                               server->screen_width, server->screen_height);
    if (server->cava) {
        server_cava_update_strips(server);
        server->cava_reported = 0;
    } else if (!server->cava_reported) {
        wlr_log(WLR_INFO, "cava: no sound server yet — bars will start when one appears");
        server->cava_reported = 1;
    }
}

/* How fast the swing bleeds off, 1/s. Some is wanted: a real window dragged by
 * its corner settles behind the hand rather than swinging forever. */
#define SWING_DAMP 1.2
/* Ceilings on what one tick may produce, because the pivot's acceleration is
 * differentiated twice from a 60Hz cursor sample: one dropped frame during a
 * fast flick is otherwise an impulse the size of a car crash. */
#define SWING_MAX_ACCEL 20000.0   /* px/s^2 */
#define SWING_MAX_SPEED    12.0   /* rad/s */

/* Time constants for the two filters between the cursor and that acceleration.
 *
 * Differentiating a hand-driven point twice is the noisiest thing in the whole
 * compositor: the pointer arrives in bursts, so at 60Hz some ticks see two
 * events and some none, and the raw second difference alternates hard enough
 * to saturate the clamp above on ordinary movement. Saturating in alternating
 * directions is not a big swing, it is a shudder — worse the further from the
 * centre the window is held, because the torque scales with the lever arm, and
 * worse again with gravity on, because then there is a real swing underneath
 * for the noise to ride on.
 *
 * Expressed as seconds rather than as per-tick blend factors so the filtering
 * means the same thing whatever the tick rate is.
 *
 * Chosen against both things that matter at once, for a hand moving at a steady
 * 300 px/s with pointer events arriving unevenly, and for a genuine flick:
 *
 *   vel/acc tau      noise      peak on a flick
 *   none             12000        20000  (clamped)
 *   0.030 / 0.060      373        15464
 *   0.040 / 0.080      327        12128   <- here
 *   0.060 / 0.150      417         7162
 *
 * Past this the noise stops improving and only the flick gets weaker, so this
 * is where the two curves cross. */
#define SWING_VEL_TAU 0.040   /* s — smooths the pivot's velocity */
#define SWING_ACC_TAU 0.080   /* s — and then its acceleration */

/* The angle to DRAW a body at, as opposed to the one it was last simulated at.
 *
 * The simulation runs on a timer and the screen presents on vsync, and the two
 * are not the same clock — the timer is armed in whole milliseconds, so a "60Hz"
 * tick is really 16ms and 62.5Hz. Nothing keeps them in phase: over about half
 * a second they drift a whole tick apart, so a run of frames each show the
 * angle one step further on, then one frame shows the same angle twice or skips
 * a step. That is a judder you can see whenever the rotation is slow enough to
 * follow — and a window held by its edge shows it most, because there the same
 * step of angle is the largest movement in pixels.
 *
 * So draw where the body IS at this instant, not where it was when the last
 * step ended: advance it by its own angular velocity over the time since. The
 * lag is capped at a tick and a half, past which the compositor has stalled and
 * extrapolating further would only invent a spin nobody performed. */
double server_render_angle(FwmServer *server, const PhysicsBody *b) {
    if (!b->spin || b->angvel == 0.0) return b->angle;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double lag = server->sim_accum
               + (double)(now.tv_sec - server->last_tick.tv_sec)
               + (double)(now.tv_nsec - server->last_tick.tv_nsec) / 1e9;
    if (lag < 0.0) lag = 0.0;
    double cap = 1.5 / PHYSICS_TICK_RATE;
    if (lag > cap) lag = cap;
    return b->angle + b->angvel * lag;
}

/* A window being dragged hangs from the point it was grabbed by.
 *
 * Physically this is a compound pendulum whose pivot is the cursor: the window
 * turns about its own center of mass, the hand holds it somewhere else, and
 * everything that would swing a real object hanging from that point swings
 * this one — gravity when it is on, and the pseudo-force of the pivot being
 * yanked around when it is not (which is what makes a flick of the wrist
 * whirl a window held by its corner even in zero-g).
 *
 *   alpha = (r x (g - a_pivot)) / (I/m)      with  I/m = (w^2+h^2)/12 + |r|^2
 *
 * The mass cancels, which is why none of it appears below. `r` runs from the
 * grab point to the window's center, so grabbing a window dead center gives
 * r = 0 and no swing at all — exactly as it should, and exactly what happens
 * with a real sheet of paper.
 *
 * The position is then placed so the grab point stays under the cursor: as the
 * window turns, its center orbits the pivot. */
static void server_drag_swing(FwmServer *server, double dt) {
    if (server->interactive.action != FWM_ACTION_MOVE || !server->interactive.view) return;
    FwmView *view = server->interactive.view;
    PhysicsBody *b = physics_find_body(&server->physics, view->id);
    if (!b || !b->spin || dt <= 0.0) return;

    /* The cursor, in the same world coordinates the bodies live in. */
    double px, py;
    server_cursor_world(server, &px, &py);

    if (!server->interactive.pivot_have) {
        server->interactive.pivot_x = px;
        server->interactive.pivot_y = py;
        server->interactive.pivot_vx = 0.0;
        server->interactive.pivot_vy = 0.0;
        server->interactive.pivot_have = 1;
        return;   /* no history yet: nothing to differentiate */
    }

    /* Velocity of the pivot, smoothed, then its change, smoothed again. Both
     * stages are needed: one filter on the velocity still leaves an
     * acceleration that alternates sign every tick (see SWING_*_TAU). */
    double nvx = (px - server->interactive.pivot_x) / dt;
    double nvy = (py - server->interactive.pivot_y) / dt;
    double kv = dt / (dt + SWING_VEL_TAU);
    double svx = server->interactive.pivot_vx + (nvx - server->interactive.pivot_vx) * kv;
    double svy = server->interactive.pivot_vy + (nvy - server->interactive.pivot_vy) * kv;

    double rax = (svx - server->interactive.pivot_vx) / dt;
    double ray = (svy - server->interactive.pivot_vy) / dt;
    double ka = dt / (dt + SWING_ACC_TAU);
    double ax = server->interactive.pivot_ax + (rax - server->interactive.pivot_ax) * ka;
    double ay = server->interactive.pivot_ay + (ray - server->interactive.pivot_ay) * ka;
    if (ax >  SWING_MAX_ACCEL) ax =  SWING_MAX_ACCEL;
    if (ax < -SWING_MAX_ACCEL) ax = -SWING_MAX_ACCEL;
    if (ay >  SWING_MAX_ACCEL) ay =  SWING_MAX_ACCEL;
    if (ay < -SWING_MAX_ACCEL) ay = -SWING_MAX_ACCEL;
    server->interactive.pivot_x = px;
    server->interactive.pivot_y = py;
    server->interactive.pivot_vx = svx;
    server->interactive.pivot_vy = svy;
    server->interactive.pivot_ax = ax;
    server->interactive.pivot_ay = ay;

    /* Grab point -> center, with the window's current rotation applied. */
    double c = cos(b->angle), s = sin(b->angle);
    double rx = -(c * server->interactive.grab_lx - s * server->interactive.grab_ly);
    double ry = -(s * server->interactive.grab_lx + c * server->interactive.grab_ly);

    double gy = server->physics.gravity * server->physics.gravity_scale;
    double ex = 0.0 - ax;      /* effective field in the pivot's frame */
    double ey = gy  - ay;

    double inertia = ((double)b->width * b->width + (double)b->height * b->height) / 12.0
                   + rx * rx + ry * ry;
    if (inertia > 1.0) {
        double alpha = (rx * ey - ry * ex) / inertia;
        b->angvel += alpha * dt;
    }
    b->angvel *= exp(-SWING_DAMP * dt);
    if (b->angvel >  SWING_MAX_SPEED) b->angvel =  SWING_MAX_SPEED;
    if (b->angvel < -SWING_MAX_SPEED) b->angvel = -SWING_MAX_SPEED;

    server_drag_swing_place(server);
}

/* Hang the window off the pivot: as it turns, its centre orbits the cursor.
 *
 * Split out of the integration above and called once per FRAME as well,
 * because where the window is drawn must follow the hand, not the physics
 * timer. The timer is free-running 60Hz and the output presents on its own
 * vsync; a position written only on the tick arrives on screen twice in one
 * frame and not at all in the next, which is a judder no amount of smoothing
 * in the pendulum can fix. Everything here is a function of the cursor and the
 * current angle, so running it more often is free and always correct — it is
 * the integration that needs a fixed step, not the placement.
 *
 * The clamp is the same one the drag itself uses: a kinematic body passes
 * straight through the play-area walls, so nothing else keeps a swinging
 * window on screen. */
void server_drag_swing_place(FwmServer *server) {
    if (server->interactive.action != FWM_ACTION_MOVE || !server->interactive.view) return;
    FwmView *view = server->interactive.view;
    PhysicsBody *b = physics_find_body(&server->physics, view->id);
    if (!b || !b->spin || !server->interactive.pivot_have) return;

    double px, py;
    server_cursor_world(server, &px, &py);

    /* The angle as it is being DRAWN this frame, not as of the last step: the
     * window hangs off the pivot at whatever angle the viewer can see, or the
     * picture and the place it is drawn disagree by a tick. */
    double a = server_render_angle(server, b);
    double c = cos(a), s = sin(a);
    double rx = -(c * server->interactive.grab_lx - s * server->interactive.grab_ly);
    double ry = -(s * server->interactive.grab_lx + c * server->interactive.grab_ly);

    double cx = px + rx, cy = py + ry;
    double nx = cx - b->width / 2.0, ny = cy - b->height / 2.0;
    double max_x = PHYSICS_WORLD_W(server->screen_width) - b->width;
    double max_y = server->screen_height - b->height;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > max_x) nx = max_x > 0 ? max_x : 0;
    if (ny > max_y) ny = max_y > 0 ? max_y : 0;

    b->x = nx;
    b->y = ny;
    view->x = (int)lround(nx);
    view->y = (int)lround(ny);
    if (view->scene_tree)
        server_place_view(server, view, nx, ny);
}

/* The camera has come to rest. Called from the tick when a slide or a pan
 * finishes, and by anything that parks the camera without moving it (a gesture
 * released on a desktop it was already standing on). */
void server_camera_settled(FwmServer *server) {
    FwmView *xv;
    wl_list_for_each(xv, &server->views, link) view_sync_position(xv);

    /* Arriving on a desktop should hand the keyboard to something there.
     * Otherwise focus stays on the window you left behind and typing goes to a
     * desktop you can no longer see. Covers every way of getting here — the
     * view: binds, the tray, edge auto-scroll, a three-finger swipe. */
    int arrived = server_active_desktop(server);

    /* Asked of the focused window itself, not of focus_desktop, because that
     * number is a cache and the cache can lie. Anything that places the
     * keyboard deliberately writes it (move_to_view:, a click in the strip) so
     * that the arrival below leaves that choice alone — which also means it can
     * be left naming a desktop the monitor is no longer on, and the arrival
     * that then lands on that very number would skip the re-home entirely and
     * strand the keyboard on a window nobody can see. No window in fwm is
     * sticky, so a focused window on another desktop is always wrong, whatever
     * the cache says.
     *
     * Another desktop than this one, that is, which nobody is showing. A
     * window on the other monitor is in plain view: any camera coming to rest
     * — a slide finishing over there — used to pull the keys off it onto the
     * screen the hand happened to be over. */
    FwmView *focused = server->focused_view;
    PhysicsBody *fb = focused
        ? physics_find_body(&server->physics, focused->id) : NULL;
    int stranded = fb && fb->desktop_id != arrived
                && !server_output_showing(server, fb->desktop_id);

    /* The `desktop` event rides the same test on purpose. It is the only place
     * one is emitted, so a cache that lied dropped the event as well as the
     * re-home — and for a control protocol a missed switch is worse than the
     * duplicate this can cost when a thrown window drifts over the line. */
    if (arrived != server->focus_desktop || stranded) {
        server->focus_desktop = arrived;
        server_refocus(server, arrived, NULL);
        ipc_emit_desktop(server->ipc, arrived);
    }

    /* The keyboard is re-homed above; the POINTER has to be as well, and it
     * has no event of its own to do it with. The hand never moved — the world
     * moved under it — so nothing would tell the window now under the cursor
     * that it has the cursor, and the window a desktop away would go on
     * believing it does. Outside the test above on purpose: the camera can
     * come to rest somewhere the keyboard was already at home (a gesture
     * released where it started, a monitor arriving at a desktop it had
     * claimed) and the pointer is no less stale for it. */
    server_pointer_resync(server);
}

/* The desktop a window in flight belongs to: the one its DESTINATION sits in.
 *
 * The step derives a body's desktop from where the body is, which is right for
 * a window drifting or dragged across the boundary and wrong for one that was
 * sent: a send is decided when the key is pressed, and the layouts, the focus
 * and the bsp tree the window now sits in were all settled against that answer
 * while the picture is still catching up. Read off tile_tx rather than kept in
 * a field of its own, so re-aiming a flight (server_tiling.c) re-aims this too. */
static int flight_desktop(FwmServer *server, FwmView *view) {
    if (server->screen_width <= 0) return 0;
    int d = (int)((view->tile_tx + view->width / 2.0) / server->screen_width);
    if (d < 0) d = 0;
    if (d >= FWM_DESKTOPS) d = FWM_DESKTOPS - 1;
    return d;
}

static int physics_tick_cb(void *data) {
    FwmServer *server = data;

    // Tick intervals
    double dt = 1.0 / PHYSICS_TICK_RATE;

    /* How much real time the simulation still owes.
     *
     * The step itself stays fixed at 1/60 — Box2D wants that, and every
     * animation below is written against it — but the TIMER cannot deliver it.
     * wl_event_source_timer_update takes whole milliseconds, so a 60Hz tick is
     * armed at 16ms and actually fires at 62.5Hz, and a busy moment delays it
     * further. Simulated time then runs ahead of the clock, in a pattern that
     * has nothing to do with the display's, and a slow rotation drawn from it
     * beats against the refresh: smooth for half a second, then a visible skip.
     *
     * So take real time in, and spend it in whole steps: usually one, sometimes
     * none, occasionally two. What is left over is `sim_accum`, which is
     * exactly how far behind the clock the simulation is — and therefore
     * exactly what the renderer must extrapolate over (server_render_angle). */
    struct timespec tick_now;
    clock_gettime(CLOCK_MONOTONIC, &tick_now);
    double elapsed = dt;
    if (server->tick_real_prev.tv_sec || server->tick_real_prev.tv_nsec) {
        elapsed = (double)(tick_now.tv_sec - server->tick_real_prev.tv_sec)
                + (double)(tick_now.tv_nsec - server->tick_real_prev.tv_nsec) / 1e9;
        /* After a real stall (VT switch, a big decode) do not try to catch up
         * on the whole gap; the steps cap below would clamp it anyway, and
         * pretending the world moved that far is worse than losing the time. */
        if (elapsed < 0.0)  elapsed = 0.0;
        if (elapsed > 0.25) elapsed = dt;
    }
    server->tick_real_prev = tick_now;
    server->sim_accum += elapsed;

    /* Never more than a couple of steps in one go: a machine that cannot keep
     * up must fall behind in real time rather than spiral, spending ever longer
     * in the tick trying to catch up with itself. */
    int steps = (int)(server->sim_accum / dt);
    if (steps > 2) {
        /* More owed than we are willing to pay in one go — a stall, or the idle
         * heartbeat, where the timer deliberately fires seconds apart. Write the
         * debt off rather than carrying it: an accumulator that only ever grows
         * would leave the renderer extrapolating over a lag that never shrinks. */
        steps = 2;
        server->sim_accum = 0.0;
    } else {
        server->sim_accum -= steps * dt;
        if (server->sim_accum < 0.0) server->sim_accum = 0.0;
    }

    /* interactive.view goes NULL when the dragged client exits mid-drag, while
     * the action stays — every read of it has to allow for that. */
    uint32_t drag_win = (server->interactive.action == FWM_ACTION_MOVE && server->interactive.collision_disabled
                         && server->interactive.view) ? server->interactive.view->id : 0;
    uint32_t dragged_win = (server->interactive.action == FWM_ACTION_MOVE && server->interactive.view)
                         ? server->interactive.view->id : 0;
    // Freeze the window being resized into a static anchor (skip_b): it must not
    // sink under gravity, get shoved by neighbors, or jitter while its collision
    // box is rebuilt every motion event — the mouse owns it entirely.
    // A window being turned by hand is frozen the same way and for the same
    // reason: the hand owns its angle, and a window that slid or fell away
    // from under the cursor mid-twist would be turning about a centre that is
    // no longer where the hand is reaching.
    uint32_t resize_win = ((server->interactive.action == FWM_ACTION_RESIZE ||
                            server->interactive.action == FWM_ACTION_TWIST) &&
                           server->interactive.view) ? server->interactive.view->id : 0;
    if (!resize_win) {
        /* The hand is off, but the window is not settled: the client is still
         * answering the last size it was asked for, and until it does, the
         * collision box is the one the DRAG asked for rather than the one the
         * window will be (view_resize_adopt sets it right). A body shoved off
         * a box that is about to change is a window that hops once at the
         * release, for reasons nothing on screen can account for. Freeze it
         * for the same reason and for the same length of time as the drag. */
        FwmView *sv;
        wl_list_for_each(sv, &server->views, link) {
            if (sv->rs_t > 0.0) { resize_win = sv->id; break; }
        }
    }

    if (resize_win) {
        PhysicsBody *rb = physics_find_body(&server->physics, resize_win);
        if (rb) { rb->flying = 0; rb->vx = 0; rb->vy = 0; }
    }
    
    if (server->interactive.action == FWM_ACTION_MOVE && server->interactive.view) {
        physics_set_velocity(&server->physics, server->interactive.view->id, server->interactive.vx, server->interactive.vy);
    }
    
    // Desktop-switch camera slide: fixed-duration ease-in-out instead of the
    // old exponential chase (fast jump + 1px/tick crawl tail). If the target
    // changes mid-flight, restart from the current position so it stays smooth.
    //
    // Per monitor: each screen slides its own camera, so switching desktops on
    // one of them leaves the other where it was.
    int any_settled = 0;
    FwmOutput *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (out->camera_x == out->target_camera_x && !out->cam_anim) {
            /* A screen standing still is not crossing anywhere, whatever it was
             * doing a moment ago. Also the one path that clears a trade whose
             * camera never animated at all: at the ring's join the camera jumps
             * rather than slides, and nothing below would ever run for it. */
            out->swap_with = NULL;
            out->swap_dx0 = out->swap_dy0 = 0;
            out->swap_dx = out->swap_dy = 0.0;
            continue;
        }

        // X11 clients place popups from their last-configured root coords;
        // tell them where they are once the camera comes to rest.
        int cam_settled = 0;

        if (out->cam_free) {
            // Continuous pan under a held bind: framerate-independent
            // exponential chase, same form as the tile glide. Unlike the slide
            // below it has no notion of "start over", so a target that moves
            // every 40ms costs nothing — the camera tracks it immediately and
            // coasts the last few px once the key is released.
            out->cam_anim = 0;
            /* A hand-driven pan has no curve to hang a crossing on, and the
             * swap it can trigger teleports the other camera anyway. */
            out->swap_dx0 = out->swap_dy0 = 0;
            out->swap_dx = out->swap_dy = 0.0;
            int gap = out->target_camera_x - out->camera_x;
            if (gap != 0) {
                double speed = server->config.camera.free_speed;
                double k = speed > 0.0 ? 1.0 - exp(-speed * dt) : 1.0;
                int step = (int)lround(gap * k);
                if (step == 0) step = gap > 0 ? 1 : -1; // never stall sub-pixel
                out->camera_x += step;
                // Snap the last pixel: edge auto-scroll only ever fires while
                // camera_x == target_camera_x exactly.
                if (abs(out->target_camera_x - out->camera_x) <= 1) {
                    out->camera_x = out->target_camera_x;
                }
                cam_settled = out->camera_x == out->target_camera_x;
            }
        } else {
            if (!out->cam_anim || out->cam_anim_to != out->target_camera_x) {
                out->cam_anim = 1;
                out->cam_anim_from = out->camera_x;
                out->cam_anim_to = out->target_camera_x;
                out->cam_anim_t = 0.0;
                /* A crossing still shrinking is re-anchored to what is LEFT of
                 * it, because the curve it was riding starts over here. Kept as
                 * a fraction of the original it would jump back to full size —
                 * a window mid-flight teleported a screen sideways the moment a
                 * second desktop switch was asked for. */
                out->swap_dx0 = (int)lround(out->swap_dx);
                out->swap_dy0 = (int)lround(out->swap_dy);
            }
            double cam_ms = server->config.camera.anim_ms;
            out->cam_anim_t += cam_ms > 0.0 ? dt * 1000.0 / cam_ms : 1.0;
            double t = out->cam_anim_t;
            if (t >= 1.0) {
                out->camera_x = out->cam_anim_to;
                out->cam_anim = 0;
                cam_settled = 1;
            } else {
                // Cubic ease-in-out.
                double e = t < 0.5 ? 4.0 * t * t * t
                                   : 1.0 - pow(-2.0 * t + 2.0, 3.0) / 2.0;
                out->camera_x = out->cam_anim_from
                    + (int)lround((out->cam_anim_to - out->cam_anim_from) * e);
                /* A desktop crossing to this screen rides the same curve out of
                 * the frame it came from — see swap_dx0 in server.h. */
                out->swap_dx = out->swap_dx0 * (1.0 - e);
                out->swap_dy = out->swap_dy0 * (1.0 - e);
            }
        }

        wallpaper_update(out->wallpaper, out->camera_x);
        /* The desktop this screen was trading for has arrived, so the crossing
         * is over and its windows are cut to this screen again like everyone
         * else's. Both cameras travel the same distance, so the two sides of a
         * trade end on the same tick. */
        if (cam_settled) {
            out->swap_with = NULL;
            out->swap_dx0 = out->swap_dy0 = 0;
            out->swap_dx = out->swap_dy = 0.0;
        }
        any_settled |= cam_settled;

        // Every window this monitor shows moves with it. Cheap enough to sweep
        // the whole list: server_place_node sends the ones it is not showing
        // off the layout, which is where they already are.
        FwmView *view;
        wl_list_for_each(view, &server->views, link) {
            if (view->id == dragged_win || !view->scene_tree) continue;
            PhysicsBody *body = physics_find_body(&server->physics, view->id);
            if (body) server_place_view(server, view, body->x, body->y);
        }
    }
    /* A window in your hand goes where you go. The loop above moved every window
     * the camera shows EXCEPT the dragged one, which is placed by the hand and
     * so has to be carried across by its anchor instead — otherwise dragging a
     * window into the screen edge scrolls you to the next desktop and leaves the
     * window behind on the old one. After the slide, so it follows the camera
     * within the same frame, and before physics_step, so the shove it hands out
     * on the way is part of this tick's simulation. */
    server_drag_follow_camera(server);
    if (any_settled) server_camera_settled(server);

    // Tile-glide animations: ease windows toward their tile slots (Hyprland-
    // style) instead of teleporting. Exponential approach is frame-rate
    // independent; the physics bridge sees these as external writes and keeps
    // the Box2D body glued to the glide. A window sent to another desktop is
    // the same machinery on a timed curve — see tile_anim in view.h.
    {
        double k = 1.0 - exp(-server->config.tiling.anim_speed * dt);
        double cam_ms = server->config.camera.anim_ms;
        FwmView *av;
        wl_list_for_each(av, &server->views, link) {
            if (!av->tile_anim) continue;
            PhysicsBody *pb = physics_find_body(&server->physics, av->id);
            if (!pb) { av->tile_anim = 0; continue; }
            int settled = 0;
            if (av->tile_anim == TILE_ANIM_FLIGHT) {
                /* A window crossing the strip rides the camera's curve, for
                 * the whole of the camera's duration — see tile_anim in
                 * view.h. Cubic ease-in-out, the same one server_goto_desktop's
                 * slide is drawn with, written out again here rather than
                 * shared: this eases a pair of doubles in world coordinates and
                 * that one eases an integer camera, and the two have wandered
                 * apart before. */
                av->tile_t += cam_ms > 0.0 ? dt * 1000.0 / cam_ms : 1.0;
                double t = av->tile_t;
                if (t >= 1.0) {
                    pb->x = av->tile_tx;
                    pb->y = av->tile_ty;
                    av->tile_anim = 0;
                    settled = 1;
                } else {
                    double e = t < 0.5 ? 4.0 * t * t * t
                                       : 1.0 - pow(-2.0 * t + 2.0, 3.0) / 2.0;
                    pb->x = av->tile_fx + (av->tile_tx - av->tile_fx) * e;
                    pb->y = av->tile_fy + (av->tile_ty - av->tile_fy) * e;
                }
            } else {
                double dx = av->tile_tx - pb->x;
                double dy = av->tile_ty - pb->y;
                if (fabs(dx) < 1.0 && fabs(dy) < 1.0) {
                    pb->x = av->tile_tx;
                    pb->y = av->tile_ty;
                    av->tile_anim = 0;
                    settled = 1;
                } else {
                    pb->x += dx * k;
                    pb->y += dy * k;
                }
            }
            pb->vx = 0; pb->vy = 0; pb->flying = 0;
            av->x = pb->x;
            av->y = pb->y;
            /* An X11 client places its menus from the root coords it was last
             * configured with, so a window that glided to a new slot without
             * being told would open them back at the old slot until something
             * else resynced it (a desktop switch did). Once per glide, at the
             * end: mid-flight configures would be a configure storm for a
             * position the window is about to leave anyway. */
            if (settled) view_sync_position(av);
        }
    }

    /* A spinning window being dragged hangs from the point it was grabbed by.
     * Runs on the tick rather than on pointer motion because a pendulum keeps
     * swinging after the hand stops, and because differentiating the cursor
     * twice needs a fixed dt — which is also why it advances once per STEP,
     * not once per tick: a tick that paid for no step must not swing it. */
    for (int i = 0; i < steps; i++) server_drag_swing(server, dt);

    // Tab bars follow their window's width (resize/tiling glides).
    group_tick(server);

    // Launcher: tile physics + overlay redraw while open.
    launcher_tick(server->launcher, dt);

    // The radial menu's petals, on exactly the same terms.
    radial_tick(server->radial, dt);

    // The sound panel: eased bars, arriving rows, and the poll that keeps
    // the list honest about what is playing.
    mixer_tick(server->mixer, elapsed);

    // The dial readout counting down its hold. Wall clock, like the menus
    // below it: nothing in the simulation is waiting on it.
    osd_tick(server->osd, elapsed);

    // And the mixer's answer, when one was asked for.
    volume_tick(server->volume, elapsed);

    // Modes menu: knobs sliding, the cava highlight travelling, rows staggering
    // in. Uses `elapsed`, not the fixed step — these are wall-clock animations
    // with nothing in the simulation depending on them.
    if (server->modes_buffer) {
        ModesState ms;
        server_modes_state(server, &ms);
        theme_use_output(server_panel_output_name(server, server->modes_buffer));
        modes_menu_tick(server->modes_buffer, &ms, elapsed);
        theme_use_output(NULL);
    }

    /* And the stats menu's, on the same terms. Not optional and not merely
     * decorative: the rows are staggered in by this tick from a reveal of zero,
     * so a menu nobody advances is a panel with nothing drawn in it. */
    if (server->stats_buffer) {
        theme_use_output(server_panel_output_name(server, server->stats_buffer));
        stats_menu_tick(server->stats_buffer, server->stats,
                        glass_fill(&server->config, server->config.decor.tray_opacity),
                        elapsed);
        theme_use_output(NULL);
    }

    /* The readouts. Sampling is cheap on the ticks where nothing is due, and
     * only a value that CHANGED asks for a repaint — a tray redrawn at the
     * frame rate to show the same number is the whole thing the strip's
     * signature exists to prevent. */
    if (server->config.stats.enabled && stats_tick(server->stats, elapsed)) {
        server_request_tray_redraw(server);
        /* The open menu shows each sensor's live value beside its switch, so it
         * is as stale as the pill would be. */
        if (server->stats_buffer) {
            theme_use_output(server_panel_output_name(server, server->stats_buffer));
            stats_menu_redraw(server->stats_buffer, server->stats,
                              glass_fill(&server->config,
                                         server->config.decor.tray_opacity));
            theme_use_output(NULL);
        }
    }

    /* Audio spectrum. Analysed once per TICK rather than once per step: it is
     * driven by the sound card's clock, not the simulation's, and running the
     * FFT twice over a tick that paid for two steps would just decay the bars
     * twice as fast on a slow frame. */
    server_cava_sync(server);
    if (server->cava) {
        /* Every tick: the floor moves with a panel's exclusive zone, and an
         * unchanged layout costs a compare. */
        server_cava_update_strips(server);
        cava_tick(server->cava, &server->config.cava, elapsed);
    }

    /* The grass: the wind, and the path by which a config change reaches the
     * strip. Sync first — a patch regrown this tick should feel the same gust
     * as the rest. */
    server_grass_sync(server);
    server_sidebar_sync(server, elapsed);
    /* Only while it is still: once it moves, server_animate drives it from the
     * frame clock, and a second driver on this timer would beat against it —
     * the same two-clocks fault the other visual effects were moved for. */
    if (!orb_busy(server->orb)) server_orb_sync(server, elapsed);
    FwmOutput *go;
    wl_list_for_each(go, &server->outputs, link) {
        if (!go->grass) continue;
        server_grass_windows(server, go);
        grass_tick(go->grass, &server->config.grass, elapsed);
    }

    /* The collision mixer: started, stopped, or left alone. No device is open
     * unless something is actually being played. */
    server_sound_sync(server);

    /* What every window weighs, when that is decided by something outside the
     * simulation. On its own timer inside, so calling it every tick is cheap. */
    server_mass_sync(server);

    /* The desktop strip shows still pictures of every desktop. Letting the
     * simulation run behind them would mean the windows you are looking at have
     * quietly moved by the time you drop one — and a window dropped onto a card
     * would be shoved by a world it was never in. Freeze it instead; nothing
     * else in the tick needs to stop, the tray and the wallpaper still live. */
    /* The ring reaches the simulation the same way gravity does: read every
     * tick, so toggling it catches a throw already in the air. */
    server->physics.wrap = server->config.camera.wrap;

    /* And so does the space bars have reserved, when [physics] solid_bars asks
     * for it. The primary monitor's, because the floor is one line across all
     * ten desktops — a bar on the second screen has no column of its own to
     * stand in. */
    server->physics.inset_top = server->physics.inset_bottom = 0;
    if (server->config.physics.solid_bars) {
        struct wlr_box u = server->usable_area;
        /* Measured against the primary MONITOR, not the strip: the strip is as
         * tall as the largest screen, and taking the bottom inset off that on a
         * shorter primary would reserve the difference between the two as a bar
         * nobody put there. */
        FwmOutput *pri = server_primary_output(server);
        int pri_h = pri && pri->box.height > 0 ? pri->box.height : server->screen_height;
        if (u.width > 0 && u.height > 0) {
            int top = u.y, bottom = pri_h - (u.y + u.height);
            /* A bar taller than the screen would leave the floor above the
             * ceiling and Box2D solving an impossible world. */
            if (top >= 0 && bottom >= 0 && top + bottom < server->screen_height) {
                server->physics.inset_top = top;
                server->physics.inset_bottom = bottom;
            }
        }
    }

    /* And so does the size of the glass each desktop is being shown on. The
     * floor and the right edge belong to the monitor, not to the strip: on a
     * 1080p screen beside a 1440p one, a floor at the strip's height is 360px
     * below the bottom of the smaller screen and windows settle out of sight,
     * and the last 640px of the column are behind the bezel. Read every tick,
     * so a hotplug or a mode change moves both under whatever is resting there.
     *
     * The two are not the same kind of wall. The floor is solid; the right edge
     * is a fence a window in flight goes straight through, because the strip
     * has to stay crossable — see physics.h, desktop_w. */
    for (int d = 0; d < FWM_DESKTOPS; d++) {
        FwmOutput *mon = server_output_showing(server, d);
        server->physics.desktop_h[d] = (mon && mon->box.height > 0) ? mon->box.height : 0;
        server->physics.desktop_w[d] = (mon && mon->box.width  > 0) ? mon->box.width  : 0;
    }

    if (expo_active(server)) steps = 0;

    /* Physics steps: as many whole 1/60 steps as the real time since the last
     * tick paid for (see the accumulator at the top). Usually one. */
    for (int i = 0; i < steps; i++) {
        /* One bar row per visible monitor desktop so physical cava pushes
         * windows on every screen rather than only the cursor's. */
        int bar_n = 0;
        const float *bar_lvl = cava_levels(server->cava, &bar_n);
        if (bar_lvl && bar_n > 0) {
            double max_rise = BAR_MAX_RISE_SPEED * server->config.cava.push;
            for (int d = 0; d < FWM_DESKTOPS; d++) {
                FwmOutput *mon = server_output_showing(server, d);
                if (!mon || !mon->enabled || mon->box.width <= 0 || mon->box.height <= 0) {
                    physics_set_bars_desktop(&server->physics, d, NULL, 0,
                                             0.0, 0.0, 0.0, 0, 0.0, 0.0);
                    continue;
                }
                /* The same floor and the same ceiling the drawn strip uses
                 * (cava_floor, and no taller than the monitor), so a window
                 * rests on the bar you can see. */
                int floor_y = cava_floor(server, mon);
                double max_h = server->config.cava.height;
                if (max_h > floor_y) max_h = floor_y;
                max_h *= server->config.cava.push;
                physics_set_bars_desktop(&server->physics, d, bar_lvl, bar_n,
                                         (double)d * server->screen_width,
                                         (double)mon->box.width, max_h,
                                         floor_y, max_rise, dt);
            }
        }

        server_planes_sync(server);
        server->hand_carried = dragged_win;
        server->hand_frozen = resize_win;
        server_liquid_forces(server);
        physics_step(&server->physics, server->screen_width, server->screen_height,
                     drag_win, resize_win, dragged_win, dt);
        /* The step that just ran is the first to carry mass = "ram" weights, so
         * this is the earliest the freeze can read a real mass. */
        if (server->hp_freeze_pending) {
            physics_freeze_hp(&server->physics, 1);
            server->hp_freeze_pending = 0;
        }
        /* Impacts are only valid until the NEXT step, so they have to be drained
         * inside the loop — collecting them after two steps would lose the
         * first step's landings entirely. */
        server_consume_impacts(server);
    }

    /* The instant the simulation's state became current. Rendering measures its
     * lag from here, plus whatever the accumulator still owes
     * (server_render_angle). */
    clock_gettime(CLOCK_MONOTONIC, &server->last_tick);

    // Synchronize scene tree nodes to physics coordinates
    FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        if (view->scene_tree) {
            PhysicsBody *body = physics_find_body(&server->physics, view->id);
            if (body && !body->pinned && view->id != dragged_win) {
                /* A window crossing the ring's join is carried the whole width
                 * of the strip in one step (physics.c). That is a teleport, not
                 * travel, and a window still ringing from the throw that sent it
                 * there must not be shoved by it — same reasoning as carrying one
                 * across with super+N. Half the strip is well past any distance
                 * a window can cover in one step at max_throw_speed. */
                double jump = body->x - view->x;
                if (fabs(jump) > 5.0 * server->screen_width)
                    view_jelly_carry(view, jump, 0.0);
                view->x = body->x;
                view->y = body->y;
                server_place_view(server, view, body->x, body->y);
            }
            if (body && view->tile_anim == TILE_ANIM_FLIGHT)
                body->desktop_id = flight_desktop(server, view);
        }
        /* Which screen a panel sees this window on. Here because a window
         * changes desktop by crossing the seam under its own momentum — there
         * is no event to hang it off, only the position it ended up at. The
         * call returns immediately unless the answer changed. */
        foreign_view_sync_output(view);

        /* The unfocused dim. Read off the focus every tick rather than hung
         * off server_focus_view: a window can stop being the focused one
         * without that function being called about it — mapped onto another
         * desktop, hidden inside a tab stack, left behind when the keyboard
         * went to an override-redirect surface — and every one of those has to
         * end up at the same place as an ordinary click elsewhere. */
        view_dim_set(view, view == server->focused_view
                           ? 1.0 : server->config.decor.inactive_opacity, false);
        view_dim_tick(view, dt);
    }

    /* Where the light is. After the windows have been placed and before the
     * frame is scheduled, so a shadow never lags the window it belongs to by a
     * frame. Costs nothing on the ticks where the sun has not moved. */
    server_sun_sync(server);

    /* And the star, which is a light with a place in it. After the sun, so a
     * window lit by both ends up with the stronger of the two rather than
     * whichever was written last. */
    server_star_sync(server, dt);

    /* And the liquid: its next step handed to its worker, its newest picture
     * put up. After the windows and the cameras, so the picture lands where
     * the desktop it stands on is this frame. */
    server_liquid_sync(server, elapsed);

    /* Anything on a screen has been seen: the red digit goes out by ARRIVING
     * at a desktop, whichever way you got there. Here rather than in the
     * switch itself so the binds, the tray, a swipe, expo and a monitor being
     * plugged in are all covered by one line (src/urgent.h). */
    urgent_sweep(server);

    /* And which monitor is showing which desktop, for the same reason and by
     * the same rule: only what changed goes out. */
    workspace_sync(server);

    // Hide the tray while a real-fullscreen window occupies the active desktop
    // (overlays outrank windows in the scene, so the surface can't cover it).
    // Fake fullscreen keeps the tray — that's its point. Checking every tick
    // also covers desktop switches and the fullscreen window closing.
    /* Per monitor: a fullscreen window on one screen must not blank the other
     * screen's tray or freeze its wallpaper. */
    FwmOutput *fo;
    wl_list_for_each(fo, &server->outputs, link) {
        bool real_fs = false;    /* hides this monitor's tray */
        bool wp_covered = false; /* hides its wallpaper: real OR fake fullscreen */
        FwmView *fsv;
        wl_list_for_each(fsv, &server->views, link) {
            PhysicsBody *fb = physics_find_body(&server->physics, fsv->id);
            if (!fb || !fb->fullscreen || fb->desktop_id != fo->desktop) continue;
            wp_covered = true;
            if (fsv->fs_real) { real_fs = true; break; } /* also hides the tray */
        }
        /* Real fullscreen hides the tray; fake fullscreen deliberately keeps
         * it. A user-hidden tray stays hidden through both, and so does one
         * that stood down for an external bar on this screen. */
        bool yielded = server->config.decor.tray_yield && fo->top_reserved;
        if (fo->tray_buffer)
            wlr_scene_node_set_enabled(&fo->tray_buffer->node,
                                       !real_fs && !server->tray_hidden && !yielded);
        /* Either kind fully hides the wallpaper (fake fills the work area and
         * the tray covers the strip above it), so pause a video behind it: the
         * decode thread then blocks on its full queue and stops burning CPU. */
        /* And under the solar system, which hides it just as completely. */
        wallpaper_set_paused(fo->wallpaper, wp_covered || server_space_on_output(server, fo));
        /* The grass is behind the same window, and swaying where nobody can see
         * it is the one cost of the feature worth refusing to pay. */
        grass_set_paused(fo->grass, wp_covered);
    }

    /* A menu hangs off a pill, and goes when that pill does — it is not merely
     * disabled like the strip, it is a panel floating over a fullscreen window
     * with nothing left to explain it.
     *
     * ITS OWN pill, on the monitor it is standing on. The tray above is decided
     * per monitor and this was not: any fullscreen window anywhere closed the
     * menu, so on two screens a game on the first one made the second one's
     * pills open a menu that vanished on the next tick — a pill that did
     * nothing at all, from the far side of the desk. */
    if (server->modes_buffer) {
        FwmOutput *mo = server_panel_output(server, server->modes_buffer);
        if (server->tray_hidden || !mo || !mo->tray_buffer || !mo->tray_buffer->node.enabled)
            server_close_modes_menu(server);
    }
    if (server->stats_buffer) {
        FwmOutput *so = server_panel_output(server, server->stats_buffer);
        if (server->tray_hidden || !so || !so->tray_buffer || !so->tray_buffer->node.enabled)
            server_close_stats_menu(server);
    }

    server_video_sync(server); /* (dis)arm the video-frame timer for the new state */
    server_space_sync(server); /* and the solar system's, for what is on screen now */

    // Redraw tray if data changed
    server_request_tray_redraw(server);

    idle_inhibit_refresh(server);

    /* And fwm's own idle clock, immediately after the inhibitors are counted:
     * it reads the flag that call just set, so a film that started this tick
     * holds the screen from this tick. */
    server_idle_tick(server, elapsed);

    /* And the charge. A line at the bottom of the screen rather than a number
     * in the corner, because the number in the corner is one you have to
     * already be looking at — and the moment worth interrupting somebody over
     * is exactly the moment they are looking at something else. */
    {
        int pct = 0;
        switch (battery_watch(&server->battery, &server->config.battery, elapsed, &pct)) {
        case BATTERY_ALERT_LOW:
            wlr_log(WLR_INFO, "battery: %d%% — low", pct);
            toast_show(server, false, "Battery low — %d%%", pct);
            break;
        case BATTERY_ALERT_CRITICAL:
            wlr_log(WLR_INFO, "battery: %d%% — critical", pct);
            toast_show(server, true, "Battery critical — %d%%", pct);
            /* The one warning allowed to act rather than only speak. Once per
             * discharge, like the line itself: a suspend command that fired
             * every ten seconds would fight whoever was trying to plug the
             * machine in. */
            if (server->config.battery.command[0])
                server_spawn(server->config.battery.command);
            break;
        case BATTERY_ALERT_NONE:
            break;
        }
    }

    // Parallax: shift each wallpaper layer by a fraction of its own monitor's
    // camera offset.
    wl_list_for_each(fo, &server->outputs, link)
        wallpaper_update(fo->wallpaper, fo->camera_x);

    /* While anything is actually moving we drive the frame loop ourselves at
     * the full tick rate. Once everything settles we drop to a slow heartbeat
     * instead of spinning at 60Hz forever: client redraws and scene node moves
     * damage the scene, and wlr_scene schedules a frame off that damage on its
     * own, so nothing depends on us for those.
     *
     * The heartbeat is not just for the tray clock. It is the safety net that
     * the old unconditional schedule used to provide: should any path ever
     * change what is on screen without damaging the scene, the screen is stale
     * for at most one beat instead of forever. */
    /* The history looks at the windows as often as this runs, at its own
     * pace — which is why it is here and not in a timer of its own: when
     * nothing moves this runs at the heartbeat, and there is nothing to see. */
    server_journal_look(server);

    int busy = server_is_busy(server);
    server_schedule_frames(server);

    /* Grass in the wind is repainted by us rather than by a client, so the loop
     * must keep running for it — but NOT at the full tick rate. It is the one
     * animation in the compositor with a rate of its own ([grass] fps, which is
     * half the tick or less), and counting it as ordinary busy work spun
     * physics, the impact scan and everything else at 60Hz to feed a strip that
     * repaints 24 times a second. A still lawn drops out of this entirely. */
    int grass_ms = 0;
    if (!busy) {
        FwmOutput *go;
        wl_list_for_each(go, &server->outputs, link) {
            if (!grass_moving(go->grass)) continue;
            double fps = server->config.grass.fps;
            grass_ms = fps > 0.0 ? (int)(1000.0 / fps) : (int)(1000.0 / PHYSICS_TICK_RATE);
            if (grass_ms < 1) grass_ms = 1;
            if (grass_ms > TICK_IDLE_MS) grass_ms = TICK_IDLE_MS;
            break;
        }
    }

    /* physics_step always advances a FIXED 1/60 regardless of when we are
     * called, so slowing the timer cannot hand Box2D an enormous dt — idle
     * simply means nothing is moving for it to integrate. */
    server->tick_idle = !busy;
    wl_event_source_timer_update(server->physics_timer,
                                 busy      ? (int)(1000.0 / PHYSICS_TICK_RATE)
                                 : grass_ms ? grass_ms
                                            : TICK_IDLE_MS);
    return 0;
}

/* Create the timers this file owns. The physics timer starts armed; the video
 * one stays disarmed until a video wallpaper actually plays (server_video_sync).
 * Here rather than in the lifecycle file so both callbacks can stay static. */
void server_tick_register(FwmServer *server, struct wl_event_loop *event_loop) {
    server->physics_timer = wl_event_loop_add_timer(event_loop, physics_tick_cb, server);
    wl_event_source_timer_update(server->physics_timer, (int)(1000.0 / PHYSICS_TICK_RATE));
    server->video_timer = wl_event_loop_add_timer(event_loop, video_timer_cb, server);
}
