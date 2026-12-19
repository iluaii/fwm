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

#ifndef FWM_CONFIG_H
#define FWM_CONFIG_H

#include <regex.h>
#include <stdbool.h>
#include <stddef.h>
#include <xkbcommon/xkbcommon.h>

#include "defines.h"

/* Modifiers */
#define FWM_MOD_SHIFT (1 << 0)
#define FWM_MOD_CTRL  (1 << 1)
#define FWM_MOD_ALT   (1 << 2)
#define FWM_MOD_LOGO  (1 << 3)

/* ── physics ─────────────────────────────────────────────────────────── */

/*
 * A named set of physics a desktop can be given:
 *
 *   [physics.moon]
 *   gravity  = 160.0
 *   desktops = [3, 4]
 *
 * Every field starts at the [physics] value and is overridden only by what the
 * profile writes, so a profile is a diff against the world, not a second copy
 * of it. A desktop no profile claims keeps the [physics] values exactly, which
 * is why an existing config behaves as it always did.
 */
#define CONFIG_MAX_PROFILES 10

typedef struct {
    char   name[32];
    double friction;
    double mass_density;
    double restitution;
    double gravity;
} PhysicsProfileConfig;

/* How many steps cycle_gravity walks through. */
#define CONFIG_MAX_GRAVITY_STEPS 8

/* What decides how heavy a window is.
 *
 *   [physics]
 *   mass = "size"   # area * mass_density — what it has always been
 *   mass = "ram"    # how much memory the application is using
 *
 * "ram" is the joke asked for in issue #5: Chrome, having eaten two gigabytes,
 * becomes the heaviest thing on the desktop and shoves everything else aside.
 * It replaces area rather than multiplying it — under "ram" a window's size
 * says nothing about its weight, which is the whole point of the choice. */
enum {
    PHYSICS_MASS_SIZE = 0,
    PHYSICS_MASS_RAM,
};

typedef struct {
    double friction;
    double mass_density;
    int    mass_mode;      /* PHYSICS_MASS_* */
    /* The memory footprint that weighs the same as a window did before any of
     * this existed, and the ceiling on how much heavier one can get. Without the
     * ceiling a 6GB browser next to a 20MB terminal is not a heavy window, it is
     * an immovable wall — and Box2D solves a 300:1 mass ratio by shoving the
     * light body through the floor. */
    double mass_ram_ref;   /* MB that counts as normal weight */
    double mass_ram_max;   /* clamp, in multiples of normal */

    /* Windows can be destroyed by a hard enough collision (issue #9). Off by
     * default and switched from the modes menu, because it is the one physics
     * setting that can lose unsaved work.
     *
     * Damage is not accumulated: a window dies only if a SINGLE hit is worth
     * more than all of its hit points. There is no wearing something down, so
     * a stack that settles overnight is not a slow execution.
     *
     *   damage(A->B) = mass_A * (v / hp_break_speed)^2 * hardness_A
     *   hp(B)        = mass_B * toughness_B
     *
     * Both sides of a collision are worked out the same way, so two equal
     * windows meeting fast enough destroy each other.
     *
     * Squared because breaking things is about energy, and because it is the
     * shape that keeps this survivable: at half the break speed a hit is worth
     * a quarter, so nudges are safe and only real slams are lethal.
     *
     * hp_break_speed reads as "how fast a window must hit another of its own
     * mass to destroy it". Left at max_throw_speed it gives the system a
     * property worth having: since nothing may travel faster than that clamp
     * (see physics.c), damage can never exceed the attacker's own mass, so a
     * window is physically incapable of breaking anything heavier than itself.
     * Set it lower and a fast light window can punch above its weight. */

    /* SESSION STATE, not a setting. There is no [physics] hp key and nothing
     * writes it to ~/.local/state/fwm/modes: every session starts with windows
     * unbreakable, and the only way to turn it on is the modes menu, this
     * session, on purpose.
     *
     * That is the whole design. A mode which destroys unsaved work must never
     * be something you are living under because of a choice you made last week
     * and have forgotten, and a config file you wrote once is exactly that. */
    int    hp;               /* 0 = windows are indestructible */
    double hp_break_speed;   /* px/s; <= 0 means "use max_throw_speed" */

    double throw_speed_multiplier;
    double max_throw_speed;
    double stop_speed_threshold;
    double restitution;
    double gravity;
    double tick_rate;

    /* A layer-shell bar that reserved space with an exclusive zone is a solid
     * object: the floor stands on top of a bar at the bottom of the screen and
     * the ceiling hangs under one at the top, so a thrown window lands on the
     * bar instead of sliding away underneath it.
     *
     * Off by default, because it changes how the world feels rather than how it
     * looks, and because without a bar running there is nothing to notice.
     *
     * Only EXCLUSIVE ZONES count — fwm's own tray is not one. The tray floats
     * over the windows and always has; a window resting under it is visibly
     * under something translucent, while a window buried under an opaque bar
     * simply looks lost, which is the difference this setting is about. */
    int    solid_bars;

    PhysicsProfileConfig profiles[CONFIG_MAX_PROFILES];
    int    profile_count;
    /* Which profile each desktop was assigned, or -1 for the [physics] values.
     * Resolved at load: a desktop claimed by two profiles goes to the last one,
     * matching how a later [[rule]] wins over an earlier one. */
    int    desktop_profile[FWM_DESKTOPS];

    /* The gravity multipliers cycle_gravity walks, in order. Defaults to the
     * built-in zero-g / space / earth trio. */
    double gravity_steps[CONFIG_MAX_GRAVITY_STEPS];
    int    gravity_step_count;
} PhysicsConfig;

/* ── tiling ──────────────────────────────────────────────────────────── */

typedef struct {
    int    gaps_in;    /* gap between adjacent tiles (px) */
    int    gaps_out;   /* gap between tiles and the screen edges (px) */
    double anim_speed; /* tile-glide speed, 1/s (higher = snappier); <= 0 disables */
    /* The size a window comes off the layout at when it is dragged out of the
     * tree, as a fraction of the screen. One size for every window, on purpose:
     * a tile is whatever shape its column happened to be, and handing you that
     * shape to carry — a full-height sliver, or most of the screen — is the
     * thing this replaces. <= 0 goes back to the old answer, which was the
     * geometry the window had before the desktop was tiled, and nothing much
     * at all for a window that was born on a tiled desktop and never had one. */
    double pickup;
    /* Where a new window joins the tree: 1 = beside the window under the
     * cursor, on the edge of it the cursor is nearest; 0 = beside the focused
     * window, split along its longer side.
     *
     * The hand already says where the window should go — it is over the half
     * of the screen you were about to put it in — and the layout may as well
     * read that instead of asking the focus, which on a tiling desktop is
     * often somewhere else entirely. It is the drop rule (server_tile_side_at)
     * applied to a window that arrives by itself rather than by being carried.
     * With the cursor off this desktop, or in the gaps between windows, there
     * is nothing to read and the focused window answers as before. */
    int spawn_cursor;
    /* What each of the ten desktops comes up as, one entry per desktop, in the
     * numbering server.h spells out: 0 physics, 1 tiling, 2 floating. For the
     * life spent inside the layout, where switching each desktop over by hand
     * at every login is a chore the file should have done. It is a STARTING
     * mode, not a lock: toggle_tiling still moves a desktop out of the layout,
     * and a reload does not drag it back in — the array is read once, at
     * start. */
    int default_mode[FWM_DESKTOPS];
    /* ...and then the desktop you switched over by hand outlives the session:
     * the modes each desktop was in at the end of the last run are written to
     * ~/.local/state/fwm/modes and stand in for default_mode above. Off, and
     * every login starts from what the file says. */
    int remember;
    /* The share of a split its EXISTING window keeps when a new one joins it.
     * 0.5 is the even cut fwm has always made; 0.6 leaves the window that was
     * already there the larger half, which is a master area without any of the
     * machinery of one. Both children of the split are still ordinary tiles
     * and the divider still drags. */
    double split_ratio;
    /* Which way a new window cuts the one it joins: -1 reads the slot and cuts
     * its longer side (what fwm has always done), 0 always side by side, 1
     * always one above the other. A window DROPPED on a particular edge is
     * unaffected — that drop named its axis outright. */
    int force_split;
    /* A desktop holding one window gets no outer gap: the window is the layout
     * and there is nothing for the margin to separate it from. The gap comes
     * back with the second window. */
    int smart_gaps;
} TilingConfig;

/* ── camera ──────────────────────────────────────────────────────────── */

typedef struct {
    double anim_ms;    /* desktop-switch slide duration; <= 0 = instant snap */
    double free_speed; /* held move_camera: chase rate, 1/s; higher = tighter */
    /* The strip is a ring: stepping right off the last desktop arrives on the
     * first, and a window sent that way goes with it.
     *
     * Only STEPS wrap — next/prev, the wheel, a gesture. A free pan still
     * stops at the ends, and the seam is never drawn: a wrapping step jumps
     * the camera outright instead of sliding it back across nine desktops,
     * which is both what the eye expects and the only cheap answer (the
     * desktops are one continuous strip in world coordinates, so there is no
     * such thing as a picture of the join). */
    int wrap;
    /* Pressing the bind for the desktop you are already on sends you to the one
     * you came from, so super+1 super+1 is a round trip rather than a no-op.
     *
     * Only a bare destination does this — view:3, a click on the tray's
     * indicator. next/prev and the wheel are steps and never resolve to where
     * they started, and view:back names the same desktop outright, for when
     * this is off or the round trip wants a key of its own. Per monitor: each
     * screen remembers the desktop IT was showing, since on two screens they
     * were never on the same one. */
    int back_and_forth;
} CameraConfig;

/* ── decorations ─────────────────────────────────────────────────────── */

