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

#include "session.h"
#include <limits.h>
#include "server.h"
#include "view.h"
#include "physics.h"
#include "launched.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/xwayland.h>
#include <wlr/util/log.h>

#define SESSION_MAX_ENTRIES 64
#define SESSION_LINE_MAX    2048
/* What server_spawn runs a command through, and so the argv a launched
 * application's line is written as. */
#define SESSION_SHELL       "/bin/sh"
/* One write every few seconds at most. The file is tiny, but the point is to
 * avoid touching the disk on every frame while a window is being dragged. */
#define SESSION_SAVE_PERIOD_SEC 3.0

struct PendingEntry {
    char argv_key[SESSION_LINE_MAX]; /* tab-joined argv, as written to the file */
    int  desktop;
    int  claimed;
};

struct FwmSessionState {
    struct PendingEntry pending[SESSION_MAX_ENTRIES];
    int   pending_count;
    char  last_written[SESSION_MAX_ENTRIES * 128];
    double last_save_time;
};

/* ── helpers ─────────────────────────────────────────────────────────── */

static void session_path(char *buf, size_t cap) {
    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    if (state && state[0]) snprintf(buf, cap, "%s/fwm/session", state);
    else if (home)         snprintf(buf, cap, "%s/.local/state/fwm/session", home);
    else                   snprintf(buf, cap, ".fwm-session");
}

static void mkdir_parents(const char *file) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", file);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = '\0';
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(dir, 0755);
        *p = '/';
    }
    mkdir(dir, 0755);
}

/* /proc/<pid>/cmdline is a NUL-separated argv. Join it with tabs, which is
 * what the state file stores and what pending entries are matched on. Returns
 * 0 when the process is gone or the cmdline is unusable. */
static int pid_argv_key(pid_t pid, char *out, size_t cap) {
    if (pid <= 0) return 0;

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;

    char raw[SESSION_LINE_MAX];
    size_t n = fread(raw, 1, sizeof(raw) - 1, f);
    fclose(f);
    if (n == 0) return 0;
    raw[n] = '\0';

    size_t used = 0;
    for (size_t i = 0; i < n; ) {
        size_t len = strlen(raw + i);
        if (len == 0) { i++; continue; }
        /* A tab inside an argument would corrupt the line on the way back in;
         * such an argument is vanishingly rare and not worth a quoting
         * scheme, so the entry is simply dropped. */
        if (strchr(raw + i, '\t')) return 0;
        int w = snprintf(out + used, cap - used, "%s%s", used ? "\t" : "", raw + i);
        if (w < 0 || (size_t)w >= cap - used) return 0;
        used += (size_t)w;
        i += len + 1;
    }
    return used > 0;
}

static struct FwmSessionState *state_of(struct FwmServer *server) {
    if (!server->session_state) {
        server->session_state = calloc(1, sizeof(struct FwmSessionState));
    }
    return (struct FwmSessionState *)server->session_state;
}

/* ── saving ──────────────────────────────────────────────────────────── */

/* Never record fwm itself.
 *
 * A nested fwm — the way every change to this compositor is tested — is an
 * ordinary client of the outer one, so it lands in the snapshot like any other
 * window. The next start then launches a compositor inside the compositor,
 * which saves ITS session, which launches another... Each generation is only
 * found by looking at the process tree, and by then there are thirty of them.
 * The state file this wrote is also read by the user's real session, so the
 * fork chain outlives the test run that created it.
 *
 * By BASENAME, not by path. The two fwms involved are deliberately different
 * binaries — the installed one running the session, and the one under test in
 * build/ — so a path comparison catches neither writing the other down, which
 * is exactly the case that produced the chain. */
static int is_ourselves(const char *argv_key) {
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0) return 0;
    self[n] = '\0';

    const char *me = strrchr(self, '/');
    me = me ? me + 1 : self;

    size_t len = strcspn(argv_key, "\t");     /* argv[0] only */
    const char *them = argv_key;
    for (size_t i = 0; i < len; i++)
        if (argv_key[i] == '/') them = argv_key + i + 1;
    len -= (size_t)(them - argv_key);

    return len == strlen(me) && strncmp(them, me, len) == 0;
}

/* Never record a game.
 *
 * Coming back from a crash to a game starting itself up is not restoring a
 * session, it is a launcher, a shader cache and a minute of fans you did not
 * ask for — and a game is the most likely thing to have been running when the
 * crash came. Steam marks every game it starts with SteamAppId / SteamGameId
 * in its environment, which the game and anything it forks inherit, and the
 * client itself does not carry; so a window whose process has either is a
 * game. Steam itself is still restored. */
