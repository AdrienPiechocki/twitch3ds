// Compare les filtres rapides à la définition de la norme, sur des blocs au hasard.
#include "h264_fast.h"
#include <stdio.h>
#include <stdlib.h>

static int clip(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static int tap(const uint8_t* p, ptrdiff_t s) { return p[-2 * s] - 5 * p[-s] + 20 * p[0] + 20 * p[s] - 5 * p[2 * s] + p[3 * s]; }
enum { W = 32 };

int main(void) {
    static uint8_t src[W * 40], got[W * 24], want[W * 24];
    long checks = 0;
    srand(1);
    for (int round = 0; round < 3000; round++) {
        // Une fois sur deux, seulement des extrêmes : c'est là que les bornes jouent.
        for (int i = 0; i < (int)sizeof src; i++) src[i] = round & 1 ? (rand() & 1) * 255 : rand() & 255;
        for (int i = 0; i < (int)sizeof got; i++) got[i] = want[i] = rand() & 255;
        const uint8_t* s = src + W * 8 + 8 + round % 4;
        int avg = (round >> 1) & 1, kind = (round >> 2) % 4;
        if (kind == 0) {
            int x = rand() % 8, y = rand() % 8, h = rand() & 1 ? 8 : 4;
            (avg ? h264f_avg__chroma8 : h264f_put__chroma8)(got, s, W, h, x, y);
            for (int i = 0; i < h; i++)
                for (int j = 0; j < 8; j++) {
                    const uint8_t* p = s + i * W + j;
                    int v = ((8 - x) * (8 - y) * p[0] + x * (8 - y) * p[1] + (8 - x) * y * p[W] + x * y * p[W + 1] + 32) >> 6;
                    want[i * W + j] = avg ? (want[i * W + j] + v + 1) >> 1 : v;
                }
        } else {
            if (kind == 1) (avg ? h264f_avg__h8 : h264f_put__h8)(got, s, W, W);
            if (kind == 2) (avg ? h264f_avg__v8 : h264f_put__v8)(got, s, W, W);
            if (kind == 3) (avg ? h264f_avg__hv8 : h264f_put__hv8)(got, s, W, W);
            for (int i = 0; i < 8; i++)
                for (int j = 0; j < 8; j++) {
                    const uint8_t* p = s + i * W + j;
                    int v;
                    if (kind == 1) v = clip((tap(p, 1) + 16) >> 5);
                    else if (kind == 2) v = clip((tap(p, W) + 16) >> 5);
                    else v = clip((tap(p - 2 * W, 1) - 5 * tap(p - W, 1) + 20 * tap(p, 1) + 20 * tap(p + W, 1) -
                                   5 * tap(p + 2 * W, 1) + tap(p + 3 * W, 1) + 512) >> 10);
                    want[i * W + j] = avg ? (want[i * W + j] + v + 1) >> 1 : v;
                }
        }
        for (int i = 0; i < (int)sizeof got; i++, checks++)
            if (got[i] != want[i]) { printf("ECART tour %d sorte %d avg %d case %d : %d au lieu de %d\n", round, kind, avg, i, got[i], want[i]); return 1; }
    }
    printf("filtres identiques (%ld octets compares)\n", checks);
    return 0;
}
