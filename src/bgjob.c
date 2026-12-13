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

/* pipe2() is a GNU extension, said before the first header. */
#define _GNU_SOURCE

#include "bgjob.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/util/log.h>

struct bgjob {
    void (*work)(void *);
    void (*done)(void *);
    void *data;
};

/* One pipe for the life of the process, written by workers and read by the
 * loop. Never closed: a worker still running at shutdown must have somewhere
 * to write that is not a reader-less pipe (SIGPIPE) or a recycled fd. */
static int pipe_fd[2] = { -1, -1 };
static struct wl_event_loop *pipe_loop;

static int on_readable(int fd, uint32_t mask, void *unused) {
    (void)mask; (void)unused;
    struct bgjob *job;
    for (;;) {
        ssize_t n = read(fd, &job, sizeof(job));
        if (n == (ssize_t)sizeof(job)) {
            job->done(job->data);
            free(job);
            continue;
        }
        /* A pointer is far below PIPE_BUF, so a write is never split; short
         * reads do not happen, only "nothing left". */
        break;
    }
    return 0;
}

static void *worker(void *arg) {
    struct bgjob *job = arg;
    job->work(job->data);
    ssize_t n;
    do n = write(pipe_fd[1], &job, sizeof(job));
    while (n < 0 && errno == EINTR);
    if (n != (ssize_t)sizeof(job))
        wlr_log(WLR_ERROR, "bgjob: could not hand a finished job back");
    return NULL;
}

static bool pipe_ready(struct wl_event_loop *loop) {
    if (pipe_loop == loop && pipe_fd[0] >= 0) return true;
    if (pipe_fd[0] < 0) {
        if (pipe2(pipe_fd, O_CLOEXEC) != 0) return false;
        /* Only the read end is non-blocking: a worker would rather wait for
         * room than drop the answer. */
        fcntl(pipe_fd[0], F_SETFL, fcntl(pipe_fd[0], F_GETFL) | O_NONBLOCK);
    }
    if (!wl_event_loop_add_fd(loop, pipe_fd[0], WL_EVENT_READABLE, on_readable, NULL))
        return false;
    pipe_loop = loop;
    return true;
}

bool bgjob_run(struct wl_event_loop *loop,
               void (*work)(void *data), void (*done)(void *data), void *data) {
    if (!loop || !work || !done || !pipe_ready(loop)) return false;
    struct bgjob *job = malloc(sizeof(*job));
    if (!job) return false;
    *job = (struct bgjob){ .work = work, .done = done, .data = data };

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    int rc = pthread_create(&t, &attr, worker, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(job);
        return false;
    }
    return true;
}
