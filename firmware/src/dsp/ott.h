/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut OTT: three bands, each pulled up when quiet and down when loud, on the whole mix (stereo, linked) */
#pragma once
#include "x0x_param.h"
enum { OTT_DEPTH, OTT_LOW, OTT_MID, OTT_HIGH, OTT_NPARAMS };
typedef struct { uint8_t pot[OTT_NPARAMS]; float z[2][4], env[3], g[3], wet; int k; } ott_t;
void ott_init(ott_t *o);
const x0x_param_t *ott_param(int i);
void ott_set(ott_t *o, int i, int v);
void ott_process(ott_t *o, float *l, float *r, int n);
