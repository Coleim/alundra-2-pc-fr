/*
 * host.c - the platform layer of the standalone engine (SDL3): window and picture, sound,
 * controllers, timing, files, and the first-launch import of the player's disc.
 *
 *   alundra2 [--data DIR] [--saves DIR] [--import IMAGE] [--fullscreen]  [--scale N]
 *            [--smooth] [--vsync] [--headless] [--frames N] [--dump-vram FILE]
 *            [--dump-ram FILE]
 *
 * Data folder: --data, else $A2_DATA, else "data" beside the program when it holds an
 * imported disc, else the user's application folder (SDL_GetPrefPath). Memory cards:
 * --saves, else $A2_SAVES, else "memcards" in the user's application folder.
 */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "cd.h"
#include "disc.h"
#include "engine.h"
#include "host.h"
#include "native_modules.h"
#include "gpu_tex.h"
#include "settings.h"

#ifdef _WIN32
/* laptops with two GPUs: ask for the fast one */
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
#endif

#define TITLE "Alundra 2"

static struct {
    int headless, cli_fullscreen, cli_scale, cli_smooth, cli_vsync, self_test, write_settings, cli_hd;
    const char *cli_aspect, *textures, *dump_textures, *video, *audio;
    long frames, shot_every;
    const char *data_opt, *saves_opt, *import, *dump_vram, *dump_ram, *shot_prefix, *verify;
} opt = { .frames = -1, .shot_prefix = "shot" };

static char s_data[1024], s_saves[1024], s_settings_path[1100];
static SDL_Window *s_win;
static SDL_Renderer *s_ren;
static SDL_Texture *s_tex15, *s_tex24, *s_texhd;
static int s_texhd_w, s_texhd_h;
static char s_video_dir[1100];                 /* HD movie frames: 00001.png, 00002.png... */
static SDL_Texture *s_texvid;
static uint32_t s_texvid_frame, s_movie_seen;
static uint64_t s_movie_changed;                /* vertical blank when the movie frame last changed */
static SDL_AudioStream *s_audio;
static SDL_Gamepad *s_pad;
static uint64_t s_vblanks;

/* a movie is playing: its frame counter moved a moment ago */
static int movie_playing(void)
{
    return s_video_dir[0] && a2n_movie_frame() > 0 && s_vblanks - s_movie_changed < 8;
}
static uint8_t s_rumble_small, s_rumble_big;

/* ---------------------------------------------------------------- time */

uint64_t a2n_host_now_ns(void) { return SDL_GetTicksNS(); }

void a2n_host_sleep_until(uint64_t ns)
{
    const uint64_t now = SDL_GetTicksNS();
    if (ns > now) SDL_DelayPrecise(ns - now);
}

/* A2_WATCHDOG=seconds: report where the game is when no vertical blank came for that long */
static uint64_t s_watch_last, s_watch_count;
static Uint32 SDLCALL watchdog(void *ud, SDL_TimerID id, Uint32 interval)
{
    (void)ud;
    (void)id;
    const uint64_t n = a2n_vblank_count();
    if (n != s_watch_count) { s_watch_count = n; s_watch_last = SDL_GetTicks(); return interval; }
    fprintf(stderr, "a2: watchdog: no vertical blank for %u s (count %llu)\n",
            (unsigned)((SDL_GetTicks() - s_watch_last) / 1000), (unsigned long long)n);
    a2n_print_stack();
    if (getenv("A2_WATCHDOG_EXIT")) _Exit(3);
    return interval;
}

/* ---------------------------------------------------------------- files */

const char *a2n_host_data_dir(void) { return s_data; }
const char *a2n_host_save_dir(void) { return s_saves; }

void *a2n_host_load(const char *relative, size_t *size)
{
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", s_data, relative);
    return SDL_LoadFile(p, size);
}

static int has_disc(const char *dir)
{
    char p[1100];
    snprintf(p, sizeof p, "%s/disc.txt", dir);
    return SDL_GetPathInfo(p, NULL);
}

static void trim_slash(char *p)
{
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\')) p[--n] = 0;
}

/* without a terminal (double-click), messages go to alundra2.log in the user's folder */
static void open_log(const char *pref)
{
    const char *forced = getenv("A2_LOG");
#ifdef _WIN32
    const int terminal = GetStdHandle(STD_ERROR_HANDLE) != NULL && GetStdHandle(STD_ERROR_HANDLE) != INVALID_HANDLE_VALUE &&
                         GetFileType(GetStdHandle(STD_ERROR_HANDLE)) != FILE_TYPE_UNKNOWN;
#else
    const int terminal = isatty(2);
#endif
    if (!forced && (terminal || !pref || opt.headless)) return;
    char path[1100];
    snprintf(path, sizeof path, "%salundra2.log", pref ? pref : "./");
    if (!freopen(forced ? forced : path, "w", stderr)) return;
    setvbuf(stderr, NULL, _IOLBF, 0);
}

static void choose_dirs(void)
{
    char *pref = SDL_GetPrefPath(NULL, "alundra2-fr");
    open_log(pref);
    const char *base = SDL_GetBasePath();
    char beside[1024] = "";
    if (base) snprintf(beside, sizeof beside, "%sdata", base);
    if (opt.data_opt) snprintf(s_data, sizeof s_data, "%s", opt.data_opt);
    else if (getenv("A2_DATA")) snprintf(s_data, sizeof s_data, "%s", getenv("A2_DATA"));
    else if (beside[0] && has_disc(beside)) snprintf(s_data, sizeof s_data, "%s", beside);
    else snprintf(s_data, sizeof s_data, "%sdata", pref ? pref : "./");
    if (opt.saves_opt) snprintf(s_saves, sizeof s_saves, "%s", opt.saves_opt);
    else if (getenv("A2_SAVES")) snprintf(s_saves, sizeof s_saves, "%s", getenv("A2_SAVES"));
    else snprintf(s_saves, sizeof s_saves, "%smemcards", pref ? pref : "./");
    trim_slash(s_data);
    trim_slash(s_saves);
    SDL_CreateDirectory(s_saves);
    snprintf(s_settings_path, sizeof s_settings_path, "%ssettings.ini", pref ? pref : "./");
    if (getenv("A2_SETTINGS")) snprintf(s_settings_path, sizeof s_settings_path, "%s", getenv("A2_SETTINGS"));
    /* memory cards of the earlier (0.2) builds: copied once, the originals stay */
    char *old = SDL_GetPrefPath(NULL, "Alundra 2");
    for (int i = 1; old && !opt.saves_opt && !getenv("A2_SAVES") && i <= 2; ++i) {
        char from[1100], to[1100];
        snprintf(from, sizeof from, "%ssaves/card%d.mcd", old, i);
        snprintf(to, sizeof to, "%s/card%d.mcd", s_saves, i);
        if (SDL_GetPathInfo(from, NULL) && !SDL_GetPathInfo(to, NULL) && SDL_CopyFile(from, to))
            fprintf(stderr, "a2: memory card copied from %s\n", from);
    }
    SDL_free(old);
    SDL_free(pref);
}

