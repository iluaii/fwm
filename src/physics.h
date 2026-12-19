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

#ifndef FWM_PHYSICS_H
#define FWM_PHYSICS_H

#include <stdint.h>
#include "defines.h"

/* --- Architecture & Independence -------------------------------------------
 * A foundational principle: the physics subsystem must remain strictly
 * independent and decoupled from the rest of the compositor.
 *
 * It must never include wlroots, Wayland protocol headers, or know about
 * surfaces, views, rendering pipelines, or seat input details. The engine deals
 * purely with abstract geometry, masses, bounding boxes, velocities, and
 * contact impulses.
 *
 * The compositor communicates with physics exclusively through the authoritative
 * PhysicsWorld mirror struct and the functions declared in this header. The
 * simulation engine (Box2D or any future solver) is fully encapsulated behind
 * an opaque pointer: the compositor never speaks Box2D directly, and the
 * physics backend never knows what an application or a window actually is.
 *
 * Preserving this boundary ensures the engine can be tested in isolation,
 * benchmarked headless, stepped deterministically, or extended (state history,
 * replay, alternative backends) without coupling to Wayland state. */

/* How wide the world is, in px, from a screen width. The strip is one screen
 * per desktop and the stride is what turns a world x into a desktop number
 * (desktop_w below), so the two cannot be set independently — a world wider
 * than FWM_DESKTOPS strides has space belonging to no desktop, and one
 * narrower has desktops standing outside the right-hand wall where nothing
 * can reach them.
 *
 * It has a name because it was written out as `10.0 * screen_w` in three
 * places — the walls, the wrap transport and the escape net — and none of the
 * three asked FWM_DESKTOPS. Changing the count moved every index and left the
 * ground where it was (#15). */
#define PHYSICS_WORLD_W(screen_w) ((double)FWM_DESKTOPS * (double)(screen_w))

#define CORNER_SHARP   0
#define CORNER_CHAMFER 1
#define CORNER_ROUND   2

typedef struct {
    uint32_t id;         /* Unique ID of the view/window */
    int active;
    int flying;
    double vx, vy;
    double mass;
    double x, y;
    int width, height;
    int desktop_id;
    int fullscreen;
    int shaped;
    double sav_x, sav_y;
    int sav_w, sav_h;
    int pinned;
    int no_collide;
    /* Which plane it stands in: -1 back, 0 the middle, 1 front. A window only
     * ever meets windows in its own; the walls it meets in all of them. */
    int layer;
    int tiled;     /* window is managed by the tiling layout: physics never moves it */
    int floating;  /* desktop is in floating mode: immovable AND non-colliding,
                    * i.e. pinned + no_collide without touching those per-window
                    * flags, so leaving the mode restores what the user set */
    double tile_sav_x, tile_sav_y;
    int tile_sav_w, tile_sav_h;
    int tiling_saved;
    int corner_mode;

    /* Free rotation (experimental). Off by default: with `spin` clear the body
     * keeps Box2D's fixedRotation and behaves exactly as it always has. With it
     * set the collision box really turns — a spinning window wedges into a
     * corner and bounces off its own edges, it is not a picture spinning over
     * an upright box. `angle` is radians, y-down like every other coordinate
     * here, so it feeds the renderer's rotation matrix unchanged; x/y stay the
     * top-left of the UNROTATED box, i.e. the rotation is about the center. */
    int spin;
    double angle;
    double angvel;   /* rad/s */

    /* Per-window material, straight from [[rule]]. NAN means "the rule said
     * nothing about it", so the desktop's profile stands — the same tri-state
     * the rest of the rule properties use, spelled for doubles because 0 is a
     * meaningful value for every one of them (a weightless window, a window
     * that does not bounce). Resolved against the profile in physics_step. */
    double rule_mass;      /* multiplies the profile's mass_density; 1 = normal */
    double rule_gravity;   /* multiplies the profile's gravity; -1 floats up */
    double rule_bounce;    /* restitution 0..1, absolute */
    double rule_friction;  /* per-tick velocity retention, absolute */
    double rule_toughness; /* multiplies hit points; 0 = glass */
    double rule_hardness;  /* multiplies damage dealt; 0 = harmless */

    /* Hit points, while [physics] hp is on. Normally just the live mass, so a
     * window resized larger is genuinely sturdier — but under mass = "ram" the
     * mass is resampled every few seconds from a number the window does not
     * control, and hit points that drifted with it would mean a window grew
     * unkillable while you were not looking. So the value is FROZEN at the
     * moment that mode takes hold and left alone until it is switched off.
     * <= 0 means "nothing frozen, use the live mass". */
    double hp_frozen;

    /* What the compositor last decided this window weighs relative to a plain
     * area * mass_density one, when something other than its size is deciding —
     * [physics] mass = "ram" (see server_mass_sync). 1.0 means "nothing has an
     * opinion", which is what every body starts on, so the simulation is
     * untouched until that mode is actually turned on. Multiplies the same
     * density rule_mass does, and is kept separate from it so a [[rule]]
     * mass = 3 still means "three times whatever this window weighs". */
    double mass_scale;

    /* What pulls on it from outside the world — the liquid it stands in — as
     * an acceleration, px/s² and rad/s² about its centre (physics_push_body).
     * It acts at every step until it is changed, like its weight does. */
    double ext_ax, ext_ay, ext_alpha;
} PhysicsBody;

