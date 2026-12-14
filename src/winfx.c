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

#include "winfx.h"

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

#include "config.h"
#include "rotate.h"
#include "server.h"
#include "snapshot.h"

static const char vert_src[] =
    "attribute vec2 pos;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_uv = pos * 0.5 + 0.5;\n"
    "  gl_Position = vec4(pos, 0.0, 1.0);\n"
    "}\n";

/* Every effect is written as the window GOING: uT is 0 for the whole window
 * and 1 for nothing left. An opening window runs the same effect backwards, so
 * each one is a pair — burnt away / forged out of embers, drained / developed,
 * and so on — without a second shader to keep in step.
 *
 * v_uv has 0 at the top (an FBO on a wlroots buffer and a texture of one agree
 * on row order). `wp` is the window's own pixel, `P` the same divided by the
 * shorter side, so noise and rings are round on any window. The picture is
 * premultiplied and so is what comes out; anything added on top is scaled by
 * the alpha it lands on and clamped to it. highp for wptrans.c's reason: a
 * hash of a pixel coordinate in fp16 is a pattern, not noise. */
static const char frag_src[] =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D uWin;\n"
    "uniform vec2 uRes;\n"
    "uniform vec2 uSize;\n"
    "uniform float uMargin;\n"
    "uniform float uT;\n"
    "uniform float uMode;\n"
    "uniform vec3 uAccent;\n"
    "uniform float uSeed;\n"
    "const float PI = 3.14159265;\n"
    "float S;\n"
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
    /* The window at a window pixel; nothing outside it, not its edge smeared. */
    "vec4 W(vec2 wp) {\n"
    "  vec2 u = wp / uSize;\n"
    "  if (u.x < 0.0 || u.y < 0.0 || u.x > 1.0 || u.y > 1.0) return vec4(0.0);\n"
    "  return texture2D(uWin, u);\n"
    "}\n"
    "vec4 glow(vec4 c, vec3 col, float k) {\n"
    "  c.rgb += col * k * c.a;\n"
    "  c.rgb = min(c.rgb, vec3(c.a));\n"
    "  return c;\n"
    "}\n"
    /* Burnt away along noise from the edges in, charring ahead of the flame;
     * the embers are the accent heated toward white. Backwards: the window is
     * forged out of a glowing outline that cools into the picture. */
    "vec4 burn(vec2 wp, vec2 P, float t) {\n"
    "  vec2 C = 0.5 * uSize / S;\n"
    "  float n = fbm(P * 3.0 + uSeed * 7.0);\n"
    "  float edge = 1.0 - clamp(length((P - C) / C) * 0.7071, 0.0, 1.0);\n"
    "  float k = n * 0.75 + edge * 0.35;\n"
    "  float x = (mix(-0.05, 1.15, t) - k) / 0.05;\n"
    "  if (x >= 1.0) return vec4(0.0);\n"
    "  vec4 c = W(wp);\n"
    "  float charr = smoothstep(-4.0, 0.0, x);\n"
    "  c.rgb *= 1.0 - 0.8 * charr;\n"
    "  vec3 hot = mix(uAccent, vec3(1.0, 0.85, 0.6), 0.4);\n"
    "  float g = smoothstep(-1.2, 0.3, x);\n"
    "  c = glow(c, hot, g * 1.6);\n"
    "  float sp = step(0.97, hash(floor(wp / 3.0) + floor(t * 40.0))) * g;\n"
    "  c = glow(c, vec3(1.0), sp);\n"
    "  return c * (1.0 - smoothstep(0.4, 1.0, x));\n"
    "}\n"
    /* Like a print in the developer: backwards, the window comes up from its
     * own highlights down to its shadows, each tone flaring in the accent as it
     * arrives; forwards it drains away shadows first. */
    "vec4 develop(vec2 wp, vec2 P, float t) {\n"
    "  vec4 c = W(wp);\n"
    "  if (c.a <= 0.0) return c;\n"
    "  vec3 s = c.rgb / c.a;\n"
    "  float k = 1.0 - luma(s) + (noise(P * 60.0) - 0.5) * 0.08;\n"
    "  float vis = smoothstep(k - 0.18, k + 0.02, mix(-0.25, 1.25, 1.0 - t));\n"
    "  float fl = vis * (1.0 - vis) * 4.0;\n"
    "  s = mix(s, vec3(luma(s)), t * 0.7);\n"
    "  s = mix(s, uAccent * 1.3, fl * 0.5);\n"
    "  return vec4(min(s, vec3(1.0)) * c.a * vis, c.a * vis);\n"
    "}\n"
    /* The signal breaks up: bands tear sideways and blink out one by one, the
     * channels split, blocks flash in the accent. */
    "vec4 glitch(vec2 wp, float t) {\n"
    "  vec2 u = wp / uSize;\n"
    "  float st = floor(t * 24.0);\n"
    "  float inten = sin(PI * min(t * 1.4, 1.0)); inten *= inten;\n"
    "  float bh = mix(0.03, 0.12, hash(vec2(floor(u.y * 14.0), st)));\n"
    "  float band = floor(u.y / bh);\n"
    "  float gone = step(hash(vec2(band, 7.7)) * 0.75 + 0.15, t);\n"
    "  float shift = (hash(vec2(band, st + 3.0)) - 0.5) * 0.3 * inten\n"
    "              * step(0.5, hash(vec2(band, st + 11.0)));\n"
    "  vec2 sp = wp + vec2(shift * uSize.x, 0.0);\n"
    "  vec2 ca = vec2(0.015 * inten * uSize.x, 0.0);\n"
    "  vec4 r = W(sp + ca), g = W(sp), b = W(sp - ca);\n"
    "  vec4 c = vec4(r.r, g.g, b.b, max(max(r.a, g.a), b.a));\n"
    "  float bt = step(0.92, hash(floor(u * vec2(20.0, 12.0)) + st)) * inten;\n"
    "  c.rgb = mix(c.rgb, uAccent * (luma(c.rgb) * 2.0 + 0.15) * c.a, bt * 0.85);\n"
    "  c.rgb *= 1.0 - 0.15 * inten * step(0.5, fract(wp.y * 0.5));\n"
    "  c.rgb = min(c.rgb, vec3(c.a));\n"
    "  return c * (1.0 - gone) * (1.0 - smoothstep(0.85, 1.0, t));\n"
    "}\n"
    /* Sucked into a whirlpool at its own centre — the middle turning faster
     * than the edges, the whole thing shrinking into the eye under an accent
     * ring. Backwards: it unwinds out of a point. */
    "vec4 vortex(vec2 wp, vec2 P, float t) {\n"
    "  vec2 C = 0.5 * uSize / S;\n"
    "  float R = length(C);\n"
    "  float e = t * t * (3.0 - 2.0 * t);\n"
    "  float sc = max(1.0 - 0.94 * e, 0.001);\n"
    "  vec2 q = (P - C) / sc;\n"
    "  float d = length(q) / R;\n"
    "  float ang = e * (2.0 + 7.0 * (1.0 - clamp(d, 0.0, 1.0)));\n"
    "  float cs = cos(ang), sn = sin(ang);\n"
    "  q = vec2(cs * q.x - sn * q.y, sn * q.x + cs * q.y);\n"
    "  vec4 c = W((q + C) * S);\n"
    "  c.rgb *= 1.0 - 0.5 * e * (1.0 - clamp(d, 0.0, 1.0));\n"
    "  c *= 1.0 - smoothstep(0.8, 1.0, t);\n"
    "  float rr = (length(P - C) - R * sc * 0.75) / (0.04 + 0.05 * sc);\n"
    "  float ring = exp(-rr * rr) * sin(PI * t) * 0.8;\n"
    "  c.rgb += uAccent * ring;\n"
    "  c.a = max(c.a, ring);\n"
    "  return vec4(min(c.rgb, vec3(c.a)), c.a);\n"
    "}\n"
    /* Blown away as dust, from the left edge across, each grain drifting up
     * and right and taking the accent as it goes. A grain's own pixel is found
     * by walking back along the drift once — exact for a grain that has not
     * started, and close enough for one already in flight that nobody can
     * tell which pixel of the picture it was. */
    "float dust_local(vec2 wp, float t) {\n"
    "  vec2 u = clamp(wp / uSize, 0.0, 1.0);\n"
    "  float delay = 0.55 * u.x + 0.25 * noise(wp / S * 4.0) + 0.2 * hash(floor(wp / 3.0));\n"
    "  return clamp((t * 1.6 - delay * 0.6) / 0.6, 0.0, 1.0);\n"
    "}\n"
    "vec4 dust(vec2 wp, float t) {\n"
    "  vec2 dir = vec2(0.55, -1.0) * uMargin * 1.8;\n"
    "  float l = dust_local(wp, t);\n"
    "  vec2 src = wp - dir * l * l;\n"
    "  l = dust_local(src, t);\n"
    "  vec2 jit = (vec2(hash(floor(src / 3.0) + 3.1), hash(floor(src / 3.0) + 7.9)) - 0.5) * uMargin;\n"
    "  src = wp - (dir + jit) * l * l;\n"
    "  l = dust_local(src, t);\n"
    "  vec4 c = W(src);\n"
    "  float keep = step(l * 1.05, hash(floor(src / 2.0) + 1.3) * 0.9 + 0.1);\n"
    "  c.rgb = mix(c.rgb, uAccent * c.a, l * 0.6);\n"
    "  c = glow(c, uAccent, l * (1.0 - l) * 2.0);\n"
    "  return c * mix(1.0, keep, step(0.001, l)) * (1.0 - l * l);\n"
    "}\n"
    "void main() {\n"
    "  vec2 px = vec2(v_uv.x, v_uv.y) * uRes;\n"
    "  vec2 wp = px - vec2(uMargin);\n"
    "  S = min(uSize.x, uSize.y);\n"
    "  vec2 P = wp / S;\n"
    "  float t = clamp(uT, 0.0, 1.0);\n"
    "  vec4 c;\n"
    "  if (uMode < 4.5)      c = burn(wp, P, t);\n"
    "  else if (uMode < 5.5) c = develop(wp, P, t);\n"
    "  else if (uMode < 6.5) c = glitch(wp, t);\n"
    "  else if (uMode < 7.5) c = vortex(wp, P, t);\n"
    "  else                  c = dust(wp, t);\n"
    "  gl_FragColor = clamp(c, 0.0, 1.0);\n"
    "}\n";