/* ---------------------------------------------------------------- messages */

static void message(int error, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fprintf(stderr, "a2: %s\n", buf);
    if (!opt.headless)
        SDL_ShowSimpleMessageBox(error ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_INFORMATION, TITLE, buf, s_win);
}

void a2n_host_fatal_hook(void)
{
    if (!opt.headless)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE,
                                 "Le jeu s'est arrêté sur une erreur interne.\n"
                                 "Les détails sont dans la sortie d'erreur (stderr).", s_win);
}

/* ---------------------------------------------------------------- window */

/* native pixels added on each side of the 4:3 picture for the chosen aspect ratio */
static int s_extra;

static double aspect_value(void)
{
    static const double v[] = { 4.0 / 3, 16.0 / 9, 16.0 / 10, 21.0 / 9, 32.0 / 9 };
    if (g_settings.aspect == A2N_ASPECT_SCREEN) {
        SDL_Rect r;
        if (s_win && SDL_GetDisplayBounds(SDL_GetDisplayForWindow(s_win), &r) && r.h > 0) return (double)r.w / r.h;
        return 16.0 / 9;
    }
    return v[g_settings.aspect];
}

static int effective_scale(void)
{
    return g_settings.aspect != A2N_ASPECT_4_3 && g_settings.render_scale < 2 ? 2 : g_settings.render_scale;
}

static void apply_fit(void);

/* the HD picture and its width follow the settings */
static void apply_render_mode(void)
{
    const double a = aspect_value();
    int extra = a > 4.0 / 3 + 0.01 ? (int)((320.0 * a / (4.0 / 3) - 320.0) / 2 + 0.5) : 0;
    if (extra > 270) extra = 270;
    s_extra = extra;
    a2n_gpu_set_hd(effective_scale(), extra);
    if (s_ren) apply_fit();
}

static void apply_fit(void)
{
    static const SDL_RendererLogicalPresentation mode[A2N_FIT_COUNT] = {
        SDL_LOGICAL_PRESENTATION_LETTERBOX, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE, SDL_LOGICAL_PRESENTATION_STRETCH };
    SDL_SetRenderLogicalPresentation(s_ren, 640 + 4 * s_extra, 480, mode[g_settings.fit]);
}

static void apply_filter(void)
{
    const SDL_ScaleMode mode = g_settings.smooth ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
    SDL_SetTextureScaleMode(s_tex15, mode);
    SDL_SetTextureScaleMode(s_tex24, mode);
    if (s_texhd) SDL_SetTextureScaleMode(s_texhd, mode);
}

static void open_window(void)
{
    if (opt.headless || s_win) return;
    const int w = 320 * g_settings.window_scale, h = 240 * g_settings.window_scale;
    s_win = SDL_CreateWindow(TITLE, w, h, SDL_WINDOW_RESIZABLE | (g_settings.fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
    if (!s_win) { fprintf(stderr, "a2: no window: %s\n", SDL_GetError()); exit(1); }
    s_ren = SDL_CreateRenderer(s_win, NULL);
    if (!s_ren) { fprintf(stderr, "a2: no renderer: %s\n", SDL_GetError()); exit(1); }
    SDL_SetRenderVSync(s_ren, g_settings.vsync ? 1 : 0);
    apply_fit();
    s_tex15 = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_XBGR1555, SDL_TEXTUREACCESS_STREAMING, 1024, 512);
    s_tex24 = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, 682, 512);
    apply_filter();
}

static void toggle_fullscreen(void)
{
    g_settings.fullscreen = !g_settings.fullscreen;
    SDL_SetWindowFullscreen(s_win, g_settings.fullscreen);
}

/* the game's picture, drawn but not yet shown */
static void draw_picture(void)
{
    int x, y, w, h, depth24, on;
    a2n_gpu_display(&x, &y, &w, &h, &depth24, &on);
    SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
    SDL_RenderClear(s_ren);
    if (on && w > 0 && h > 0) {
        const uint16_t *vram = a2n_gpu_vram();
        if (w > 1024) w = 1024;
        if (h > 512) h = 512;
        x &= 1023;
        y &= 511;
        if (movie_playing()) {                                                 /* the HD movie frame */
            const uint32_t frame = a2n_movie_frame();
            if (frame != s_texvid_frame) {
                char p[1200];
                snprintf(p, sizeof p, "%s/%05u.png", s_video_dir, (unsigned)frame);
                SDL_Surface *img = SDL_LoadPNG(p);
                if (img) {
                    if (s_texvid) SDL_DestroyTexture(s_texvid);
                    s_texvid = SDL_CreateTextureFromSurface(s_ren, img);
                    if (s_texvid) SDL_SetTextureScaleMode(s_texvid, SDL_SCALEMODE_LINEAR);
                    SDL_DestroySurface(img);
                    s_texvid_frame = frame;
                }
            }
            if (s_texvid && s_texvid_frame == frame) {
                const SDL_FRect vdst = { (float)(2 * s_extra), 0, 640, 480 };
                SDL_RenderTexture(s_ren, s_texvid, NULL, &vdst);
                return;
            }
        }
        int hd_scale = 0, hd_extra = 0;
        size_t hd_stride = 0;
        const uint32_t *hd = a2n_gpu_hd(&hd_scale, &hd_extra, &hd_stride);
        const int E = w == 320 ? hd_extra : 0;
        if (hd && hd_scale > 1 && !depth24 && x + w + E <= 1024 && x - E >= -hd_extra) {
            const int tw = (w + 2 * E) * hd_scale, th = h * hd_scale;
            if (!s_texhd || s_texhd_w != tw || s_texhd_h != th) {
                if (s_texhd) SDL_DestroyTexture(s_texhd);
                s_texhd = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, tw, th);
                s_texhd_w = tw;
                s_texhd_h = th;
                apply_filter();
            }
            if (s_texhd) {
                const SDL_Rect hr = { 0, 0, tw, th };
                SDL_UpdateTexture(s_texhd, &hr, hd + (size_t)y * hd_scale * hd_stride + (ptrdiff_t)(x - E) * hd_scale,
                                  (int)(hd_stride * 4));
                const float f = 640.0f / (float)w;
                const SDL_FRect hs = { 0, 0, (float)tw, (float)th }, hdst = { 0, 0, f * (float)(w + 2 * E), 480 };
                SDL_RenderTexture(s_ren, s_texhd, &hs, &hdst);
                return;
            }
        }
        SDL_Texture *t = depth24 ? s_tex24 : s_tex15;
        const int vw = depth24 ? (w * 3 + 1) / 2 : w;          /* width in VRAM halfwords */
        const SDL_Rect r = { 0, 0, w, h };
        if (x + vw <= 1024 && y + h <= 512) {
            SDL_UpdateTexture(t, &r, vram + y * 1024 + x, 2048);
        } else {                                                /* wraps around VRAM */
            static uint16_t tmp[1024 * 512];
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < vw; ++i) tmp[j * vw + i] = vram[((y + j) & 511) * 1024 + ((x + i) & 1023)];
            SDL_UpdateTexture(t, &r, tmp, vw * 2);
        }
        const SDL_FRect src = { 0, 0, (float)w, (float)h }, dst = { (float)(2 * s_extra), 0, 640, 480 };
        SDL_RenderTexture(s_ren, t, &src, &dst);
    }
}

