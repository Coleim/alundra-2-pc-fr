/*
 * gpu_tex.c - HD texture replacement. The game uploads its textures to VRAM with LoadImage;
 * each upload is identified by a hash of its content. When a polygon samples a VRAM halfword
 * that came from an upload, the file <hash>_<depth>_<palette hash>.png in the replacement
 * folder (if any) stands for that whole upload, decoded with the palette in use, at any
 * resolution that is a whole multiple of the original. The same naming is used to dump the
 * originals (--dump-textures), which an upscaler then enlarges (tools/hd_textures.py).
 */
#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "gpu_hd.h"
#include "gpu_tex.h"

int g_gpu_tex_on;

#define MAX_LOADS 20000
#define MIN_LOAD_HALFWORDS 64                 /* smaller uploads are palettes and fragments */
#define MAX_LOAD_HALFWORDS (256 * 256)        /* larger ones are pictures (movies, backgrounds) */
#define REPL_SLOTS 32768

typedef struct {
    uint64_t hash;
    int x, y, w, h;
} Load;

typedef struct {
    int state;                                /* 0 empty, 1 none, 2 loaded */
    uint32_t load, depth, clut;
    int w, h;
    uint32_t *px;                             /* 0xAARRGGBB */
} Repl;

static char s_replace_dir[1024], s_dump_dir[1024];
static Load s_loads[MAX_LOADS];
static int s_n_loads;
static uint16_t *s_id;                        /* per VRAM halfword: 1 + index in s_loads, 0 = none */
static Repl *s_repl;

static uint64_t hash64(const void *p, size_t n, uint64_t h)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

void gpu_tex_init(const char *replace_dir, const char *dump_dir)
{
    s_replace_dir[0] = s_dump_dir[0] = 0;
    if (replace_dir && *replace_dir) snprintf(s_replace_dir, sizeof s_replace_dir, "%s", replace_dir);
    if (dump_dir && *dump_dir) {
        snprintf(s_dump_dir, sizeof s_dump_dir, "%s", dump_dir);
        SDL_CreateDirectory(s_dump_dir);
    }
    g_gpu_tex_on = s_replace_dir[0] || s_dump_dir[0];
    if (g_gpu_tex_on && !s_id) {
        s_id = calloc((size_t)VRAM_W * VRAM_H, sizeof *s_id);
        s_repl = calloc(REPL_SLOTS, sizeof *s_repl);
    }
}

static void reset(void)
{
    for (int i = 0; i < REPL_SLOTS; ++i) free(s_repl[i].px);
    memset(s_repl, 0, REPL_SLOTS * sizeof *s_repl);
    memset(s_id, 0, (size_t)VRAM_W * VRAM_H * sizeof *s_id);
    s_n_loads = 0;
}

void gpu_tex_note_clear(int x, int y, int w, int h)
{
    if (!g_gpu_tex_on) return;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) s_id[((y + j) & 511) * VRAM_W + ((x + i) & 1023)] = 0;
}

void gpu_tex_note_load(int x, int y, int w, int h, const uint16_t *src)
{
    if (!g_gpu_tex_on) return;
    if (w * h < MIN_LOAD_HALFWORDS || w * h > MAX_LOAD_HALFWORDS || w > 256 || h > 256) {
        gpu_tex_note_clear(x, y, w, h);
        return;
    }
    uint64_t hash = 1469598103934665603ull;
    const int dims[2] = { w, h };
    hash = hash64(dims, sizeof dims, hash);
    hash = hash64(src, (size_t)w * h * 2, hash);
    int id = -1;
    for (int i = 0; i < s_n_loads; ++i)                       /* the same content, loaded again */
        if (s_loads[i].hash == hash) { id = i; break; }
    if (id < 0) {
        if (s_n_loads == MAX_LOADS) reset();
        id = s_n_loads++;
        s_loads[id].hash = hash;
        s_loads[id].w = w;
        s_loads[id].h = h;
    }
    s_loads[id].x = x & 1023;                                 /* where it lies now */
    s_loads[id].y = y & 511;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) s_id[((y + j) & 511) * VRAM_W + ((x + i) & 1023)] = (uint16_t)(id + 1);
}

void gpu_tex_note_copy(int sx, int sy, int dx, int dy, int w, int h)
{
    (void)sx;
    (void)sy;
    gpu_tex_note_clear(dx, dy, w, h);                         /* a copy is not an upload we know */
}

/* ---- palette and replacement lookup ---- */

static int s_clut_x, s_clut_y;
static uint32_t s_clut_hash;

static int depth_mult(int depth) { return depth == 0 ? 4 : depth == 1 ? 2 : 1; }

void gpu_tex_begin(int clut_x, int clut_y)
{
    s_clut_x = clut_x;
    s_clut_y = clut_y;
    const int n = g_gpu.tex_depth == 0 ? 16 : g_gpu.tex_depth == 1 ? 256 : 0;
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; ++i) {
        const uint16_t c = g_vram[(clut_y & 511) * VRAM_W + ((clut_x + i) & 1023)];
        h = hash64(&c, 2, h);
    }
    s_clut_hash = (uint32_t)(h ^ (h >> 32));
}

static void file_name(char *out, size_t n, const char *dir, uint64_t hash, int depth, uint32_t clut)
{
    snprintf(out, n, "%s/%016llx_%d_%08x.png", dir, (unsigned long long)hash, depth, clut);
}

static uint32_t expand_argb(uint16_t c)
{
    const uint32_t r = (uint32_t)(((c & 31) << 3) | ((c & 31) >> 2));
    const uint32_t g = (uint32_t)((((c >> 5) & 31) << 3) | (((c >> 5) & 31) >> 2));
    const uint32_t b = (uint32_t)((((c >> 10) & 31) << 3) | (((c >> 10) & 31) >> 2));
    return (c ? 0xFF000000u : 0) | (r << 16) | (g << 8) | b;
}