typedef struct {
    int   border_width;      /* px; 0 disables borders */
    float col_active[4];     /* RGBA 0..1, focused window */
    float col_inactive[4];   /* RGBA 0..1, unfocused windows */
    double fade_in_ms;       /* window fade-in duration; <= 0 disables */
    double wallpaper_fade_ms;/* wallpaper cross-fade duration; <= 0 = instant cut */
    /* How a picked wallpaper takes over: WALLPAPER_TRANSITION_*. "fade" is
     * the plain cross-fade over wallpaper_fade_ms; the rest are shaders that
     * run for wallpaper_transition_ms and fall back on the fade where GLES2
     * is not to be had. */
    int    wallpaper_transition;
    double wallpaper_transition_ms;
    /* How a window appears and how it goes: WINDOW_FX_*, one setting each.
     * Opening defaults to none: any animation there is time before the window
     * can be used, and the owner felt every millisecond of it at launch.
     * "fade" is the cover fade over fade_in_ms; the shader effects run for
     * window_fx_ms and fall back on the fade where GLES2 is not to be had. */
    int    window_open;
    int    window_close;
    double window_fx_ms;
    double tray_opacity;     /* island fill alpha 0..1 for the tray bar */
    /* Stand the status strip down on a monitor where a layer-shell panel has
     * reserved space along the top — an external bar replacing it rather than
     * stacking with it.
     *
     * OFF by default, and deliberately so: fwm's chrome is part of what fwm is,
     * and a client should not be able to take it off the screen by asking. The
     * user who runs a bar says so here, once. */
    int    tray_yield;
    double launcher_opacity; /* island fill alpha 0..1 for the app launcher */
    char   icon_theme[64];   /* launcher icon theme; "" = auto (gtk3 setting, then hicolor) */
    int    color_source;     /* COLOR_SOURCE_* — where the UI palette comes from */
    double tint_strength;    /* 0..1: how far the island fill moves toward the
                              * wallpaper hue when color_source = wallpaper */
    /* How much of itself an unfocused window keeps. 1.0 = the old behaviour,
     * every window drawn at full strength; below that the windows you are not
     * working in fall back a step and the focused one comes forward without
     * the border having to shout. Applies to the window's own content, so it
     * is the client's pixels that dim, not fwm's chrome. */
    double inactive_opacity;
    double dim_ms;           /* how long that dim takes to fade in/out */
} DecorConfig;

enum {
    COLOR_SOURCE_CONFIG    = 0, /* col_active/col_inactive + built-in dark scheme */
    COLOR_SOURCE_WALLPAPER = 1, /* tint + accent derived from the wallpaper image */
};

enum {
    WALLPAPER_TRANSITION_RANDOM  = 0, /* one of the shader effects, never twice running */
    WALLPAPER_TRANSITION_FADE    = 1,
    WALLPAPER_TRANSITION_RIPPLE  = 2,
    WALLPAPER_TRANSITION_BURN    = 3,
    WALLPAPER_TRANSITION_DEVELOP = 4,
    WALLPAPER_TRANSITION_SHATTER = 5,
    WALLPAPER_TRANSITION_VORTEX  = 6,
    WALLPAPER_TRANSITION_GLITCH  = 7,
    WALLPAPER_TRANSITION_COUNT
};

/* The names [decor] wallpaper_transition takes, indexed by the enum above. */
extern const char *const wallpaper_transition_names[WALLPAPER_TRANSITION_COUNT];

enum {
    WINDOW_FX_RANDOM  = 0, /* one of the shader effects, never twice running */
    WINDOW_FX_CYCLE   = 1, /* the shader effects in turn */
    WINDOW_FX_NONE    = 2, /* no animation at all */
    WINDOW_FX_FADE    = 3,
    WINDOW_FX_BURN    = 4,
    WINDOW_FX_DEVELOP = 5,
    WINDOW_FX_GLITCH  = 6,
    WINDOW_FX_VORTEX  = 7,
    WINDOW_FX_DUST    = 8,
    WINDOW_FX_COUNT
};
#define WINDOW_FX_FIRST_SHADER WINDOW_FX_BURN

/* The names [decor] window_open / window_close take, indexed by the enum above. */
extern const char *const window_fx_names[WINDOW_FX_COUNT];

/* ── glass ───────────────────────────────────────────────────────────────
 *
 * What fwm's own panels are made of: the desktop behind them blurred, and a
 * shadow under them. Every panel fwm draws is covered — the tray, the
 * launcher, the modes and stats menus, the sound panel, the hints sheet, a
 * toast — because none of them has to say anything about its own shape to be
 * frosted. See src/glass.h for why.
 *
 * A decoration, and off until it is asked for, the same bargain [grass] makes.
 *
 * Switching it on changes what a panel's opacity MEANS, which is why `fill` is
 * here and not four separate numbers: the islands now sit on frosted glass
 * rather than straight on the desktop, so how opaque they are is how much
 * glass there is to see. While the glass is on, this replaces [decor]
 * tray_opacity and launcher_opacity and every panel's own hardcoded alpha —
 * one number, because they are meant to be one material.
 */
typedef struct {
    int    enabled;
    double radius;        /* px of blur on the desktop behind a panel */
    double fill;          /* 0..1 of flat colour left standing on the frost */
    double tint;          /* 0..1, how far the frost is pulled toward tint_color */
    float  tint_color[4]; /* premultiplied, the shape every colour here has */
    double brightness;    /* multiplier on the blurred desktop; 1 leaves it alone */

    /* The shadow.
     *
     * Which way it falls and how dark it may get belong to [sun]: a panel is
     * one more object lying on the desktop under the same light, and a tray
     * casting north while the windows cast east is the one thing on screen
     * disagreeing about where the light is. What a panel decides for itself is
     * only this — whether it casts, how far (it lies much closer to the
     * desktop than a window floats above it), how soft, and how much of the
     * sun's darkness it takes. [sun] off, or night, and there is no panel
     * shadow either. */
    int    shadow;
    double shadow_length;  /* px of cast; the bearing comes from [sun] */
    double shadow_blur;    /* px of penumbra */
    double shadow_opacity; /* 0..1, scaled by the sun's own alpha */
} GlassConfig;

/* ── the sun ─────────────────────────────────────────────────────────────
 *
 * There is one light over the desktop and every window casts a shadow from it.
 * A window floating over the wallpaper is lit by a distant source, so its
 * shadow is the same rectangle translated — which is why this needs no shape,
 * only a direction and a distance.
 *
 * Two ways to say where the light is:
 *
 *   "manual"  azimuth/elevation are exactly what is written here, and the
 *             sun_* actions move them by hand.
 *   "clock"   the sun rises at `sunrise`, crosses to `dusk_azimuth` by
 *             `sunset`, and is under the horizon between them — at night
 *             there is no shadow at all. Nothing is darkened; the shadows
 *             simply go out, which is what a room with no sun in it looks
 *             like.
 *
 * Angles: azimuth is degrees clockwise from the top of the screen, so 0 puts
 * the light above the desktop and drops every shadow straight down, and +90
 * lights it from the right. Elevation is degrees above the horizon: high sun,
 * short shadow; at or below 0 it is night.
 */
enum { SUN_MODE_MANUAL = 0, SUN_MODE_CLOCK = 1 };
enum { CAPS_TAP_NONE = 0, CAPS_TAP_LAYOUT = 1 };

typedef struct {
    int    enabled;        /* 0 = no shadows, and none of this runs */
    int    mode;           /* SUN_MODE_* */

    /* manual, and the live position in clock mode */
    double azimuth;        /* deg clockwise from the top of the screen */
    double elevation;      /* deg above the horizon; <= 0 is night */

    /* clock */
    double sunrise, sunset;          /* local hours, 0..24 */
    double dawn_azimuth, dusk_azimuth; /* where the light comes from at each end */
    double noon_elevation;           /* how high it gets at the middle of the day */

    /* the shadow itself */
    double length;         /* px cast at 45 degrees — the reference length */
    double length_max;     /* px it may never exceed, however low the sun */
    double opacity;        /* 0..1 at full strength */
    double blur;           /* px of penumbra; 0 = a hard-edged cast shadow */
    /* RGBA as parse_hex_color leaves it: premultiplied, four floats, the same
     * shape as every other colour in the file so `fwmctl set sun.color` can
     * write it through the same typed path. The alpha is NOT a second opacity
     * — `opacity` is the one knob for how dark a shadow is — so what is drawn
     * is this colour undone back to straight RGB. */
    float  color[4];
    /* Whether the shadow is drawn in the part of itself the window is standing
     * on. Off, because a window is not necessarily opaque: a terminal at 80%
     * would otherwise have its own shadow showing through it as a dark panel
     * rather than the wallpaper. The part you can actually see — everything
     * the window is not covering — is unaffected either way. */
    int    under_window;
} SunConfig;

/* ── star ────────────────────────────────────────────────────────────── */

/*
 * A star standing on a desktop: a light with a place in the world, and a life.
 *
 * The sun is a direction. This is an object — it is somewhere, so the shadows
 * fan out from it instead of all pointing the same way, and it is close, so
 * the far side of the screen is lit less than the near one. It also ENDS: it
 * spends fuel while it burns, takes mass from the windows thrown past it, and
 * when the fuel runs out the mass decides what is left. Under 1.44 solar
 * masses an ember, under 2.5 a pulsar, over that a black hole. Those two
 * numbers are physics and live in star.c; everything here is the dial.
 *
 * It does not replace [sun]. Both can be up, and a window then throws the
 * shadow of whichever is throwing more light on it.
 */