static struct {
    GLuint id;
    GLint u_win, u_res, u_size, u_margin, u_t, u_mode, u_accent, u_seed;
    bool tried, ok;
    struct wlr_renderer *owner;
} prog;

struct FwmWinFx {
    FwmServer *server;
    struct wlr_scene_buffer *node;
    struct wlr_buffer *pic;
    struct wlr_texture *pic_tex;
    struct wlr_buffer *out[2];
    int next;
    int w, h, margin;
    int effect;
    bool closing;
    float accent[3];
    float seed;
};

/* wptrans.c's generator, for wptrans.c's reason: rand() is seeded by nobody. */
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

int winfx_resolve(int configured, bool closing) {
    static int last[2];
    int first = WINDOW_FX_FIRST_SHADER;
    int n = WINDOW_FX_COUNT - first;
    int *prev = &last[closing ? 1 : 0];
    int e;
    if (configured == WINDOW_FX_CYCLE) {
        e = *prev >= first ? first + (*prev - first + 1) % n : first;
    } else if (configured == WINDOW_FX_RANDOM) {
        e = first + (int)(rnd() % (unsigned)n);
        if (e == *prev) e = first + (e - first + 1 + (int)(rnd() % (unsigned)(n - 1))) % n;
    } else {
        return configured;
    }
    *prev = e;
    return e;
}

