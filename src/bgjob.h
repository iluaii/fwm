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

#ifndef FWM_BGJOB_H
#define FWM_BGJOB_H

#include <stdbool.h>

struct wl_event_loop;

/* One piece of work that may take longer than a frame, run on a thread of its
 * own, with its answer handed back on the compositor's thread.
 *
 * `work` runs on the worker and must touch nothing but `data`. `done` runs
 * later from the event loop, on the compositor's thread, and owns `data` from
 * then on. A job is never cancelled: a caller that no longer wants the answer
 * marks it so in `data` and lets `done` throw it away — the work is bounded
 * and waits on nothing, so letting it finish costs less than stopping it.
 *
 * False when no thread could be had; nothing has run then, and the caller does
 * the work in place. */
bool bgjob_run(struct wl_event_loop *loop,
               void (*work)(void *data), void (*done)(void *data), void *data);

#endif /* FWM_BGJOB_H */