typedef struct {
    int    enabled;
    int    desktop;        /* which desktop it stands on */
    double x, y;           /* px from that desktop's top-left */
    /* How high above the plane the windows lie on. This is the ONE scale in
     * here: it sets how fast the shadows lengthen away from the star and how
     * fast its light falls off, because both are the same geometry. */
    double height;

    double radius;         /* px across, on the main sequence */
    double mass;           /* solar masses at ignition */
    double mass_max;       /* it may not be fed past this; 0 = no ceiling */
    /* What one thrown window is worth, and the speed that figure is written
     * for: a window going twice as fast hands over twice as much. */
    double mass_per_throw;
    double throw_speed;    /* px/s */

    /* How hard it pulls, as the acceleration in px/s^2 it applies one
     * `height` away from itself, at one solar mass. Inverse square from there,
     * clamped at the surface. 0 = a light with no weight to it.
     *
     * It is a field, not a body in the solver: a tiled window ignores it the
     * way it ignores every other force, and nothing that walks the bodies has
     * to learn about a fixture it must never move or destroy. */
    double pull;

    /* What one solar mass weighs, in the units the physics uses for windows
     * (which are area times density, so a plain 800x600 window comes to about
     * 480000). Nothing lighter than the star can move it: throw a terminal at
     * a star and the terminal bounces. Raise this and the star becomes
     * furniture; lower it and it can be knocked about like anything else. */
    double weight;

    /* The hole at the centre of the orrery — expo's ring of desktops with `o`
     * pressed — as a fraction of the screen's height. It is not the star from
     * the desktops and does not have to match it: what suits one desktop is
     * not what suits the middle of a circle of ten. 0 leaves it out. */
    double orrery_size;

    double lifetime_s;     /* seconds of fuel, from ignition */
    double collapse_s;     /* how long the squeeze takes */
    double pulsar_hz;      /* beam revolutions per second, once it is one */

    /* The shadows it throws. Their CHARACTER — blur, colour, whether they are
     * drawn under the window — stays [sun]'s: a shadow is a shadow whatever
     * cast it, and two sets of those keys would be two answers to one question. */
    double length;         /* px at 45 degrees, the reference length */
    double length_max;     /* px it may never exceed */
    double opacity;        /* 0..1 at full strength */
} StarConfig;

/* [space]: the wallpaper as a living solar system (space.h). Each desktop is a
 * planet, each window a moon of it; switching desktop flies the camera to the
 * planet, focusing a window flies it to that moon. It is CHOSEN in the
 * wallpaper picker, like an image — this section only says what it is made of
 * and what it may cost. */
#define SPACE_KIND_COUNT 10   /* planet kinds: terra ochre saturn ice lava ocean neptune titan selva jupiter */
#define SPACE_STAR_COUNT 6    /* sun red_giant blue_giant white_dwarf pulsar black_hole */
typedef struct {
    int star;                   /* what is in the middle, 0..SPACE_STAR_COUNT-1 */
    int planets[FWM_DESKTOPS];  /* the planet on each desktop, 0..SPACE_KIND_COUNT-1 */
    /* What it may cost. It is the busiest thing fwm draws, so it is drawn at
     * its own rate, not the monitor's — and a slower one while nothing but the
     * planets turning is going on — and `scale` can draw it at a fraction of
     * the screen's resolution, stretched back up, at the price of a softer
     * picture. */
    double fps;                 /* while something happens: a flight, a birth, a swap */
    double calm_fps;            /* while nothing does: the slow turning of it all */
    double scale;
    double exposure;            /* brightness, 1 = as designed */
    double speed;               /* how fast the system turns, 1 = as designed */
} SpaceConfig;

/* The names [space] takes for its planets and stars, in index order. */
extern const char *const config_space_kinds[SPACE_KIND_COUNT];
extern const char *const config_space_stars[SPACE_STAR_COUNT];

/* ── input ───────────────────────────────────────────────────────────── */

/*
 * Keyboard, and the pointer/touchpad knobs libinput owns.
 *
 * The touchpad half is all TRI-STATE: -1 means "say nothing about it", and the
 * device keeps whatever libinput itself decided. That matters because these
 * settings are per-device capabilities — a mouse has no tap and no
 * disable-while-typing — and because libinput's defaults are chosen per model,
 * which is a better answer than a number in a config file.
 *
 * `tap` is the one exception: it defaults to ON. libinput ships tap-to-click
 * disabled, and a laptop where touching the pad does not click is not a laptop
 * anyone can work on. Set tap = false for libinput's own default back.
 */
typedef struct {
    char kbd_layout[64];   /* xkb layout list, e.g. "us,ru"; "" = environment */
    char kbd_variant[64];  /* xkb variant list, may be empty */
    char kbd_options[128]; /* xkb options, e.g. "grp:alt_shift_toggle" */
    int  repeat_rate;      /* key repeat, chars/s */
    int  repeat_delay;     /* ms before repeat starts */

    /* How long CapsLock has to be HELD before it locks anything. 0 (default):
     * it works the way it always has, locking the moment it goes down.
     *
     * The key is enormous, it sits under the little finger on the home row,
     * and everything it does is done to the next sentence rather than to the
     * one being typed — so the cost of brushing it is paid several words after
     * the mistake. Asking for a deliberate hold takes the accident out of it
     * without taking the key away: a tap does nothing at all, and nothing at
     * all is what a tap was already worth. */
    int  caps_hold_ms;

    /* [input] caps_tap = "layout" (CAPS_TAP_LAYOUT): the tap that
     * caps_hold_ms leaves idle moves to the next xkb layout instead. Only meaningful with a hold set —
     * without one there is no tap to tell apart from the lock. Kept apart
     * from grp:caps_toggle on purpose: that option makes the key stop being
     * CapsLock at all, and the hold could then never lock anything. */
    int  caps_tap;   /* CAPS_TAP_*; an int so config_set can carry it */

    /* How far one detent of a knob may carry a menu when it is being spun
     * rather than clicked: 1 is off, and the steps in between are earned by
     * keeping the turn going. A knob is the one input fwm has that can be
     * turned FAST, and a list of three hundred applications walked one row per
     * detent is a list nobody reaches the end of. See server_knob_step. */
    int  knob_accel;       /* biggest step one detent may become, 1..16 */

    /* What happens at the stretch of a shared edge that only one of two
     * monitors covers. 1 (default): the pointer goes through it, coming out at
     * the nearest point of the neighbour's edge — see seam.h. 0: wlroots'
     * plain clamp, where that overhang is a wall. Crossings at a height both
     * screens cover keep their height either way; that is the layout's doing,
     * not this flag's. */
    int  seam_nearest;

    /* Touchpad / pointer. -1 = leave libinput's default alone. */
    int  tap;              /* tap-to-click (default 1, see above) */
    int  tap_drag;         /* tap-and-drag: tap then slide moves */
    int  drag_lock;        /* a dragged item stays held between slides */
    int  natural_scroll;   /* content follows the fingers */
    int  dwt;              /* disable the pad while typing */
    int  middle_emulation; /* left+right together = middle click */
    int  left_handed;      /* swap the buttons */
    double accel_speed;    /* -1..1; 2.0 = untouched (out of libinput's range) */
    char accel_profile[16];/* "adaptive" | "flat"; "" = untouched */
    char scroll_method[16];/* "two_finger" | "edge" | "button" | "none"; "" = untouched */
    char click_method[16]; /* "button_areas" | "clickfinger" | "none"; "" = untouched */
} InputConfig;

/* accel_speed value meaning "the file said nothing"; libinput's range is
 * -1..1, so anything outside it can carry that. */
#define INPUT_ACCEL_UNSET 2.0

/* ── focus ───────────────────────────────────────────────────────────── */

/* What an xdg-activation request (an app asking to be raised — a link opening
 * in a running browser, a chat client jumping to a message) is allowed to do.
 * Split three ways because on fwm the disruptive part is not the focus change
 * but the CAMERA leaving the desktop the user is working on. */
typedef enum {
    FOCUS_ACTIVATE_NEVER = 0,   /* ignore activation requests entirely */
    FOCUS_ACTIVATE_SAME_DESKTOP,/* focus only if already on the visible desktop */
    FOCUS_ACTIVATE_ALWAYS,      /* focus, and pan the camera to reach it */
} FocusActivatePolicy;

typedef struct {
    FocusActivatePolicy on_activate;
} FocusConfig;

/* ── idle ────────────────────────────────────────────────────────────── */

/*
 * What an unattended session does with itself.
 *
 * fwm has always spoken ext-idle-notify, so swayidle could do this from
 * outside — and it still can, on exactly the same timers. What it could not do
 * was happen on a machine where nobody installed swayidle, which is every
 * machine on its first evening: a compositor whose physics tick schedules
 * frames forever leaves the monitor lit all night unless something else tells
 * it not to. Two numbers here are cheaper than a second daemon in the session,
 * and the daemon still works if you prefer it.
 *
 * `blank_after` is the screens; `lock_after` runs `lock`, because locking is
 * not fwm's to do — it serves the session-lock protocol and something else
 * (swaylock, gtklock, waylock) draws the screen behind it. With `lock` empty
 * the timer does nothing at all rather than pretending to lock.
 *
 * An idle inhibitor freezes both: a client asking to be left alone while a
 * video plays is asking about exactly this. So does a locker's own surface —
 * the count starts again from the moment the screen locks, so `blank_after`
 * measures from the lock rather than from the last keystroke before it.
 *
 * `audio_holds` is the same question asked of the machine rather than of a
 * client, and it exists because the inhibitor is a courtesy plenty of players
 * never pay: watch a video in a browser tab that does not raise one and the
 * screens go out in the middle of it. While a sound card is playing, both
 * timers start over. It sees anything that reaches a card — a browser, mpv, a
 * game — and nothing that does not, Bluetooth output being the gap.
 */
typedef struct {
    double blank_after;   /* seconds of no input before the screens go dark; 0 = never */
    double lock_after;    /* seconds before `lock` is run; 0 = never */
    char   lock[256];     /* the locker's command line; "" = no locking */
    int    audio_holds;   /* 1 = sound playing counts as somebody being here */
} IdleConfig;

/* ── battery ─────────────────────────────────────────────────────────── */

/*
 * When a laptop should interrupt you about its charge.
 *
 * The tray's `bat` readout is a number you have to be looking at; this is the
 * one that comes to you. Two thresholds rather than one because they mean
 * different things — "finish what you are doing" and "it is about to stop" —
 * and only the second one is allowed to run a command, since suspending a
 * machine is not something to do at 15%.
 *
 * Either at 0 turns that warning off. A machine with no battery never reads
 * any of this.
 */
typedef struct {
    int  low;         /* % at or below which the first warning shows; 0 = never */
    int  critical;    /* ... and the second, red one; 0 = never */
    char command[256];/* run once when critical is crossed; "" = nothing */
} BatteryConfig;

