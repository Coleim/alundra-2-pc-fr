/* gpu_hd.h - high-definition rendering: a second frame buffer, `scale` times larger than the
 * PlayStation's VRAM in each direction, drawn alongside it by the same commands (gpu_hd.c).
 * The game keeps reading the native VRAM; only the picture shown comes from this buffer. */
#ifndef A2N_GPU_HD_H
#define A2N_GPU_HD_H

#include <stddef.h>
#include <stdint.h>

#include "gpu.h"

typedef struct {
    int x, y;
    int r, g, b;
    int u, v;
} Vtx;

extern int g_gpu_hd_scale;       /* 0 when off */

/* extra: native pixels shown on each side of the scene (widescreen); the buffer is then wider on the left */
void gpu_hd_set_mode(int scale, int extra);
int gpu_hd_extra(void);
size_t gpu_hd_stride(void);                      /* pixels per row of gpu_hd_buffer() */
void gpu_hd_env(void);                           /* a new drawing environment was applied */

/* 0 or 1: off. Reallocates and clears the HD buffer. */
void gpu_hd_set_scale(int scale);
int gpu_hd_scale(void);
/* pixels 0x00RRGGBB (bit 31: the mask bit); the first pixel is native (0, 0), negative columns
 * (widescreen margin) lie before it; NULL when off */
const uint32_t *gpu_hd_buffer(void);

void gpu_hd_triangle(const Vtx *v0, const Vtx *v1, const Vtx *v2, int gouraud, int textured, int semi, int raw,
                     int clut_x, int clut_y);
void gpu_hd_rect(int x, int y, int w, int h, int r, int g, int b, int textured, int semi, int raw, int u0, int v0,
                 int clut_x, int clut_y);
void gpu_hd_line(const Vtx *a, const Vtx *b, int gouraud, int semi);
void gpu_hd_fill(int x, int y, int w, int h, uint32_t color);
void gpu_hd_copy(int sx, int sy, int dx, int dy, int w, int h);
void gpu_hd_load(int x, int y, int w, int h, const uint16_t *src);

/* gpu.c: texel of the current texture page (0 = transparent) */
uint16_t gpu_texel(int u, int v, int clut_x, int clut_y);

#endif
