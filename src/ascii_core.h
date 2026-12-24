/* ============================================================================
   ascii_core.h - portable ASCII/ANSI video frame renderer.
   Pure C99 + math.h. No other dependencies.

   Turns an RGB frame into a terminal image made of latin letters and digits,
   per-cell 24-bit colour, with controlled "boiling" of the glyphs.

   Pipeline per frame
     1. box-filter every cell          -> average colour + luminance + contrast
     2. auto-levels (2nd/98th pct)     -> the picture always uses the full range
     3. tone curve + ordered dither    -> glyph picked from the density ramp
     4. phosphor persistence           -> previous frame bleeds through a little
     5. glyph boil / glitch + colour   -> ANSI string, colour escapes deduped
   ============================================================================ */
#ifndef ASCII_CORE_H
#define ASCII_CORE_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---------------------------------------------------------------- charsets */

/* Density ramp, ordered by ink coverage: letters + digits + a few symbols,
   exactly as a terminal renders them. */
static const char ASCII_RAMP[] =
    " `.'-,:;~!*\\/()r|<>+vlx][YczLjs=inuJtT1f}{%VwkoF4ZS3aAe$q&O90@EWDQR8Ng#B";

/* Characters used for the "boiling" glitch layer. */
static const char ASCII_GLITCH[] =
    "0123456789ABCDEFXY#%$&@*+=/\\|<>[]{}";

typedef struct {
    int cols, rows;
    int mode;       /* 0 truecolour 1 xterm256 2 green 3 amber 4 ice 5 mono */
    int flicker;    /* 0..100 : how much the glyphs boil */
    int scanlines;  /* dim every other row, CRT style */
    int autolevel;  /* 0..100: how hard the histogram is stretched per frame */

    /* tuning, all dimensionless */
    double gamma;        /* <1 brightens midtones */
    double local_weight; /* local contrast -> extra ramp push */
    double sat;          /* saturation boost */
    double env_floor;    /* brightness of the darkest visible cell */
    double persist;      /* 0..1 phosphor trail from the previous frame */
    double fizz;         /* per-cell colour jitter */
    double lo_pct, hi_pct; /* autocontrast percentiles, 0..1 */
    int dark_cut;        /* RGB sum below this renders as a plain space */

    /* scratch */
    unsigned char *cell_rgb;  /* 3 bytes per cell */
    float *cell_lum;          /* 1 float per cell */
    unsigned char *prev_lum;  /* previous frame, for persistence */
    int have_prev;

    char *out;
    size_t cap, len;

    double avg_lum; /* last frame, for the HUD */
} ascii_ctx;

/* --------------------------------------------------------------- utilities */

static inline unsigned ascii_rnd(unsigned *s) {
    unsigned x = *s ? *s : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x;
    return x;
}

static inline char *ascii_put_uint(char *p, unsigned v) {
    char tmp[4];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    while (n) *p++ = tmp[--n];
    return p;
}

static inline int ascii_clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

static void ascii_reserve(ascii_ctx *c, size_t need) {
    if (need <= c->cap) return;
    size_t cap = c->cap ? c->cap : 8192;
    while (cap < need) cap <<= 1;
    char *p = (char *)realloc(c->out, cap);
    if (!p) { c->len = 0; return; }
    c->out = p;
    c->cap = cap;
}

static void ascii_alloc_cells(ascii_ctx *c) {
    size_t n = (size_t)c->cols * c->rows;
    free(c->cell_rgb); free(c->cell_lum); free(c->prev_lum);
    c->cell_rgb = (unsigned char *)malloc(n * 3);
    c->cell_lum = (float *)malloc(n * sizeof(float));
    c->prev_lum = (unsigned char *)calloc(n, 1);
    c->have_prev = 0;
    ascii_reserve(c, n * 24 + (size_t)c->rows * 12 + 64);
}

/* ------------------------------------------------------------ construction */