static void present(void)
{
    draw_picture();
    SDL_RenderPresent(s_ren);
}

/* ---------------------------------------------------------------- controllers */

enum {
    B_SELECT = 1 << 0, B_L3 = 1 << 1, B_R3 = 1 << 2, B_START = 1 << 3,
    B_UP = 1 << 4, B_RIGHT = 1 << 5, B_DOWN = 1 << 6, B_LEFT = 1 << 7,
    B_L2 = 1 << 8, B_R2 = 1 << 9, B_L1 = 1 << 10, B_R1 = 1 << 11,
    B_TRIANGLE = 1 << 12, B_CIRCLE = 1 << 13, B_CROSS = 1 << 14, B_SQUARE = 1 << 15,
};

static uint8_t axis8(Sint16 v) { return (uint8_t)((v + 32768) >> 8); }

/* --input FILE: scripted buttons for tests, one rule a line: START END PERIOD HOLD BUTTONS
 * (vertical blanks; the buttons are held while (vblank - START) % PERIOD < HOLD), BUTTONS
 * as names joined by '+': UP DOWN LEFT RIGHT CROSS CIRCLE SQUARE TRIANGLE L1 R1 L2 R2
 * START SELECT L3 R3 */
typedef struct { long start, end, period, hold; uint16_t buttons; } InputRule;
static InputRule *s_rules;
static int s_n_rules;

static uint16_t button_bits(const char *names)
{
    static const struct { const char *name; uint16_t bit; } map[] = {
        { "UP", B_UP }, { "DOWN", B_DOWN }, { "LEFT", B_LEFT }, { "RIGHT", B_RIGHT },
        { "CROSS", B_CROSS }, { "CIRCLE", B_CIRCLE }, { "SQUARE", B_SQUARE }, { "TRIANGLE", B_TRIANGLE },
        { "L1", B_L1 }, { "R1", B_R1 }, { "L2", B_L2 }, { "R2", B_R2 },
        { "START", B_START }, { "SELECT", B_SELECT }, { "L3", B_L3 }, { "R3", B_R3 },
    };
    uint16_t bits = 0;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", names);
    for (char *t = strtok(buf, "+"); t; t = strtok(NULL, "+"))
        for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i)
            if (!strcmp(t, map[i].name)) bits |= map[i].bit;
    return bits;
}

static void load_input_script(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "a2: cannot read %s\n", path); exit(2); }
    char line[512], names[256];
    int cap = 0;
    while (fgets(line, sizeof line, f)) {
        InputRule r;
        if (line[0] == '#' || sscanf(line, "%ld %ld %ld %ld %255s", &r.start, &r.end, &r.period, &r.hold, names) != 5) continue;
        r.buttons = button_bits(names);
        if (r.period < 1) r.period = 1;
        if (s_n_rules == cap) s_rules = realloc(s_rules, sizeof *s_rules * (size_t)(cap = cap ? cap * 2 : 16));
        s_rules[s_n_rules++] = r;
    }
    fclose(f);
}

static uint16_t scripted_buttons(void)
{
    const long v = (long)s_vblanks;
    uint16_t bits = 0;
    for (int i = 0; i < s_n_rules; ++i) {
        const InputRule *r = &s_rules[i];
        if (v >= r->start && v < r->end && (v - r->start) % r->period < r->hold) bits |= r->buttons;
    }
    return bits;
}

void a2n_host_pad(int port, A2nPadState *out)
{
    memset(out, 0, sizeof *out);
    if (port != 0) return;
    out->connected = 1;
    out->analog = 1;
    out->lx = out->ly = out->rx = out->ry = 0x80;
    out->buttons = scripted_buttons();
    if (opt.headless) return;
    const bool *kb = SDL_GetKeyboardState(NULL);
    for (int b = 0; b < A2N_NBUTTONS; ++b)
        for (int i = 0; i < A2N_KEYS_PER_BUTTON; ++i)
            if (g_settings.key[b][i] && kb[g_settings.key[b][i]]) out->buttons |= (uint16_t)(1u << b);
    if (s_pad) {
        for (int b = 0; b < A2N_NBUTTONS; ++b) {
            const int p = g_settings.pad[b];
            const int down = p == A2N_PAD_TRIGGER_L2 ? SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000
                           : p == A2N_PAD_TRIGGER_R2 ? SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000
                           : p >= 0 && SDL_GetGamepadButton(s_pad, (SDL_GamepadButton)p);
            if (down) out->buttons |= (uint16_t)(1u << b);
        }
        out->lx = axis8(SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_LEFTX));
        out->ly = axis8(SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_LEFTY));
        out->rx = axis8(SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_RIGHTX));
        out->ry = axis8(SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_RIGHTY));
    }
}

void a2n_host_rumble(int port, uint8_t small, uint8_t big)
{
    if (port != 0) return;
    s_rumble_small = small;
    s_rumble_big = big;
}

static int s_menu_wanted;

static void open_first_gamepad(void)
{
    if (s_pad) return;
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    if (ids && n > 0) s_pad = SDL_OpenGamepad(ids[0]);
    SDL_free(ids);
}