/* ── clipboard ───────────────────────────────────────────────────────── */

/*
 * Wayland's clipboard is a promise by the window you copied from, so closing
 * that window empties it. `persist` is fwm reading the text once, while the
 * client is still there, and offering it again when the client is gone — see
 * src/clipboard.h for the whole of it.
 *
 * Text only, and only up to `max_kb`: what this is for is the command copied
 * out of a terminal that has since been closed, not a silent cache of every
 * image anybody ever put on the clipboard.
 */
typedef struct {
    int persist;    /* 1 = keep the last text after its window dies */
    double max_kb;  /* biggest selection kept; larger ones are left alone */
} ClipboardConfig;

/* ── effects ─────────────────────────────────────────────────────────── */

typedef struct {
    double camera_shake;  /* impact shake strength; 0 disables, 1 = default */
    double squash;        /* impact squash & stretch; 0 disables, 1 = default */
    /* Wobble while a window is dragged: it lags behind the cursor and stretches
     * along the way it is being pulled. 0 disables, 1 = default. Never applies
     * to a spinning window. */
    double jelly;
    /* A window carried off a tiling layout is drawn as a drop: rounded off at
     * the corners on the way out, and on the way back in it lands where the
     * cursor let go and spreads to the edges of its new slot. 0 disables — the
     * window then simply changes size, which is [tiling] pickup's doing and
     * happens either way. 1 = default and as round as this goes, a true circle
     * inscribed in the window; below that the corners are merely pulled in.
     *
     * Rides the wobble's machinery but not its setting: this is on even with
     * [effects] jelly at 0, and a drop that is not also wobbling is a drop that
     * holds its shape while it is carried. */
    double droplet;
    /* The drop drawn as a bead of glass rather than a bent picture: the middle
     * magnifies, the rim splits the colours and catches the accent, a
     * highlight sits on top. 0 = the plain picture, 1 = default, up to 2. */
    double droplet_gloss;
    /* Resize rubber: while a window is being resized by hand it is drawn at the
     * size the HAND is asking for, stretched from the picture the client has
     * already given us, instead of stepping along in whatever unit the client
     * answers in (a terminal answers in whole character cells) a frame or three
     * behind the cursor. 0 disables — the window then changes size exactly when
     * the client redraws, which is what fwm did before and what a client whose
     * content must not be scaled for a moment wants. */
    double rubber;
    /* Free window rotation (EXPERIMENTAL), strength of the spin_window kick.
     * 0 makes the bind do nothing. Nothing rotates on its own: a window only
     * ever spins because the bind told it to. */
    double spin;
    /* Live content behind the spin and the wobble: a window that is a single
     * surface is drawn from the client's own texture and keeps drawing while
     * the effect hides it. 0 puts every window back on the periodic snapshot —
     * a still frame that costs the machine nothing, which is the better trade
     * on hardware where the effect judders under a slow hand. */
    double live;
    /* The region screenshot peeling off the screen and flying away toward the
     * line that says it was copied. Strength doubles as duration: 0 disables,
     * 1 = default, 2 makes it twice as slow and twice as far. Only the region
     * shot has it — a whole screen taking off is a lot of motion for something
     * you may be doing every minute. */
    double shot_fly;
} EffectsConfig;

/* ── session ─────────────────────────────────────────────────────────── */

/*
 * When a restarted fwm should put your applications back.
 *
 * The distinction that matters is not "did fwm start" but "did the last run
 * end the way you meant it to". Coming back from a crash with your windows
 * where you left them is a rescue; doing the same after you deliberately
 * closed everything and logged out is just an unwanted pile of windows.
 *
 * fwm tells the two apart without help: the state file is deleted on a clean
 * shutdown, so finding one at startup means the previous run died.
 */
typedef enum {
    SESSION_RESTORE_CRASH = 0, /* default — only after an unclean exit */
    SESSION_RESTORE_ALWAYS,    /* every start, including a normal login */
    SESSION_RESTORE_NEVER,     /* never; nothing is recorded either */
} SessionRestorePolicy;

typedef struct {
    SessionRestorePolicy restore;
} SessionConfig;

/* ── autostart ───────────────────────────────────────────────────────── */

#define FWM_STARTUP_MAX 16
#define FWM_STARTUP_CMD_LEN 256

/* Commands run once, after the Wayland socket exists and WAYLAND_DISPLAY and
 * FWM_SOCKET are exported, so a helper started here can talk to the session
 * that started it. They are orphaned deliberately: fwm does not supervise
 * them, and it does not stop them on the way out either — a helper that wants
 * to clean up after the compositor should notice the socket going away.
 *
 * This is for things that follow the session (a backlight bridge, a bar), not
 * for applications: session restore already puts those back. */
typedef struct {
    char cmd[FWM_STARTUP_MAX][FWM_STARTUP_CMD_LEN];
    int  count;
} StartupConfig;

/* ── binds ───────────────────────────────────────────────────────────── */

/*
 * action string format:
 *   system:  "killclient", "toggle_tiling", "EXIT", ...
 *   spawn:   "spawn:kitty -o background_opacity=1.0"
 *   camera:  "move_camera:-50"
 *   view:    "view:3"
 */

typedef struct {
    unsigned int    mod; /* FWM_MOD_* masks */
    xkb_keysym_t    key;
    char            action[256];
} KeyBind;

/* ── modes (submaps) ─────────────────────────────────────────────────── */

/*
 * A second keymap you step into, so single keys can mean something:
 *
 *   [mode.physics]
 *   enter  = "super+o"
 *   "g"    = "cycle_gravity"
 *   "c"    = "calm_all"
 *   "r"    = "spin_all"
 *
 * While a mode is active it owns the keyboard outright: its own binds fire,
 * Escape leaves, and every other key does nothing rather than reaching the
 * application underneath. That is the whole point of a mode — a bare "g" is
 * only safe to bind if nothing else can receive it — and it is why leaving is
 * unconditional and always available.
 *
 * By default a mode is one-shot: the first action fires and drops back to the
 * root map, because that is what a leader key is usually for. `sticky = true`
 * keeps it open until Escape, for a mode meant to be held (nudging a window's
 * size a dozen times).
 *
 * `enter` is a convenience: it registers "mode:<name>" in the root map for
 * you. Binding "mode:<name>" by hand in [binds] does the same thing, and
 * "mode:default" from anywhere returns to the root map.
 */
#define CONFIG_MAX_MODES 8

/* Action prefix that switches modes, and the name that means "back to root". */
#define FWM_MODE_ACTION  "mode:"
#define FWM_MODE_DEFAULT "default"

typedef struct {
    char      name[32];
    int       sticky;     /* stay in the mode until Escape */
    KeyBind  *keys;
    int       key_count;
} ConfigMode;

/* ── the radial menu ─────────────────────────────────────────────────── */

/*
 * A ring of actions around a hub, meant for a knob:
 *
 *   [radial]
 *   enter  = "super+shift+XF86AudioMute"   # the knob's own press, with mods
 *   radius = 200
 *   center = "~/.config/fwm/radial.png"    # or center_text = "fwm"
 *
 *   [[radial.item]]
 *   label  = "Terminal"
 *   icon   = "foot"                        # theme name or a path to an image
 *   action = "spawn:foot"
 *
 * Order in the file is order around the ring, clockwise from the top. `icon`
 * is a picture and `text` is a glyph or two drawn in its place; an item may
 * give either, and with neither the label alone stands in the petal.
 *
 * A petal may hold a ring of its own instead of an action — its items are
 * written one level deeper, and turning to it and pressing swaps the ring for
 * theirs:
 *
 *   [[radial.item]]
 *   label = "Power"
 *   text  = "⏻"
 *
 *   [[radial.item.item]]
 *   label  = "Sleep"
 *   action = "spawn:systemctl suspend"
 *
 * Nesting goes as deep as the file cares to write, up to the ring budget
 * below. The hub is the way back out: it shows what was pressed to get here,
 * and pressing it (or Escape) returns one ring.
 *
 * Ten is the cap on one ring because a ring stops being readable well before
 * it: the petals are picked by turning, and past a dozen the turn becomes a
 * hunt. A sub-ring is exactly how a menu grows past that without becoming one.
 * `enter` works exactly as a mode's does — a convenience that registers
 * "radial_menu" in the root map, which can equally be bound by hand.
 */

#define CONFIG_MAX_RADIAL 10        /* petals in one ring */
#define CONFIG_MAX_RADIAL_MENUS 12  /* rings in the whole menu, root included */
#define FWM_RADIAL_ACTION "radial_menu"

typedef struct {
    char label[64];
    char icon[256];   /* icon theme name, or a path; "" for none */
    char text[16];    /* drawn when there is no icon; "" for none */
    char action[256];
    /* The ring this petal opens: an index into RadialConfig.menus, or 0 for
     * none. Zero can mean "none" because menus[0] is the root ring and nothing
     * descends back into it — which also makes a zeroed item a leaf, as every
     * memset in the loader expects. */
    int  submenu;
} RadialItem;

/* One ring. The root is menus[0]; a sub-ring inherits the hub picture of the
 * petal that opens it unless it names its own. */
typedef struct {
    RadialItem items[CONFIG_MAX_RADIAL];
    int        item_count;
    char       center[512];   /* image in the hub; "" for none */
    char       center_text[32];
} RadialMenu;

typedef struct {
    RadialMenu menus[CONFIG_MAX_RADIAL_MENUS];
    int        menu_count;    /* >= 1 once anything is configured */
    double     radius;        /* hub centre to petal centre, px */
} RadialConfig;

/* ── mouse binds ─────────────────────────────────────────────────────── */

/*
 * What a drag with a modifier held does:
 *
 *   [mouse]
 *   "super+left"       = "move"
 *   "super+shift+left" = "move_nocollide"
 *   "super+right"      = "resize"
 *   "super+ctrl+left"  = "twist"
 *
 * These used to be four lines of C in the button handler, which is a strange
 * thing to be unable to change when every key on the keyboard is yours to
 * rebind. The verbs below are the ones only a drag can express; anything else
 * in the value is an ordinary [binds] action, fired once on the press.
 *
 * Modifiers are matched EXACTLY, like keybinds: super+left does not fire while
 * shift is also down. A bind with no modifier at all is honoured, and will eat
 * that button from every client — yours to do, but do it knowingly.
 */

