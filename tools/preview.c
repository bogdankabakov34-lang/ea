/* tools/preview.c - Linux harness for ascii_core.h.
 *
 * Reads a raw RGB24 "movie" and writes ANSI frames, so the exact renderer that
 * ships inside ascii.exe can be eyeballed (and PNG-ified by tools/ansi2png.py).
 *
 * in : u32 w, u32 h, u32 frames, then frames*w*h*3 bytes (LE)
 * out: per frame: u32 len + len bytes of ANSI
 * usage: preview in.rgb out.ansi [cols] [rows] [mode] [flicker] [gamma]
 *                [persist] [env_floor] [sat] [autolevel]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../src/ascii_core.h"

static uint32_t rd32(FILE *f) {
    unsigned char b[4];
    if (fread(b, 1, 4, f) != 4) return 0;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void wr32(FILE *f, uint32_t v) {
    unsigned char b[4] = {(unsigned char)(v & 255), (unsigned char)((v >> 8) & 255),
                          (unsigned char)((v >> 16) & 255), (unsigned char)((v >> 24) & 255)};
    fwrite(b, 1, 4, f);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s in.rgb out.ansi [cols] [rows] [mode] [flicker] [gamma] [persist] [env_floor] [sat] [autolevel]\n", argv[0]);
        return 1;
    }
    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror("in"); return 1; }
    FILE *out = fopen(argv[2], "wb");
    if (!out) { perror("out"); return 1; }

    uint32_t w = rd32(in), h = rd32(in), n = rd32(in);
    ascii_ctx c;
    ascii_init(&c, argc > 3 ? atoi(argv[3]) : 160, argc > 4 ? atoi(argv[4]) : 45);
    if (argc > 5) c.mode = atoi(argv[5]);
    if (argc > 6) c.flicker = atoi(argv[6]);
    if (argc > 7) c.gamma = atof(argv[7]);
    if (argc > 8) c.persist = atof(argv[8]);
    if (argc > 9) c.env_floor = atof(argv[9]);
    if (argc > 10) c.sat = atof(argv[10]);
    if (argc > 11) c.autolevel = atoi(argv[11]);

    unsigned char *buf = malloc((size_t)w * h * 3);
    unsigned seed = 12345;
    for (uint32_t i = 0; i < n; i++) {
        if (fread(buf, 3, (size_t)w * h, in) != (size_t)w * h) break;
        size_t len = ascii_frame(&c, buf, (int)w, (int)h, (int)w * 3, 1, 1, i, &seed);
        wr32(out, (uint32_t)len);
        fwrite(c.out, 1, len, out);
    }
    fclose(in); fclose(out);
    ascii_free(&c);
    free(buf);
    fprintf(stderr, "rendered %ux%u frames %u -> %dx%d grid, mode %d gamma %.2f\n",
            w, h, n, c.cols, c.rows, c.mode, c.gamma);
    return 0;
}
