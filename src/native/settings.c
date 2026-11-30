/* settings.c - settings.ini: a plain "key = value" file, sections [video], [keyboard], [gamepad] */
#include "settings.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

A2nSettings g_settings;

const char *const A2N_BUTTON_NAMES[A2N_NBUTTONS] = {
    "SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT",
    "L2", "R2", "L1", "R1", "TRIANGLE", "CIRCLE", "CROSS", "SQUARE",
};
const char *const A2N_ASPECT_NAMES[A2N_ASPECT_COUNT] = { "4:3", "16:9", "16:10", "21:9", "32:9", "screen" };
const char *const A2N_FIT_NAMES[A2N_FIT_COUNT] = { "letterbox", "integer", "stretch" };

enum { SELECT, L3, R3, START, UP, RIGHT, DOWN, LEFT, L2, R2, L1, R1, TRIANGLE, CIRCLE, CROSS, SQUARE };

void a2n_settings_defaults(void)
{
    memset(&g_settings, 0, sizeof g_settings);
    g_settings.window_scale = 3;
    g_settings.fit = A2N_FIT_LETTERBOX;
    g_settings.render_scale = 1;
    for (int i = 0; i < A2N_NBUTTONS; ++i) g_settings.pad[i] = -1;

    int(*k)[A2N_KEYS_PER_BUTTON] = g_settings.key;
    k[UP][0] = SDL_SCANCODE_UP;       k[DOWN][0] = SDL_SCANCODE_DOWN;
    k[LEFT][0] = SDL_SCANCODE_LEFT;   k[RIGHT][0] = SDL_SCANCODE_RIGHT;
    k[CROSS][0] = SDL_SCANCODE_X;     k[CROSS][1] = SDL_SCANCODE_SPACE;
    k[CIRCLE][0] = SDL_SCANCODE_C;    k[SQUARE][0] = SDL_SCANCODE_Z;     k[TRIANGLE][0] = SDL_SCANCODE_S;
    k[L1][0] = SDL_SCANCODE_Q;        k[R1][0] = SDL_SCANCODE_E;
    k[L2][0] = SDL_SCANCODE_1;        k[R2][0] = SDL_SCANCODE_3;
    k[START][0] = SDL_SCANCODE_RETURN;
    k[SELECT][0] = SDL_SCANCODE_BACKSPACE; k[SELECT][1] = SDL_SCANCODE_RSHIFT;

    int *p = g_settings.pad;
    p[CROSS] = SDL_GAMEPAD_BUTTON_SOUTH;    p[CIRCLE] = SDL_GAMEPAD_BUTTON_EAST;
    p[SQUARE] = SDL_GAMEPAD_BUTTON_WEST;    p[TRIANGLE] = SDL_GAMEPAD_BUTTON_NORTH;
    p[SELECT] = SDL_GAMEPAD_BUTTON_BACK;    p[START] = SDL_GAMEPAD_BUTTON_START;
    p[L3] = SDL_GAMEPAD_BUTTON_LEFT_STICK;  p[R3] = SDL_GAMEPAD_BUTTON_RIGHT_STICK;
    p[L1] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER; p[R1] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    p[UP] = SDL_GAMEPAD_BUTTON_DPAD_UP;     p[DOWN] = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
    p[LEFT] = SDL_GAMEPAD_BUTTON_DPAD_LEFT; p[RIGHT] = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
    p[L2] = A2N_PAD_TRIGGER_L2;             p[R2] = A2N_PAD_TRIGGER_R2;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static int button_index(const char *name)
{
    for (int i = 0; i < A2N_NBUTTONS; ++i)
        if (!SDL_strcasecmp(name, A2N_BUTTON_NAMES[i])) return i;
    return -1;
}

static void parse_keys(int button, char *value)
{
    int n = 0;
    memset(g_settings.key[button], 0, sizeof g_settings.key[button]);
    for (char *t = strtok(value, ","); t && n < A2N_KEYS_PER_BUTTON; t = strtok(NULL, ",")) {
        t = trim(t);
        if (!*t || !SDL_strcasecmp(t, "none")) continue;
        const SDL_Scancode sc = SDL_GetScancodeFromName(t);
        if (sc != SDL_SCANCODE_UNKNOWN) g_settings.key[button][n++] = (int)sc;
    }
}

static void parse_pad(int button, const char *value)
{
    if (!SDL_strcasecmp(value, "none")) { g_settings.pad[button] = -1; return; }
    if (!SDL_strcasecmp(value, "lefttrigger")) { g_settings.pad[button] = A2N_PAD_TRIGGER_L2; return; }
    if (!SDL_strcasecmp(value, "righttrigger")) { g_settings.pad[button] = A2N_PAD_TRIGGER_R2; return; }
    const SDL_GamepadButton b = SDL_GetGamepadButtonFromString(value);
    if (b != SDL_GAMEPAD_BUTTON_INVALID) g_settings.pad[button] = (int)b;
}

void a2n_settings_load(const char *path)
{
    a2n_settings_defaults();
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512], section[32] = "";
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) { *e = 0; snprintf(section, sizeof section, "%s", s + 1); }
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(s), *val = trim(eq + 1);
        if (!strcmp(section, "video")) {
            if (!strcmp(key, "fullscreen")) g_settings.fullscreen = atoi(val) != 0;
            else if (!strcmp(key, "window_scale")) g_settings.window_scale = atoi(val) < 1 ? 1 : atoi(val);
            else if (!strcmp(key, "smooth")) g_settings.smooth = atoi(val) != 0;
            else if (!strcmp(key, "vsync")) g_settings.vsync = atoi(val) != 0;
            else if (!strcmp(key, "render_scale")) g_settings.render_scale = atoi(val) < 1 ? 1 : atoi(val) > 16 ? 16 : atoi(val);
            else if (!strcmp(key, "aspect"))
                for (int i = 0; i < A2N_ASPECT_COUNT; ++i)
                    if (!SDL_strcasecmp(val, A2N_ASPECT_NAMES[i])) g_settings.aspect = i;
            else if (!strcmp(key, "fit"))
                for (int i = 0; i < A2N_FIT_COUNT; ++i)
                    if (!SDL_strcasecmp(val, A2N_FIT_NAMES[i])) g_settings.fit = i;
        } else if (!strcmp(section, "keyboard")) {
            const int b = button_index(key);
            if (b >= 0) parse_keys(b, val);
        } else if (!strcmp(section, "gamepad")) {
            const int b = button_index(key);
            if (b >= 0) parse_pad(b, val);
        }
    }
    fclose(f);
}

