/*
 * gpu_hd.c - the high-definition frame buffer. Every drawing command that gpu.c carries out on
 * the PlayStation's 1024x512 VRAM is repeated here on a buffer `scale` times larger in each
 * direction, with 8 bits per color channel. Geometry keeps the same pixel convention as the
 * native rasteriser (a pixel is covered when its top-left corner is inside, top-left edge
 * rule), so the picture is the native one with finer edges and smoother shading. Texels come
 * from the native VRAM (the game's textures): each is magnified to scale x scale pixels.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_hd.h"
#include "gpu_tex.h"

int g_gpu_hd_scale;
static uint32_t *s_hd;
static size_t s_stride;           /* pixels per row */
static size_t s_origin;           /* index of native pixel (0, 0): the margin to its left is for widescreen */
static int s_extra;               /* native pixels added on each side of the scene area (widescreen) */
static int s_scene_x0, s_scene_x1 = -1;   /* the scene's drawing area (>= 256 wide), in native pixels */

void gpu_hd_set_mode(int scale, int extra)
{
    if (scale < 1) scale = 1;
    if (scale > 16) scale = 16;
    if (extra < 0) extra = 0;
    if (extra > 400) extra = 400;
    const int want = scale > 1 ? scale : 0;
    if (want == g_gpu_hd_scale && (!want || extra == s_extra)) return;
    free(s_hd);
    s_hd = NULL;
    g_gpu_hd_scale = 0;
    s_extra = 0;
    s_scene_x1 = -1;
    if (!want) return;
    s_hd = calloc((size_t)(VRAM_W + extra) * want * VRAM_H * want, sizeof *s_hd);
    if (!s_hd) { fprintf(stderr, "a2: no memory for the %dx picture\n", want); return; }
    s_stride = (size_t)(VRAM_W + extra) * want;
    s_origin = (size_t)extra * want;
    s_extra = extra;
    g_gpu_hd_scale = want;
}

void gpu_hd_set_scale(int scale) { gpu_hd_set_mode(scale, 0); }
int gpu_hd_scale(void) { return g_gpu_hd_scale ? g_gpu_hd_scale : 1; }
int gpu_hd_extra(void) { return g_gpu_hd_scale ? s_extra : 0; }
const uint32_t *gpu_hd_buffer(void) { return s_hd ? s_hd + s_origin : NULL; }
size_t gpu_hd_stride(void) { return s_stride; }

/* the drawing area, in native pixels, with the widescreen margins when it is the scene's */
static void bounds(int *x0, int *x1)
{
    *x0 = g_gpu.area_x0;
    *x1 = g_gpu.area_x1;
    if (s_extra && *x1 - *x0 + 1 >= 256) {
        *x0 -= s_extra;
        *x1 += s_extra;
        if (*x1 > VRAM_W - 1) *x1 = VRAM_W - 1;
    }
}

/* a new drawing environment: remember the scene's area, and blank its margins (they hold
 * whatever the VRAM mirror had there, nothing the game draws). */
void gpu_hd_env(void)
{
    if (!s_hd || !s_extra) return;
    if (g_gpu.area_x1 - g_gpu.area_x0 + 1 < 256) return;
    s_scene_x0 = g_gpu.area_x0;
    s_scene_x1 = g_gpu.area_x1;
    const int S = g_gpu_hd_scale;
    const int y1 = g_gpu.area_y0 + 240 > VRAM_H ? VRAM_H : g_gpu.area_y0 + 240;     /* the whole picture height */
    for (int y = g_gpu.area_y0 * S; y < y1 * S; ++y) {
        uint32_t *row = s_hd + (size_t)y * s_stride + s_origin;
        for (int x = -s_extra * S; x < s_scene_x0 * S; ++x) row[x] = 0;
        const int xe = (s_scene_x1 + 1 + s_extra > VRAM_W ? VRAM_W : s_scene_x1 + 1 + s_extra) * S;
        for (int x = (s_scene_x1 + 1) * S; x < xe; ++x) row[x] = 0;
    }
}

/* texture uploads and copies must not write where the scene's right margin shows */
static inline int protected_col(int x)
{
    return s_extra && s_scene_x1 >= 0 && x > s_scene_x1 && x <= s_scene_x1 + s_extra;
}