struct egl_save {
    EGLDisplay display;
    EGLContext context;
    EGLSurface draw, read;
};

/* Fifth copy, blur.c's reason: each GLES2 file stands on its own. */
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
        wlr_log(WLR_ERROR, "window effect: %s shader: %s",
                type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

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
        wlr_log(WLR_ERROR, "window effect: shader would not link: %s", log);
        glDeleteProgram(id);
        return false;
    }
    prog.id       = id;
    prog.u_win    = glGetUniformLocation(id, "uWin");
    prog.u_res    = glGetUniformLocation(id, "uRes");
    prog.u_size   = glGetUniformLocation(id, "uSize");
    prog.u_margin = glGetUniformLocation(id, "uMargin");
    prog.u_t      = glGetUniformLocation(id, "uT");
    prog.u_mode   = glGetUniformLocation(id, "uMode");
    prog.u_accent = glGetUniformLocation(id, "uAccent");
    prog.u_seed   = glGetUniformLocation(id, "uSeed");
    prog.ok = true;
    return true;
}

/* A dying or unborn window takes no clicks: they belong to whatever is under. */
static bool declines_input(struct wlr_scene_buffer *buffer, double *sx, double *sy) {
    (void)buffer; (void)sx; (void)sy;
    return false;
}

/* Room for the dust to blow into and the glitch to tear into: a fraction of
 * the window, so a terminal's effect is not lost in a frame wider than it. */
static int margin_for(int w, int h) {
    int m = (int)lround((w < h ? w : h) * 0.12);
    if (m < 24) m = 24;
    if (m > 96) m = 96;
    return m;
}