/* ---------------------------------------------------------------- events */

static void run_menu(void);

static void handle_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_QUIT:
        SDL_Quit();
        exit(0);
    case SDL_EVENT_KEY_DOWN:
        if (e->key.scancode == SDL_SCANCODE_F11 ||
            (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & SDL_KMOD_ALT)))
            toggle_fullscreen();
        else if (e->key.scancode == SDL_SCANCODE_ESCAPE && g_settings.fullscreen)
            toggle_fullscreen();
        else if (e->key.scancode == SDL_SCANCODE_F1)
            s_menu_wanted = 1;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) s_menu_wanted = 1;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        open_first_gamepad();
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (s_pad && e->gdevice.which == SDL_GetGamepadID(s_pad)) {
            SDL_CloseGamepad(s_pad);
            s_pad = NULL;
            open_first_gamepad();
        }
        break;
    default:
        break;
    }
}


/* ---------------------------------------------------------------- settings menu (F1) */

static void save_settings(void) { a2n_settings_save(s_settings_path); }

static const char *key_label(int b, char *buf, size_t n)
{
    buf[0] = 0;
    for (int i = 0; i < A2N_KEYS_PER_BUTTON; ++i)
        if (g_settings.key[b][i]) snprintf(buf + strlen(buf), n - strlen(buf), "%s%s", buf[0] ? ", " : "",
                                           SDL_GetScancodeName((SDL_Scancode)g_settings.key[b][i]));
    if (!buf[0]) snprintf(buf, n, "-");
    return buf;
}

static const char *pad_label(int b)
{
    const int p = g_settings.pad[b];
    if (p == A2N_PAD_TRIGGER_L2) return "gachette gauche";
    if (p == A2N_PAD_TRIGGER_R2) return "gachette droite";
    if (p < 0) return "-";
    const char *s = SDL_GetGamepadStringForButton((SDL_GamepadButton)p);
    return s ? s : "?";
}

/* a key goes to one button only */
static void bind_key(int b, SDL_Scancode sc)
{
    for (int j = 0; j < A2N_NBUTTONS; ++j)
        for (int i = 0; i < A2N_KEYS_PER_BUTTON; ++i)
            if (g_settings.key[j][i] == (int)sc) g_settings.key[j][i] = 0;
    memset(g_settings.key[b], 0, sizeof g_settings.key[b]);
    g_settings.key[b][0] = (int)sc;
}

static void bind_pad(int b, int code)
{
    for (int j = 0; j < A2N_NBUTTONS; ++j)
        if (g_settings.pad[j] == code) g_settings.pad[j] = -1;
    g_settings.pad[b] = code;
}

enum { MENU_MAIN, MENU_KEYS, MENU_PAD };
enum { M_RES, M_ASPECT, M_FIT, M_SMOOTH, M_FULL, M_VSYNC, M_KEYS, M_PAD, M_DEFAULT_KEYS, M_CLOSE, M_COUNT };

static void menu_text(float x, float y, const char *s, int selected)
{
    SDL_SetRenderDrawColor(s_ren, selected ? 255 : 200, selected ? 220 : 200, selected ? 80 : 200, 255);
    SDL_RenderDebugText(s_ren, x / 1.5f, y / 1.5f, s);
}

