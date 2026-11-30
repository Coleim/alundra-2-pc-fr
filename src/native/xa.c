/*
 * xa.c - XA-ADPCM audio sectors (streamed music and voices) decoded for the sound chip.
 *
 * An audio sector holds 18 groups of 128 bytes; each group has 8 units of 28 four-bit
 * samples (or 4 units of eight-bit samples) with a shift and a prediction filter per unit.
 * Stereo sectors alternate left and right units. The output (37.8 or 18.9 kHz) is
 * resampled to the sound chip's 44.1 kHz and mixed in as its CD input (spu.c).
 */
#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native_modules.h"

static const int K0[4] = { 0, 60, 115, 98 };
static const int K1[4] = { 0, 0, -52, -55 };

static int s_old[2], s_older[2];
static double s_phase;
static int16_t s_hist[2][4];                    /* last input samples, per channel */

/* ---- HD replacement: sectors found by the CRC of their payload in hd/audio/index.bin
 * (made by tools/hd_audio.py), played from WAV files at their own sample rate ---- */

typedef struct { uint64_t key; uint16_t stream; uint32_t offset, length; } XaEntry;
typedef struct { FILE *f; long data; long frames; int rate, channels; } XaStream;

static XaEntry *s_entries;
static uint32_t s_n_entries;
static XaStream *s_streams;
static int s_n_streams;

static int wav_open(XaStream *w, const char *path)
{
    w->f = fopen(path, "rb");
    if (!w->f) return 0;
    uint8_t h[12];
    if (fread(h, 1, 12, w->f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return 0;
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, w->f) != 8) return 0;
        const uint32_t size = (uint32_t)c[4] | ((uint32_t)c[5] << 8) | ((uint32_t)c[6] << 16) | ((uint32_t)c[7] << 24);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t f[16];
            if (size < 16 || fread(f, 1, 16, w->f) != 16) return 0;
            w->channels = f[2] | (f[3] << 8);
            w->rate = (int)((uint32_t)f[4] | ((uint32_t)f[5] << 8) | ((uint32_t)f[6] << 16) | ((uint32_t)f[7] << 24));
            if ((f[14] | (f[15] << 8)) != 16 || (w->channels != 1 && w->channels != 2)) return 0;
            fseek(w->f, (long)size - 16 + (long)(size & 1), SEEK_CUR);
        } else if (!memcmp(c, "data", 4)) {
            w->data = ftell(w->f);
            w->frames = (long)size / (2 * w->channels);
            return w->channels > 0;
        } else {
            fseek(w->f, (long)size + (long)(size & 1), SEEK_CUR);
        }
    }
}

static int entry_cmp(const void *a, const void *b)
{
    const uint64_t x = ((const XaEntry *)a)->key, y = ((const XaEntry *)b)->key;
    return x < y ? -1 : x > y;
}

void a2n_xa_use_replacement(const char *dir)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/index.bin", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t m[8];
    uint32_t n_streams = 0, n_entries = 0;
    if (fread(m, 1, 4, f) != 4 || memcmp(m, "A2XI", 4) || fread(&n_streams, 4, 1, f) != 1 || n_streams > 4096) { fclose(f); return; }
    s_streams = calloc(n_streams, sizeof *s_streams);
    for (uint32_t i = 0; i < n_streams; ++i) {
        uint16_t len;
        char name[512];
        if (fread(&len, 2, 1, f) != 1 || len >= sizeof name || fread(name, 1, len, f) != len) break;
        name[len] = 0;
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!wav_open(&s_streams[i], path)) fprintf(stderr, "a2: HD audio: cannot use %s\n", path);
        s_n_streams++;
    }
    if (fread(&n_entries, 4, 1, f) == 1 && n_entries < 50000000u) {
        s_entries = malloc((size_t)n_entries * sizeof *s_entries);
        for (uint32_t i = 0; s_entries && i < n_entries; ++i) {
            uint8_t e[18];
            if (fread(e, 1, 18, f) != 18) break;
            XaEntry *x = &s_entries[s_n_entries++];
            memcpy(&x->key, e, 8);
            x->stream = (uint16_t)(e[8] | (e[9] << 8));
            memcpy(&x->offset, e + 10, 4);
            memcpy(&x->length, e + 14, 4);
        }
        if (s_entries) qsort(s_entries, s_n_entries, sizeof *s_entries, entry_cmp);
    }
    fclose(f);
    fprintf(stderr, "a2: HD audio: %u sectors in %d files (%s)\n", (unsigned)s_n_entries, s_n_streams, dir);
}

static uint64_t sector_key(const uint8_t *raw)
{
    const uint8_t *p = raw + 24;
    return ((uint64_t)SDL_crc32(0, p, 2304) << 32) | SDL_crc32(0x12345678u, p, 2304) ^ raw[19];
}