/* Buttons, kept as an enum rather than linux/input-event-codes.h values so
 * config.c stays free of kernel headers (and testable off a compositor).
 * server_pointer.c maps them to BTN_*. */
enum {
    FWM_BTN_LEFT = 0,
    FWM_BTN_RIGHT,
    FWM_BTN_MIDDLE,
    FWM_BTN_SIDE,
    FWM_BTN_EXTRA,
    FWM_BTN_COUNT,
};

/* The drag verbs. Everything else is dispatched as a normal action.
 *
 * What a verb means depends on the desktop's mode, exactly as the hard-coded
 * behaviour it replaces did: on a tiling desktop `resize` drags the BSP border
 * under the cursor and `move_nocollide` swaps two tiles, because the layout
 * owns tile geometry and there is nothing else those gestures could mean
 * there. */
#define FWM_MOUSE_MOVE           "move"
#define FWM_MOUSE_MOVE_NOCOLLIDE "move_nocollide"
#define FWM_MOUSE_RESIZE         "resize"
#define FWM_MOUSE_SWAP           "swap"
#define FWM_MOUSE_TWIST          "twist"

#define CONFIG_MAX_MOUSE 16

typedef struct {
    unsigned int mod;    /* FWM_MOD_* masks */
    int          button; /* FWM_BTN_* */
    char         action[256];
} MouseBind;

typedef struct {
    MouseBind binds[CONFIG_MAX_MOUSE];
    int       bind_count;
} MouseConfig;

/* ── touchpad gestures ───────────────────────────────────────────────── */

/*
 * Gestures are binds like any other, keyed on how many fingers moved which
 * way instead of on a keysym:
 *
 *   [gestures]
 *   "swipe3+left"  = "pan_desktop"
 *   "swipe3+up"    = "launcher"
 *   "pinch2+in"    = "calm_all"
 *
 * The action vocabulary is the same one [binds] uses, plus `pan_desktop`,
 * which only makes sense as a gesture: it hands the camera to the fingers and
 * pans across the desktop strip live, settling on a desktop when they lift.
 * Bind it to both horizontal directions — it is one gesture, not two.
 *
 * A finger count with nothing bound to it is left alone entirely, so a client
 * that understands gestures itself (pinch-to-zoom in a browser or an image
 * viewer) still gets them. See gestures.h for the state machine.
 */

enum {
    GESTURE_SWIPE_LEFT = 0,
    GESTURE_SWIPE_RIGHT,
    GESTURE_SWIPE_UP,
    GESTURE_SWIPE_DOWN,
    GESTURE_PINCH_IN,
    GESTURE_PINCH_OUT,
};

/* The one action that exists only as a gesture (see above). */
#define GESTURE_ACTION_PAN "pan_desktop"

#define CONFIG_MAX_GESTURES 32

typedef struct {
    int  fingers;      /* 2..5, as libinput reports them */
    int  dir;          /* GESTURE_SWIPE_* / GESTURE_PINCH_* */
    char action[256];
} GestureBind;

typedef struct {
    double      sensitivity; /* px of camera travel per px of finger travel */
    int         natural;     /* 1 = the desktop strip follows the fingers */
    GestureBind binds[CONFIG_MAX_GESTURES];
    int         bind_count;
} GesturesConfig;

/* ── audio visualiser ────────────────────────────────────────────────── */

/*
 * A row of spectrum bars along the bottom of the screen, fed by loopback
 * capture of whatever is playing (see src/audio.h, src/cava.c).
 *
 *   [cava]
 *   mode = "both"    # off | visual | physical | both
 *   bars = 48
 *   height = 160
 *
 * The two halves of `mode` are genuinely independent, which is why this is one
 * key with four values rather than two booleans nobody would think to combine:
 *
 *   "visual"    draw the bars, do not touch the windows
 *   "physical"  the bars are invisible but REAL — a row of kinematic bodies
 *               along the floor that windows stand on and get tossed by
 *   "both"      the default, and the point of the feature
 *   "off"       nothing runs, no audio stream is opened at all
 *
 * `push` scales the physical bar height against the drawn one, so the dance can
 * be tuned down (or up past what is drawn) without changing the look.
 */
enum {
    CAVA_MODE_OFF      = 0,
    CAVA_MODE_VISUAL   = 1,       /* bit 0: drawn */
    CAVA_MODE_PHYSICAL = 2,       /* bit 1: collides */
    CAVA_MODE_BOTH     = 3,
};

/* Bars are one kinematic body each while physical, so this is a real cost, not
 * just an array bound. 128 across a 4K screen is a 30px bar. */
#define CONFIG_MAX_BARS 128

typedef struct {
    int    mode;        /* CAVA_MODE_* */
    int    bars;        /* how many bands, 2..CONFIG_MAX_BARS */
    double height;      /* px the loudest band reaches */
    double gap;         /* px between bars */
    double sensitivity; /* multiplies the normalised magnitude */
    double smoothing;   /* 0..1 fall inertia; 0 = bars snap straight down */
    double push;        /* physical bar height as a fraction of `height` */
    double opacity;     /* 0..1 on the drawn bars */
    double min_hz, max_hz; /* band edges of the log-spaced spectrum */
} CavaConfig;

/* ── grass ───────────────────────────────────────────────────────────── */

/*
 * A strip of grass along the bottom of every monitor, standing on the same line
 * a window comes to rest on (see src/grass.c):
 *
 *   [grass]
 *   enabled = true
 *   height  = 100     # px the tallest blades reach
 *   density = 42      # blades per 100px of screen width
 *   width   = 5       # px at the base of a front-row blade
 *   wind    = 0.35    # how hard it blows; 0 = a still lawn
 *   color   = "#4f7a34"
 *
 * Off by default: it is a decoration, and a compositor should not start
 * painting one because it was installed.
 *
 * `height` is the size knob — everything else is scaled against it, so raising
 * it grows the whole patch rather than stretching thin blades.
 *
 * Wind costs: a swaying patch is repainted, so it keeps the frame loop running
 * exactly as a playing visualiser does. `fps` is the ceiling on that — grass
 * moves slowly enough that 30 is generous, and 60 buys nothing anyone can see.
 * `wind = 0` puts the whole thing back to a still picture that is drawn once.
 */
/* What the modes menu switches the wind ON to, when nothing better is
 * remembered. The same number [grass] wind defaults to — a switch flicked on
 * should give what the config would have. */
#define GRASS_WIND_DEFAULT 0.35

typedef struct {
    int    enabled;
    double height;   /* px the tallest blades reach */
    double density;  /* blades per 100px of screen width */
    double width;    /* px across the base of a front-row blade */
    double opacity;  /* 0..1 over the wallpaper */
    double wind;     /* 0 = still; how far the gusts bend a blade over */
    double wind_speed; /* px/s the gusts travel across the screen */
    double fps;      /* ceiling on repaints while anything is moving */
    /* RGBA as parse_hex_color leaves it: premultiplied. */
    float  color[4];
} GrassConfig;

/* ── collision sound ─────────────────────────────────────────────────── */

/*
 * Windows make a noise when they hit something (issue #6):
 *
 *   [sound]
 *   collisions = true
 *   path       = "~/sounds/knock.wav"   # empty = the built-in click
 *   volume     = 0.6
 *   min_speed  = 200.0                  # px/s below which a hit is silent
 *   max_speed  = 2000.0                 # ... and at which it is at full volume
 *
 * Off by default, like [cava] and for the same reason: opening a playback stream
 * is not something a compositor should do because it was installed. Also
 * switchable from the modes menu, which remembers the choice.
 *
 * `path` is a WAV file (16-bit PCM or 32-bit float, mono or stereo). Anything
 * else — a missing file, an mp3, a header we cannot read — falls back to the
 * built-in click and reports the problem, because a config typo must not leave
 * the feature silently doing nothing.
 */
typedef struct {
    int    collisions;  /* the feature's on/off, the only thing the menu flips */
    char   path[512];   /* WAV to play; "" = the built-in click */
    double volume;      /* 0..1 master gain */
    double min_speed;   /* px/s: quieter than this is not worth hearing */
    double max_speed;   /* px/s: full volume at and above this */
} SoundConfig;

/* ── system volume ───────────────────────────────────────────────────── */

/*
 * How fwm talks to the mixer, for the `volume:` action:
 *
 *   [volume]
 *   get  = "wpctl get-volume @DEFAULT_AUDIO_SINK@"
 *   set  = "wpctl set-volume @DEFAULT_AUDIO_SINK@ %v%"   # %v = 0..max
 *   mute = "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"
 *   max  = 100
 *
 * Left alone, these are wpctl's — or pactl's on a machine with no wpctl, which
 * is decided when the config loads by looking for the binary. Shell commands
 * rather than a library because fwm does not own the audio session: PipeWire
 * does, and the one thing a compositor needs from it is a number to show and a
 * way to move it. The same reasoning as [stats] custom sensors.
 *
 * `set` is given an ABSOLUTE value, never a step, so what fwm shows and what
 * the mixer holds cannot drift apart over a fast turn of a knob.
 */
typedef struct {
    char   get[256];
    char   set[256];    /* %v is replaced with the percentage to set */
    char   mute[256];
    double max;         /* the loudest `volume:` will go, percent */
} VolumeConfig;

/* ── the mixer panel ─────────────────────────────────────────────────── */