static void run_menu(void)
{
    if (s_audio) SDL_PauseAudioStreamDevice(s_audio);
    int page = MENU_MAIN, sel = 0, waiting = 0, done = 0;
    SDL_SetRenderScale(s_ren, 1, 1);
    while (!done) {
        SDL_Event e;
        int up = 0, down = 0, left = 0, right = 0, ok = 0, back = 0;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) { save_settings(); SDL_Quit(); exit(0); }
            if (e.type == SDL_EVENT_GAMEPAD_ADDED) open_first_gamepad();
            if (waiting && page == MENU_KEYS && e.type == SDL_EVENT_KEY_DOWN) {
                if (e.key.scancode == SDL_SCANCODE_ESCAPE) { }
                else if (e.key.scancode == SDL_SCANCODE_DELETE) memset(g_settings.key[sel], 0, sizeof g_settings.key[sel]);
                else bind_key(sel, e.key.scancode);
                waiting = 0;
                continue;
            }
            if (waiting && page == MENU_PAD) {
                if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) { bind_pad(sel, e.gbutton.button); waiting = 0; }
                else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e.gaxis.value > 20000 &&
                         (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
                    bind_pad(sel, e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? A2N_PAD_TRIGGER_L2 : A2N_PAD_TRIGGER_R2);
                    waiting = 0;
                } else if (e.type == SDL_EVENT_KEY_DOWN) {
                    if (e.key.scancode == SDL_SCANCODE_DELETE) g_settings.pad[sel] = -1;
                    waiting = 0;
                }
                continue;
            }
            if (e.type == SDL_EVENT_KEY_DOWN) {
                switch (e.key.scancode) {
                case SDL_SCANCODE_UP: up = 1; break;
                case SDL_SCANCODE_DOWN: down = 1; break;
                case SDL_SCANCODE_LEFT: left = 1; break;
                case SDL_SCANCODE_RIGHT: right = 1; break;
                case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: ok = 1; break;
                case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_F1: back = 1; break;
                default: break;
                }
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                switch (e.gbutton.button) {
                case SDL_GAMEPAD_BUTTON_DPAD_UP: up = 1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: down = 1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT: left = 1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: right = 1; break;
                case SDL_GAMEPAD_BUTTON_SOUTH: ok = 1; break;
                case SDL_GAMEPAD_BUTTON_EAST: case SDL_GAMEPAD_BUTTON_GUIDE: back = 1; break;
                default: break;
                }
            }
        }
        const int count = page == MENU_MAIN ? M_COUNT : A2N_NBUTTONS + 1;
        if (!waiting) {
            if (up) sel = (sel + count - 1) % count;
            if (down) sel = (sel + 1) % count;
            if (back) {
                if (page == MENU_MAIN) done = 1;
                else { sel = page == MENU_KEYS ? M_KEYS : M_PAD; page = MENU_MAIN; }
            }
            if (page == MENU_MAIN) {
                const int step = right - left;
                if (sel == M_RES && (step || ok)) {
                    static const int steps[] = { 1, 2, 3, 4, 6, 8 };
                    int i = 0;
                    while (i < 5 && steps[i] < g_settings.render_scale) i++;
                    i = (i + (step ? step : 1) + 6) % 6;
                    g_settings.render_scale = steps[i];
                    apply_render_mode();
                }
                if (sel == M_ASPECT && (step || ok)) {
                    g_settings.aspect = (g_settings.aspect + (step ? step : 1) + A2N_ASPECT_COUNT) % A2N_ASPECT_COUNT;
                    apply_render_mode();
                }
                if (sel == M_FIT && (step || ok)) g_settings.fit = (g_settings.fit + (step ? step : 1) + A2N_FIT_COUNT) % A2N_FIT_COUNT, apply_fit();
                if (sel == M_SMOOTH && (step || ok)) g_settings.smooth = !g_settings.smooth, apply_filter();
                if (sel == M_FULL && (step || ok)) toggle_fullscreen();
                if (sel == M_VSYNC && (step || ok)) g_settings.vsync = !g_settings.vsync, SDL_SetRenderVSync(s_ren, g_settings.vsync);
                if (ok && sel == M_KEYS) { page = MENU_KEYS; sel = 0; }
                if (ok && sel == M_PAD) { page = MENU_PAD; sel = 0; }
                if (ok && sel == M_DEFAULT_KEYS) {
                    const A2nSettings keep = g_settings;
                    a2n_settings_defaults();
                    const A2nSettings def = g_settings;
                    g_settings = keep;
                    memcpy(g_settings.key, def.key, sizeof g_settings.key);
                    memcpy(g_settings.pad, def.pad, sizeof g_settings.pad);
                }
                if (ok && sel == M_CLOSE) done = 1;
            } else if (ok) {
                if (sel == A2N_NBUTTONS) { page = MENU_MAIN; sel = 0; }
                else waiting = 1;
            }
        }

        draw_picture();
        SDL_SetRenderDrawBlendMode(s_ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(s_ren, 0, 0, 24, 215);
        const SDL_FRect all = { 0, 0, (float)(640 + 4 * s_extra), 480 };
        SDL_RenderFillRect(s_ren, &all);
        SDL_SetRenderScale(s_ren, 1.5f, 1.5f);
        char line[200], keys[160];
        if (page == MENU_MAIN) {
            menu_text(40, 30, "ALUNDRA 2 - REGLAGES", 0);
            const char *fit_name[] = { "entiere, bandes noires", "multiple entier", "etiree" };
            if (g_settings.render_scale > 1) snprintf(line, sizeof line, "Definition : %dx (%dx%d)", g_settings.render_scale, 320 * g_settings.render_scale, 240 * g_settings.render_scale);
            else snprintf(line, sizeof line, "Definition : d'origine (320x240)");
            menu_text(40, 40, line, sel == M_RES);
            snprintf(line, sizeof line, "Format de l'image : %s%s", A2N_ASPECT_NAMES[g_settings.aspect], g_settings.aspect && g_settings.render_scale < 2 ? " (definition 2x)" : "");
            menu_text(40, 70, line, sel == M_ASPECT);
            snprintf(line, sizeof line, "Image dans la fenetre : %s", fit_name[g_settings.fit]); menu_text(40, 100, line, sel == M_FIT);
            snprintf(line, sizeof line, "Lissage de l'image : %s", g_settings.smooth ? "oui" : "non"); menu_text(40, 130, line, sel == M_SMOOTH);
            snprintf(line, sizeof line, "Plein ecran : %s", g_settings.fullscreen ? "oui" : "non"); menu_text(40, 160, line, sel == M_FULL);
            snprintf(line, sizeof line, "Synchronisation verticale : %s", g_settings.vsync ? "oui" : "non"); menu_text(40, 190, line, sel == M_VSYNC);
            menu_text(40, 230, "Touches du clavier...", sel == M_KEYS);
            menu_text(40, 260, "Boutons de la manette...", sel == M_PAD);
            menu_text(40, 290, "Remettre les touches par defaut", sel == M_DEFAULT_KEYS);
            menu_text(40, 330, "Fermer", sel == M_CLOSE);
            menu_text(40, 400, "Haut/bas : choisir", 0);
            menu_text(40, 420, "Gauche/droite ou Entree : changer", 0);
            menu_text(40, 440, "Echap : fermer", 0);
        } else {
            menu_text(40, 20, page == MENU_KEYS ? "TOUCHES DU CLAVIER" : "BOUTONS DE LA MANETTE", 0);
            for (int b = 0; b < A2N_NBUTTONS; ++b) {
                if (waiting && b == sel) snprintf(line, sizeof line, "%-9s  ...", A2N_BUTTON_NAMES[b]);
                else snprintf(line, sizeof line, "%-9s  %s", A2N_BUTTON_NAMES[b], page == MENU_KEYS ? key_label(b, keys, sizeof keys) : pad_label(b));
                menu_text(40, 50 + b * 17.0f, line, sel == b);
            }
            menu_text(40, 50 + A2N_NBUTTONS * 17.0f + 6, "Retour", sel == A2N_NBUTTONS);
            menu_text(40, 420, waiting ? (page == MENU_KEYS ? "Appuyez sur une touche" : "Appuyez sur un bouton")
                                       : "Entree : changer ce bouton", 0);
            menu_text(40, 440, waiting ? (page == MENU_KEYS ? "Echap : annuler   Suppr : effacer" : "Clavier : annuler")
                                       : "Echap : retour", 0);
        }
        SDL_SetRenderScale(s_ren, 1, 1);
        SDL_SetRenderDrawBlendMode(s_ren, SDL_BLENDMODE_NONE);
        if (getenv("A2_MENU_SHOT")) {            /* test: save the menu's picture and leave */
            SDL_Surface *shot = SDL_RenderReadPixels(s_ren, NULL);
            if (shot) { SDL_SaveBMP(shot, getenv("A2_MENU_SHOT")); SDL_DestroySurface(shot); }
            if (getenv("A2_MENU_PAGE") && page == MENU_MAIN) { page = atoi(getenv("A2_MENU_PAGE")); sel = 0; setenv("A2_MENU_SHOT", "/tmp/a2n/menu2.bmp", 1); continue; }
            done = 1;
        }
        SDL_RenderPresent(s_ren);
        SDL_Delay(16);
    }
    save_settings();
    if (s_audio) { SDL_ClearAudioStream(s_audio); SDL_ResumeAudioStreamDevice(s_audio); }
}

/* ---------------------------------------------------------------- sound */

/* --dump-audio FILE: the mixed sound as a 44.1 kHz stereo WAV (diagnostics) */
static FILE *s_wav;
static uint32_t s_wav_frames;

