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

/* What is left of the compositor object once the rest of it moved into its own
 * files: focus, and the window-level operations that belong to no single
 * subsystem — the interactive grabs a client can ask for, fullscreen, and the
 * tray's redraw request. The heartbeat is server_tick.c, startup and teardown
 * server_lifecycle.c, the layout server_tiling.c; see server_internal.h for the
 * whole map. */
#include "server.h"
#include "server_journal.h"
#include "view.h"
#include "physics.h"
#include "bsp.h"
#include "theme.h"
#include "layer.h"
#include "lock.h"
#include "foreign.h"
#include "ipc.h"
#include "expo.h"
#include <wlr/util/edges.h>
#include <signal.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include "ui/tray.h"
#include "ui/modes.h"
#include "ui/stats_menu.h"
#include "stats.h"
#include "ui/errors.h"
#include "ui/welcome.h"
#include "ui/launcher.h"
#include "ui/cairo_overlay.h"
#include "server_internal.h"
#include "glass.h"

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

/* Hand focus to something sensible without waiting for the pointer to move.
 * Prefers whatever sits under the cursor, which is what focus-follows-pointer
 * would have chosen anyway; otherwise takes a window on `desktop` so arriving
 * somewhere never leaves the keyboard pointing at nothing.
 *
 * `skip` is the view being unmapped: it is still in the list and may still own
 * scene nodes when this runs, so it must be excluded explicitly. */
void server_refocus(FwmServer *server, int desktop, struct FwmView *skip) {
    struct wlr_surface *surface = NULL;
    double sx, sy;
    FwmView *under = view_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
    if (under && under != skip) {
        server_focus_view(server, under);
        return;
    }

    /* A fullscreen X11 game is not a view and so is invisible to everything
     * below — but it is what is on the screen, and arriving on its desktop
     * with the keys going to some window behind it is exactly the case where
     * the game sits there black and unplayable. */
    if (server_xwl_unmanaged_refocus(server, desktop)) return;

    /* Nothing under the pointer: take the most recently mapped window on the
     * desktop. Views are inserted at the head, so the first match is the
     * newest — closest to what the user last worked with. */
    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        if (v == skip) continue;
        PhysicsBody *b = physics_find_body(&server->physics, v->id);
        /* No body means a hidden tab-stack member: not a focus candidate. */
        if (!b || b->desktop_id != desktop) continue;
        server_focus_view(server, v);
        return;
    }

    /* Genuinely empty desktop: drop the keyboard rather than leave it pointed
     * at a window the user can no longer see. Through server_focus_view, not by
     * clearing the seat here — the window being left has to be told it lost the
     * focus (deactivated, unhighlighted, and for an X client an actual
     * FocusOut), and only that path does it. Setting focused_view straight to
     * NULL left the old window believing it was still in front: a game kept its
     * grab of the pointer instead of pausing to its menu, and the cursor stayed
     * frozen for the whole session. */
    server_focus_view(server, NULL);
}



FwmView *server_find_view(FwmServer *server, uint32_t id) {
    FwmView *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->id == id) return v;
    }
    return NULL;
}



/* Where the keyboard belongs at this moment. Usually the focused window, but
 * two things outrank it for as long as they hold the keys — anything handing
 * the keyboard back (the launcher closing) has to return it to whoever was
 * actually holding it, not to the window behind.
 *
 * A layer surface first: it is either demanding the keyboard (a menu, a
 * session dialog) or was clicked into, and both outlive an overlay opening and
 * closing over them. Then an override-redirect surface. Then the window. */
struct wlr_surface *server_keyboard_target(FwmServer *server) {
    if (server->focused_layer)
        return server->focused_layer->layer_surface->surface;
    if (server->focused_unmanaged) return server->focused_unmanaged->surface;
    return server->focused_view ? view_surface(server->focused_view) : NULL;
}

/* How far `v` hangs under `anc` in the parent chain: 0 for the window itself,
 * 1 for its dialog, 2 for a dialog of that dialog, and -1 for a window that is
 * no relation of it at all. The chain is walked with a guard rather than
 * trusted, because a client is free to hand us a parent loop and the answer
 * here must not be an infinite one. */