int a2n_settings_save(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fprintf(f, "# Alundra 2 settings. Edited by the in-game menu (F1); keys use SDL names\n"
               "# (https://wiki.libsdl.org/SDL3/SDL_Scancode), up to %d per button, or \"none\".\n\n"
               "[video]\nfullscreen = %d\nwindow_scale = %d\nsmooth = %d\nvsync = %d\nrender_scale = %d\naspect = %s\nfit = %s\n\n[keyboard]\n",
            A2N_KEYS_PER_BUTTON, g_settings.fullscreen, g_settings.window_scale, g_settings.smooth, g_settings.vsync, g_settings.render_scale,
            A2N_ASPECT_NAMES[g_settings.aspect], A2N_FIT_NAMES[g_settings.fit]);
    for (int b = 0; b < A2N_NBUTTONS; ++b) {
        fprintf(f, "%s = ", A2N_BUTTON_NAMES[b]);
        int n = 0;
        for (int i = 0; i < A2N_KEYS_PER_BUTTON; ++i) {
            const int sc = g_settings.key[b][i];
            if (sc) fprintf(f, "%s%s", n++ ? ", " : "", SDL_GetScancodeName((SDL_Scancode)sc));
        }
        fprintf(f, "%s\n", n ? "" : "none");
    }
    fprintf(f, "\n[gamepad]\n");
    for (int b = 0; b < A2N_NBUTTONS; ++b) {
        const int p = g_settings.pad[b];
        const char *name = p == A2N_PAD_TRIGGER_L2 ? "lefttrigger" : p == A2N_PAD_TRIGGER_R2 ? "righttrigger" :
                           p >= 0 ? SDL_GetGamepadStringForButton((SDL_GamepadButton)p) : NULL;
        fprintf(f, "%s = %s\n", A2N_BUTTON_NAMES[b], name ? name : "none");
    }
    fclose(f);
    return 1;
}