static void wav_header(FILE *f, uint32_t frames)
{
    const uint32_t data = frames * 4, riff = 36 + data, fmt_size = 16, rate = 44100, bps = 44100 * 4;
    const uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt_size, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f);
    fwrite(&bps, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fseek(f, 0, SEEK_END);
}

static void wav_close(void)
{
    if (!s_wav) return;
    wav_header(s_wav, s_wav_frames);
    fclose(s_wav);
    s_wav = NULL;
}

void a2n_host_audio(const int16_t *stereo, int frames)
{
    if (s_wav) {
        fwrite(stereo, 4, (size_t)frames, s_wav);
        s_wav_frames += (uint32_t)frames;
    }
    if (!s_audio) return;
    /* keep at most ~150 ms queued: the host clock and the sound card drift apart */
    if (SDL_GetAudioStreamQueued(s_audio) > 44100 * 4 * 15 / 100) return;
    SDL_PutAudioStreamData(s_audio, stereo, frames * 4);
}

static void open_audio(void)
{
    if (opt.headless) return;
    const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, 44100 };
    s_audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!s_audio) { fprintf(stderr, "a2: no sound: %s\n", SDL_GetError()); return; }
    SDL_ResumeAudioStreamDevice(s_audio);
}

/* ---------------------------------------------------------------- vertical blank */

static void dump(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(p, 1, n, f);
    fclose(f);
}

/* the picture on screen as a BMP file (--shot-every N: diagnostics, headless runs) */
static void screenshot(const char *path)
{
    int x, y, w, h, depth24, on;
    a2n_gpu_display(&x, &y, &w, &h, &depth24, &on);
    if (w <= 0 || h <= 0) return;
    if (w > 1024) w = 1024;
    if (h > 512) h = 512;
    if (on && movie_playing()) {                                                    /* the HD movie frame */
        char vp[1200];
        snprintf(vp, sizeof vp, "%s/%05u.png", s_video_dir, (unsigned)a2n_movie_frame());
        SDL_Surface *img = SDL_LoadPNG(vp);
        if (img) { SDL_SaveBMP(img, path); SDL_DestroySurface(img); return; }
    }
    int hd_scale = 0, hd_extra = 0;
    size_t hd_stride = 0;
    const uint32_t *hd = a2n_gpu_hd(&hd_scale, &hd_extra, &hd_stride);
    const int E = w == 320 ? hd_extra : 0;
    if (hd && hd_scale > 1 && on && !depth24 && x + w + E <= 1024 && x - E >= -hd_extra && y + h <= 512) {   /* the HD picture */
        SDL_Surface *hs = SDL_CreateSurface((w + 2 * E) * hd_scale, h * hd_scale, SDL_PIXELFORMAT_RGB24);
        if (!hs) return;
        for (int j = 0; j < h * hd_scale; ++j) {
            uint8_t *row = (uint8_t *)hs->pixels + j * hs->pitch;
            const uint32_t *src = hd + (size_t)(y * hd_scale + j) * hd_stride + (ptrdiff_t)(x - E) * hd_scale;
            for (int i = 0; i < (w + 2 * E) * hd_scale; ++i) {
                row[i * 3] = (uint8_t)(src[i] >> 16);
                row[i * 3 + 1] = (uint8_t)(src[i] >> 8);
                row[i * 3 + 2] = (uint8_t)src[i];
            }
        }
        SDL_SaveBMP(hs, path);
        SDL_DestroySurface(hs);
        return;
    }
    SDL_Surface *s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGB24);
    if (!s) return;
    const uint16_t *vram = a2n_gpu_vram();
    const uint8_t *bytes = (const uint8_t *)vram;
    for (int j = 0; j < h; ++j) {
        uint8_t *row = (uint8_t *)s->pixels + j * s->pitch;
        for (int i = 0; i < w; ++i) {
            uint8_t r = 0, g = 0, b = 0;
            if (!on) {
            } else if (depth24) {
                const int bx = x * 2 + i * 3;
                const uint8_t *p = bytes + (((y + j) & 511) * 2048);
                r = p[(bx) & 2047];
                g = p[(bx + 1) & 2047];
                b = p[(bx + 2) & 2047];
            } else {
                const uint16_t c = vram[((y + j) & 511) * 1024 + ((x + i) & 1023)];
                r = (uint8_t)((c & 31) << 3);
                g = (uint8_t)(((c >> 5) & 31) << 3);
                b = (uint8_t)(((c >> 10) & 31) << 3);
            }
            row[i * 3] = r;
            row[i * 3 + 1] = g;
            row[i * 3 + 2] = b;
        }
    }
    SDL_SaveBMP(s, path);
    SDL_DestroySurface(s);
}

static void finish_run(void)
{
    wav_close();
    if (opt.dump_vram) dump(opt.dump_vram, a2n_gpu_vram(), 1024 * 512 * 2);
    if (opt.dump_ram) dump(opt.dump_ram, a2n_ram, A2N_RAM_SIZE);
}

/* A2_POKE=vblank:addr=value[:size][,...]: write guest memory at given vertical blanks (tests;
 * size 1, 2 or 4 bytes, 4 by default) */
static void pokes(void)
{
    static const char *list;
    static int init;
    if (!init) { init = 1; list = getenv("A2_POKE"); }
    if (!list) return;
    for (const char *p = list; p && *p;) {
        unsigned long v = 0;
        unsigned a = 0, val = 0, size = 4;
        if (sscanf(p, "%lu:%x=%x:%u", &v, &a, &val, &size) >= 3 && v == s_vblanks) {
            if (size == 1) a2n_w8(a, (uint8_t)val);
            else if (size == 2) a2n_w16(a, (uint16_t)val);
            else a2n_w32(a, val);
            fprintf(stderr, "a2: poke %08x = %x (%u bytes) at vblank %lu\n", a, val, size, v);
        }
        p = strchr(p, ',');
        if (p) p++;
    }
}

void a2n_host_vblank(void)
{
    s_vblanks++;
    if (a2n_movie_frame() != s_movie_seen) { s_movie_seen = a2n_movie_frame(); s_movie_changed = s_vblanks; }
    pokes();
    if (opt.shot_every > 0 && s_vblanks % (uint64_t)opt.shot_every == 0) {
        char p[1100];
        snprintf(p, sizeof p, "%s_%06llu.bmp", opt.shot_prefix, (unsigned long long)s_vblanks);
        screenshot(p);
    }
    if (opt.frames >= 0 && (long)s_vblanks >= opt.frames) {
        finish_run();
        fprintf(stderr, "a2: stopped after %ld vertical blanks\n", opt.frames);
        a2n_print_stack();
        exit(0);
    }
    if (opt.headless) return;
    SDL_Event e;
    while (SDL_PollEvent(&e)) handle_event(&e);
    if (s_menu_wanted || (getenv("A2_MENU_SHOT") && s_vblanks == 200)) { s_menu_wanted = 0; run_menu(); if (getenv("A2_MENU_SHOT")) exit(0); }
    if (s_pad) SDL_RumbleGamepad(s_pad, s_rumble_small ? 0xFFFF : 0, (Uint16)(s_rumble_big * 257u), 100);
    present();
}