static int view_depth_from(FwmView *v, FwmView *anc) {
    for (int depth = 0; v && depth < 16; depth++) {
        if (v == anc) return depth;
        v = view_parent(v);
    }
    return -1;
}

/* A window's dialogs belong over the window: the "are you sure" that cannot be
 * answered around, the file chooser the save is waiting on. Raising the window
 * buries them, and every focus raises the window — so taking a window with a
 * dialog open into focus hid the dialog behind it, and clicking the window
 * again only did it a second time.
 *
 * So a raise is followed by this: the dialogs going back on top of what was
 * just raised. Depth by depth outward, because a dialog of a dialog has to end
 * up over its own parent too, and the window list is in no order of kinship.
 * The pass stops at the first depth with nobody in it, so the common window
 * without dialogs costs one walk of the list. */
void server_restack_children(FwmServer *server, FwmView *view) {
    if (!view) return;
    for (int depth = 1; depth < 16; depth++) {
        bool any = false;
        FwmView *v;
        wl_list_for_each(v, &server->views, link) {
            if (v == view || !v->scene_tree) continue;
            if (view_depth_from(v, view) != depth) continue;
            wlr_scene_node_raise_to_top(&v->scene_tree->node);
            any = true;
        }
        if (!any) break;
    }
}

/* A real fullscreen window owns the glass its desktop is shown on: nothing
 * ordinary may be drawn over it.
 *
 * The stack is otherwise simply "whatever was raised last is on top", and
 * plenty of things raise: a focus, a window opening, a click. So a fullscreen
 * video kept its place only until the next window appeared, and then sank
 * behind it — for good, since nothing ever put it back. This is the putting
 * back, and it runs wherever something was raised.
 *
 * Fake fullscreen is deliberately not included: it is an ordinary window that
 * happens to fill the work area, tray and all, and stacking it specially would
 * take away the one thing that tells the two modes apart.
 *
 * Cheap enough to run on every focus: the list is the windows that exist, and
 * a raise on a node already at the top is a no-op inside the scene graph. */
void server_restack_fullscreen(FwmServer *server) {
    FwmView *fs;
    wl_list_for_each(fs, &server->views, link) {
        if (!fs->scene_tree || !fs->fs_real) continue;
        PhysicsBody *b = physics_find_body(&server->physics, fs->id);
        if (!b || !b->fullscreen) continue;

        wlr_scene_node_raise_to_top(&fs->scene_tree->node);

        /* Its own dialogs go back over it afterwards — raising the fullscreen
         * window has just buried them. */
        server_restack_children(server, fs);
    }
    /* And the menus of X clients, which are not views at all. */
    server_xwl_unmanaged_raise(server);
}

void server_focus_view(FwmServer *server, struct FwmView *view) {
    /* An on-demand layer surface that was clicked into holds the keyboard
     * until the user works somewhere else, and a window is somewhere else. An
     * exclusive one keeps them, and the enter below is refused for it. */
    bool from_layer = layer_keyboard_release(server);

    /* Not a plain no-op when something else holds the keyboard: the window may
     * already be focused_view and still not have the keys, because an
     * override-redirect surface took them (server_shell.c) or a bar was
     * clicked into. Coming back to the window has to bring them back, and
     * coming back to the window is exactly the call that lands here with
     * view == focused_view. */
    if (server->focused_view == view && !server->focused_unmanaged && !from_layer) return;
    server->focused_unmanaged = NULL;

    struct FwmView *prev_focus = server->focused_view;
    server->focused_view = view;
    /* Only a real move: taking the keys back from a menu is not the user
     * going somewhere else (see launched_takes_focus). */
    if (prev_focus != view) server->focus_serial++;

    /* Before anything else: whatever was holding the pointer is not what the
     * user is on any more, and a held lock would freeze the cursor everywhere. */
    constraints_drop_unless(server, view ? view_surface(view) : NULL);

    if (view) {
        if (view->scene_tree) {
            wlr_scene_node_raise_to_top(&view->scene_tree->node);
            /* Its dialogs stay over it: the raise just went over them. */
            server_restack_children(server, view);
        }
        
        server_keyboard_enter(server, view_surface(view));
        view_set_activated(view, true);
        foreign_view_set_activated(view, true);
        
        PhysicsBody *pb = physics_find_body(&server->physics, view->id);
        if (pb) {
            pb->corner_mode = CORNER_ROUND;
        }
        view_refresh_border_color(view);
    } else {
        server_keyboard_clear(server);
    }
    ipc_emit_window(server->ipc, FWM_EV_WINDOW_FOCUS, view);
    server_journal_focus(server, view);

    /* prev_focus == view when the keyboard is being taken back from an
     * unmanaged surface: the window never stopped being the focused one, so
     * deactivating it here would put out the border of the window that just
     * got the keys. */
    if (prev_focus && prev_focus != view) {
        view_set_activated(prev_focus, false);
        foreign_view_set_activated(prev_focus, false);
        PhysicsBody *pb = physics_find_body(&server->physics, prev_focus->id);
        if (pb) {
            int d = pb->desktop_id;
            pb->corner_mode = (server->desktop_mode[d] == DESKTOP_MODE_PHYSICS) ? CORNER_CHAMFER : CORNER_SHARP;
        }
        view_refresh_border_color(prev_focus);
    }

    /* The raise above may have buried a fullscreen window sharing this
     * desktop. It goes back on top; the window that just took the focus keeps
     * the keyboard either way. */
    server_restack_fullscreen(server);

    server_request_tray_redraw(server);
}

