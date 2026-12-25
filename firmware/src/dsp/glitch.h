/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut GLITCH: on some of the acid line's steps, the last bit of sound stutters, plays backwards
 * or stops like a tape. The line is kept at half rate: half the memory, and it sounds chewed. */
#pragma once
#include <stdint.h>
#include "x0x_param.h"
enum { GL_AMOUNT, GL_MODE, GL_SIZE, GL_APOS, GL_BPOS, GL_NPARAMS };   /* A POS, B POS: not a glitch, the 808's two places (bass.h), kept here */
#define GLITCH_BUF 4096                   /* half-rate samples (a power of two): 186 ms */
typedef struct {
    uint8_t pot[GL_NPARAMS];
    int16_t buf[GLITCH_BUF];
    uint32_t w, rng;                      /* samples written; */
    int left, len, slice, mode, pos;      /* full-rate samples: still to go, the whole glitch, one slice */
    uint32_t from;                        /* where in the line it started */
    float dc, wet;
} glitch_t;
void glitch_init(glitch_t *g);
int glitch_nparams(void);
const x0x_param_t *glitch_param(int i);
void glitch_set(glitch_t *g, int i, int v);
void glitch_step(glitch_t *g, float step_samples);     /* the acid line's step: maybe a glitch */
int glitch_active(const glitch_t *g);
void glitch_process(glitch_t *g, float *x, int n);