/* replacement samples of this sector into in[0], in[1] (at *rate); frames, or 0 */
static int replacement(const uint8_t *raw, int16_t (*in)[16384], double *rate)
{
    if (!s_n_entries) return 0;
    const uint64_t key = sector_key(raw);
    uint32_t lo = 0, hi = s_n_entries;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        if (s_entries[mid].key < key) lo = mid + 1; else hi = mid;
    }
    if (lo >= s_n_entries || s_entries[lo].key != key) return 0;
    const XaEntry *e = &s_entries[lo];
    if (e->stream >= s_n_streams || !s_streams[e->stream].f || e->length > 16384) return 0;
    const XaStream *w = &s_streams[e->stream];
    static int16_t buf[16384 * 2];
    if (fseek(w->f, w->data + (long)e->offset * 2 * w->channels, SEEK_SET)) return 0;
    const size_t got = fread(buf, 2 * (size_t)w->channels, e->length, w->f);
    for (size_t i = 0; i < got; ++i) {
        in[0][i] = buf[i * w->channels];
        in[1][i] = buf[i * w->channels + (w->channels - 1)];
    }
    *rate = w->rate;
    return (int)got;
}

void a2n_xa_reset(void)
{
    memset(s_old, 0, sizeof s_old);
    memset(s_older, 0, sizeof s_older);
    memset(s_hist, 0, sizeof s_hist);
    s_phase = 0;
}

static inline int16_t clamp16(int v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

static void decode_unit(const uint8_t *group, int unit, int eight_bit, int ch, int16_t *out)
{
    const uint8_t param = group[4 + unit];
    int shift = param & 0x0F;
    if (shift > 12) shift = 9;
    const int filter = (param >> 4) & 3;
    for (int j = 0; j < 28; ++j) {
        int s;
        if (eight_bit) s = (int16_t)(group[16 + j * 4 + unit] << 8);
        else s = (int16_t)(((group[16 + j * 4 + (unit >> 1)] >> ((unit & 1) * 4)) & 0xF) << 12);
        s >>= shift;
        s += (s_old[ch] * K0[filter] + s_older[ch] * K1[filter] + 32) >> 6;
        const int16_t v = clamp16(s);
        s_older[ch] = s_old[ch];
        s_old[ch] = v;
        out[j] = v;
    }
}

/* cubic interpolation between p1 and p2 at t in [0, 1) */
static inline int cubic(int p0, int p1, int p2, int p3, double t)
{
    const double a = -0.5 * p0 + 1.5 * p1 - 1.5 * p2 + 0.5 * p3;
    const double b = p0 - 2.5 * p1 + 2.0 * p2 - 0.5 * p3;
    const double c = -0.5 * p0 + 0.5 * p2;
    return (int)(((a * t + b) * t + c) * t + p1);
}

void a2n_xa_sector(const uint8_t *raw, int ll, int lr, int rr, int rl)
{
    const uint8_t coding = raw[19];
    const int stereo = coding & 1, half_rate = (coding >> 2) & 1, eight_bit = (coding >> 4) & 1;
    const int units = eight_bit ? 4 : 8;
    static int16_t in[2][16384];
    int n[2] = { 0, 0 };
    const uint8_t *data = raw + 24;
    for (int g = 0; g < 18; ++g) {
        const uint8_t *group = data + g * 128;
        for (int u = 0; u < units; ++u) {
            const int ch = stereo ? (u & 1) : 0;
            decode_unit(group, u, eight_bit, ch, in[ch] + n[ch]);
            n[ch] += 28;
        }
    }
    if (!stereo) { memcpy(in[1], in[0], sizeof(int16_t) * (size_t)n[0]); n[1] = n[0]; }

    double rate = half_rate ? 18900.0 : 37800.0;
    const int hd = replacement(raw, in, &rate);
    if (hd > 0) n[0] = n[1] = hd;
    /* resample to 44.1 kHz */
    const double step = rate / 44100.0;
    static int16_t out[2 * 16384];
    int frames = 0;
    const int count = n[0];
    while (frames < 16384) {
        const int i = (int)s_phase;
        if (i >= count) break;
        const double t = s_phase - i;
        int v[2];
        for (int ch = 0; ch < 2; ++ch) {
            const int16_t *h = s_hist[ch];
            const int p0 = i - 1 >= 0 ? in[ch][i - 1] : h[3];
            const int p1 = in[ch][i];
            const int p2 = i + 1 < count ? in[ch][i + 1] : in[ch][i];
            const int p3 = i + 2 < count ? in[ch][i + 2] : p2;
            v[ch] = cubic(p0, p1, p2, p3, t);
        }
        /* CD volume matrix (0x80 = 100 %) */
        out[frames * 2] = clamp16((v[0] * ll + v[1] * rl) >> 7);
        out[frames * 2 + 1] = clamp16((v[1] * rr + v[0] * lr) >> 7);
        frames++;
        s_phase += step;
    }
    s_phase -= count;
    for (int ch = 0; ch < 2; ++ch)
        for (int k = 0; k < 4; ++k) s_hist[ch][k] = count - 4 + k >= 0 ? in[ch][count - 4 + k] : 0;
    a2n_spu_cd_audio(out, frames, 44100);
}
