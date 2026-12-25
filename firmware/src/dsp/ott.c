/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut OTT (ott.h). The bands add back to the input exactly, so at rest nothing changes */
#include "ott.h"
#include "fastmath.h"
#define CTL 16
static const x0x_param_t P[OTT_NPARAMS] = {{"OTT", 127, 0, 0}, {"LOW", 127, 64, 0}, {"MID", 127, 64, 0}, {"HIGH", 127, 64, 0}};
const x0x_param_t *ott_param(int i) { return i >= 0 && i < OTT_NPARAMS ? &P[i] : 0; }
void ott_init(ott_t *o)
{
    uint8_t *z = (uint8_t *)o;
    unsigned i;
    for (i = 0; i < sizeof *o; i++) z[i] = 0;
    for (i = 0; i < OTT_NPARAMS; i++) o->pot[i] = P[i].def;
    o->g[0] = o->g[1] = o->g[2] = 1.0f;
}
void ott_set(ott_t *o, int i, int v) { if (i >= 0 && i < OTT_NPARAMS) o->pot[i] = (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v); }

void ott_process(ott_t *o, float *l, float *r, int n)
{
    static const float AT[3] = {0.022f, 0.045f, 0.09f}, RE[3] = {0.0022f, 0.0036f, 0.0055f};   /* a control step */
    static const float TG[3] = {-4.0f, -3.4f, -3.0f};                                        /* log2 of each band's target */
    const float want = (float)o->pot[OTT_DEPTH] * (1.0f / 127.0f);
    float *x[2], pk[3], g[3], dg[3];
    int i, j, c, b, m;
    if (!o->pot[OTT_DEPTH] && o->wet < 1e-4f) {
        o->wet = 0.0f;
        return;
    }
    x[0] = l; x[1] = r;
    for (i = 0; i < n; i += m) {
        float w0 = o->wet, dw;
        m = n - i < CTL ? n - i : CTL;
        o->wet += (want - o->wet) * 0.03f;
        dw = (o->wet - w0) / (float)m;
        for (b = 0; b < 3; b++) {
            float e = fm_log2f(o->env[b] + 1e-5f), d = TG[b] - e, k;
            k = d > 0.0f ? d * 0.45f : d * 0.6f;               /* up when quiet, down when loud */
            if (k > 2.2f) k = 2.2f;                            /* +13 dB at most, */
            if (e < -10.0f) k *= e < -14.0f ? 0.0f : (e + 14.0f) * 0.25f;   /* and silence stays silent */
            k += (float)((int)o->pot[OTT_LOW + b] - 64) * (2.0f / 63.0f);
            k = fm_exp2f(k);
            g[b] = o->g[b];
            dg[b] = (k - g[b]) * 0.25f / (float)m;
            o->g[b] += (k - g[b]) * 0.25f;
            pk[b] = 0.0f;
        }
        for (c = 0; c < 2; c++) {
            float *y = x[c] + i, *z = o->z[c], a0 = g[0], a1 = g[1], a2 = g[2], w = w0;
            for (j = 0; j < m; j++) {
                float s = y[j], lo, md, hi;
                z[0] += (s - z[0]) * 0.0142f;  z[1] += (z[0] - z[1]) * 0.0142f;     /* 100 Hz */
                z[2] += (s - z[2]) * 0.2998f;  z[3] += (z[2] - z[3]) * 0.2998f;     /* 2.5 kHz */
                lo = z[1]; hi = s - z[3]; md = z[3] - z[1];
                a0 += dg[0]; a1 += dg[1]; a2 += dg[2]; w += dw;
                if (fm_fabsf(lo) > pk[0]) pk[0] = fm_fabsf(lo);
                if (fm_fabsf(md) > pk[1]) pk[1] = fm_fabsf(md);
                if (fm_fabsf(hi) > pk[2]) pk[2] = fm_fabsf(hi);
                y[j] = s + ((lo * a0 + md * a1 + hi * a2) - s) * w;
            }
        }
        for (b = 0; b < 3; b++)
            o->env[b] += (pk[b] - o->env[b]) * (pk[b] > o->env[b] ? AT[b] * 6.0f : RE[b] * 4.0f);
    }
    for (c = 0; c < 2; c++)
        for (j = 0; j < 4; j++)
            o->z[c][j] = fm_flush(o->z[c][j]);
}