static inline int e8(int c5) { return (c5 << 3) | (c5 >> 2); }
static inline int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static inline void plot(int X, int Y, int r, int g, int b, int semi, uint32_t maskbit)
{
    uint32_t *p = &s_hd[(size_t)Y * s_stride + s_origin + (size_t)X];
    const uint32_t back = *p;
    if (g_gpu.mask_check && (back >> 31)) return;
    if (semi) {
        const int br = (back >> 16) & 255, bg = (back >> 8) & 255, bb = back & 255;
        switch (g_gpu.semi_mode) {
        case 0: r = (br + r) >> 1; g = (bg + g) >> 1; b = (bb + b) >> 1; break;
        case 1: r = br + r; g = bg + g; b = bb + b; break;
        case 2: r = br - r; g = bg - g; b = bb - b; break;
        default: r = br + (r >> 2); g = bg + (g >> 2); b = bb + (b >> 2); break;
        }
        r = clamp8(r);
        g = clamp8(g);
        b = clamp8(b);
    }
    if (g_gpu.mask_set) maskbit = 1;
    *p = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b | (maskbit << 31);
}

/* a native pixel (x, y) as a block of scale x scale pixels */
static inline void block(int x, int y, int r, int g, int b, int semi, uint32_t maskbit)
{
    const int S = g_gpu_hd_scale;
    for (int j = 0; j < S; ++j)
        for (int i = 0; i < S; ++i) plot(x * S + i, y * S + j, r, g, b, semi, maskbit);
}

/* ---- polygons ---- */

typedef struct { int64_t dx, dy, base; } Grad;      /* per HD pixel, 2^-32 units */

static void grad(Grad *gr, const Vtx *v0, const Vtx *v1, const Vtx *v2, int a0, int a1, int a2, int64_t area)
{
    const int S = g_gpu_hd_scale;
    const int64_t d1 = a1 - a0, d2 = a2 - a0;
    const int64_t y1 = v1->y - v0->y, y2 = v2->y - v0->y, x1 = v1->x - v0->x, x2 = v2->x - v0->x;
    gr->dx = ((d1 * y2 - d2 * y1) * ((int64_t)1 << 32)) / area / S;
    gr->dy = ((d2 * x1 - d1 * x2) * ((int64_t)1 << 32)) / area / S;
    gr->base = (int64_t)a0 << 32;
}