static void ascii_init(ascii_ctx *c, int cols, int rows) {
    memset(c, 0, sizeof(*c));
    c->cols = cols > 0 ? cols : 1;
    c->rows = rows > 0 ? rows : 1;
    c->mode = 0;
    c->flicker = 45;
    c->scanlines = 1;
    c->autolevel = 30;
    c->gamma = 0.95;
    c->local_weight = 0.18;
    c->sat = 1.35;
    c->env_floor = 0.20;
    c->persist = 0.18;
    c->fizz = 0.05;
    c->lo_pct = 0.02;
    c->hi_pct = 0.985;
    c->dark_cut = 22;
    ascii_alloc_cells(c);
}

static void ascii_free(ascii_ctx *c) {
    free(c->cell_rgb); free(c->cell_lum); free(c->prev_lum); free(c->out);
    c->cell_rgb = NULL; c->cell_lum = NULL; c->prev_lum = NULL; c->out = NULL;
    c->cap = c->len = 0;
}

static void ascii_resize(ascii_ctx *c, int cols, int rows) {
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (cols == c->cols && rows == c->rows) return;
    c->cols = cols; c->rows = rows;
    ascii_alloc_cells(c);
}

/* ------------------------------------------------------------------ colour */

static const unsigned char CUBE6[6] = {0, 95, 135, 175, 215, 255};

static int rgb_to_256(int r, int g, int b) {
    int ri = (r * 5 + 127) / 255, gi = (g * 5 + 127) / 255, bi = (b * 5 + 127) / 255;
    int cr = CUBE6[ri], cg = CUBE6[gi], cb = CUBE6[bi];
    int cube_err = (cr - r) * (cr - r) + (cg - g) * (cg - g) + (cb - b) * (cb - b);
    int gray_avg = (r + g + b) / 3;
    int k = (gray_avg - 8) / 10;
    if (k < 0) k = 0;
    if (k > 23) k = 23;
    int gv = 8 + k * 10;
    int gray_err = (gv - r) * (gv - r) + (gv - g) * (gv - g) + (gv - b) * (gv - b);
    return gray_err < cube_err ? 232 + k : 16 + 36 * ri + 6 * gi + bi;
}

/* Bayer 4x4 ordered dither, breaks up ramp banding */
static const signed char BAYER4[16] = {
    -8, 0, -6, 2, 4, -4, 6, -2, -5, 3, -7, 1, 7, -1, 5, -3};

#define ASCII_SAMPLES 5 /* box filter taps per axis */

/* ------------------------------------------------------------------ render */

