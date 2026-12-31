/* test.sh golden: the upmixer against the prototype it came from (../g80-upmix), sample by sample. Build with -DPROTO for the prototype. */
#include <upmix.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
int main(void)
{
#ifdef PROTO
    upmix_cfg cfg = {UPMIX_CPU, UPMIX_CLASSIC, 0}; upmix *u = upmix_open(&cfg, NULL, 0); enum { UPMIX_ON = UPMIX_CLASSIC };
#else
    upmix *u = upmix_open();
#endif
    static float in[2 * UPMIX_BLOCK], y[UPMIX_CH][UPMIX_BLOCK] __attribute__((aligned(16))); float *const p[UPMIX_CH] = {y[0], y[1], y[2], y[3], y[4], y[5]};
    static const float amount[2][4] = {UPMIX_HOUSE, {-9, -9, -14, -14}};
    unsigned s = 7; upmix_set_mode(u, UPMIX_ON);
    for (int b = 0; b < 400; b++) {
        if (b % 100 == 0) { upmix_set_amounts(u, amount[b / 100 % 2]); upmix_set_mode(u, b == 300 ? UPMIX_OFF : UPMIX_ON); }
        for (int i = 0; i < UPMIX_BLOCK; i++) {
            float n[2]; for (int k = 0; k < 2; k++) { s = s * 1103515245 + 12345; n[k] = (float)(s >> 16 & 0x7fff) / 32768 - .5f; }
            float m = .3f * sinf((float)(b * UPMIX_BLOCK + i) * .03f); in[2 * i] = m + .3f * n[0] * (float)(b / 7 % 3); in[2 * i + 1] = m * .5f + .3f * n[1] * (float)(b / 5 % 2);
        }
        upmix_process_f(u, in, p); fwrite(y, sizeof y, 1, stdout);
    }
    upmix_close(u); return 0;
}
