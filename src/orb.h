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

#ifndef FWM_ORB_H
#define FWM_ORB_H

#include <stdbool.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>
#include "config.h"

/*
 * The orb ([orb]): one object that drifts over the wallpaper, under the
 * windows, and carries the machine's readouts — a level of liquid, a ring, a
 * glow and a number. It is a picture in the scene graph that this file moves
 * and repaints; it is NOT a Box2D body. It does not touch windows, so it has
 * nothing to teach the physics mirror, and a tiling desktop is not shoved by
 * a decoration.
 *
 * It owns its own sensors (the same stats engine the tray and the sidebar
 * use) and samples only the ones its four slots name.
 */

typedef struct FwmOrb FwmOrb;

FwmOrb *orb_create(struct wlr_scene_tree *parent, const OrbConfig *cfg);
void orb_destroy(FwmOrb *o);

/* Advance by `dt` seconds on the monitor `area` (layout px) and repaint if
 * anything on the picture changed. `output` names the monitor whose palette
 * paints the colours the config left unsaid. A reload is noticed here: the
 * orb compares what it was built from with what it is given. */
void orb_tick(FwmOrb *o, const OrbConfig *cfg, double dt,
              const struct wlr_box *area, const char *output);

/* True while something is moving on it, so the frame loop must not drop to the
 * heartbeat. A still orb on a still desktop is not busy. */
bool orb_busy(const FwmOrb *o);

#endif /* FWM_ORB_H */