static int is_game(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/environ", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;

    char var[256];
    size_t n = 0;
    int game = 0, c;
    while (!game && (c = fgetc(f)) != EOF) {
        if (c != '\0') {
            if (n < sizeof(var) - 1) var[n++] = (char)c;
            continue;
        }
        var[n] = '\0';
        n = 0;
        if (strncmp(var, "SteamAppId=", 11) == 0 || strncmp(var, "SteamGameId=", 12) == 0)
            game = 1;
    }
    fclose(f);
    return game;
}

/* What the session writes down for a window, and what a relaunched window is
 * matched back on: the command fwm started its application with when there is
 * one (launched.h says why that is the one to keep), otherwise its process's
 * own argv. `ident` is the process the line stands for, which is what
 * duplicates are judged by.
 *
 * The command is looked for here too, not only when the window maps: Steam
 * keeps a dozen X windows that never map at all, and they have to be known
 * for its launch as well (build_snapshot says why). */
static int view_session_key(struct FwmView *view, char *out, size_t cap, pid_t *ident) {
    pid_t pid = view_pid(view);
    if (!pid_argv_key(pid, out, cap)) return 0;
    if (is_ourselves(out) || is_game(pid)) return 0;
    *ident = pid;

    if (!view->launch_cmd) {
        char cmd[LAUNCHED_CMD_MAX];
        pid_t lpid;
        if (launched_command(view->server, view, &lpid, cmd, sizeof(cmd))) {
            view->launch_cmd = strdup(cmd);
            view->launch_pid = lpid;
        }
    }

    const char *cmd = view->launch_cmd;
    if (cmd && !strchr(cmd, '\t') && !strchr(cmd, '\n')) {
        int w = snprintf(out, cap, "%s\t-c\t%s", SESSION_SHELL, cmd);
        if (w < 0 || (size_t)w >= cap) return pid_argv_key(pid, out, cap);
        *ident = view->launch_pid;
    }
    return 1;
}

/* Build the whole file contents. One line per distinct application: several
 * windows of one process (a browser, a terminal with two windows) must not
 * relaunch it several times, so entries are deduplicated by the process each
 * line stands for — for Steam, whose two windows come from two processes of
 * one launch, that is the launch.
 *
 * Only windows on screen are written. A window that was never shown is no
 * evidence of anything a person opened, and Steam's were worse than that: each
 * wrote down its own process, ./steamwebhelper and the client binary that only
 * runs under steam.sh. After a crash that binary started first, took Steam's
 * one-instance lock and died without its runtime, and the real Steam, started
 * after it, handed itself over to it and quit. A hidden window that came from
 * a launch still counts for the launch, though: it means the application is
 * running, only out of sight — in the tray, where Steam and Discord spend most
 * of their time. Those go after the windows, from the launches. */
static void build_snapshot(struct FwmServer *server, char *out, size_t cap) {
    out[0] = '\0';
    size_t used = 0;

    pid_t seen[SESSION_MAX_ENTRIES];
    int seen_count = 0;

    struct FwmView *view;
    wl_list_for_each(view, &server->views, link) {
        char key[SESSION_LINE_MAX];
        pid_t pid;
        if (!view_session_key(view, key, sizeof(key), &pid)) continue;

        bool launched = view->launch_cmd && pid == view->launch_pid;
        struct wlr_surface *surface = view_surface(view);
        if (!surface || !surface->mapped) {
            if (launched) launched_written(server, pid, -1);
            continue;
        }

        int dup = 0;
        for (int i = 0; i < seen_count; i++) if (seen[i] == pid) { dup = 1; break; }
        if (dup) continue;
        if (seen_count >= SESSION_MAX_ENTRIES) break;
        seen[seen_count++] = pid;

        PhysicsBody *b = physics_find_body(&server->physics, view->id);
        int desktop = b ? b->desktop_id
                        : (server->screen_width > 0 ? view->x / server->screen_width : 0);
        if (desktop < 0) desktop = 0;
        if (desktop > FWM_DESKTOPS - 1) desktop = FWM_DESKTOPS - 1;
        if (launched) launched_written(server, pid, desktop);

        int w = snprintf(out + used, cap - used, "%d\t%s\n", desktop, key);
        if (w < 0 || (size_t)w >= cap - used) break;
        used += (size_t)w;
    }

    struct LaunchedApp apps[SESSION_MAX_ENTRIES];
    int n = launched_running(server, apps, SESSION_MAX_ENTRIES);
    for (int i = 0; i < n && seen_count < SESSION_MAX_ENTRIES; i++) {
        int dup = 0;
        for (int j = 0; j < seen_count; j++) if (seen[j] == apps[i].pid) { dup = 1; break; }
        if (dup || strchr(apps[i].cmd, '\t') || strchr(apps[i].cmd, '\n')) continue;
        seen[seen_count++] = apps[i].pid;

        int w = snprintf(out + used, cap - used, "%d\t%s\t-c\t%s\n",
                         apps[i].desktop, SESSION_SHELL, apps[i].cmd);
        if (w < 0 || (size_t)w >= cap - used) break;
        used += (size_t)w;
    }
}