void gpu_hd_triangle(const Vtx *a, const Vtx *b, const Vtx *c, int gouraud, int textured, int semi, int raw,
                     int clut_x, int clut_y)
{
    if (!s_hd) return;
    const int S = g_gpu_hd_scale;
    const int minx = a->x < b->x ? (a->x < c->x ? a->x : c->x) : (b->x < c->x ? b->x : c->x);
    const int maxx = a->x > b->x ? (a->x > c->x ? a->x : c->x) : (b->x > c->x ? b->x : c->x);
    const int miny = a->y < b->y ? (a->y < c->y ? a->y : c->y) : (b->y < c->y ? b->y : c->y);
    const int maxy = a->y > b->y ? (a->y > c->y ? a->y : c->y) : (b->y > c->y ? b->y : c->y);
    if (maxx - minx >= 1024 || maxy - miny >= 512) return;
    int64_t area = (int64_t)(b->x - a->x) * (c->y - a->y) - (int64_t)(c->x - a->x) * (b->y - a->y);
    if (area == 0) return;
    const Vtx *v0 = a, *v1 = b, *v2 = c;
    if (area < 0) { v1 = c; v2 = b; area = -area; }

    int bx0, bx1;
    bounds(&bx0, &bx1);
    int x0 = minx * S, x1 = maxx * S - 1, y0 = miny * S, y1 = maxy * S - 1;
    if (x0 < bx0 * S) x0 = bx0 * S;
    if (y0 < g_gpu.area_y0 * S) y0 = g_gpu.area_y0 * S;
    if (x1 > (bx1 + 1) * S - 1) x1 = (bx1 + 1) * S - 1;
    if (y1 > (g_gpu.area_y1 + 1) * S - 1) y1 = (g_gpu.area_y1 + 1) * S - 1;
    if (x0 > x1 || y0 > y1) return;

    if (textured && g_gpu_tex_on) gpu_tex_begin(clut_x, clut_y);
    Grad gr, gg, gb, gu, gv;
    if (gouraud) {
        grad(&gr, v0, v1, v2, v0->r, v1->r, v2->r, area);
        grad(&gg, v0, v1, v2, v0->g, v1->g, v2->g, area);
        grad(&gb, v0, v1, v2, v0->b, v1->b, v2->b, area);
    }
    if (textured) {
        grad(&gu, v0, v1, v2, v0->u, v1->u, v2->u, area);
        grad(&gv, v0, v1, v2, v0->v, v1->v, v2->v, area);
    }

    /* edge functions in HD coordinates; E(X + 1) = E - ey, E(Y + 1) = E + ex */
    const Vtx *ea[3] = { v1, v2, v0 }, *eb[3] = { v2, v0, v1 };
    int64_t ex[3], ey[3], ox[3], oy[3];
    int tl[3];
    for (int k = 0; k < 3; ++k) {
        ex[k] = (int64_t)(eb[k]->x - ea[k]->x) * S;
        ey[k] = (int64_t)(eb[k]->y - ea[k]->y) * S;
        ox[k] = (int64_t)ea[k]->x * S;
        oy[k] = (int64_t)ea[k]->y * S;
        tl[k] = (ea[k]->y == eb[k]->y && eb[k]->x > ea[k]->x) || (eb[k]->y < ea[k]->y);
    }
    const int64_t bx = (int64_t)v0->x * S, by = (int64_t)v0->y * S;

    for (int Y = y0; Y <= y1; ++Y) {
        /* the span of this row inside the triangle: each edge function is linear in X */
        int64_t w[3];
        int xs = x0, xe = x1;
        for (int k = 0; k < 3 && xs <= xe; ++k) {
            w[k] = ex[k] * (Y - oy[k]) - ey[k] * (x0 - ox[k]);
            const int64_t need = tl[k] ? 0 : 1;               /* w >= need keeps the pixel */
            const int64_t slope = -ey[k];                     /* change of w per +1 in X */
            if (slope > 0) {
                const int64_t d = need - w[k];
                if (d > 0) { const int64_t n = (d + slope - 1) / slope; if (x0 + n > xs) xs = (int)(x0 + n > x1 + 1 ? x1 + 1 : x0 + n); }
            } else if (slope < 0) {
                const int64_t d = w[k] - need;
                if (d < 0) { xe = -1; break; }
                const int64_t n = d / -slope;
                if (x0 + n < xe) xe = (int)(x0 + n);
            } else if (w[k] < need) {
                xe = -1;
            }
        }
        if (xs > xe) continue;
        const int64_t dxr = (int64_t)(xs - bx), dyv = (int64_t)(Y - by);
        int64_t rr = 0, gv_ = 0, bv = 0, uu = 0, vv = 0;
        if (gouraud) {
            rr = gr.base + gr.dx * dxr + gr.dy * dyv;
            gv_ = gg.base + gg.dx * dxr + gg.dy * dyv;
            bv = gb.base + gb.dx * dxr + gb.dy * dyv;
        }
        if (textured) {
            uu = gu.base + gu.dx * dxr + gu.dy * dyv;
            vv = gv.base + gv.dx * dxr + gv.dy * dyv;
        }
        int last_u = -1000, last_v = -1000;
        uint16_t last_t = 0;
        for (int X = xs; X <= xe; ++X) {
            int r = v0->r, g = v0->g, bl = v0->b;
            if (gouraud) { r = clamp8((int)(rr >> 32)); g = clamp8((int)(gv_ >> 32)); bl = clamp8((int)(bv >> 32)); }
            if (textured) {
                const int tu = (int)(uu >> 32), tv = (int)(vv >> 32);
                if (tu != last_u || tv != last_v) { last_u = tu; last_v = tv; last_t = gpu_texel(tu, tv, clut_x, clut_y); }
                const uint16_t t = last_t;
                if (t) {
                    int tr = e8(t & 31), tg = e8((t >> 5) & 31), tb = e8((t >> 10) & 31);
                    if (g_gpu_tex_on) {
                        uint32_t argb;
                        const int rc = gpu_tex_sample(tu, tv, (float)(uint32_t)uu * (1.0f / 4294967296.0f),
                                                      (float)(uint32_t)vv * (1.0f / 4294967296.0f), &argb);
                        if (rc == 2) goto next_pixel;
                        if (rc == 1) { tr = (int)((argb >> 16) & 255); tg = (int)((argb >> 8) & 255); tb = (int)(argb & 255); }
                    }
                    if (!raw) {
                        tr = clamp8((tr * r) >> 7);
                        tg = clamp8((tg * g) >> 7);
                        tb = clamp8((tb * bl) >> 7);
                    }
                    plot(X, Y, tr, tg, tb, semi && (t & 0x8000), (t >> 15) & 1u);
                }
            } else {
                plot(X, Y, r, g, bl, semi, 0);
            }
        next_pixel:
            rr += gr.dx; gv_ += gg.dx; bv += gb.dx;
            uu += gu.dx; vv += gv.dx;
        }
    }
}