/*
 * Per-application volume, for the `mixer` action:
 *
 *   [mixer]
 *   list = "pactl list sink-inputs"
 *   set  = "pactl set-sink-input-volume %i %v%"   # %i = stream, %v = 0..max
 *   mute = "pactl set-sink-input-mute %i toggle"
 *   step = 5
 *   max  = 100
 *
 * Shell commands for [volume]'s reason: fwm does not own the audio session and
 * has no business linking a mixer library to move one slider. Left alone these
 * are pactl's, which is what a PipeWire machine answers on as readily as a
 * PulseAudio one — wpctl is not used here even where [volume] picked it,
 * because `wpctl status` is a tree drawn for a human and the sink-input list
 * has to be parsed, not looked at.
 *
 * The master row of the panel is NOT read through `list`: it is [volume]'s
 * get/set/mute, the same three commands the volume keys already use, so the
 * two never disagree about what the machine is playing at.
 *
 * `list` may print pactl's own blocks or one stream per line as
 *
 *   id<TAB>percent<TAB>muted<TAB>name
 *
 * which is the escape hatch — a machine with an unusual setup writes one line
 * of awk rather than waiting for fwm to grow a backend for it.
 */
typedef struct {
    char   list[512];
    char   set[256];    /* %i = stream id, %v = the percentage to set */
    char   mute[256];   /* %i = stream id */
    double step;        /* percent per detent of the knob */
    double max;         /* the loudest the panel will go, percent */
} MixerConfig;

/* The action that opens the panel. Registered like the radial menu's, so a
 * petal can carry it: action = "mixer". */
#define FWM_MIXER_ACTION "mixer"

/* ── stats pill ──────────────────────────────────────────────────────── */

/*
 * What the machine is doing, in the tray:
 *
 *   [stats]
 *   items    = ["cpu", "ram", "gpu", "vol"]
 *   interval = 2.0
 *   vol = "pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1"
 *
 * `items` is both the selection and the order. Three names are built in — cpu,
 * ram, gpu — and ANY OTHER KEY in the table defines a sensor of that name whose
 * value is what its command prints on the first line.
 *
 * One line per sensor is the whole point of the shape. The alternative,
 * [[stats]] with name/label/exec/interval fields, is what the rest of this file
 * does for wallpapers and outputs — but those have four things to say about
 * each entry and this has one, and four lines of ceremony to put the volume in
 * the tray is how a feature ends up unused.
 *
 * A name in `items` that is neither built in nor defined is a config error, not
 * a silent omission: a typo in a sensor name is otherwise indistinguishable
 * from a sensor that has nothing to report yet.
 */
/* 24, not the dozen a tray pill could ever hold: the [sidebar] reads through
 * the same engine, and a wall of readouts runs past twelve easily. */
#define STATS_MAX_ITEMS   24
#define STATS_NAME_MAX    16
#define STATS_CMD_MAX    512

typedef struct {
    char name[STATS_NAME_MAX];
    char cmd[STATS_CMD_MAX];
} StatsCustom;

typedef struct {
    int         enabled;    /* the pill is drawn and its sensors sampled */
    /* Names in draw order, as written. Held as text rather than resolved here
     * because config.c cannot know which sensors the machine can actually
     * answer — that is stats.c's business, and it needs the name to say so. */
    char        items[STATS_MAX_ITEMS][STATS_NAME_MAX];
    int         item_count;
    double      interval;   /* seconds between runs of the custom commands */
    StatsCustom custom[STATS_MAX_ITEMS];
    int         custom_count;
} StatsConfig;

/* ── sidebar ─────────────────────────────────────────────────────────── */

/*
 * A column of text down the right edge of every monitor, on the wallpaper:
 * under the windows, without a panel behind it.
 *
 *   [sidebar]
 *   enabled = true
 *   width   = 0.10                 # share of the screen's width, at least
 *   font    = "monospace 10"
 *   lines   = [
 *     "ilu@void",
 *     "",
 *     "CPU   {cpu}",
 *     "TEMP  {temp}",
 *     "{disks}",
 *   ]
 *   temp  = "sensors | awk '/Tctl/ {print $2}'"
 *   disks = "df -h / /home | tail -n +2"
 *
 * The same shape as [stats], for the same reason: one line per readout. A
 * line is plain text, and `{name}` in it is replaced by a readout — the five
 * built-ins (cpu, ram, gpu, bat, net) or any OTHER key in the table, which is
 * a shell command whose whole output stands in for it, every line of it.
 * `{{` and `}}` are a literal brace. Pango markup works within a line (<b>,
 * <span color=...>); a line it cannot parse is shown as it is written.
 */
#define SIDEBAR_MAX_LINES 64
#define SIDEBAR_LINE_MAX  256
#define SIDEBAR_FONT_MAX  64

typedef struct {
    int    enabled;
    double width;     /* share of the monitor's width, 0.03..0.5: the floor —
                       * a longer line widens the column (sidebar.c) */
    double margin;    /* px between the text and the column's edges */
    double interval;  /* seconds between runs of the commands */
    int    align;     /* 0 left, 1 right, within the column */
    int    shadow;    /* a soft dark copy under the text, for a light wallpaper */
    char   font[SIDEBAR_FONT_MAX];
    /* Unset: the palette's text colour, which follows the wallpaper. Set:
     * RGBA as parse_hex_color leaves it, premultiplied. */
    int    has_color;
    float  color[4];
    /* Unset: black at 0.6 of the text's opacity. Premultiplied, like color. */
    int    has_shadow_color;
    float  shadow_color[4];
    double line_spacing;    /* x the font's height; 0 = the font's own */
    double letter_spacing;  /* px added between letters, may be negative */
    char   lines[SIDEBAR_MAX_LINES][SIDEBAR_LINE_MAX];
    int    line_count;
    StatsCustom custom[STATS_MAX_ITEMS];
    int    custom_count;
} SidebarConfig;

/* ── orb ─────────────────────────────────────────────────────────────── */

/*
 * One object that drifts over the wallpaper, under the windows, and says how
 * the machine is doing ([orb]): a level of liquid, a ring round the edge, a
 * glow and a number, each wired to a readout by name — the five built-ins of
 * [stats] or any command defined in the table, like [sidebar]. A readout that
 * is not a share (net, a temperature with a unit) has no level to draw and is
 * shown as its text in the middle only.
 */
#define ORB_NAME_MAX 16

enum { ORB_CIRCLE = 0, ORB_FLOWER, ORB_SQUIRCLE, ORB_POLYGON, ORB_STAR };

typedef struct { int has; float c[4]; } OrbColor;   /* c: premultiplied, as parse_hex_color */

typedef struct {
    int    enabled;
    char   output[32];    /* the monitor it lives on, by name; "" = the primary one */
    double size;          /* px across, 60..500 */
    int    shape;         /* ORB_* */
    int    petals;        /* corners / lobes of a flower, polygon or star, 3..16 */
    double depth;         /* how far the lobes of a flower or star cut in, 0..0.45 */
    double spin;          /* degrees a second the shape turns, may be negative */
    char   fill[ORB_NAME_MAX], ring[ORB_NAME_MAX], glow[ORB_NAME_MAX], center[ORB_NAME_MAX];
    OrbColor fill_color, ring_color, back_color, border_color, text_color, glow_color;
    double border_width;  /* px, 0 = none */
    double ring_width;    /* px */
    double opacity;       /* 0..1, the whole object */
    int    waves;         /* 1..3 surfaces of the liquid, each a shade lighter */
    double wave_amp;      /* px */
    double wave_len;      /* share of the size one crest takes, 0.2..2 */
    double wave_speed;    /* crests a second, 0 = a still surface */
    int    drift;         /* 0: stands still where it was put */
    double speed;         /* px/s it keeps up while weightless */
    double gravity;       /* px/s^2 pulling it down; 0 = weightless */
    double bounce;        /* 0..1 of its speed kept off a wall; with gravity only */
    double slosh;         /* 0..2 how far the liquid tips when it is knocked */
    char   font[SIDEBAR_FONT_MAX];  /* family and style; the size is the orb's own */
    StatsCustom custom[STATS_MAX_ITEMS];
    int    custom_count;
} OrbConfig;

/* ── wallpaper / parallax ────────────────────────────────────────────── */

/*
 * Each layer is one image (PNG/JPEG/WebP) that scrolls at `factor` px per camera
 * Layers are drawn back-to-front in the order listed. `fit` controls scaling:
 *   "cover"   (default) fills the screen, cropping overflow; static.
 *   "contain"           shows the whole image centered (letterboxed); static.
 *   "pan"               a background you walk across: the image fills the screen
 *                       and scrolls smoothly from its left edge (desktop 0) to
 *                       its right edge (last desktop). `zoom` trades sharpness
 *                       for how far it travels (auto = native = sharpest).
 * Configured in TOML as an array of tables:
 *
 *   [[wallpaper]]
 *   path = "/home/me/Pictures/scene.jpg"
 *   fit  = "pan"
 *   # zoom = 1.5   # optional: more travel, slightly softer
 *
 * `output` names the monitor a layer belongs to, as fwm logs it ("DP-1"). A
 * monitor that is named anywhere in the array shows ONLY the layers naming it;
 * every other monitor shows only the layers that name none. That is what makes
 * the common shape work — a general wallpaper plus one screen that differs —
 * without the general one showing through underneath the special one:
 *
 *   [[wallpaper]]
 *   path = "~/Pictures/sky.jpg"        # everything without an entry of its own
 *
 *   [[wallpaper]]
 *   path = "~/Pictures/desk.jpg"
 *   output = "HDMI-A-1"
 */
enum {
    WALLPAPER_FIT_COVER   = 0, /* fill screen, crop overflow, static */
    WALLPAPER_FIT_CONTAIN = 1, /* whole image, letterboxed, static */
    WALLPAPER_FIT_PAN     = 2, /* fill screen height, walk across the width (parallax) */
    WALLPAPER_FIT_VIDEO   = 3, /* looping video, scaled to cover the screen */
};

