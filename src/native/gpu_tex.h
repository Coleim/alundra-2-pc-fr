/* gpu_tex.h - HD texture replacement, keyed by the content of what the game uploads to VRAM */
#ifndef A2N_GPU_TEX_H
#define A2N_GPU_TEX_H

#include <stdint.h>

extern int g_gpu_tex_on;                /* replacement or dump active */

/* replace_dir: PNG files <hash>_<depth>_<palette>.png (NULL: none); dump_dir: write the
 * textures the game uses as PNG files in that naming (NULL: no dump) */
void gpu_tex_init(const char *replace_dir, const char *dump_dir);

/* VRAM writes, to keep track of which upload each VRAM halfword came from */
void gpu_tex_note_load(int x, int y, int w, int h, const uint16_t *src);
void gpu_tex_note_copy(int sx, int sy, int dx, int dy, int w, int h);
void gpu_tex_note_clear(int x, int y, int w, int h);

/* before the pixels of a textured primitive: its palette */
void gpu_tex_begin(int clut_x, int clut_y);
/* texel (u, v) of the current page, fu/fv in [0,1) inside the texel. 0: no replacement;
 * 1: *argb is the replacement color; 2: the replacement is transparent here */
int gpu_tex_sample(int u, int v, float fu, float fv, uint32_t *argb);

#endif