/* ---- lines and rectangles (native pixels, shown as blocks) ---- */

void gpu_hd_line(const Vtx *a, const Vtx *b, int gouraud, int semi)
{
    if (!s_hd) return;
    const int dx = b->x - a->x, dy = b->y - a->y;
    if (abs(dx) >= 1024 || abs(dy) >= 512) return;
    const int n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    int bx0, bx1;
    bounds(&bx0, &bx1);
    for (int i = 0; i <= n; ++i) {
        const int x = n ? a->x + (int)(((int64_t)dx * i * 2 + (dx >= 0 ? n : -n)) / (2 * n)) : a->x;
        const int y = n ? a->y + (int)(((int64_t)dy * i * 2 + (dy >= 0 ? n : -n)) / (2 * n)) : a->y;
        int r = a->r, g = a->g, bl = a->b;
        if (gouraud && n) {
            r = a->r + (b->r - a->r) * i / n;
            g = a->g + (b->g - a->g) * i / n;
            bl = a->b + (b->b - a->b) * i / n;
        }
        if (x >= bx0 && x <= bx1 && y >= g_gpu.area_y0 && y <= g_gpu.area_y1)
            block(x, y, clamp8(r), clamp8(g), clamp8(bl), semi, 0);
    }
}

void gpu_hd_rect(int x, int y, int w, int h, int r, int g, int b, int textured, int semi, int raw, int u0, int v0,
                 int clut_x, int clut_y)
{
    if (!s_hd) return;
    if (textured && g_gpu_tex_on) gpu_tex_begin(clut_x, clut_y);
    int bx0, bx1;
    bounds(&bx0, &bx1);
    for (int j = 0; j < h; ++j) {
        const int py = y + j;
        if (py < g_gpu.area_y0 || py > g_gpu.area_y1) continue;
        for (int i = 0; i < w; ++i) {
            const int px = x + i;
            if (px < bx0 || px > bx1) continue;
            if (textured) {
                const int u = g_gpu.flip_x ? u0 - i : u0 + i;
                const int v = g_gpu.flip_y ? v0 - j : v0 + j;
                const uint16_t t = gpu_texel(u, v, clut_x, clut_y);
                if (!t) continue;
                int tr = e8(t & 31), tg = e8((t >> 5) & 31), tb = e8((t >> 10) & 31);
                if (g_gpu_tex_on) {                    /* each HD pixel of the block samples its own spot */
                    const int S = g_gpu_hd_scale;
                    for (int sb = 0; sb < S; ++sb)
                        for (int sa = 0; sa < S; ++sa) {
                            int cr = tr, cg = tg, cb = tb;
                            uint32_t argb;
                            const float fu = (float)(g_gpu.flip_x ? S - 1 - sa : sa) / (float)S + 0.5f / (float)S;
                            const float fv = (float)(g_gpu.flip_y ? S - 1 - sb : sb) / (float)S + 0.5f / (float)S;
                            const int rc = gpu_tex_sample(u, v, fu, fv, &argb);
                            if (rc == 2) continue;
                            if (rc == 1) { cr = (int)((argb >> 16) & 255); cg = (int)((argb >> 8) & 255); cb = (int)(argb & 255); }
                            if (!raw) {
                                cr = clamp8((cr * r) >> 7);
                                cg = clamp8((cg * g) >> 7);
                                cb = clamp8((cb * b) >> 7);
                            }
                            plot(px * S + sa, py * S + sb, cr, cg, cb, semi && (t & 0x8000), (t >> 15) & 1u);
                        }
                    continue;
                }
                if (!raw) {
                    tr = clamp8((tr * r) >> 7);
                    tg = clamp8((tg * g) >> 7);
                    tb = clamp8((tb * b) >> 7);
                }
                block(px, py, tr, tg, tb, semi && (t & 0x8000), (t >> 15) & 1u);
            } else {
                block(px, py, r, g, b, semi, 0);
            }
        }
    }
}

