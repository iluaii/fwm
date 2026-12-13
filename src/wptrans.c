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

#include "wptrans.h"

#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>

#include <wlr/render/egl.h>
#include <wlr/render/gles2.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

#include "server.h"
#include "snapshot.h"
#include "wallpaper.h"

static const char vert_src[] =
    "attribute vec2 pos;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_uv = pos * 0.5 + 0.5;\n"
    "  gl_Position = vec4(pos, 0.0, 1.0);\n"
    "}\n";

/* v_uv has 0 at the TOP, as blur.c explains: an FBO on a wlroots buffer and a
 * texture of one agree on row order, so nothing here flips. Distances are
 * measured in `P`, the same point with x stretched by the aspect, so a ring is
 * round on a wide screen. highp throughout: mediump is fp16 on the RX 570, and
 * a hash of a pixel coordinate in fp16 is a pattern, not noise. */
static const char frag_src[] =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D uOld;\n"
    "uniform sampler2D uNew;\n"
    "uniform vec2 uRes;\n"
    "uniform float uT;\n"
    "uniform float uMode;\n"
    "uniform vec2 uOrigin;\n"
    "uniform vec3 uAccent;\n"
    "uniform float uSeed;\n"
    "const float PI = 3.14159265;\n"
    "float A;\n"
    "float hash(vec2 p) {\n"
    "  p = fract(p * vec2(123.34, 456.21) + uSeed);\n"
    "  p += dot(p, p + 45.32);\n"
    "  return fract(p.x * p.y);\n"
    "}\n"
    "float noise(vec2 p) {\n"
    "  vec2 i = floor(p), f = fract(p);\n"
    "  vec2 u = f * f * (3.0 - 2.0 * f);\n"
    "  float a = hash(i), b = hash(i + vec2(1.0, 0.0));\n"
    "  float c = hash(i + vec2(0.0, 1.0)), d = hash(i + vec2(1.0, 1.0));\n"
    "  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);\n"
    "}\n"
    "float fbm(vec2 p) {\n"
    "  float v = 0.0, a = 0.5;\n"
    "  for (int i = 0; i < 5; i++) { v += a * noise(p); p = p * 2.03 + vec2(1.7, 9.2); a *= 0.5; }\n"
    "  return v;\n"
    "}\n"
    "float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }\n"
    "vec3 O(vec2 uv) { return texture2D(uOld, clamp(uv, 0.0, 1.0)).rgb; }\n"
    "vec3 N(vec2 uv) { return texture2D(uNew, clamp(uv, 0.0, 1.0)).rgb; }\n"
    "vec2 toUv(vec2 p) { return vec2(p.x / A, p.y); }\n"
    "float ease(float t) {\n"
    "  return t < 0.5 ? 4.0 * t * t * t : 1.0 - pow(-2.0 * t + 2.0, 3.0) * 0.5;\n"
    "}\n"
    /* A wave runs out from the origin; behind it is the new picture, and the
     * front bends both, splits the colours and glows in the new image's own
     * colours, warmed toward the accent. */
    "vec3 ripple(vec2 uv, vec2 P, vec2 Or, float maxR, float t) {\n"
    "  float r = ease(t) * (maxR + 0.15);\n"
    "  vec2 dv = P - Or; float d = length(dv);\n"
    "  vec2 dir = d > 1e-4 ? dv / d : vec2(0.0);\n"
    "  float band = d - r;\n"
    "  float ring = exp(-band * band * 90.0);\n"
    "  vec2 off = toUv(dir * sin(band * 55.0) * 0.035 * (1.0 - t) * ring);\n"
    "  float m = 1.0 - smoothstep(-0.04, 0.02, band);\n"
    "  vec3 nc = vec3(N(uv + off * 1.3).r, N(uv + off).g, N(uv + off * 0.7).b);\n"
    "  vec3 c = mix(O(uv + off), nc, m);\n"
    "  float behind = max(r - d, 0.0);\n"
    "  c *= 1.0 + sin(behind * 42.0) * exp(-behind * 5.0) * (1.0 - t) * 0.12 * m;\n"
    "  vec3 edge = mix(uAccent, N(uv) * 1.5 + 0.1, 0.45);\n"
    "  c += edge * exp(-band * band * 900.0) * (1.0 - 0.7 * t);\n"
    "  return c;\n"
    "}\n"
    /* The old picture burns away along noise, charring ahead of the flame;
     * the embers are the accent heated toward white, with sparks. */
    "vec3 burn(vec2 uv, vec2 P, vec2 Or, float maxR, float t) {\n"
    "  float n = fbm(P * 3.2 + uSeed * 7.0);\n"
    "  float k = n * 0.7 + 0.3 * clamp(length(P - Or) / maxR, 0.0, 1.0);\n"
    "  float x = (mix(0.08, 1.12, t) - k) / 0.07;\n"
    "  float charr = smoothstep(-2.5, 0.0, x) * step(x, 0.0);\n"
    "  vec3 oc = O(uv) * (1.0 - 0.85 * charr);\n"
    "  float a = clamp(x, 0.0, 1.0);\n"
    "  vec3 c = mix(oc, N(uv), smoothstep(0.35, 1.0, a));\n"
    "  vec3 hot = mix(uAccent, vec3(1.0, 0.82, 0.55), 0.35);\n"
    "  float g = a * (1.0 - a) * 4.0;\n"
    "  c = mix(c, hot, g * 0.75) + hot * g * 0.35 + hot * 0.3 * charr * charr;\n"
    "  float sp = step(0.985, hash(floor(uv * uRes / 3.0) + floor(t * 30.0)));\n"
    "  c = mix(c, vec3(1.0, 0.95, 0.85), sp * g);\n"
    "  return c;\n"
    "}\n"
    /* Like a print in the developer: the new picture comes up from its own
     * highlights down to its shadows, while the old one drains to grey. The
     * order is the image's own, so no two wallpapers develop alike. */
    "vec3 develop(vec2 uv, vec2 P, float t) {\n"
    "  vec3 nc = N(uv), oc = O(uv);\n"
    "  float k = 1.0 - luma(nc) + (noise(P * 40.0) - 0.5) * 0.08;\n"
    "  float m = smoothstep(k - 0.18, k + 0.02, mix(-0.25, 1.25, t));\n"
    "  float od = smoothstep(0.0, 0.7, t);\n"
    "  vec3 og = mix(oc, vec3(luma(oc)), od * 0.8) * (1.0 - 0.6 * od);\n"
    "  vec3 c = mix(og, nc, m);\n"
    "  float glow = m * (1.0 - m) * 4.0;\n"
    "  c = mix(c, mix(nc, uAccent, 0.35) * 1.25, glow * 0.35);\n"
    "  float s = sin(PI * t);\n"
    "  c *= 1.0 + 0.12 * s * s * s * s;\n"
    "  return c;\n"
    "}\n"
    /* Cells of a Voronoi mosaic, jittered per seed. */
    "void vor(vec2 p, float sc, out vec2 cen, out float edge, out vec2 id) {\n"
    "  vec2 g = p * sc; vec2 ip = floor(g), fp = fract(g);\n"
    "  float d1 = 8.0, d2 = 8.0; vec2 bc = vec2(0.0); id = vec2(0.0);\n"
    "  for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {\n"
    "    vec2 o = vec2(float(i), float(j));\n"
    "    vec2 h = vec2(hash(ip + o), hash(ip + o + 17.3));\n"
    "    vec2 c = o + 0.15 + 0.7 * h - fp;\n"
    "    float d = dot(c, c);\n"
    "    if (d < d1) { d2 = d1; d1 = d; bc = c; id = ip + o; }\n"
    "    else if (d < d2) { d2 = d; }\n"
    "  }\n"
    "  cen = (g + bc) / sc; edge = sqrt(d2) - sqrt(d1);\n"
    "}\n"
    /* The old picture breaks into shards that turn over, one after another
     * outward from the origin, with the new one on their backs; the seams
     * light up in the accent while they move. */
    "vec3 shatter(vec2 uv, vec2 P, vec2 Or, float maxR, float t) {\n"
    "  const float sc = 7.0;\n"
    "  vec2 cen, id; float e;\n"
    "  vor(P, sc, cen, e, id);\n"
    "  float delay = clamp(length(cen - Or) / maxR, 0.0, 1.0) * 0.55 + hash(id + 3.1) * 0.15;\n"
    "  float lt = clamp((t - delay) / 0.3, 0.0, 1.0);\n"
    "  float s = cos(ease(lt) * PI);\n"
    "  float sx = max(abs(s), 0.02);\n"
    "  vec2 q = P - cen;\n"
    "  if (hash(id + 9.7) > 0.5) q.y /= sx; else q.x /= sx;\n"
    "  q += cen;\n"
    "  vec2 cen2, id2; float e2;\n"
    "  vor(q, sc, cen2, e2, id2);\n"
    "  float moving = lt * (1.0 - lt) * 4.0;\n"
    "  if (length(id2 - id) > 0.5)\n"
    "    return mix(O(uv), N(uv), lt) * 0.35 + uAccent * 0.05;\n"
    "  vec3 face = s > 0.0 ? O(toUv(q)) : N(toUv(q));\n"
    "  vec3 c = face * (0.7 + 0.3 * sx);\n"
    "  c += uAccent * (1.0 - smoothstep(0.0, 0.06, e2)) * moving * 1.1;\n"
    "  c += vec3(pow(1.0 - sx, 6.0) * 0.35) * moving;\n"
    "  return c;\n"
    "}\n"
    /* A whirlpool at the origin twists the old picture in and unwinds the
     * new one out; the eye darkens and an accent ring rides the current. */
    "vec3 vortex(vec2 uv, vec2 P, vec2 Or, float maxR, float t) {\n"
    "  vec2 dv = P - Or; float d = length(dv);\n"
    "  float fall = clamp(1.0 - d / (maxR * 0.9), 0.0, 1.0);\n"
    "  float st = sin(PI * t);\n"
    "  float ang = st * st * 7.0 * fall * fall;\n"
    "  float zoom = 1.0 + 0.35 * st * fall;\n"
    "  float cs = cos(ang), sn = sin(ang);\n"
    "  vec2 r = vec2(cs * dv.x - sn * dv.y, sn * dv.x + cs * dv.y) / zoom + Or;\n"
    "  float m = smoothstep(0.3, 0.7, t + fall * 0.25 - 0.125);\n"
    "  vec3 c = mix(O(toUv(r)), N(toUv(r)), m);\n"
    "  c *= 1.0 - 0.45 * st * fall * fall;\n"
    "  float rr = (fall - 0.6) * 7.0;\n"
    "  c += uAccent * 0.4 * st * exp(-rr * rr) * (0.6 + 0.4 * sin(ang * 3.0));\n"
    "  return c;\n"
    "}\n"
    /* The signal breaks up: bands of the screen tear sideways and swap over
     * one by one, the channels split, and blocks flash in the accent. */
    "vec3 glitch(vec2 uv, float t) {\n"
    "  float st = floor(t * 24.0);\n"
    "  float inten = sin(PI * t); inten *= inten;\n"
    "  float bh = mix(0.02, 0.12, hash(vec2(floor(uv.y * 14.0), st)));\n"
    "  float band = floor(uv.y / bh);\n"
    "  float which = step(hash(vec2(band, 7.7)) * 0.8 + 0.1, t);\n"
    "  float shift = (hash(vec2(band, st + 3.0)) - 0.5) * 0.25 * inten\n"
    "              * step(0.55, hash(vec2(band, st + 11.0)));\n"
    "  vec2 su = vec2(uv.x + shift, uv.y);\n"
    "  vec2 ca = vec2(0.012 * inten, 0.0);\n"
    "  vec3 oc = vec3(O(su + ca).r, O(su).g, O(su - ca).b);\n"
    "  vec3 nc = vec3(N(su + ca).r, N(su).g, N(su - ca).b);\n"
    "  vec3 c = mix(oc, nc, which);\n"
    "  float bt = step(0.93, hash(floor(uv * vec2(24.0, 14.0)) + st)) * inten;\n"
    "  c = mix(c, uAccent * (luma(c) * 2.2 + 0.1), bt * 0.85);\n"
    "  c *= 1.0 - 0.12 * inten * step(0.5, fract(uv.y * uRes.y * 0.5));\n"
    "  return c;\n"
    "}\n"
    "void main() {\n"
    "  A = uRes.x / uRes.y;\n"
    "  vec2 uv = v_uv;\n"
    "  vec2 P = vec2(uv.x * A, uv.y);\n"
    "  vec2 Or = vec2(uOrigin.x * A, uOrigin.y);\n"
    "  float maxR = max(max(length(Or), length(Or - vec2(A, 0.0))),\n"
    "                   max(length(Or - vec2(0.0, 1.0)), length(Or - vec2(A, 1.0))));\n"
    "  float t = clamp(uT, 0.0, 1.0);\n"
    "  vec3 c;\n"
    "  if (uMode < 2.5)      c = ripple(uv, P, Or, maxR, t);\n"
    "  else if (uMode < 3.5) c = burn(uv, P, Or, maxR, t);\n"
    "  else if (uMode < 4.5) c = develop(uv, P, t);\n"
    "  else if (uMode < 5.5) c = shatter(uv, P, Or, maxR, t);\n"
    "  else if (uMode < 6.5) c = vortex(uv, P, Or, maxR, t);\n"
    "  else                  c = glitch(uv, t);\n"
    "  gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