typedef struct {
    char   path[512];
    char   output[64]; /* monitor this layer is for; "" = every monitor that
                        * has no layer of its own (see above) */
    int    fit;    /* WALLPAPER_FIT_* */
    double pan_crop; /* "pan" only, 0..0.9: how much of the image height may be
                      * given up to buy pan travel when the image is not wide
                      * enough to pan on its own. 0 (default) = never crop, so
                      * only genuinely wide images move. */
    double zoom;   /* "pan" only: render width = screen_w * zoom; <= 0 = auto
                    * (image's native width — sharpest, no upscaling). Larger
                    * zoom = more travel but the image is scaled up (softer). */
    double fps;    /* "video" only: cap presentation fps; <= 0 = source rate
                    * (clamped to 30). Lower it to cut CPU on weak hardware. */
} WallpaperLayer;

/* ── window rules ────────────────────────────────────────────────────── */

/*
 * Per-window overrides applied ONCE, when the window is mapped. Configured as
 * an array of tables, each with at least one matcher:
 *
 *   [[rule]]
 *   app_id    = "^mpv$"
 *   nocollide = true
 *   pin       = true
 *
 * Matchers are POSIX extended regexes (libc regcomp, so no new dependency)
 * tested against the window's app_id / title — the same anchored style
 * Hyprland users already write. A rule with several matchers requires ALL of
 * them to hit. Rules are evaluated in file order and every match is applied,
 * so a later rule overrides an earlier one field by field.
 *
 * There is deliberately no per-window "float": tiling on fwm is a property of
 * the DESKTOP, not of the window, so such a rule could not be honoured.
 *
 * `desktop` names where the APPLICATION opens, and stops there: a window that
 * names a parent goes to the parent's desktop instead, wherever that window has
 * been carried since (see view_parent). A rule is not a chain on every dialog
 * the application will ever open.
 */

#define CONFIG_MAX_RULES 64

/* What a window can be made of: a name a [[rule]] picks it by, and how dense
 * it is against water — under 1 floats, sitting that share of its height
 * under; over 1 sinks. Some are built in; [[material]] adds more, or changes
 * one by its name:
 *
 *   [[material]]
 *   name    = "balsa"
 *   density = 0.15
 */
#define CONFIG_MATERIAL_NAME 32
#define CONFIG_MAX_MATERIALS 32
typedef struct {
    char   name[CONFIG_MATERIAL_NAME];
    double density;
} ConfigMaterial;

/* Rarely more than three; the cap only stops a typo'd file from allocating. */
#define CONFIG_MAX_OUTPUTS 8

/*
 * Where a monitor sits, how it is driven, and what it starts on.
 *
 *   [[output]]
 *   name      = "HDMI-A-1"     # as fwm logs it at startup
 *   mode      = "1920x1080@60" # resolution, refresh optional
 *   scale     = 1.5            # HiDPI factor
 *   transform = "90"           # rotation / flip
 *   x         = 1366           # top-left in layout coordinates; both or neither
 *   y         = 0
 *   desktop   = 3              # the desktop it comes up on
 *   enabled   = false          # leave it dark
 *
 * Without an entry a monitor comes up in its preferred mode, is placed to the
 * right of the ones already there and takes the lowest free desktop, which is
 * what fwm did before this existed.
 */
typedef struct {
    char name[64];
    int  have_pos;   /* x/y were given */
    int  x, y;
    int  desktop;    /* -1: take whatever is free */
    int  enabled;    /* 0 only when the file says so */

    /* Mode, scale and rotation. Each has an "unset" value rather than a
     * default, because "leave the monitor as the backend brought it up" is a
     * different thing from any value we could pick: an entry that only moves a
     * screen must not also force a resolution on it. */
    int    have_mode;
    int    mode_w, mode_h;
    int    mode_refresh;   /* mHz; 0 = any refresh at that size */
    double scale;          /* 0 = leave alone */
    int    transform;      /* -1 = leave alone; else a wl_output_transform */

    /* Variable refresh rate, and whether a fullscreen client may tear. Both
     * -1 for "leave alone", which is not the same as 0: a monitor the backend
     * brought up with adaptive sync already on is left that way by an entry
     * that only moves it.
     *
     * They are two halves of the same question — how a frame reaches this
     * screen — and they answer it in opposite directions. VRR holds the frame
     * back until the display is ready for it and shows it whole. Tearing gives
     * up on whole frames and swaps mid-scanout, so the newest one is on the
     * glass a refresh sooner. A monitor that can do VRR wants VRR; tearing is
     * for the fixed-refresh panel that cannot. */
    int    adaptive_sync;  /* -1 leave alone, 0 off, 1 on */
    int    allow_tearing;  /* -1 leave alone, 0 off, 1 on */
} ConfigOutput;

/* "1920x1080" or "1920x1080@59.94", the wlr-randr spelling. The refresh is
 * given in Hz and comes back in mHz, or 0 when the string named none. False on
 * anything malformed, and the out-params are then left untouched.
 *
 * Lives here rather than beside the compositor because both the config file
 * and `fwmctl output` take the same spelling, and two parsers would drift. */
bool config_parse_mode(const char *s, int *w, int *h, int *refresh_mhz);

/* "normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180",
 * "flipped-270" — the wlr-randr vocabulary. Returns the matching
 * wl_output_transform value (0..7), or -1 if the name is not one of them. */
int config_parse_transform(const char *s);

/* The spelling config_parse_transform would accept for this value, for error
 * messages and for `fwmctl outputs`. "?" if it is not a valid transform. */
const char *config_transform_name(int transform);

typedef struct {
    /* Compiled matchers; the has_* flag says whether the regex_t is live. */
    int     has_app_id;
    int     has_title;
    regex_t re_app_id;
    regex_t re_title;
    char    pat_app_id[128];  /* kept for diagnostics / `fwmctl rules` */
    char    pat_title[128];

    /* Properties. -1 means "this rule says nothing about it", so an earlier
     * rule's decision survives. */
    int nocollide;  /* PhysicsBody.no_collide */
    int pin;        /* PhysicsBody.pinned */
    int desktop;    /* 0..9; where the window opens */

    /* What the window is made of. NAN is the "says nothing" state here, because
     * 0 is a meaningful value for every one of them: a weightless window, one
     * that does not bounce, one that slides forever. Applied to the physics
     * body, which resolves them against the desktop's profile every step — so
     * a heavy window stays heavy when it is dragged onto the moon desktop.
     *
     *   mass     multiplies the desktop's mass_density. 8 = a window that
     *            shrugs off anything shoving it, 0.1 = one that skitters.
     *   gravity  multiplies the desktop's gravity. 0 = weightless in a room
     *            where everything else falls, -0.2 = a balloon.
     *   bounce   restitution, absolute 0..1.
     *   friction per-tick velocity retention, absolute 0..1, like
     *            [physics] friction.
     *
     * The last two only mean anything while [physics] hp is on:
     *
     *   toughness multiplies the window's hit points, which are otherwise
     *             simply its mass. 0 = made of glass, 10 = a safe.
     *   hardness  multiplies the damage this window DEALS. A window can be
     *             tough without being dangerous, and the two are separate so
     *             a heavy soft thing (a browser full of tabs) does not have to
     *             be a hammer. */
    double mass;
    double gravity;
    double bounce;
    double friction;
    double toughness;
    double hardness;

    /* How much of itself the window shows, 0..1, the whole window at once —
     * text and pictures included, which is what sets it apart from a client
     * that draws its own background translucent (foot). Multiplies [decor]
     * inactive_opacity rather than replacing it, so an unfocused translucent
     * window still steps back like the rest. NAN says nothing. */
    double opacity;

    /* What it is made of: a ConfigMaterial's name, "" says nothing. That is
     * its density against water, and so how heavy it is — `mass` in the same
     * rule then scales it. */
    char material[CONFIG_MATERIAL_NAME];

    /* The background only: what a terminal does for itself, for a client that
     * does not. Pixels of the window's background colour are drawn at
     * bg_alpha and everything else — text, pictures — at full strength.
     * bg_auto takes the colour off the window itself, every frame it draws,
     * which is what a browser needs: every site paints its own. Otherwise
     * bg_color is the one colour to clear. bg_alpha NAN says nothing; bg_auto
     * -1 the same. */
    double bg_alpha;
    int    bg_auto;
    float  bg_color[4];

    /* Frosted glass desktop behind this window (glass.h).
     * blur: -1 unset, 0 false, 1 true.
     * blur_radius: px reach, NAN = use [glass] radius. */
    int    blur;
    double blur_radius;
} ConfigRule;

/* ── runtime-settable options ────────────────────────────────────────── */

/*
 * The scalar knobs, addressable by name ("physics.gravity") so that IPC can
 * read and write any of them without a line of code per option — the one part
 * of Hyprland's string-keyed config registry that pays for itself at this
 * size. Arrays ([binds], [[wallpaper]], [[rule]]) are NOT here: they are not
 * scalars, and reloading is the right way to change them.
 *
 * Writes are RUNTIME-ONLY. config.toml is never rewritten — it is the source
 * of truth, and `reload_config` (super+shift+r) discards every override. This
 * matches how the wallpaper picker already behaves.
 */

typedef enum {
    CFG_OPT_DOUBLE,
    CFG_OPT_INT,
    CFG_OPT_COLOR,   /* float[4] premultiplied RGBA, written as "#RRGGBB[AA]" */
} ConfigOptType;

typedef struct {
    const char   *name;   /* "section.field" */
    ConfigOptType type;
    size_t        offset; /* into FwmConfig */
    double        min, max;
    const char   *help;
} ConfigOption;

/* ── config diagnostics ──────────────────────────────────────────────── */

/* A broken config must never leave the compositor unusable: config_load always
 * produces a working FwmConfig (defaults, plus built-in binds when the file
 * yielded none) and records what went wrong here. The tray surfaces the count
 * as a clickable pill; the expanded panel lists these messages. */

#define CONFIG_MAX_ERRORS 24
#define CONFIG_ERR_LEN    200

/* ── liquids ─────────────────────────────────────────────────────────── */