/* ---- fills and copies ---- */

void gpu_hd_fill(int x, int y, int w, int h, uint32_t color)
{
    if (!s_hd) return;
    x &= 0x3F0;
    y &= 0x1FF;
    w = ((w & 0x3FF) + 0xF) & ~0xF;
    h &= 0x1FF;
    const uint32_t c = (color & 0xFF) << 16 | (color & 0xFF00) | ((color >> 16) & 0xFF);
    const int S = g_gpu_hd_scale;
    int i0 = 0, i1 = w;
    if (s_extra && s_scene_x1 >= 0 && x == s_scene_x0 && w >= s_scene_x1 - s_scene_x0 + 1) { i0 = -s_extra; i1 = w + s_extra; }
    for (int j = 0; j < h; ++j)
        for (int i = i0; i < i1; ++i) {
            const int nx = x + i;
            if (nx < -s_extra || nx > 1023 || (i >= w && nx > 1023)) continue;
            if (protected_col(nx) && i < w) continue;
            const int X = nx * S, Y = ((y + j) & 511) * S;
            for (int b = 0; b < S; ++b)
                for (int a = 0; a < S; ++a) s_hd[(size_t)(Y + b) * s_stride + s_origin + (size_t)(X + a)] = c;
        }
}

void gpu_hd_copy(int sx0, int sy0, int dx0, int dy0, int w, int h)
{
    if (!s_hd) return;
    const int S = g_gpu_hd_scale;
    w = ((w - 1) & 0x3FF) + 1;
    h = ((h - 1) & 0x1FF) + 1;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            const int SX = ((sx0 + i) & 1023) * S, SY = ((sy0 + j) & 511) * S;
            if (protected_col((dx0 + i) & 1023)) continue;
            const int DX = ((dx0 + i) & 1023) * S, DY = ((dy0 + j) & 511) * S;
            for (int b = 0; b < S; ++b)
                for (int a = 0; a < S; ++a) {
                    uint32_t *d = &s_hd[(size_t)(DY + b) * s_stride + s_origin + (size_t)(DX + a)];
                    const uint32_t c = s_hd[(size_t)(SY + b) * s_stride + s_origin + (size_t)(SX + a)];
                    if (g_gpu.mask_check && (*d >> 31)) continue;
                    *d = (c & 0x7FFFFFFFu) | ((c >> 31 | (uint32_t)g_gpu.mask_set) << 31);
                }
        }
}

void gpu_hd_load(int x, int y, int w, int h, const uint16_t *src)
{
    if (!s_hd) return;
    const int S = g_gpu_hd_scale;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            const uint16_t c = src[j * w + i];
            const uint32_t px = ((uint32_t)e8(c & 31) << 16) | ((uint32_t)e8((c >> 5) & 31) << 8) |
                                (uint32_t)e8((c >> 10) & 31);
            if (protected_col((x + i) & 1023)) continue;
            const int X = ((x + i) & 1023) * S, Y = ((y + j) & 511) * S;
            for (int b = 0; b < S; ++b)
                for (int a = 0; a < S; ++a) {
                    uint32_t *d = &s_hd[(size_t)(Y + b) * s_stride + s_origin + (size_t)(X + a)];
                    if (g_gpu.mask_check && (*d >> 31)) continue;
                    *d = px | (((c >> 15) | (uint32_t)g_gpu.mask_set) & 1u) << 31;
                }
        }
}