void session_maybe_save(struct FwmServer *server) {
    /* A -debug run's windows are not the session; the file belongs to the one
     * this was started beside. */
    if (server->debug) return;
    if (server->config.session.restore == SESSION_RESTORE_NEVER) return;

    struct FwmSessionState *st = state_of(server);
    if (!st) return;

    /* Rate-limit against the frame clock rather than a timer of its own. */
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double t = (double)now.tv_sec + (double)now.tv_nsec / 1e9;
    if (st->last_save_time != 0.0 && t - st->last_save_time < SESSION_SAVE_PERIOD_SEC) return;
    st->last_save_time = t;

    char snapshot[sizeof(st->last_written)];
    build_snapshot(server, snapshot, sizeof(snapshot));

    /* Comparing against the last write is what makes dragging a window between
     * desktops get picked up without needing every caller to flag it dirty. */
    if (strcmp(snapshot, st->last_written) == 0) return;

    char sp[512];
    session_path(sp, sizeof(sp));
    mkdir_parents(sp);

    FILE *f = fopen(sp, "w");
    if (!f) {
        wlr_log(WLR_ERROR, "cannot write session state to %s", sp);
        return;
    }
    fputs(snapshot, f);
    fclose(f);
    snprintf(st->last_written, sizeof(st->last_written), "%s", snapshot);
}

void session_save_now(struct FwmServer *server) {
    struct FwmSessionState *st = state_of(server);
    if (st) st->last_save_time = 0.0;
    session_maybe_save(server);
}

/* ── restoring ───────────────────────────────────────────────────────── */

/* Split a tab-joined argv key and exec it. No shell: the arguments came out of
 * /proc verbatim and must go back in verbatim. */
static void spawn_argv_key(const char *key) {
    char buf[SESSION_LINE_MAX];
    snprintf(buf, sizeof(buf), "%s", key);

    char *argv[64];
    int argc = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, "\t", &save);
         tok && argc < (int)(sizeof(argv) / sizeof(argv[0])) - 1;
         tok = strtok_r(NULL, "\t", &save)) {
        argv[argc++] = tok;
    }
    argv[argc] = NULL;
    if (argc == 0) return;

    pid_t pid = fork();
    if (pid == 0) {
        /* Child: double-fork to orphan the grandchild process */
        if (fork() == 0) {
            setsid();
            execvp(argv[0], argv);
            _exit(1);
        }
        _exit(0);
    } else if (pid > 0) {
        /* Bounded wait: the middle child calls _exit(0) immediately,
         * so this waitpid never blocks the event loop. */
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    } else {
        wlr_log(WLR_ERROR, "fwm: failed to fork process for session restore: %s", argv[0]);
    }
}

void session_autostart(struct FwmServer *server) {
    const StartupConfig *s = &server->config.startup;
    for (int i = 0; i < s->count; i++) {
        /* Through a shell, unlike session restore: these come from a config
         * file a person wrote, where "fwm-kbd --rest c0" and a pipe are both
         * reasonable things to type. Restore takes its argv from /proc and
         * must not let a shell near it. */
        char cmd[FWM_STARTUP_CMD_LEN + 8];
        snprintf(cmd, sizeof(cmd), "%s", s->cmd[i]);

        pid_t pid = fork();
        if (pid == 0) {
            if (fork() == 0) {
                setsid();
                execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
                _exit(1);
            }
            _exit(0);
        } else if (pid > 0) {
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
            wlr_log(WLR_INFO, "fwm: startup: %s", cmd);
        } else {
            wlr_log(WLR_ERROR, "fwm: failed to fork for startup: %s", cmd);
        }
    }
}