/*
 * A liquid on a desktop, poured with `fwmctl liquid pour` (see src/liquid.h for
 * what it is and src/server_liquid.c for how it reaches the screen):
 *
 *   [liquids]
 *   enabled   = true
 *   particles = 30000    # the most one desktop may hold
 *   spacing   = 6        # px between particles at rest: the finest detail
 *   viscosity = 60       # px²/s; hundreds is oil, thousands honey
 *   tension   = 30       # px; how strongly its surface pulls
 *   color     = "#3a8be0cc"
 *   threads   = 0        # how many a step is split across; 0 = one per core
 *
 * Off by default and experimental: it is a toy, and its simulation takes the
 * CPU's cores for as long as anything in it is moving.
 *
 * `particles` is the budget, and the cost: a step is proportional to it.
 * `spacing` decides how much screen that budget covers — the same particles at
 * 8 px fill nearly twice the area of 6 px, in coarser drops. Both take effect
 * on the next pour; a new spacing empties what is there, since particles of
 * one size do not become particles of another.
 */
typedef struct {
    int    enabled;
    int    particles;  /* budget per desktop */
    double spacing;    /* px between particles at rest */
    double viscosity;  /* px²/s, kinematic */
    double tension;    /* px, capillary length under earth gravity */
    /* RGBA as parse_hex_color leaves it: premultiplied. The alpha is how
     * opaque the body of the liquid is. */
    float  color[4];
    int    threads;    /* a step split across this many; 0 = one per core */
    /* How dense a normal window is against water: under 1 it floats, sitting
     * that share of its height under; over 1 it sinks. A window's [[rule]]
     * mass, and its desktop's mass_density, scale it as they scale its
     * weight. */
    double window_density;
    /* What is behind the liquid is seen through it, bent at its surface:
     * the desktop under it is drawn once more each time the liquid is. */
    int    refraction;
} LiquidsConfig;

/* The liquids ready to pick in the liquids menu beside water and the ones
 * made there: [[liquid]] tables, or, with none in the config, the ones built
 * in — oil, honey, milk, coffee, wine, syrup, brine, spirit, slime, tar,
 * lava and mercury.
 *
 *   [[liquid]]
 *   name      = "Oil"
 *   color     = "#D9A32ECC"   # straight, alpha is how see-through
 *   viscosity = 300           # px²/s
 *   density   = 0.9           # against water
 */
#define CONFIG_MAX_LIQUIDS 16
typedef struct {
    char   name[32];
    float  color[4];     /* straight */
    double viscosity;
    double density;
} ConfigLiquid;

typedef struct {
    char msg[CONFIG_ERR_LEN];
} ConfigError;

/* ── top-level config ────────────────────────────────────────────────── */

typedef struct {
    PhysicsConfig   physics;
    TilingConfig    tiling;
    CameraConfig    camera;
    DecorConfig     decor;
    SunConfig       sun;
    StarConfig      star;
    SpaceConfig     space;
    InputConfig     input;
    FocusConfig     focus;
    IdleConfig      idle;
    ClipboardConfig clipboard;
    BatteryConfig   battery;
    EffectsConfig   effects;
    SessionConfig   session;
    StartupConfig   startup;
    MouseConfig     mouse;
    GesturesConfig  gestures;
    CavaConfig      cava;
    GlassConfig     glass;
    GrassConfig     grass;
    LiquidsConfig   liquids;
    SoundConfig     sound;
    VolumeConfig    volume;
    MixerConfig     mixer;
    StatsConfig     stats;
    SidebarConfig   sidebar;
    OrbConfig       orb;
    KeyBind        *keys;
    int             key_count;
    ConfigMode      modes[CONFIG_MAX_MODES];
    int             mode_count;
    RadialConfig    radial;
    WallpaperLayer *wallpapers;
    int             wallpaper_count;
    ConfigLiquid    liquids_ready[CONFIG_MAX_LIQUIDS];
    int             liquid_ready_count;
    ConfigMaterial  materials[CONFIG_MAX_MATERIALS];
    int             material_count;
    ConfigRule     *rules;
    int             rule_count;
    ConfigOutput    outputs[CONFIG_MAX_OUTPUTS];
    int             output_count;
    /* Which monitor the wallpaper palette is taken from, when monitors differ.
     * Runtime-only (never in the file): the compositor points it at the active
     * output, so picking an image on the screen you are looking at is what
     * recolours the UI. Empty = sample the first layer, as before. */
    char            palette_output[64];

    /* [wallpaper_gen] enabled — whether fwm draws itself a landscape when
     * nothing else has said what the desktop looks like. Off goes back to a
     * black background. It cannot override anything: one [[wallpaper]] layer,
     * or one image picked at runtime, and the generator never runs. */
    int             wallpaper_gen;

    /* [wallpaper_picker] dir — where the built-in picker looks for images.
     * "~" is expanded at load. */
    char            wallpaper_dir[512];
    double          wallpaper_picker_fps; /* base fps cap for videos set via the
                                           * picker; 0 = the clip's own rate */

    /* diagnostics from the last config_load */
    ConfigError     errors[CONFIG_MAX_ERRORS];
    int             error_count;    /* messages stored in errors[] */
    int             error_total;    /* problems seen (may exceed the stored cap) */
    int             fallback_binds; /* built-in binds in use (file had none usable) */
    char            source[512];    /* file this config was loaded from */
} FwmConfig;

/* ── api ─────────────────────────────────────────────────────────────── */

/* Does this layer belong on the monitor named `output` (NULL/"" = a monitor
 * whose name we do not know, which gets the un-named layers)? See the
 * [[wallpaper]] comment above for the rule this implements. */
bool config_wallpaper_on_output(const FwmConfig *cfg, const WallpaperLayer *layer,
                                const char *output);

/* The first layer that monitor shows, or NULL when it shows none. What the
 * palette samples, and what `fwmctl theme` reports. */
const WallpaperLayer *config_wallpaper_first(const FwmConfig *cfg, const char *output);

/* Point that monitor's wallpaper at `path`, growing the array by one "cover"
 * layer if it has none yet (the picker's path: it only ever sets an image, and
 * a layer it did not write keeps its own fit and zoom). `output` NULL or "" is
 * the un-named set. Returns the layer written, or NULL if it could not grow. */
WallpaperLayer *config_wallpaper_set_path(FwmConfig *cfg, const char *output,
                                          const char *path);

void config_load(FwmConfig *cfg, const char *path);
void config_free(FwmConfig *cfg);

/* Record a config problem for the tray pill. Used by config.c itself and by
 * consumers that only discover a mistake when they act on the value (e.g. the
 * theme asking for wallpaper colours when no wallpaper is set). */
void config_report_error(FwmConfig *cfg, const char *fmt, ...);

/* Runtime-settable options (see ConfigOption above). */

/* The table itself, for listing. */
const ConfigOption *config_options(int *count);

/* Look one up by name; NULL if unknown. */
const ConfigOption *config_option_find(const char *name);

/* Parse `value` and store it. Returns 1 on success; on failure returns 0 and
 * writes a human-readable reason into err. Out-of-range values are rejected
 * rather than clamped: a silent clamp over a socket is indistinguishable from
 * the value having been accepted. */
int config_option_set(FwmConfig *cfg, const ConfigOption *opt,
                      const char *value, char *err, size_t errcap);

/* The same parse and the same rules, storing nothing. What lets a request that
 * carries several settings be answered before ANY of them is applied: a
 * command with a typo in its third pair must not leave the first two standing,
 * and the alternative — checking by hand alongside config_option_set — is two
 * readings of one rule waiting to disagree. */
int config_option_check(const ConfigOption *opt, const char *value,
                        char *err, size_t errcap);

/* Format the current value into out (never fails for a valid opt). */
void config_option_get(const FwmConfig *cfg, const ConfigOption *opt,
                       char *out, size_t cap);

/* The current value as a number. 0 for a colour, which is not one. */
int config_option_number(const FwmConfig *cfg, const ConfigOption *opt, double *out);

/* Add `delta` to a numeric option and store the result, CLAMPED to the
 * option's range rather than refused at the edge of it — see the comment on
 * the definition; this is the "set:name+5" path, a hand on a dial rather than
 * a script over a socket. `hit_end` (may be NULL) comes back 1 when the range
 * stopped it. Returns 0 with a reason in err for a colour or an unknown. */
int config_option_nudge(FwmConfig *cfg, const ConfigOption *opt, double delta,
                        int *hit_end, char *err, size_t errcap);

/* Fold every matching rule's properties into `out`, in file order. Returns 0
 * if nothing matched. app_id/title may be NULL. */
/* The material by that name, or NULL. */
const ConfigMaterial *config_material(const FwmConfig *cfg, const char *name);
int config_match_rules(const FwmConfig *cfg, const char *app_id, const char *title,
                       ConfigRule *out);

/* The [[output]] entry for a monitor of this name, or NULL. */
const ConfigOutput *config_find_output(const FwmConfig *cfg, const char *name);

/* The bind whose key and modifiers match, or NULL. `mods` must equal the
 * bind's own mask exactly — a bind on super+q does not fire for super+shift+q.
 * The keysym is compared case-insensitively; see the implementation for why
 * that is load-bearing rather than lenient. */
const KeyBind *config_match_bind(const FwmConfig *cfg, xkb_keysym_t sym, unsigned int mods);

/* A mode by name, or -1. The name may be the whole action string ("mode:foo")
 * or just the name — callers have one or the other and neither should have to
 * do string surgery to ask. */
int config_mode_find(const FwmConfig *cfg, const char *name);

/* The bind for this key inside `mode` (an index from config_mode_find), or
 * NULL. Same exact-modifier rule as config_match_bind. */
const KeyBind *config_match_mode_bind(const FwmConfig *cfg, int mode,
                                      xkb_keysym_t sym, unsigned int mods);

/* The mouse bind for this button and modifier set, or NULL. Same exact-match
 * rule as config_match_bind. */
const MouseBind *config_match_mouse(const FwmConfig *cfg, int button, unsigned int mods);

/* Whether an action string is one of the drag verbs (FWM_MOUSE_*), i.e. only
 * meaningful as a mouse bind. */
int config_action_is_drag(const char *action);

/* Whether holding the key down should keep firing the action. */
int config_action_is_repeatable(const char *action);

#define FWM_CONFIG_PATH "/.config/fwm/config.toml"

#endif /* FWM_CONFIG_H */
