/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut GLITCH (glitch.h) */
#include "glitch.h"
#include "fastmath.h"
static const char *const N_MODE[] = {"MIX", "STUT", "REV", "TAPE"};
static const char *const N_SIZE[] = {"MIX", "16TH", "32ND", "64TH"};
static const x0x_param_t P[GL_NPARAMS] = {{"GLITCH", 127, 0, 0}, {"MODE", 3, 0, N_MODE}, {"SIZE", 3, 0, N_SIZE}, {"A POS", 127, 0, 0}, {"B POS", 127, 80, 0}};
int glitch_nparams(void) { return GL_NPARAMS; }
const x0x_param_t *glitch_param(int i) { return i >= 0 && i < GL_NPARAMS ? &P[i] : 0; }
void glitch_init(glitch_t *g)
{
    uint8_t *z = (uint8_t *)g;
    unsigned i;
    for (i = 0; i < sizeof *g; i++)
        z[i] = 0;
    g->rng = 0x9E3779B9u;
}
void glitch_set(glitch_t *g, int i, int v)
{
    if (i >= 0 && i < GL_NPARAMS)
        g->pot[i] = (uint8_t)(v < 0 ? 0 : v > P[i].max ? P[i].max : v);
}
int glitch_active(const glitch_t *g) { return g->left > 0 || g->wet > 0.0f; }
static uint32_t rnd(glitch_t *g) { g->rng = g->rng * 1664525u + 1013904223u; return g->rng >> 16; }

void glitch_step(glitch_t *g, float st)
{
    int sz, len = (int)st;
    if (g->left > 64 || !g->pot[GL_AMOUNT])                  /* one at a time: a long one runs over its next step */
        return;
    if ((rnd(g) & 127u) >= (uint32_t)g->pot[GL_AMOUNT])
        return;
    g->mode = g->pot[GL_MODE] ? g->pot[GL_MODE] : 1 + (int)((rnd(g) * 5u >> 16) + 1u) / 2;   /* MIX: mostly stutters */
    if (g->mode > 3)
        g->mode = 3;
    sz = g->pot[GL_SIZE] ? g->pot[GL_SIZE] : 1 + (int)(rnd(g) % 3u);
    if (len > 2 * GLITCH_BUF - 256)
        len = 2 * GLITCH_BUF - 256;                          /* slow tempos: what the line holds */
    g->slice = len >> (sz - 1);
    g->len = g->left = g->mode == 1 && sz == 1 ? (int)st * 2 : (int)st;
    g->pos = 0;
    g->from = g->w;
}

void glitch_process(glitch_t *g, float *x, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        float in = x[i], y = in, e = 1.0f, tw = 0.0f;
        /* STUT records its first slice, then holds the line still; REV reads what was there before */
        int hold = g->left > 0 && (g->mode == 2 || (g->mode == 1 && g->pos >= g->slice));
        if (!hold) {
            g->dc += in;
            if (g->w & 1u) {
                float v = fm_clampf(g->dc * 0.5f, -1.99f, 1.99f);
                g->buf[(g->w >> 1) & (GLITCH_BUF - 1)] = (int16_t)(v * 16384.0f);
                g->dc = 0.0f;
            }
            g->w++;
        }
        if (g->left > 0) {
            float back = 0.0f, r, f;                         /* the read point, in full-rate samples from `from` */
            int p = g->pos, q = 0, k, sl = g->slice;
            if (g->mode == 1) {
                q = p % sl;
                back = (float)q;
                tw = p >= sl ? 1.0f : 0.0f;                  /* the first slice is the line itself */
            } else if (g->mode == 2) {
                q = p % sl;
                back = -(float)q - 4.0f;
                tw = 1.0f;
            } else {                                         /* the tape slows to a stop */
                float t = (float)p / (float)g->len;
                q = p; sl = g->len;
                back = (float)p - 0.5f * t * (float)p - 4.0f;
                e = 1.0f - t * t;
                tw = 1.0f;
            }
            if (tw > 0.0f) {                                 /* 1.5 ms at a slice's ends: no clicks */
                if (q < 64) e *= (float)q * (1.0f / 64.0f);
                if (sl - q < 64) e *= (float)(sl - q) * (1.0f / 64.0f);
            }
            r = back * 0.5f + (float)(2 * GLITCH_BUF);
            k = (int)r; f = r - (float)k;
            {
                uint32_t b = (g->from >> 1) + (uint32_t)k;
                float a0 = (float)g->buf[b & (GLITCH_BUF - 1)], a1 = (float)g->buf[(b + 1u) & (GLITCH_BUF - 1)];
                y = (a0 + (a1 - a0) * f) * (e * (1.0f / 16384.0f));
            }
            g->pos++;
            g->left--;
        }
        if (g->wet < tw) { g->wet += 1.0f / 64.0f; if (g->wet > tw) g->wet = tw; }
        else if (g->wet > tw) { g->wet -= 1.0f / 64.0f; if (g->wet < 0.0f) g->wet = 0.0f; }
        if (g->left > 0 || tw > 0.0f)
            x[i] = in + (y - in) * g->wet;
        else
            x[i] = in * (1.0f - g->wet);                     /* the line comes back */
    }
}
