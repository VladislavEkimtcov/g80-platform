/* upmix.h: stereo -> 5.1, 48 kHz floats, one block (1024 frames) at a time and one block late. No allocation after upmix_open.
 * L = Lf + g C + g Ls and R = Rf + g C + g Rs with g = sqrt 1/2: what is given to center and rear is taken from the fronts, nothing is added. */
#ifndef UPMIX_H
#define UPMIX_H
#include <stddef.h>
#include <stdint.h>
enum { UPMIX_BLOCK = 1024 };
enum { UPMIX_FL, UPMIX_FR, UPMIX_FC, UPMIX_LFE, UPMIX_SL, UPMIX_SR, UPMIX_CH };      /* the order the unit's AC-3 encoder takes */
enum { UPMIX_OFF, UPMIX_ON };                                                         /* OFF: the fronts are the input, the rest is silent */
typedef struct upmix upmix;
upmix *upmix_open(void);                                                              /* NULL: no memory */
void upmix_process_f(upmix *u, const float *in, float *const out[UPMIX_CH]);          /* in: pairs; out: planar, aligned to 16 */
void upmix_set_mode(upmix *u, int mode);                                              /* both settings: crossfade over one block */
/* how much goes to the center and to the rear, dB against the input, -30 .. +6, each below and above 600 Hz */
#define UPMIX_HOUSE { -12.f, -12.f, -6.f, -6.f }                                      /* the middle of commercial 5.1 albums */
void upmix_set_amounts(upmix *u, const float db[4]);
void upmix_close(upmix *u);
#endif