static struct {
    GLuint id;
    GLint u_old, u_new, u_res, u_t, u_mode, u_origin, u_accent, u_seed;
    bool tried, ok;
    struct wlr_renderer *owner;
} prog;

struct FwmWpTrans {
    FwmServer *server;
    struct wlr_scene_buffer *node;
    struct wlr_buffer *pic[2];          /* 0 the outgoing set, 1 the incoming */
    struct wlr_texture *pic_tex[2];
    struct wlr_buffer *out[2];
    int next;
    int w, h;
    int effect;
    double t, ms;
    float origin[2];
    float accent[3];
    float seed;
    bool composed;
};

static int last_effect;

/* A generator of our own: rand() is seeded by nobody at all unless a video
 * wallpaper happened to be played, and then every session would draw the same
 * sequence of effects. */
static unsigned rnd(void) {
    static unsigned x;
    if (!x) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        x = (unsigned)(ts.tv_nsec ^ (ts.tv_sec * 2654435761u)) | 1u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

int wptrans_resolve(int configured) {
    if (configured != WALLPAPER_TRANSITION_RANDOM) return configured;
    int first = WALLPAPER_TRANSITION_RIPPLE;
    int n = WALLPAPER_TRANSITION_COUNT - first;
    int e = first + (int)(rnd() % (unsigned)n);
    if (e == last_effect) e = first + (e - first + 1 + (int)(rnd() % (unsigned)(n - 1))) % n;
    last_effect = e;
    return e;
}

struct egl_save {
    EGLDisplay display;
    EGLContext context;
    EGLSurface draw, read;
};

/* Fourth copy of this in the tree, for blur.c's reason: each GLES2 file stands
 * on its own. */
static bool egl_enter(struct wlr_renderer *renderer, struct egl_save *save) {
    struct wlr_egl *egl = wlr_gles2_renderer_get_egl(renderer);
    if (!egl) return false;
    EGLDisplay dpy = wlr_egl_get_display(egl);
    EGLContext ctx = wlr_egl_get_context(egl);
    if (dpy == EGL_NO_DISPLAY || ctx == EGL_NO_CONTEXT) return false;
    save->display = eglGetCurrentDisplay();
    save->context = eglGetCurrentContext();
    save->draw    = eglGetCurrentSurface(EGL_DRAW);
    save->read    = eglGetCurrentSurface(EGL_READ);
    return eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) == EGL_TRUE;
}

