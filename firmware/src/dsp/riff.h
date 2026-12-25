/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut: five acid lines for ARP (BASS and LEAD). They are fixed: nothing is drawn at random, nothing is written in
 * the pattern; the note held is their root. A bar of 16ths each: semitones above the root, and flags. */
#pragma once
#include <stdint.h>
#define NRIFF 5
/* the ACID page's pots, heard on these lines only: how much the filter whistles, the accents, the slides; the wave folded.
 * At their defaults a line is as its sound was made */
enum { AC_SQUELCH, AC_ACCENT, AC_SLIDE, AC_FOLD, AC_NPARAMS };
#define RA 32                              /* accent */
#define RS 64                              /* slides in from the one before, which is held up to it */
#define R_ 128                             /* a rest */
static const uint8_t RIFF[NRIFF][16] = {
    {0 | RA, 0, 12, 0 | RS, R_, 0, 12 | RA, 0,   0, R_, 10 | RA, 12 | RS, 0, 0, 7 | RA, 12 | RS},
    {0 | RA, R_, 0, 12 | RA, 0 | RS, R_, 0, 0,   12 | RA, 0, R_, 0, 10, 12 | RA | RS, R_, 0},
    {0, 12 | RA, 0, 0, 12 | RA, 0, 7, 12 | RS,   0, 12 | RA, 0, 0, 15 | RA, 12 | RS, 10, 0 | RS},
    {0 | RA, 0, 0, 3 | RS, 0, 12 | RA, 0, 0,     0 | RA, 0, 10, 12 | RS, 0, 7 | RA, 3, 0 | RS},
    {0 | RA, 0, R_, 7, 12 | RA | RS, 10 | RS, 7, R_,   3 | RA, 3, R_, 5, 7 | RA | RS, 0 | RS, 12 | RA, R_}};
static inline int riff_add(int r, int s) { return RIFF[r][s & 15] & 31; }
/* a step slides in from the one before: SLIDE takes the slides away at the bottom, and ties more and more notes up high */
static inline int riff_slide(int r, int s, int slide)
{
    const int c = RIFF[r][s & 15], p = RIFF[r][(s - 1) & 15];
    return slide < 14 ? 0 : (c & RS) ? 1 : !(c & R_) && !(p & R_) && (slide > 116 || (slide > 90 && (s & 1)));
}
/* an accent of ACCENT: octaves of filter for one at its usual depth, and its level */
static inline float riff_level(int acc, int pot)
{
    const float k = (float)pot * (1.0f / 64.0f), up = k > 1.0f ? k - 1.0f : 0.0f;
    return acc ? 1.0f + 0.33f * k : 1.0f - 0.3f * up;      /* past the middle the others step back */
}
/* a note's length: short and dry under the middle, longer over it */
static inline float riff_len(int slide) { const float k = (float)(slide - 64) * (1.0f / 63.0f); return 1.0f + (k < 0.0f ? 0.6f : 0.55f) * k; }
static inline int riff_is(int r, int s, int f) { return (RIFF[r][s & 15] & f) != 0; }