/* ---------------------------------------------------------------- first launch: import */

static SDL_AtomicInt s_progress;      /* per mille */
static SDL_AtomicInt s_import_done;
static const char *s_import_error;
static char s_import_path[1024];

static void import_progress(double f, void *ctx)
{
    (void)ctx;
    const int pm = (int)(f * 1000);
    if (opt.headless && pm / 10 != SDL_GetAtomicInt(&s_progress) / 10) fprintf(stderr, "\ra2: import %3d %%", pm / 10);
    SDL_SetAtomicInt(&s_progress, pm);
}

static int SDLCALL import_thread(void *ud)
{
    (void)ud;
    s_import_error = a2n_disc_import(s_import_path, s_data, import_progress, NULL);
    SDL_SetAtomicInt(&s_import_done, 1);
    return 0;
}

static SDL_AtomicInt s_dialog_state;   /* 0 waiting, 1 chosen, 2 cancelled */
static char s_dialog_path[1024];

static void SDLCALL dialog_done(void *ud, const char *const *files, int filter)
{
    (void)ud;
    (void)filter;
    if (files && files[0]) {
        snprintf(s_dialog_path, sizeof s_dialog_path, "%s", files[0]);
        SDL_SetAtomicInt(&s_dialog_state, 1);
    } else {
        SDL_SetAtomicInt(&s_dialog_state, 2);
    }
}

static void draw_text_screen(const char *const *lines, int n, int progress)
{
    SDL_SetRenderDrawColor(s_ren, 8, 12, 32, 255);
    SDL_RenderClear(s_ren);
    SDL_SetRenderDrawColor(s_ren, 230, 230, 230, 255);
    for (int i = 0; i < n; ++i) SDL_RenderDebugText(s_ren, 32, (float)(48 + i * 16), lines[i]);
    if (progress >= 0) {
        const SDL_FRect frame = { 32, 400, 576, 20 }, bar = { 34, 402, 572.0f * (float)progress / 1000.0f, 16 };
        SDL_RenderRect(s_ren, &frame);
        SDL_SetRenderDrawColor(s_ren, 80, 160, 255, 255);
        SDL_RenderFillRect(s_ren, &bar);
    }
    SDL_RenderPresent(s_ren);
}

/* import `image` into the data folder, with a progress bar; 1 on success */
static int run_import(const char *image)
{
    snprintf(s_import_path, sizeof s_import_path, "%s", image);
    SDL_SetAtomicInt(&s_progress, 0);
    SDL_SetAtomicInt(&s_import_done, 0);
    s_import_error = NULL;
    if (opt.headless) {
        import_thread(NULL);
        fprintf(stderr, "\n");
    } else {
        SDL_Thread *t = SDL_CreateThread(import_thread, "import", NULL);
        while (!SDL_GetAtomicInt(&s_import_done)) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                if (e.type == SDL_EVENT_QUIT) { SDL_Quit(); exit(0); }
            char pct[64];
            snprintf(pct, sizeof pct, "Import en cours : %d %%", SDL_GetAtomicInt(&s_progress) / 10);
            const char *lines[] = { "Alundra 2 - installation", "", "Copie des fichiers de votre disque...", "",
                                    pct, "", "L'image du disque ne sera plus necessaire ensuite." };
            draw_text_screen(lines, 7, SDL_GetAtomicInt(&s_progress));
            SDL_Delay(30);
        }
        SDL_WaitThread(t, NULL);
    }
    if (s_import_error) {
        message(1, "Import impossible : %s", s_import_error);
        return 0;
    }
    return 1;
}

static void first_launch(void)
{
    open_window();
    static const SDL_DialogFileFilter filters[] = {
        { "Image de disque PlayStation (.cue, .bin)", "cue;bin" },
        { "Tous les fichiers", "*" },
    };
    for (;;) {
        SDL_SetAtomicInt(&s_dialog_state, 0);
        int asked = 0;
        for (;;) {
            SDL_Event e;
            int go = 0;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT) { SDL_Quit(); exit(0); }
                if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                    e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)
                    go = 1;
            }
            if (go && !asked) {
                asked = 1;
                SDL_ShowOpenFileDialog(dialog_done, NULL, s_win, filters, 2, NULL, false);
            }
            const int st = SDL_GetAtomicInt(&s_dialog_state);
            if (st == 1) break;
            if (st == 2) { asked = 0; SDL_SetAtomicInt(&s_dialog_state, 0); }
            const char *lines[] = {
                "Alundra 2 - premier lancement", "",
                "Le jeu utilise les fichiers de VOTRE disque :", "Alundra 2 version francaise (SLES-02601).", "",
                "Faites une image du disque (.cue + .bin, mode 2/2352)", "avec votre lecteur, puis choisissez-la.", "",
                "Appuyez sur une touche pour choisir le fichier .cue", "", "Les fichiers seront copies dans :", s_data,
            };
            draw_text_screen(lines, 12, -1);
            SDL_Delay(30);
        }
        if (run_import(s_dialog_path) && a2n_disc_open(s_data)) return;
    }
}

/* --verify-disc IMAGE.bin: compare every sector the drive would read with the image */
static int verify_disc(const char *bin)
{
    FILE *f = fopen(bin, "rb");
    if (!f) { fprintf(stderr, "a2: cannot open %s\n", bin); return 1; }
    uint8_t a[2352], b[2352];
    uint32_t data_bad = 0, header_bad = 0, missing = 0;
    const uint32_t n = a2n_disc_sectors();
    for (uint32_t lba = 0; lba < n; ++lba) {
        if (fread(a, 1, sizeof a, f) != sizeof a) { missing++; break; }
        if (!a2n_disc_read(lba, b)) { missing++; continue; }
        if (memcmp(a + 24, b + 24, 2048)) {
            if (data_bad++ < 5) fprintf(stderr, "a2: sector %u: data differs\n", lba);
        } else if (memcmp(a, b, 24)) {
            if (header_bad++ < 8) {
                fprintf(stderr, "a2: sector %u header:", lba);
                for (int i = 12; i < 24; ++i) fprintf(stderr, " %02x/%02x", a[i], b[i]);
                fprintf(stderr, "\n");
            }
        }
    }
    fclose(f);
    fprintf(stderr, "a2: %u sectors: %u with different data, %u with a different header only, %u unreadable\n", n,
            data_bad, header_bad, missing);
    return data_bad || missing ? 1 : 0;
}