static void egl_leave(struct wlr_renderer *renderer, const struct egl_save *save) {
    if (save->display == EGL_NO_DISPLAY) {
        struct wlr_egl *egl = wlr_gles2_renderer_get_egl(renderer);
        eglMakeCurrent(wlr_egl_get_display(egl), EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        return;
    }
    eglMakeCurrent(save->display, save->draw, save->read, save->context);
}

static GLuint compile(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(sh, sizeof log, NULL, log);
        wlr_log(WLR_ERROR, "wallpaper transition: %s shader: %s",
                type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

/* Built in place, on the compositor's thread, the first time one is wanted.
 * Small enough that this is a few ms warm from Mesa's cache; the solar
 * system's three cold seconds are what earned space_gl.c its build thread. */
static bool program_ready(struct wlr_renderer *renderer) {
    if (prog.owner != renderer) {
        prog.id = 0;
        prog.tried = prog.ok = false;
        prog.owner = renderer;
    }
    if (prog.ok) return true;
    if (prog.tried) return false;
    prog.tried = true;

    GLuint vs = compile(GL_VERTEX_SHADER, vert_src);
    GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, frag_src) : 0;
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        return false;
    }
    GLuint id = glCreateProgram();
    glAttachShader(id, vs);
    glAttachShader(id, fs);
    glBindAttribLocation(id, 0, "pos");
    glLinkProgram(id);
    glDetachShader(id, vs);
    glDetachShader(id, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(id, sizeof log, NULL, log);
        wlr_log(WLR_ERROR, "wallpaper transition: shader would not link: %s", log);
        glDeleteProgram(id);
        return false;
    }
    prog.id       = id;
    prog.u_old    = glGetUniformLocation(id, "uOld");
    prog.u_new    = glGetUniformLocation(id, "uNew");
    prog.u_res    = glGetUniformLocation(id, "uRes");
    prog.u_t      = glGetUniformLocation(id, "uT");
    prog.u_mode   = glGetUniformLocation(id, "uMode");
    prog.u_origin = glGetUniformLocation(id, "uOrigin");
    prog.u_accent = glGetUniformLocation(id, "uAccent");
    prog.u_seed   = glGetUniformLocation(id, "uSeed");
    prog.ok = true;
    return true;
}

/* Clicks go through to the desktop. */
static bool declines_input(struct wlr_scene_buffer *buffer, double *sx, double *sy) {
    (void)buffer; (void)sx; (void)sy;
    return false;
}

FwmWpTrans *wptrans_create(FwmServer *server, struct wlr_scene_tree *parent,
                           int w, int h, int effect, double ms,
                           double ox, double oy, const double accent[3]) {
    if (!server || !parent || w <= 0 || h <= 0 || ms <= 0.0) return NULL;
    struct wlr_renderer *r = server->wlr_renderer;
    if (!r || !wlr_renderer_is_gles2(r)) return NULL;
    if (effect < WALLPAPER_TRANSITION_RIPPLE || effect >= WALLPAPER_TRANSITION_COUNT)
        return NULL;

    FwmWpTrans *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->server = server;
    t->w = w;
    t->h = h;
    t->effect = effect;
    t->ms = ms;
    t->origin[0] = (float)(ox / w);
    t->origin[1] = (float)(oy / h);
    for (int i = 0; i < 3; i++) t->accent[i] = (float)accent[i];
    t->seed = (float)(rnd() % 1000) / 1000.0f;

    for (int i = 0; i < 2; i++) {
        t->pic[i] = snapshot_alloc(server, w, h);
        t->out[i] = snapshot_alloc(server, w, h);
        if (!t->pic[i] || !t->out[i]) goto fail;
        t->pic_tex[i] = wlr_texture_from_buffer(r, t->pic[i]);
        if (!t->pic_tex[i] || !wlr_texture_is_gles2(t->pic_tex[i])) goto fail;
        struct wlr_gles2_texture_attribs at = {0};
        wlr_gles2_texture_get_attribs(t->pic_tex[i], &at);
        /* An external-only import cannot be sampled by a sampler2D. */
        if (at.target != GL_TEXTURE_2D) goto fail;
    }
    /* Not shown until the first frame is drawn: an unwritten buffer is
     * whatever the allocator last held. */
    t->node = wlr_scene_buffer_create(parent, NULL);
    if (!t->node) goto fail;
    t->node->point_accepts_input = declines_input;
    return t;

fail:
    wptrans_destroy(t);
    return NULL;
}

void wptrans_place(FwmWpTrans *t, int x, int y) {
    if (t && t->node) wlr_scene_node_set_position(&t->node->node, x, y);
}

static void bind_tex(struct wlr_texture *tex, GLenum unit) {
    struct wlr_gles2_texture_attribs at = {0};
    wlr_gles2_texture_get_attribs(tex, &at);
    glActiveTexture(unit);
    glBindTexture(GL_TEXTURE_2D, at.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static bool draw(FwmWpTrans *t, struct wlr_buffer *dst, float progress) {
    struct wlr_renderer *r = t->server->wlr_renderer;
    struct egl_save save;
    if (!egl_enter(r, &save)) return false;
    bool ok = false;
    if (!program_ready(r)) goto out;
    GLuint fbo = wlr_gles2_renderer_get_buffer_fbo(r, dst);
    if (!fbo) goto out;

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, dst->width, dst->height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);   /* every pixel written, opaque */

    glUseProgram(prog.id);
    bind_tex(t->pic_tex[0], GL_TEXTURE0);
    bind_tex(t->pic_tex[1], GL_TEXTURE1);
    glUniform1i(prog.u_old, 0);
    glUniform1i(prog.u_new, 1);
    glUniform2f(prog.u_res, (GLfloat)dst->width, (GLfloat)dst->height);
    glUniform1f(prog.u_t, progress);
    glUniform1f(prog.u_mode, (GLfloat)t->effect);
    glUniform2f(prog.u_origin, t->origin[0], t->origin[1]);
    glUniform3f(prog.u_accent, t->accent[0], t->accent[1], t->accent[2]);
    glUniform1f(prog.u_seed, t->seed);

    static const GLfloat quad[8] = { -1.0f, -1.0f,  1.0f, -1.0f,  -1.0f, 1.0f,  1.0f, 1.0f };
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    ok = true;
out:
    egl_leave(r, &save);
    return ok;
}

int wptrans_frame(FwmWpTrans *t, struct FwmWallpaper *from, struct FwmWallpaper *to,
                  double dt) {
    if (!t) return -1;
    struct wlr_renderer *r = t->server->wlr_renderer;

    /* Pictures of both sets: once, unless one of them is a playing video,
     * which would otherwise stand still for the length of the effect. */
    bool live = wallpaper_playing(from) || wallpaper_playing(to);
    if (!t->composed || live) {
        if (!wallpaper_compose(from, r, t->pic[0])) return -1;
        if (!wallpaper_compose(to, r, t->pic[1])) return -1;
        t->composed = true;
    }

    /* One 60 Hz frame at most: the loop idles at 200 ms, and the first frame
     * after that would otherwise carry the whole gap. */
    if (dt > 1.0 / 60.0) dt = 1.0 / 60.0;
    if (dt < 0.0) dt = 0.0;
    t->t += dt * 1000.0 / t->ms;
    if (t->t >= 1.0) return 0;

    struct wlr_buffer *target = t->out[t->next];
    if (!draw(t, target, (float)t->t)) return -1;
    wlr_scene_buffer_set_buffer_with_damage(t->node, target, NULL);
    wlr_scene_buffer_set_dest_size(t->node, t->w, t->h);
    t->next ^= 1;
    return 1;
}

void wptrans_destroy(FwmWpTrans *t) {
    if (!t) return;
    if (t->node) wlr_scene_node_destroy(&t->node->node);
    for (int i = 0; i < 2; i++) {
        if (t->pic_tex[i]) wlr_texture_destroy(t->pic_tex[i]);
        if (t->pic[i]) wlr_buffer_drop(t->pic[i]);
        if (t->out[i]) wlr_buffer_drop(t->out[i]);
    }
    free(t);
}

void wptrans_gl_finish(void) {
    /* Forgotten, not deleted: the context it lived in is going or gone. */
    prog.id = 0;
    prog.tried = prog.ok = false;
    prog.owner = NULL;
}