/* the upload as an image of texels, with the current palette */
static void dump_texture(const Load *L, int depth, uint32_t clut)
{
    char path[1400];
    file_name(path, sizeof path, s_dump_dir, L->hash, depth, clut);
    if (SDL_GetPathInfo(path, NULL)) return;
    const int mult = depth_mult(depth), tw = L->w * mult, th = L->h;
    SDL_Surface *s = SDL_CreateSurface(tw, th, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    for (int j = 0; j < th; ++j) {
        uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + j * s->pitch);
        for (int i = 0; i < tw; ++i) {
            const uint16_t w = g_vram[((L->y + j) & 511) * VRAM_W + ((L->x + i / mult) & 1023)];
            uint16_t c;
            if (depth == 0) c = g_vram[(s_clut_y & 511) * VRAM_W + ((s_clut_x + ((w >> ((i & 3) * 4)) & 0xF)) & 1023)];
            else if (depth == 1) c = g_vram[(s_clut_y & 511) * VRAM_W + ((s_clut_x + ((w >> ((i & 1) * 8)) & 0xFF)) & 1023)];
            else c = w;
            row[i] = expand_argb(c);
        }
    }
    SDL_SavePNG(s, path);
    SDL_DestroySurface(s);
}

static void load_replacement(Repl *r, const Load *L, int depth, uint32_t clut)
{
    char path[1400];
    file_name(path, sizeof path, s_replace_dir, L->hash, depth, clut);
    SDL_Surface *img = SDL_LoadPNG(path);
    if (!img) return;
    SDL_Surface *c = SDL_ConvertSurface(img, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(img);
    if (!c) return;
    const int mult = depth_mult(depth);
    if (c->w % (L->w * mult) == 0 && c->h % L->h == 0) {
        r->px = malloc((size_t)c->w * c->h * 4);
        if (r->px) {
            r->w = c->w;
            r->h = c->h;
            for (int j = 0; j < c->h; ++j)
                memcpy(r->px + (size_t)j * c->w, (uint8_t *)c->pixels + j * c->pitch, (size_t)c->w * 4);
            r->state = 2;
        }
    } else {
        fprintf(stderr, "a2: %s: size is not a multiple of %dx%d, ignored\n", path, L->w * mult, L->h);
    }
    SDL_DestroySurface(c);
}

static Repl *find(uint32_t load, int depth, uint32_t clut)
{
    const uint64_t k = ((uint64_t)load << 40) ^ ((uint64_t)depth << 36) ^ ((uint64_t)clut * 0x9E3779B97F4A7C15ull);
    uint32_t slot = (uint32_t)(k ^ (k >> 29)) & (REPL_SLOTS - 1);
    for (int probe = 0; probe < 64; ++probe, slot = (slot + 1) & (REPL_SLOTS - 1)) {
        Repl *r = &s_repl[slot];
        if (r->state && r->load == load && r->depth == (uint32_t)depth && r->clut == clut) return r;
        if (!r->state) {
            r->load = load;
            r->depth = (uint32_t)depth;
            r->clut = clut;
            r->state = 1;
            if (s_dump_dir[0]) dump_texture(&s_loads[load], depth, clut);
            if (s_replace_dir[0]) load_replacement(r, &s_loads[load], depth, clut);
            return r;
        }
    }
    return NULL;
}

int gpu_tex_sample(int u, int v, float fu, float fv, uint32_t *argb)
{
    u = (u & ~(g_gpu.tw_mask_x * 8)) | ((g_gpu.tw_off_x & g_gpu.tw_mask_x) * 8);
    v = (v & ~(g_gpu.tw_mask_y * 8)) | ((g_gpu.tw_off_y & g_gpu.tw_mask_y) * 8);
    u &= 0xFF;
    v &= 0xFF;
    const int depth = g_gpu.tex_depth > 2 ? 2 : g_gpu.tex_depth;
    const int mult = depth_mult(depth);
    const int vx = (g_gpu.tex_x + (u / mult)) & 1023, vy = (g_gpu.tex_y + v) & 511;
    const int id = s_id[vy * VRAM_W + vx];
    if (!id) return 0;
    static Repl *last;
    static uint32_t last_load = 0xFFFFFFFFu, last_clut;
    static int last_depth = -1;
    Repl *r;
    const uint32_t clut = depth == 2 ? 0 : s_clut_hash;
    if (last && last_load == (uint32_t)(id - 1) && last_depth == depth && last_clut == clut) {
        r = last;
    } else {
        r = find((uint32_t)(id - 1), depth, clut);
        last = r;
        last_load = (uint32_t)(id - 1);
        last_depth = depth;
        last_clut = clut;
    }
    if (!r || r->state != 2) return 0;
    const Load *L = &s_loads[id - 1];
    const int tx = ((vx - L->x) & 1023) * mult + (depth == 2 ? 0 : u % mult), ty = (vy - L->y) & 511;
    if (tx >= L->w * mult || ty >= L->h) return 0;
    const float kx = (float)r->w / (float)(L->w * mult), ky = (float)r->h / (float)L->h;
    int px = (int)(((float)tx + fu) * kx), py = (int)(((float)ty + fv) * ky);
    if (px >= r->w) px = r->w - 1;
    if (py >= r->h) py = r->h - 1;
    const uint32_t c = r->px[(size_t)py * r->w + px];
    if ((c >> 24) < 128) return 2;
    *argb = c;
    return 1;
}