/* ---------------------------------------------------------------- main */

static void usage(void)
{
    fprintf(stderr,
            "usage: alundra2 [--data DIR] [--saves DIR] [--import IMAGE.cue] [--fullscreen]\n"
            "                [--scale N] [--hd N] [--aspect 16:9] [--textures DIR] [--dump-textures DIR] [--video DIR] [--audio DIR] [--smooth] [--vsync] [--headless] [--frames N]\n"
            "                [--dump-vram FILE] [--dump-ram FILE]\n");
}

int main(int argc, char *argv[])
{
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--headless")) opt.headless = 1;
        else if (!strcmp(a, "--fullscreen")) opt.cli_fullscreen = 1;
        else if (!strcmp(a, "--smooth")) opt.cli_smooth = 1;
        else if (!strcmp(a, "--vsync")) opt.cli_vsync = 1;
        else if (!strcmp(a, "--data") && v) opt.data_opt = argv[++i];
        else if (!strcmp(a, "--saves") && v) opt.saves_opt = argv[++i];
        else if (!strcmp(a, "--import") && v) opt.import = argv[++i];
        else if (!strcmp(a, "--scale") && v) opt.cli_scale = atoi(argv[++i]);
        else if (!strcmp(a, "--frames") && v) opt.frames = atol(argv[++i]);
        else if (!strcmp(a, "--dump-vram") && v) opt.dump_vram = argv[++i];
        else if (!strcmp(a, "--dump-ram") && v) opt.dump_ram = argv[++i];
        else if (!strcmp(a, "--shot-every") && v) opt.shot_every = atol(argv[++i]);
        else if (!strcmp(a, "--input") && v) load_input_script(argv[++i]);
        else if (!strcmp(a, "--verify-disc") && v) opt.verify = argv[++i];
        else if (!strcmp(a, "--self-test")) opt.self_test = 1;
        else if (!strcmp(a, "--write-settings")) opt.write_settings = 1;
        else if (!strcmp(a, "--hd") && v) opt.cli_hd = atoi(argv[++i]);
        else if (!strcmp(a, "--aspect") && v) opt.cli_aspect = argv[++i];
        else if (!strcmp(a, "--textures") && v) opt.textures = argv[++i];
        else if (!strcmp(a, "--video") && v) opt.video = argv[++i];
        else if (!strcmp(a, "--audio") && v) opt.audio = argv[++i];
        else if (!strcmp(a, "--dump-textures") && v) opt.dump_textures = argv[++i];
        else if (!strcmp(a, "--dump-audio") && v) {
            s_wav = fopen(argv[++i], "wb");
            if (s_wav) wav_header(s_wav, 0);
        }
        else if (!strcmp(a, "--shot-prefix") && v) opt.shot_prefix = argv[++i];
        else if (!strncmp(a, "-psn_", 5)) { }                      /* macOS Finder */
        else { usage(); return 2; }
    }
    if (!SDL_Init(opt.headless ? 0 : SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "a2: SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetAppMetadata(TITLE, "1.0", "alundra2-fr");
    choose_dirs();
    a2n_settings_load(s_settings_path);
    if (opt.cli_fullscreen) g_settings.fullscreen = 1;
    if (opt.cli_smooth) g_settings.smooth = 1;
    if (opt.cli_vsync) g_settings.vsync = 1;
    if (opt.cli_scale > 0) g_settings.window_scale = opt.cli_scale;
    if (opt.cli_hd > 0) g_settings.render_scale = opt.cli_hd;
    for (int i = 0; opt.cli_aspect && i < A2N_ASPECT_COUNT; ++i)
        if (!SDL_strcasecmp(opt.cli_aspect, A2N_ASPECT_NAMES[i])) g_settings.aspect = i;
    if (opt.write_settings) return a2n_settings_save(s_settings_path) ? 0 : 1;

    if (opt.self_test) return a2n_card_self_test();
    if (opt.import && !run_import(opt.import)) return 1;
    if (!a2n_disc_open(s_data)) {
        if (opt.headless) {
            fprintf(stderr, "a2: no imported disc in %s (use --import alundra.cue)\n", s_data);
            return 1;
        }
        first_launch();
    }
    if (opt.verify) return verify_disc(opt.verify);
    size_t size = 0;
    void *exe = a2n_host_load("files/SLES_026.01", &size);
    if (!exe || !a2n_load_exe(exe, size)) {
        message(1, "Le dossier de données %s est incomplet (SLES_026.01). Supprimez-le et relancez le jeu.", s_data);
        return 1;
    }
    SDL_free(exe);

    open_window();
    apply_render_mode();
    {   /* HD textures: --textures DIR, else hd/textures in the user's folder when it exists */
        char dir[1100];
        char *pref = SDL_GetPrefPath(NULL, "alundra2-fr");
        const char *pref2 = pref;
        snprintf(dir, sizeof dir, "%shd/textures", pref ? pref : "./");
        const char *rep = opt.textures ? opt.textures : SDL_GetPathInfo(dir, NULL) ? dir : NULL;
        gpu_tex_init(rep, opt.dump_textures);
        snprintf(dir, sizeof dir, "%shd/video", pref2 ? pref2 : "./");
        if (opt.video) snprintf(s_video_dir, sizeof s_video_dir, "%s", opt.video);
        else if (SDL_GetPathInfo(dir, NULL)) snprintf(s_video_dir, sizeof s_video_dir, "%s", dir);
        snprintf(dir, sizeof dir, "%shd/audio", pref2 ? pref2 : "./");
        if (opt.audio) a2n_xa_use_replacement(opt.audio);
        else if (SDL_GetPathInfo(dir, NULL)) a2n_xa_use_replacement(dir);
        SDL_free(pref);
    }
    open_audio();
    open_first_gamepad();
    if (getenv("A2_WATCHDOG")) {
        s_watch_last = SDL_GetTicks();
        SDL_AddTimer((Uint32)(atoi(getenv("A2_WATCHDOG")) * 1000), watchdog, NULL);
    }
    a2n_run();
    return 0;
}