void server_start_interactive_move(FwmServer *server, struct FwmView *view, uint32_t serial) {
    (void)serial;
    PhysicsBody *pb = physics_find_body(&server->physics, view->id);
    if (!pb || pb->pinned) return;
    
    int tiling = (server->desktop_mode[pb->desktop_id] == DESKTOP_MODE_TILING);
    if (tiling) {
        // Swap drag in tiling mode requires shift key, handled in handle_cursor_button
        return;
    }
    
    server->interactive.action = FWM_ACTION_MOVE;
    server->interactive.view = view;
    server->interactive.start_x = server->cursor->x;
    server->interactive.start_y = server->cursor->y;
    server->interactive.view_start_x = view->x;   /* world, not screen */
    server->interactive.view_start_y = view->y;
    server->interactive.view_start_width = view->width;
    server->interactive.view_start_height = view->height;
    server->interactive.last_x = server->cursor->x;
    server->interactive.last_y = server->cursor->y;
    clock_gettime(CLOCK_MONOTONIC, &server->interactive.last_time);
    server->interactive.vx = 0;
    server->interactive.vy = 0;
    server->interactive.hist_count = 0;
    server->interactive.collision_disabled = 0;
    /* Seeded on the first tick, from whichever monitor the hand is over. Left
     * unseeded here so a drag that starts with the cursor off every monitor is
     * simply not following a camera yet, rather than following a stale one. */
    server->interactive.cam_have = 0;
    server->interactive.cam_output = NULL;

    physics_stop_body(&server->physics, view->id);
}

void server_start_interactive_resize(FwmServer *server, struct FwmView *view, uint32_t edges, uint32_t serial) {
    (void)serial;
    PhysicsBody *pb = physics_find_body(&server->physics, view->id);
    if (!pb || pb->pinned) return;
    if (server->desktop_mode[pb->desktop_id] == DESKTOP_MODE_TILING) return;
    
    server->interactive.action = FWM_ACTION_RESIZE;
    server->interactive.view = view;
    server->interactive.start_x = server->cursor->x;
    server->interactive.start_y = server->cursor->y;
    server->interactive.view_start_x = view->x;   /* world, not screen */
    server->interactive.view_start_y = view->y;
    server->interactive.view_start_width = view->width;
    server->interactive.view_start_height = view->height;
    /* The client named the edge it is dragging — a CSD window's own frame, and
     * the only thing that knows which one the pointer went down on, since the
     * grab is the client's and we never saw the press. Ignoring it left every
     * one of them resizing from the bottom-right: dragging the left edge of a
     * GTK window moved the right one instead. */
    server->interactive.resize_left = (edges & WLR_EDGE_LEFT) != 0;
    server->interactive.resize_top  = (edges & WLR_EDGE_TOP)  != 0;
    server->interactive.sent_w = view->width;
    server->interactive.sent_h = view->height;
    /* Pinned to the screen it is being resized ON, so that growing it across a
     * join does not hand it to another monitor mid-drag (server_view_frame). */
    server->interactive.cam_output = view->drawn_on;
    /* Drawn at the hand's size for the length of the drag, as with the mouse
     * bind: a client resizing itself through its own frame is the same gesture
     * and has the same lag behind it. */
    view_rubber_begin(view);
    
    physics_stop_body(&server->physics, view->id);
}