static size_t ascii_frame(ascii_ctx *c, const unsigned char *rgb, int w, int h,
                          int stride, int row0, int col0, unsigned frame, unsigned *seed) {
    (void)frame;
    if (w <= 0 || h <= 0 || !c->cell_lum) return 0;
    const int cols = c->cols, rows = c->rows;
    size_t need = (size_t)cols * rows * 24 + (size_t)rows * 12 + 64;
    ascii_reserve(c, need);
    if (!c->out || c->cap < need) return 0;

    unsigned rng = *seed ? *seed : 0x9E3779B9u;
    unsigned char *cell_rgb = c->cell_rgb;
    float *cell_lum = c->cell_lum;

    /* ---------------------------------------------------------- pass 1: cells */
    float lum_min = 1e9f, lum_max = -1e9f;
    for (int cy = 0; cy < rows; cy++) {
        int y0 = (int)((long long)cy * h / rows);
        int y1 = (int)((long long)(cy + 1) * h / rows);
        if (y1 <= y0) y1 = y0 + 1;
        int stepy = (y1 - y0) / ASCII_SAMPLES; if (stepy < 1) stepy = 1;

        for (int cx = 0; cx < cols; cx++) {
            int x0 = (int)((long long)cx * w / cols);
            int x1 = (int)((long long)(cx + 1) * w / cols);
            if (x1 <= x0) x1 = x0 + 1;
            int stepx = (x1 - x0) / ASCII_SAMPLES; if (stepx < 1) stepx = 1;

            unsigned sr = 0, sg = 0, sb = 0, cnt = 0;
            int mn = 255, mx = 0;
            for (int y = y0; y < y1; y += stepy) {
                const unsigned char *row = rgb + (size_t)y * stride;
                for (int x = x0; x < x1; x += stepx) {
                    const unsigned char *px = row + (size_t)x * 3;
                    unsigned r = px[0], g = px[1], b = px[2];
                    sr += r; sg += g; sb += b; cnt++;
                    int l = (int)((r * 54 + g * 183 + b * 19) >> 8);
                    if (l < mn) mn = l;
                    if (l > mx) mx = l;
                }
            }
            if (!cnt) cnt = 1;
            int i = cy * cols + cx;
            cell_rgb[i * 3 + 0] = (unsigned char)(sr / cnt);
            cell_rgb[i * 3 + 1] = (unsigned char)(sg / cnt);
            cell_rgb[i * 3 + 2] = (unsigned char)(sb / cnt);

            double lum = (cell_rgb[i * 3] * 0.2126 + cell_rgb[i * 3 + 1] * 0.7152 +
                          cell_rgb[i * 3 + 2] * 0.0722) / 255.0;
            double local = (mx - mn) / 255.0;
            lum += local * c->local_weight;
            if (lum < 0) lum = 0;
            if (lum > 1) lum = 1;
            cell_lum[i] = (float)lum;
            if (lum < lum_min) lum_min = (float)lum;
            if (lum > lum_max) lum_max = (float)lum;
        }
    }

    /* -------------------------------------------------- pass 1b: auto-levels */
    double lo = 0.0, hi = 1.0;
    if (c->autolevel > 0 && cols * rows > 32) {
        enum { NB = 64 };
        int hist[NB];
        memset(hist, 0, sizeof(hist));
        int total = cols * rows;
        for (int i = 0; i < total; i++) {
            int b = (int)(cell_lum[i] * (NB - 1) + 0.5f);
            if (b < 0) b = 0;
            if (b > NB - 1) b = NB - 1;
            hist[b]++;
        }
        int need_lo = (int)(total * c->lo_pct);
        int need_hi = (int)(total * (1.0 - c->hi_pct));
        int acc = 0, blo = 0, bhi = NB - 1;
        for (int i = 0; i < NB; i++) { acc += hist[i]; if (acc >= need_lo) { blo = i; break; } }
        acc = 0;
        for (int i = NB - 1; i >= 0; i--) { acc += hist[i]; if (acc >= need_hi) { bhi = i; break; } }
        if (bhi - blo >= 2) { lo = blo / (double)(NB - 1); hi = bhi / (double)(NB - 1); }
    }
    const double span = (hi - lo) > 0.02 ? (hi - lo) : 1.0;
    const double inv_span = 1.0 / span;
    const double alw = c->autolevel / 100.0;

    /* ------------------------------------------------------ pass 2: emit ANSI */
    const int flick = c->flicker;
    const int ramp_len = (int)sizeof(ASCII_RAMP) - 1;
    const double persist = c->persist;
    char *p = c->out;
    double lum_sum = 0;

    for (int cy = 0; cy < rows; cy++) {
        *p++ = '\x1b'; *p++ = '[';
        p = ascii_put_uint(p, (unsigned)(row0 + cy));
        *p++ = ';';
        if (col0 > 1) p = ascii_put_uint(p, (unsigned)col0);
        else *p++ = '1';
        *p++ = 'H';

        int last_r = -1, last_g = -1, last_b = -1;
        for (int cx = 0; cx < cols; cx++) {
            int i = cy * cols + cx;
            double raw = cell_lum[i];
            double stretched = (raw - lo) * inv_span;
            if (stretched < 0) stretched = 0;
            if (stretched > 1) stretched = 1;
            double l = raw * (1.0 - alw) + stretched * alw;

            l = pow(l, c->gamma);
            l = l * l * (3 - 2 * l) * 0.30 + l * 0.70; /* gentle shoulder */

            if (c->have_prev && persist > 0.0) {
                double prev = c->prev_lum[i] / 255.0;
                l = l * (1.0 - persist) + prev * persist;
            }
            double bayer = BAYER4[((cy & 3) << 2) | (cx & 3)] * 0.010;
            double ls = l + bayer;
            if (ls < 0) ls = 0;
            if (ls > 1) ls = 1;
            c->prev_lum[i] = (unsigned char)(ls * 255.0);
            lum_sum += l;

            int ci = (int)(ls * (ramp_len - 1) + 0.5);
            if (ci < 0) ci = 0;
            if (ci >= ramp_len) ci = ramp_len - 1;

            /* ---- glyph boil ---- */
            char ch = ASCII_RAMP[ci];
            unsigned rr = ascii_rnd(&rng);
            if (flick > 0 && ls > 0.02) {
                /* a few percent of cells hop to a neighbouring glyph: the
                   text looks alive without destroying the picture */
                unsigned jitterp = (unsigned)(flick * 12) / 10u;
                if ((rr % 1000u) < jitterp) {
                    int span2 = 2 + flick / 22;
                    int off = (int)((rr >> 8) % (unsigned)(span2 * 2 + 1)) - span2;
                    int j = ci + off;
                    if (j < 1) j = 1;
                    if (j >= ramp_len) j = ramp_len - 1;
                    ch = ASCII_RAMP[j];
                }
                /* rare corrupted glyph flash */
                if ((rr % 4000u) < 2u + (unsigned)(flick / 12)) {
                    ch = ASCII_GLITCH[(rr >> 12) % (sizeof(ASCII_GLITCH) - 1)];
                }
            }

            /* ---- colour ---- */
            int r = cell_rgb[i * 3], g = cell_rgb[i * 3 + 1], b = cell_rgb[i * 3 + 2];
            double gray = (r + g + b) / 3.0;
            double fr = gray + (r - gray) * c->sat;
            double fg = gray + (g - gray) * c->sat;
            double fb = gray + (b - gray) * c->sat;

            double env = c->env_floor + (1.0 - c->env_floor) * l;
            fr *= env; fg *= env; fb *= env;

            unsigned r2 = ascii_rnd(&rng);
            double fizz = (flick / 100.0) * c->fizz;
            fr *= 1.0 + fizz * (double)((int)(r2 & 15) - 7) / 7.0;
            fb *= 1.0 + fizz * (double)((int)((r2 >> 4) & 15) - 7) / 7.0;

            if (c->scanlines && (cy & 1)) { fr *= 0.84; fg *= 0.84; fb *= 0.84; }

            int ir = ascii_clamp255((int)fr), ig = ascii_clamp255((int)fg), ib = ascii_clamp255((int)fb);
            switch (c->mode) {
            case 2: ir = ascii_clamp255((int)(l * 70 + 10)); ig = ascii_clamp255((int)(l * 255)); ib = ascii_clamp255((int)(l * 90 + 6)); break;
            case 3: ir = ascii_clamp255((int)(l * 255)); ig = ascii_clamp255((int)(l * 152)); ib = ascii_clamp255((int)(l * 34)); break;
            case 4: ir = ascii_clamp255((int)(l * 60)); ig = ascii_clamp255((int)(l * 175)); ib = ascii_clamp255((int)(l * 255)); break;
            case 5: ir = ig = ib = ascii_clamp255((int)(l * 232)); break;
            default: break;
            }

            if (ch == ' ' || (ir + ig + ib) < c->dark_cut) { *p++ = ' '; continue; }

            if (ir != last_r || ig != last_g || ib != last_b) {
                if (c->mode == 1) {
                    int q = rgb_to_256(ir, ig, ib);
                    *p++ = '\x1b'; *p++ = '['; *p++ = '3'; *p++ = '8';
                    *p++ = ';'; *p++ = '5'; *p++ = ';';
                    p = ascii_put_uint(p, (unsigned)q); *p++ = 'm';
                } else {
                    *p++ = '\x1b'; *p++ = '['; *p++ = '3'; *p++ = '8';
                    *p++ = ';'; *p++ = '2'; *p++ = ';';
                    p = ascii_put_uint(p, (unsigned)ir); *p++ = ';';
                    p = ascii_put_uint(p, (unsigned)ig); *p++ = ';';
                    p = ascii_put_uint(p, (unsigned)ib); *p++ = 'm';
                }
                last_r = ir; last_g = ig; last_b = ib;
            }
            *p++ = ch;
        }
    }
    *p++ = '\x1b'; *p++ = '['; *p++ = '0'; *p++ = 'm';

    c->have_prev = 1;
    c->len = (size_t)(p - c->out);
    *seed = rng;
    c->avg_lum = cols * rows ? lum_sum / (double)(cols * rows) : 0;
    return c->len;
}

#endif /* ASCII_CORE_H */