void session_restore(struct FwmServer *server) {
    if (server->config.session.restore == SESSION_RESTORE_NEVER) return;

    struct FwmSessionState *st = state_of(server);
    if (!st) return;

    char sp[512];
    session_path(sp, sizeof(sp));
    FILE *f = fopen(sp, "r");
    if (!f) return;

    char line[SESSION_LINE_MAX];
    while (fgets(line, sizeof(line), f) && st->pending_count < SESSION_MAX_ENTRIES) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (!len) continue;

        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';

        int desktop = atoi(line);
        if (desktop < 0) desktop = 0;
        if (desktop > FWM_DESKTOPS - 1) desktop = FWM_DESKTOPS - 1;

        struct PendingEntry *e = &st->pending[st->pending_count++];
        e->desktop = desktop;
        e->claimed = 0;
        snprintf(e->argv_key, sizeof(e->argv_key), "%s", tab + 1);

        /* A command fwm launched goes back through the same spawn, so the
         * relaunched application is a launch again: its windows find the
         * command (and the desktop) the same way the first ones did, and the
         * next snapshot writes the same line. */
        const char *prefix = SESSION_SHELL "\t-c\t";
        if (strncmp(e->argv_key, prefix, strlen(prefix)) == 0) {
            const char *cmd = e->argv_key + strlen(prefix);
            launched_note(server, server_spawn(cmd), desktop, cmd, false);
        } else {
            spawn_argv_key(e->argv_key);
        }
    }
    fclose(f);

    if (st->pending_count > 0)
        wlr_log(WLR_INFO, "session: relaunching %d application(s)", st->pending_count);
}

int session_claim_desktop(struct FwmServer *server, struct FwmView *view) {
    struct FwmSessionState *st = (struct FwmSessionState *)server->session_state;
    if (!st || st->pending_count == 0) return -1;

    char key[SESSION_LINE_MAX];
    pid_t ident;
    if (!view_session_key(view, key, sizeof(key), &ident)) return -1;

    for (int i = 0; i < st->pending_count; i++) {
        struct PendingEntry *e = &st->pending[i];
        if (e->claimed) continue;
        if (strcmp(e->argv_key, key) != 0) continue;
        e->claimed = 1;
        return e->desktop;
    }
    return -1;
}

/* ── the -debug desktop ──────────────────────────────────────────────── */

/* What a -debug run comes up with, and the reason the flag exists at all.
 *
 * A second fwm started from another TTY to try a build in shares a HOME with
 * the session you are still using, and the session note is the piece of that
 * HOME which reaches back out of this process: the debug run read it and
 * relaunched everything it listed — a second Steam, talking to the first one
 * over its own socket — then wrote its own windows over the note and deleted it
 * on the way out, so the real session had nothing left to come back to. Every
 * one of those is switched off (session_maybe_save, session_clear_on_clean_exit
 * and server_run's own branch), and [startup] with them: fwm-kbd and wlsunset
 * are exactly the kind of thing one does not want a second copy of on somebody
 * else's keyboard and screen.
 *
 * Which leaves an empty desktop, and an empty desktop is not much to test on.
 * So: a terminal on the first desktop, and a second on the next one with the
 * layout switched to tiling — one window under physics and one under the tree,
 * which is both halves of how fwm can hold a window, with no key pressed.
 *
 * The desktop each one lands on is written down against its pid rather than
 * left to the camera (launched.h): a terminal takes long enough to start that
 * the second one would otherwise open wherever you had wandered to. */
void session_debug_desktop(struct FwmServer *server) {
    const char *cmd = server_terminal_command(server);
    if (!cmd) return;   /* it has already said so, in the tray */

    /* Both modes are SET, not assumed. The first desktop is meant to be the
     * loose half of the demonstration, and it is only loose by default: a
     * config with `[tiling] default = true` (or `remember` carrying yesterday's
     * choice over) had already tiled all ten before we got here, so the debug
     * run came up tiled on both desktops and showed the same half twice. What
     * this function puts on screen is its own business, not the config's. */
    server_set_desktop_mode(server, 0, DESKTOP_MODE_PHYSICS);
    launched_note(server, server_spawn(cmd), 0, cmd, false);

    /* Tiling before the window rather than after it, so the second terminal is
     * a tile from the moment it maps instead of a floating window the layout
     * takes hold of a frame later. */
    server_set_desktop_mode(server, 1, DESKTOP_MODE_TILING);
    launched_note(server, server_spawn(cmd), 1, cmd, false);

    wlr_log(WLR_INFO, "fwm -debug: no session restore, no startup commands, "
                      "two terminals (desktop 1 physics, desktop 2 tiling)");
}

/* Called only on the way out of a NORMAL shutdown — a crash never reaches
 * server_destroy. Removing the file here is what lets the next start tell the
 * two apart: a state file that survived means the last run died. */
void session_clear_on_clean_exit(struct FwmServer *server) {
    /* And it must not take the real session's note with it when it goes: the
     * file surviving IS the evidence that a run died, and a debug run exiting
     * cleanly is no evidence about the session next door. */
    if (server->debug) return;
    if (server->restarting) return;
    if (server->config.session.restore == SESSION_RESTORE_ALWAYS) return;

    char sp[512];
    session_path(sp, sizeof(sp));
    unlink(sp);
}

void session_finish(struct FwmServer *server) {
    free(server->session_state);
    server->session_state = NULL;
}