/* Real fullscreen covers the whole output; fake fullscreen fills the work area
 * — below our tray and clear of any layer-shell bar that reserved space — so
 * the tray stays visible.
 *
 * "The output" is the monitor the window is standing on, not the world: on two
 * monitors a fullscreen video must not straddle the bezel. A desktop is one
 * screen, so fullscreen is that screen — the physical one, not the strip's idea
 * of one. A column is the size of the largest monitor, so on any smaller one
 * "the whole column" is the wrong box: too tall on a shorter screen (the bottom
 * of the video falls off the bottom of the glass) and too wide on a narrower
 * one (the right of the video behind the bezel). The monitor showing this desktop
 * knows its own size; with nobody showing it, the column is all there is. */
void server_fullscreen_box(FwmServer *server, int desktop, bool real,
                           int *x, int *y, int *w, int *h) {
    if (!real) {
        /* Fake fullscreen is "as large as a window is allowed to be", which is
         * the same question the tiling layout answers — so it is the same
         * function, gaps and all. A window filling the screen this way sits
         * where a single tile would, rather than butting against the edges
         * while every tiled window keeps its margin. */
        server_work_area(server, desktop, x, y, w, h);
        return;
    }
    FwmOutput *mon = server_output_showing(server, desktop);
    *x = desktop * server->screen_width;
    *y = 0;
    *w = mon ? mon->box.width  : server->screen_width;
    *h = mon ? mon->box.height : server->screen_height;
}

void server_set_fullscreen(FwmServer *server, struct FwmView *view, bool fullscreen, bool real) {
    PhysicsBody *b = physics_find_body(&server->physics, view->id);
    if (!b) return;
    
    int d = b->desktop_id;
    if (fullscreen) {
        if (!b->fullscreen) {
            b->sav_x = b->x; b->sav_y = b->y;
            b->sav_w = b->width; b->sav_h = b->height;
        }
        b->fullscreen = 1;
        b->flying = 0; b->vx = 0; b->vy = 0;
        /* Into the front plane before the raise below: a raise only lifts a
         * window within the plane it is in. */
        server_view_plane_sync(server, view);
        /* A tile glide still in the air would carry the window off the screen
         * it is being handed: the animation moves it every tick toward a slot
         * that stopped applying the moment it went fullscreen. Windows that
         * open fullscreen on a tiling desktop are laid out and then immediately
         * fullscreened, so this is not a corner case, it is the normal path. */
        view->tile_anim = 0;

        server_fullscreen_box(server, d, real,
                              &view->x, &view->y, &view->width, &view->height);

        // Keep the physics body in sync with the fullscreen geometry, otherwise
        // physics_tick_cb re-syncs the scene node back to the body's stale
        // position every tick and the window snaps out of fullscreen.
        b->x = view->x; b->y = view->y;
        b->width = view->width; b->height = view->height;
        
        view_set_size(view, view->width, view->height);
        view_set_fullscreen_hint(view, real);
        
        if (view->scene_tree) {
            server_place_view(server, view, view->x, view->y);
            wlr_scene_node_raise_to_top(&view->scene_tree->node);
            /* Fake fullscreen has no other keeper — server_restack_fullscreen
             * below speaks for the real kind only — so its dialogs come back
             * over it here. */
            server_restack_children(server, view);
        }
        view_set_border_enabled(view, 0); // borderless fullscreen
        view->fs_real = real ? 1 : 0;

        /* On a tiling desktop the window must leave the layout while
         * fullscreen: otherwise its own fullscreen commit trips
         * server_align_tiles (view.c) and shrinks it straight back into its
         * tile slot. Pull it from the tree and re-tile what remains. */
        if (server->desktop_mode[d] == DESKTOP_MODE_TILING) {
            b->tiled = 0;
            if (bsp_find(server->bsp_roots[d], view->id)) {
                bsp_remove(&server->bsp_roots[d], view->id);
                server_apply_tiling(server, d);
            }
        }
        /* Above everything on this desktop from here on, and its own dialogs
         * above it. The raise a few lines up only settles this instant. */
        server_restack_fullscreen(server);
    } else {
        if (b->fullscreen) {
            b->fullscreen = 0;
            server_view_plane_sync(server, view);
            b->x = b->sav_x; b->y = b->sav_y;
            b->width = b->sav_w; b->height = b->sav_h;
            
            view->x = b->x; view->y = b->y;
            view->width = b->width; view->height = b->height;
            view_set_size(view, view->width, view->height);
            view_set_fullscreen_hint(view, false);
            
            if (view->scene_tree) {
                server_place_view(server, view, view->x, view->y);
            }
            view_set_border_enabled(view, 1);
            view->fs_real = 0;
            /* Rejoin the tiling layout. The window may never have been a tile
             * (fullscreened under physics, then tiling switched on), so insert
             * it if the tree does not know it yet before re-applying. */
            if (server->desktop_mode[d] == DESKTOP_MODE_TILING) {
                if (!bsp_find(server->bsp_roots[d], view->id))
                    server_tile_insert(server, d, view->id);
                server_apply_tiling(server, d);
            }
        }
    }
    
    /* External panels track this window's size state; it just changed by a
     * bind, a client request or their own button. */
    foreign_view_sync_fullscreen(view);

    server_request_tray_redraw(server);
}

