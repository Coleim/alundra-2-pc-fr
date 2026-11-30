/* settings.h - the player's settings (settings.ini in the user's application folder) */
#ifndef A2N_SETTINGS_H
#define A2N_SETTINGS_H

#ifdef __cplusplus
extern "C" {
#endif

#define A2N_NBUTTONS 16                 /* PlayStation button bits, in the order of A2N_BUTTON_NAMES */
#define A2N_KEYS_PER_BUTTON 3
#define A2N_PAD_TRIGGER_L2 1000         /* gamepad "button" codes for the analog triggers */
#define A2N_PAD_TRIGGER_R2 1001

enum { A2N_ASPECT_4_3, A2N_ASPECT_16_9, A2N_ASPECT_16_10, A2N_ASPECT_21_9, A2N_ASPECT_32_9, A2N_ASPECT_SCREEN, A2N_ASPECT_COUNT };
extern const char *const A2N_ASPECT_NAMES[A2N_ASPECT_COUNT];

enum { A2N_FIT_LETTERBOX, A2N_FIT_INTEGER, A2N_FIT_STRETCH, A2N_FIT_COUNT };

typedef struct {
    int fullscreen;
    int window_scale;                   /* size of the first window, in multiples of 320x240 */
    int smooth;                         /* linear filter when the picture is enlarged */
    int vsync;
    int render_scale;                   /* internal resolution: 1 = the PlayStation's, 2..8 = HD */
    int aspect;                         /* A2N_ASPECT_*: width of the picture; wider than 4:3 needs the HD picture */
    int fit;                            /* A2N_FIT_* : how the picture fills the window */
    int key[A2N_NBUTTONS][A2N_KEYS_PER_BUTTON];     /* SDL scancodes, 0 = none */
    int pad[A2N_NBUTTONS];              /* SDL gamepad buttons, -1 = none, or A2N_PAD_TRIGGER_* */
} A2nSettings;

extern A2nSettings g_settings;
extern const char *const A2N_BUTTON_NAMES[A2N_NBUTTONS];     /* in the bit order of the pad register */
extern const char *const A2N_FIT_NAMES[A2N_FIT_COUNT];

void a2n_settings_defaults(void);
void a2n_settings_load(const char *path);       /* missing file or entry: the default stays */
int a2n_settings_save(const char *path);

#ifdef __cplusplus
}
#endif

#endif