FwmWinFx *winfx_create(FwmServer *server, struct wlr_scene_tree *parent,
                       int w, int h, int effect, bool closing, const double accent[3]) {
    if (!server || !parent || w <= 0 || h <= 0) return NULL;
    struct wlr_renderer *r = server->wlr_renderer;
    if (!r || !wlr_renderer_is_gles2(r)) return NULL;
    if (effect < WINDOW_FX_FIRST_SHADER || effect >= WINDOW_FX_COUNT) return NULL;

    FwmWinFx *fx = calloc(1, sizeof(*fx));
    if (!fx) return NULL;
    fx->server = server;
    fx->w = w;
    fx->h = h;
    fx->margin = margin_for(w, h);
    fx->effect = effect;
    fx->closing = closing;
    for (int i = 0; i < 3; i++) fx->accent[i] = (float)accent[i];
    fx->seed = (float)(rnd() % 1000) / 1000.0f;

    fx->pic = snapshot_alloc(server, w, h);
    if (!fx->pic) goto fail;
    fx->pic_tex = wlr_texture_from_buffer(r, fx->pic);
    if (!fx->pic_tex || !wlr_texture_is_gles2(fx->pic_tex)) goto fail;
    struct wlr_gles2_texture_attribs at = {0};
    wlr_gles2_texture_get_attribs(fx->pic_tex, &at);
    /* An external-only import cannot be sampled by a sampler2D. */
    if (at.target != GL_TEXTURE_2D) goto fail;
    for (int i = 0; i < 2; i++) {
        fx->out[i] = snapshot_alloc(server, w + 2 * fx->margin, h + 2 * fx->margin);
        if (!fx->out[i]) goto fail;
    }
    fx->node = wlr_scene_buffer_create(parent, NULL);
    if (!fx->node) goto fail;
    fx->node->point_accepts_input = declines_input;
    return fx;

fail:
    winfx_destroy(fx);
    return NULL;
}

struct wlr_buffer *winfx_picture(FwmWinFx *fx) { return fx ? fx->pic : NULL; }
int winfx_margin(const FwmWinFx *fx) { return fx ? fx->margin : 0; }
struct wlr_scene_buffer *winfx_node(FwmWinFx *fx) { return fx ? fx->node : NULL; }
int winfx_width(const FwmWinFx *fx) { return fx ? fx->w : 0; }
int winfx_height(const FwmWinFx *fx) { return fx ? fx->h : 0; }

bool winfx_picture_from(FwmWinFx *fx, struct wlr_texture *tex) {
    if (!fx || !tex) return false;
    /* rotate_blit at no angle is a straight copy, and it already knows both
     * texture targets a client buffer can arrive on. */
    return rotate_blit(fx->server->wlr_renderer, fx->pic, tex, fx->w, fx->h, 0.0);
}

static bool draw(FwmWinFx *fx, struct wlr_buffer *dst, float t) {
    struct wlr_renderer *r = fx->server->wlr_renderer;
    struct egl_save save;
    if (!egl_enter(r, &save)) return false;
    bool ok = false;
    if (!program_ready(r)) goto out;
    GLuint fbo = wlr_gles2_renderer_get_buffer_fbo(r, dst);
    if (!fbo) goto out;

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, dst->width, dst->height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);   /* every pixel written, the margin included */

    glUseProgram(prog.id);
    struct wlr_gles2_texture_attribs at = {0};
    wlr_gles2_texture_get_attribs(fx->pic_tex, &at);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, at.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUniform1i(prog.u_win, 0);
    glUniform2f(prog.u_res, (GLfloat)dst->width, (GLfloat)dst->height);
    glUniform2f(prog.u_size, (GLfloat)fx->w, (GLfloat)fx->h);
    glUniform1f(prog.u_margin, (GLfloat)fx->margin);
    glUniform1f(prog.u_t, t);
    glUniform1f(prog.u_mode, (GLfloat)fx->effect);
    glUniform3f(prog.u_accent, fx->accent[0], fx->accent[1], fx->accent[2]);
    glUniform1f(prog.u_seed, fx->seed);

    static const GLfloat quad[8] = { -1.0f, -1.0f,  1.0f, -1.0f,  -1.0f, 1.0f,  1.0f, 1.0f };
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(0);

    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    ok = true;
out:
    egl_leave(r, &save);
    return ok;
}

bool winfx_draw(FwmWinFx *fx, double progress) {
    if (!fx) return false;
    if (progress < 0.0) progress = 0.0;
    if (progress > 1.0) progress = 1.0;
    /* Opening is the same effect run backwards. */
    double t = fx->closing ? progress : 1.0 - progress;
    struct wlr_buffer *target = fx->out[fx->next];
    if (!draw(fx, target, (float)t)) return false;
    wlr_scene_buffer_set_buffer_with_damage(fx->node, target, NULL);
    wlr_scene_buffer_set_dest_size(fx->node, target->width, target->height);
    fx->next ^= 1;
    return true;
}

void winfx_destroy(FwmWinFx *fx) {
    if (!fx) return;
    if (fx->node) wlr_scene_node_destroy(&fx->node->node);
    if (fx->pic_tex) wlr_texture_destroy(fx->pic_tex);
    if (fx->pic) wlr_buffer_drop(fx->pic);
    for (int i = 0; i < 2; i++)
        if (fx->out[i]) wlr_buffer_drop(fx->out[i]);
    free(fx);
}

void winfx_gl_finish(void) {
    /* Forgotten, not deleted: the context it lived in is going or gone. */
    prog.id = 0;
    prog.tried = prog.ok = false;
    prog.owner = NULL;
}