/* The physics of one desktop. Every field starts as the [physics] value and is
 * overridden by the [physics.<name>] profile the desktop was assigned, so a
 * desktop nobody configured behaves exactly as the whole world used to. */
typedef struct {
    double gravity;      /* px/s^2 for this desktop, before gravity_scale */
    double friction;     /* per-tick velocity retention */
    double restitution;
    double mass_density;
} PhysicsProfile;

/* One collision hard enough to be worth reacting to, reported through the
 * mirror so the compositor never has to talk to Box2D. Valid only until the
 * next physics_step, which refills the list from scratch. */
#define PHYSICS_MAX_IMPACTS 32

typedef struct {
    uint32_t id_a, id_b;   /* window ids; 0 means a play-area wall */
    double x, y;           /* impact point, world px */
    double nx, ny;         /* contact normal, pointing from A to B */
    double speed;          /* approach speed, px/s — always positive */
} PhysicsImpact;

typedef struct {
    PhysicsBody bodies[MAX_WINDOWS];
    int body_count;

    PhysicsImpact impacts[PHYSICS_MAX_IMPACTS];
    int impact_count;
    double gravity_scale;
    /* The ten desktops are a ring ([camera] wrap): a window thrown off one end
     * of the world arrives at the other, still flying. Set from the config on
     * every step, like gravity_scale, so toggling the ring reaches a throw
     * already in the air. */
    int wrap;

    /* How far the floor and the ceiling are pulled in from the screen, in px:
     * the space a layer-shell bar reserved with an exclusive zone ([physics]
     * solid_bars). 0 and 0 is the plain screen, which is what a world without
     * bars — or with the setting off — always gets. Set on every step like
     * wrap, so a bar appearing moves the floor under a window already resting
     * on it and the window is pushed up rather than left buried. */
    int inset_top, inset_bottom;

    /* How tall the monitor showing each desktop is, in px, or 0 for "nobody is
     * showing it" — which is the same answer as "as tall as the screen", since
     * a desktop nobody looks at may as well keep the default floor.
     *
     * A desktop column is screen_height tall for LAYOUT purposes on every
     * monitor, because the world is one strip and the strip has one shape. But
     * the floor a window lands on belongs to the glass it lands on: with a
     * 1080p monitor next to a 1440p one, a floor at 1440 is 360px below the
     * bottom of the smaller screen and windows settle where nobody can see
     * them. Set on every step like wrap, so a mode change or a hotplug moves
     * the floor under a window already resting on it. */
    int desktop_h[FWM_DESKTOPS];

    /* And how WIDE that monitor is, same convention: 0 for "nobody is showing
     * it", which is the same answer as "as wide as the strip's stride".
     *
     * A column is one stride wide on every monitor and cannot be anything else:
     * the stride is what turns a world x into a desktop number. A monitor
     * narrower than the widest one therefore has a band along its right that is
     * part of the column and behind the bezel, and a window left standing there
     * is alive, focusable, and nowhere on the glass.
     *
     * So the band gets a wall — the horizontal half of what desktop_h does for
     * the floor. It cannot be a plain one: a window has to be able to be
     * CARRIED from desktop d to d+1, and a solid edge would make the desktops
     * uncrossable. It is a fence instead, and a window in flight is not stopped
     * by it (CAT_FENCE, physics.c): you can still throw a window to the next
     * screen, and a drag is kinematic and never met a wall in its life. What
     * the fence catches is windows at REST — one shoved by a neighbour, or one
     * that came down in the band and stopped there. Those are pushed back onto
     * the glass, which is the one place a window is allowed to sit still.
     *
     * A window wider than the glass keeps its exemption for good (physics.c):
     * it does not fit, so a fence could only shove it off the left edge. */
    int desktop_w[FWM_DESKTOPS];

    /* Configurable physics parameters */
    double friction;
    double mass_density;
    double throw_speed_multiplier;
    double max_throw_speed;
    double stop_speed_threshold;
    double restitution;
    double gravity;

    /* Per-desktop physics. Filled from the config at load and reload; the
     * defaults above are what an unassigned desktop gets. Indexed by
     * PhysicsBody.desktop_id, so a window carries its desktop's physics with it
     * the moment it is dragged across the edge. */
    PhysicsProfile desktops[FWM_DESKTOPS];

    /* Opaque Box2D engine state (see physics.c). The struct above is the
     * authoritative "mirror" that the rest of the compositor reads and writes;
     * physics_step pushes it into Box2D, steps, and pulls results back. */
    void *engine;
} PhysicsWorld;

void physics_init(PhysicsWorld *world);
/* Point every desktop at the world's own scalars. Call it after those change
 * (config load, reload, `fwmctl set`), then write the desktops a
 * [physics.<name>] profile claims over the top. */