void server_request_tray_redraw(FwmServer *server) {
    /* Nothing to draw into an invisible node — and this runs every physics
     * tick, so skipping it is the point of hiding the tray, not a micro-opt. */
    if (server->tray_hidden) return;
    if (wl_list_empty(&server->outputs)) return;
    
    TrayData data = {0};
    for (int i = 0; i < FWM_DESKTOPS; i++) {
        data.desktop_window_counts[i] = 0;
        data.desktop_urgent[i] = server->desktop_urgent[i];
    }
    
    // Count windows per desktop
    for (int i = 0; i < server->physics.body_count; i++) {
        PhysicsBody *body = &server->physics.bodies[i];
        if (body->active) {
            int d = (int)((body->x + body->width / 2.0) / server->screen_width);
            if (d >= 0 && d < FWM_DESKTOPS) {
                data.desktop_window_counts[d]++;
            }
        }
    }
    
    // Active keyboard layout tag, shown only when several are configured.
    // Prefer the short name from [input] kbd_layout ("us,ru" -> "US"/"RU");
    // fall back to the xkb layout name's first letters.
    struct wlr_keyboard *kbd = wlr_seat_get_keyboard(server->seat);
    if (kbd && kbd->keymap && xkb_keymap_num_layouts(kbd->keymap) > 1) {
        xkb_layout_index_t idx =
            xkb_state_serialize_layout(kbd->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
        const char *src = server->config.input.kbd_layout;
        int cur = 0;
        const char *p = src;
        while (*p && cur < (int)idx) {
            if (*p == ',') cur++;
            p++;
        }
        if (*p && cur == (int)idx) {
            int n = 0;
            while (p[n] && p[n] != ',' && p[n] != '(' && n < 2) n++;
            for (int i = 0; i < n; i++) {
                char c = p[i];
                data.kbd_layout[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
            }
            data.kbd_layout[n] = '\0';
        } else {
            const char *name = xkb_keymap_layout_get_name(kbd->keymap, idx);
            if (name) snprintf(data.kbd_layout, sizeof(data.kbd_layout), "%.2s", name);
        }
    }

    data.opacity = glass_fill(&server->config, server->config.decor.tray_opacity);
    data.error_count = server->config.error_total;
    data.error_expanded = server->errors_buffer != NULL;
    data.mode_name = (server->key_mode >= 0 && server->key_mode < server->config.mode_count)
                         ? server->config.modes[server->key_mode].name : NULL;
    /* Modes pill. Gravity, cava and the ring are global; the per-desktop half
     * is filled in per monitor below. Read live rather than tracked, which is
     * what lets a keybind, `fwmctl set` and the menu all show up here without
     * any of them knowing the pill exists. */
    {
        data.modes_gravity  = server->physics.gravity_scale > 0.0;
        data.modes_cava     = server->config.cava.mode;
        data.modes_ring     = server->config.camera.wrap;
        data.modes_open     = server->modes_buffer != NULL;
    }
    /* The stats pill's whole content, formatted by the sensor engine — the tray
     * draws the line and knows nothing about what is in it. */
    char stats_line[160];
    stats_format(server->stats, stats_line, sizeof(stats_line));
    data.stats_text = stats_line;
    data.stats_open = server->stats_buffer != NULL;
    data.stats_hidden = !server->config.stats.enabled;
    if (server->focused_view) {
        PhysicsBody *b = physics_find_body(&server->physics, server->focused_view->id);
        if (b) {
            data.win_name = view_title(server->focused_view);
            if (!data.win_name) data.win_name = "Window";
            data.speed = hypot(b->vx, b->vy);
            data.angle = atan2(b->vy, b->vx) * 180.0 / M_PI;
            data.mass = b->mass;
            data.flying = b->flying;
        }
    }
    
    /* Each monitor's strip reports ITS OWN desktop: the marker, the layout
     * pill and the window name all belong to the screen they are drawn on. */
    FwmOutput *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (!out->tray_buffer) continue;
        TrayData d2 = data;

        /* While the desktop strip is up, the camera is parked and the strip's
         * own pan is what moved — so ask it instead, or the marker would sit on
         * the desktop the strip was entered from however far it travelled. */
        if (!expo_view_position(server, &d2.active_pos))
            d2.active_pos = (double)out->camera_x / server->screen_width;
        if (d2.active_pos < 0.0) d2.active_pos = 0.0;
        if (d2.active_pos > FWM_DESKTOPS - 1.0) d2.active_pos = FWM_DESKTOPS - 1.0;
        d2.active_desktop = (int)lround(d2.active_pos);
        if (d2.active_desktop < 0) d2.active_desktop = 0;
        if (d2.active_desktop > FWM_DESKTOPS - 1) d2.active_desktop = FWM_DESKTOPS - 1;

        /* Where every OTHER screen is parked, so this strip can mark the
         * desktops that are taken. Their live camera rather than their
         * out->desktop: the marker then slides with them exactly as this
         * monitor's does, and a trade reads as the two crossing. A dark screen
         * holds nothing (server_output_showing skips it), so it gets no
         * marker. */
        d2.other_count = 0;
        FwmOutput *o2;
        wl_list_for_each(o2, &server->outputs, link) {
            if (o2 == out || !o2->enabled) continue;
            if (d2.other_count >= TRAY_MAX_OTHER) break;
            double p = (double)o2->camera_x / server->screen_width;
            if (p < 0.0) p = 0.0;
            if (p > FWM_DESKTOPS - 1.0) p = FWM_DESKTOPS - 1.0;
            d2.other_pos[d2.other_count++] = p;
        }

        /* Layout is per-desktop, so the pill reports this monitor's desktop;
         * gravity and cava are global. */
        d2.modes_tiling   = server->desktop_mode[d2.active_desktop] == DESKTOP_MODE_TILING;
        d2.modes_floating = server->desktop_mode[d2.active_desktop] == DESKTOP_MODE_FLOATING;

        /* The focused window belongs to whichever monitor is showing its
         * desktop; the others have nothing to say about it. */
        if (server->focused_view) {
            PhysicsBody *fb = physics_find_body(&server->physics, server->focused_view->id);
            if (!fb || fb->desktop_id != out->desktop) {
                d2.win_name = NULL;
                d2.speed = d2.angle = d2.mass = 0.0;
                d2.flying = 0;
            }
        }

        /* In THIS monitor's colours: with a wallpaper each, the strip on a
         * dark screen must not be painted from the accent of the bright one
         * next door. The scope is cleared before the loop moves on. */
        theme_use_output(out->wlr_output->name);
        tray_redraw(out->tray_buffer, &d2, &out->tray_strip);
        theme_use_output(NULL);
    }
}