void physics_reset_profiles(PhysicsWorld *world);
void physics_destroy(PhysicsWorld *world);
PhysicsBody *physics_sync_body(PhysicsWorld *world, uint32_t id, int x, int y, int width, int height, int screen_width);
void physics_stop_body(PhysicsWorld *world, uint32_t id);
void physics_throw_body(PhysicsWorld *world, uint32_t id, double vx, double vy);
void physics_step(PhysicsWorld *world, int screen_width, int screen_height,
                  uint32_t skip_a, uint32_t skip_b, uint32_t dragged_id, double dt);
void physics_set_velocity(PhysicsWorld *world, uint32_t id, double vx, double vy);
PhysicsBody *physics_find_body(PhysicsWorld *world, uint32_t id);
void physics_remove_body(PhysicsWorld *world, uint32_t id);
/* Free rotation (experimental). physics_spin_body turns it on and gives the
 * window a kick of `angvel` rad/s; physics_unspin_body stops it and settles the
 * body back upright. Both are no-ops for an unknown id. */
void physics_spin_body(PhysicsWorld *world, uint32_t id, double angvel);
void physics_unspin_body(PhysicsWorld *world, uint32_t id);

void physics_push_away(PhysicsWorld *world, uint32_t pushed, uint32_t pusher, double speed);
void physics_push_overlapping(PhysicsWorld *world, uint32_t pusher, double speed);

/* What something outside the world does to a body — the liquid — as an
 * acceleration, px/s² and rad/s² about its centre, that goes on acting at
 * every step until it is changed. Not a push given once: the liquid runs on a
 * clock of its own and hands over what it did over a stretch of time, and a
 * window given that all at once and then left to its weight for the rest of
 * the stretch would hop. Only a body the simulation moves feels it; the turn
 * only one that turns. A body at rest under it is left asleep while it does
 * not change. */
void physics_push_body(PhysicsWorld *world, uint32_t id, double ax, double ay, double alpha);

/* The gravity a body feels, px/s² down: its desktop's, times the gravity
 * switch, times its rule's. And how dense it is against a normal window: its
 * desktop's profile, its rule, and what the compositor decided it weighs. */
double physics_body_gravity(const PhysicsWorld *world, const PhysicsBody *b);
double physics_body_density(const PhysicsWorld *world, const PhysicsBody *b);

/* ── hit points ──────────────────────────────────────────────────────── */

/* What this window can absorb before a single blow destroys it: its mass —
 * frozen if a freeze is in force — times whatever its rule says it is made of.
 * Never negative. Meaningless unless [physics] hp is on; nothing here reads
 * that flag, because the callers already have the config in hand. */
double physics_body_hp(const PhysicsBody *b);

/* What this window's blows are worth, as a multiple of the plain mass-and-speed
 * result. 1.0 unless a rule said otherwise. */
double physics_body_hardness(const PhysicsBody *b);

/* Pin every body's hit points to the mass it has right now, or release them
 * back to the live mass. Called when mass = "ram" takes hold or lets go: see
 * PhysicsBody.hp_frozen for why that mode in particular needs it. */
void physics_freeze_hp(PhysicsWorld *world, int freeze);

/* ── audio visualiser bars ───────────────────────────────────────────── */

/* Ceiling on the bar row. Each bar is a real body in the world, so this is a
 * cost and not just an array bound; it matches CONFIG_MAX_BARS. */
#define PHYSICS_MAX_BARS 128

/* Stand desktop `desktop`'s row of `count` bars on the floor, spanning `span_w` px starting at
 * world x `origin_x`, with bar i rising `levels[i]` (0..1) of `max_h` px.
 *
 * The bars are KINEMATIC, not static: a static body moved by teleporting it
 * passes through a resting window without ever touching it, because the solver
 * only sees the overlap after the fact and pushes the window out sideways —
 * whichever way is nearer. A kinematic body given a velocity is what the
 * contact solver actually integrates against, so a rising bar hands the window
 * above it real upward momentum. `dt` is the step the velocity is aimed at, and
 * it must be the same one physics_step is about to take.
 *
 * `max_rise` caps that velocity in the upward direction only, because the whole
 * of it lands in whatever is standing on the bar — see BAR_MAX_RISE_SPEED.
 *
 * Call once per step before physics_step. `count` 0 tears the row down, which
 * is also what an unconfigured compositor does forever.
 *
 * One row per desktop, because with several monitors several desktops are on
 * screen at once and each has its own floor. `desktop` outside
 * 0..FWM_DESKTOPS-1 is ignored. */
void physics_set_bars_desktop(PhysicsWorld *world, int desktop,
                              const float *levels, int count,
                              double origin_x, double span_w, double max_h,
                              int screen_h, double max_rise, double dt);
/* Every desktop's row torn down. */
void physics_clear_bars(PhysicsWorld *world);

/* The floor windows of `desktop` rest on, in that monitor's px: its height
 * (desktop_h, else `screen_h`) less what a solid bar reserved, never above the
 * ceiling. What the visualiser stands its rows on. */
double physics_floor_y(const PhysicsWorld *world, int desktop, int screen_h);

#endif /* FWM_PHYSICS_H */
