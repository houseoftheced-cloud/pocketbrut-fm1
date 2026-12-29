/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut BASS (bass.h). Single precision only, no libm. */
#include "bass.h"
#include "fastmath.h"
#include "riff.h"

#define SR 44100.0f
static const char *const N_SOUND[] = {"SAW", "TURBO", "SQUARE", "REESE", "METAL", "808"};
static const char *const N_OO[] = {"OFF", "ON"};
static const char *const N_PAT[] = {"8TH", "OFFBT", "16TH", "ROLL", "GALOP", "OCT 8", "OCT16", "RUN", "ACID1", "ACID2", "ACID3", "ACID4", "ACID5", "BEAT1", "BEAT2", "BEAT3", "BEAT4", "BEAT5"};
static const char *const N_OCT[] = {"-2", "-1", "0", "+1"};
static const x0x_param_t P[BASS_NPARAMS] = {
    {"SOUND", BS_NUM - 1, BS_SAW, N_SOUND}, {"CUTOFF", 127, 66, 0}, {"RESO", 127, 34, 0}, {"SUB", 127, 42, 0},
    {"DRIVE", 127, 82, 0}, {"PUNCH", 127, 66, 0}, {"WIDTH", 127, 45, 0}, {"VOLUME", 127, 98, 0},
    {"ATTACK", 127, 0, 0}, {"DECAY", 127, 66, 0}, {"RELEAS", 127, 20, 0}, {"GLIDE", 127, 0, 0},
    {"ARP", 1, 1, N_OO}, {"PATTERN", 7 + NRIFF, 0, N_PAT}, {"OCTAVE", 3, 1, N_OCT}, {"LENGTH", 127, 90, 0}};
/* a bar of each pattern: a hit on step s where bit s is set, and what it adds to the note */
static const uint16_t HIT[8] = {0x5555, 0x4444, 0xFFFF, 0xEEEE, 0xDDDD, 0x5555, 0xFFFF, 0xFFFF};
static const int8_t ADD[8] = {0, 0, 12, 0, 7, 0, 12, 7};       /* RUN */

static const x0x_param_t ACP[AC_NPARAMS] = {{"SQUELCH", 127, 64, 0}, {"ACCENT", 127, 64, 0}, {"SLIDE", 127, 64, 0}, {"FOLD", 127, 0, 0}};
const x0x_param_t *acid_param(int i) { return i >= 0 && i < AC_NPARAMS ? &ACP[i] : 0; }
int bass_nparams(void) { return BASS_NPARAMS; }
const x0x_param_t *bass_param(int i) { return i >= 0 && i < BASS_NPARAMS ? &P[i] : 0; }

void bass_init(bass_t *b)
{
    uint8_t *z = (uint8_t *)b;
    unsigned i;
    for (i = 0; i < sizeof *b; i++)
        z[i] = 0;
    for (i = 0; i < BASS_NPARAMS; i++)
        b->pot[i] = P[i].def;
    for (i = 0; i < AC_NPARAMS; i++)
        b->acid[i] = ACP[i].def;
    b->idle = 1;
}

void bass_set(bass_t *b, int i, int v)
{
    if (i < 0 || i >= BASS_NPARAMS)
        return;
    v = v < 0 ? 0 : v > P[i].max ? P[i].max : v;
    if (i == BASS_ARP && v != b->pot[i])              /* switched while a note rings: it stops cleanly */
        bass_stop(b);
    b->pot[i] = (uint8_t)v;
}

static void hit(bass_t *b, int note, int vel, int slide, float len)
{
    int vp = !vel ? 70 : vel == 1 ? 100 : vel;
    note += 12 * ((int)b->pot[BASS_OCTAVE] - 2);
    while (note < 16) note += 12;                     /* E0: under that nothing is heard */
    b->inc_t = 440.0f / SR * fm_exp2f((float)(note - 69) * (1.0f / 12.0f));
    if ((!slide && !b->pot[BASS_GLIDE]) || b->idle)
        b->inc = b->inc_t;
    b->vel = vp >= 70 ? 1.0f + (float)(vp - 70) * (0.33f / 30.0f) : 0.2f + 0.8f * (float)vp * (1.0f / 70.0f);
    b->acc = (float)(vp - 70) * (vp >= 70 ? 0.8f / 30.0f : 0.8f / 75.0f);
    if (!slide || !b->gate) {
        b->stage = 0;
        b->env = 0.0f;
        b->drop = 1.0f;
        if (b->amp < 0.02f)                           /* from silence: the same start each time */
            b->ph[0] = b->ph[1] = 0;
    }
    b->slow = 0;
    b->gate = 1;
    b->left = len;
    b->idle = 0;
    b->quiet = 0;
}

static int cur_root(const bass_t *b) { return b->root[1] ? 1 : 0; }
int bass_pulsing(const bass_t *b) { return b->pot[BASS_ARP] && (b->root[0] || b->root[1]); }

static int hits(int p, int s) { return p > 7 ? !riff_is(p - 8, s, R_) : HIT[p] >> (s & 15) & 1; }

static void acid(bass_t *b, int r, int s, int first, float len16)   /* ACID1..5: accents and slides */
{
    const int w = cur_root(b), rest = riff_is(r, s, R_), a = !rest && riff_is(r, s, RA), v = b->rvel[w];
    const int d = b->acid[AC_SLIDE], sl = !first && !rest && riff_slide(r, s, d), on = riff_slide(r, s + 1, d);
    float len = (0.15f + 0.6f * (float)b->pot[BASS_LENGTH] * (1.0f / 127.0f)) * riff_len(d);
    hit(b, b->root[w] + (rest ? 0 : riff_add(r, s)), a ? 1 : v, sl, len16 * (on ? 1.4f : len > 0.96f ? 0.96f : len));
    b->slow = (uint8_t)sl;
    if (a) {
        b->acc = 1.5f * (float)b->acid[AC_ACCENT] * (1.0f / 64.0f);   /* an accent opens the filter, as on the silver box */
        b->vel = riff_level(1, b->acid[AC_ACCENT]);
    } else
        b->vel *= riff_level(0, b->acid[AC_ACCENT]);
    if (s < b->last16)                                /* another bar */
        b->bar++;
    b->last16 = (uint8_t)s;
    b->acc += riff_open(r, (unsigned)(b->bar & 3) * 16u + (unsigned)s);
}

static void pulse(bass_t *b, int step, int first, float len16)
{
    const int p = b->pot[BASS_PATTERN], s = step & 15, w = cur_root(b);
    int add = p == 5 ? (s & 2 ? 12 : 0) : p == 6 ? (s & 1 ? 12 : 0) : p == 7 ? ADD[s & 7] : 0, v = b->rvel[w], n = 1;
    if (p > 7) {
        acid(b, p - 8, s, first, len16);
        return;
    }
    while (n < 4 && !hits(p, s + n))  /* to the next one */
        n++;
    if (p == 2 && !(s & 3) && v != 1)                 /* 16ths: under the kick on the beat, then up: it rolls */
        v = (v ? v : 70) * 3 / 4;
    hit(b, b->root[w] + add, v, 0, len16 * (float)n * (0.12f + 0.86f * (float)b->pot[BASS_LENGTH] * (1.0f / 127.0f)));
}

void bass_note_on(bass_t *b, int note, int accent, int slide, int live, int step, float len16)
{
    const int p = b->pot[BASS_PATTERN];
    b->root[live] = note;
    b->rvel[live] = accent;
    if (!live && b->root[1])                          /* a finger is on it: the pattern waits */
        return;
    if (!b->pot[BASS_ARP])
        hit(b, note, accent, slide, 0.0f);
    else if (live || (p != 1 && p != 3) || hits(p, step))   /* (OFFBT and ROLL leave the beat alone) */
        pulse(b, step, 1, len16);
}

void bass_note_off(bass_t *b, int live)
{
    const int was = cur_root(b);
    b->root[live] = 0;
    if (was != live)
        return;
    if (live && b->root[0] && !b->pot[BASS_ARP])      /* the finger is gone, the pattern's note goes on */
        hit(b, b->root[0], b->rvel[0], 1, 0.0f);
    else if (!b->root[!live])
        b->gate = 0;
}

void bass_step(bass_t *b, int step, int tie, float len16)
{
    if (bass_pulsing(b) && (b->root[1] || tie) && hits(b->pot[BASS_PATTERN], step))
        pulse(b, step, 0, len16);
}

void bass_stop(bass_t *b)
{
    b->root[0] = b->root[1] = 0;
    b->gate = 0;
}

static inline uint32_t turns32(float t) { return (uint32_t)(int32_t)(t * 2147483648.0f) << 1; }   /* 0 <= t < 1 */
/* a saw as the slope of its parabola (keys.c) */
static inline float sq(uint32_t p) { float x = (float)(int32_t)p * (1.0f / 2147483648.0f); return x * x; }
static inline float qsin(uint32_t p)
{
    float x = (float)(int32_t)p * (1.0f / 4294967296.0f), y = x * (8.0f - 16.0f * fm_fabsf(x));
    return y + 0.225f * (y * fm_fabsf(y) - y);
}
static inline float sat(float x)
{
    float z;
    x = x > 3.0f ? 3.0f : x < -3.0f ? -3.0f : x;
    z = x * x;
    return x * (27.0f + z) / (27.0f + 9.0f * z);
}
/* seconds of a pot, 2 ms .. 6 s, as a one-pole step a control tick */
static float rate(int pot) { return 1.0f - fm_expf(-(float)BASS_CTL / (SR * 0.002f * fm_exp2f((float)pot * (11.55f / 127.0f)))); }

/* FOLD: the wave folded back on itself, further while the filter's envelope is up. t: turns of a sine over it, m: how much */
static inline float fold(float x, float t, float m, float lean)   /* lean: the note's own sine: a flat pulse would fold into silence */
{
    return x + m * (1.05f * qsin((uint32_t)(int32_t)((x * t + lean) * 268435456.0f) << 4) - x);
}

void bass_render(bass_t *b, float *out, int n)
{
    const int ac = b->pot[BASS_ARP] && b->pot[BASS_PATTERN] > 7;
    const float sq0 = ac ? (float)(b->acid[AC_SQUELCH] - 64) * (1.0f / 63.0f) : 0.0f, up = sq0 > 0.0f ? sq0 : 0.0f, dn = sq0 < 0.0f ? -sq0 : 0.0f;
    const float fo = ac ? (float)b->acid[AC_FOLD] * (1.0f / 127.0f) : 0.0f, fm = fo > 0.3f ? 1.0f : fo * (1.0f / 0.3f), ft = fo * (0.45f + 0.55f * fo);
    const float sk = (float)(b->acid[AC_SLIDE] - 64) * (1.0f / 63.0f), asl = 0.009f * fm_exp2f(sk > 0.0f ? -1.8f * sk : -3.0f * sk);
    const int snd = b->pot[BASS_SOUND];
    const float ra = rate(b->pot[BASS_ATTACK]), rd = rate(b->pot[BASS_DECAY]), rr = rate(b->pot[BASS_RELEASE]);
    const float wid = (float)b->pot[BASS_WIDTH] * (1.0f / 127.0f), dt = fm_exp2f((float)b->pot[BASS_DRIVE] * (5.0f / 127.0f));
    const float vt = (float)b->pot[BASS_VOLUME] * (float)b->pot[BASS_VOLUME] * (1.0f / 16129.0f);
    const float st = (float)b->pot[BASS_SUB] * (0.62f / 127.0f), mk = fm_exp2f((float)b->pot[BASS_DRIVE] * (-1.55f / 127.0f));
    const float base = (float)b->pot[BASS_CUTOFF] * (8.0f / 127.0f) - 0.9f * up - 1.1f * dn + 0.7f * fo, pn = (float)b->pot[BASS_PUNCH] * (5.0f / 127.0f) * (1.0f - 0.6f * dn) + 4.6f * up;
    const float hot = b->pot[BASS_RESO] > 100 ? (float)(b->pot[BASS_RESO] - 100) * (4.0f / 27.0f) : 0.0f;   /* its last quarter sings */
    float r2 = 1.31f / (1.0f + (float)b->pot[BASS_RESO] * (6.0f / 127.0f) + hot) * fm_exp2f(2.6f * dn - 1.8f * up);
    const float gl = b->pot[BASS_GLIDE] ? 1.0f - fm_expf(-(float)BASS_CTL / (SR * 0.006f * fm_exp2f((float)b->pot[BASS_GLIDE] * (5.0f / 127.0f)))) : b->slow ? asl : 0.02f;
    int i, j, m;
    for (i = 0; i < n; i++)
        out[i] = 0.0f;
    if (b->idle)
        return;
    r2 = r2 > 1.31f ? 1.31f : sq0 > 0.0f && r2 < 0.05f ? 0.05f : r2;
    if (b->drv < 1.0f) { b->drv = dt; b->vol = vt; b->sub = st; }
    for (i = 0; i < n; i += m) {
        float oct, g, a1, a2, a3, b1, b2, b3, tgt, da, d, c, y0, y, amp, dg, dc, x[BASS_CTL];
        uint32_t w, wu, wd, p0 = b->ph[0], p1 = b->ph[1], p2 = b->ph[2], ps = b->ph[0];
        m = n - i < BASS_CTL ? n - i : BASS_CTL;
        if (b->left > 0.0f && (b->left -= (float)m) <= 0.0f) {   /* the pulse is over */
            b->left = 0.0f;
            b->gate = 0;
        }
        b->drv += (dt - b->drv) * 0.05f;
        b->vol += (vt - b->vol) * 0.05f;
        b->sub += (st - b->sub) * 0.05f;
        b->inc += (b->inc_t - b->inc) * gl;
        if (b->stage == 0) {
            b->env += (1.15f - b->env) * ra * 3.0f;
            if (b->env >= 1.0f || ra > 0.1f) { b->env = 1.0f; b->stage = 1; }
            tgt = b->env;
        } else {
            b->env -= b->env * (b->gate ? rd : rr);
            tgt = snd == BS_808 ? b->env : 0.62f + 0.38f * b->env;   /* (an 808 dies away, however long it is held) */
        }
        tgt = b->gate ? tgt * b->vel : 0.0f;
        da = (tgt - b->amp) * (b->gate ? 0.4f : rr > 0.25f ? 0.25f : rr) / (float)m;
        oct = base + pn * b->env * b->env + b->acc + b->cut_mod;
        oct = oct < 0.0f ? 0.0f : oct > 8.6f ? 8.6f : oct;
        g = fm_tanf(FM_PI * 40.0f / SR * fm_exp2f(oct));          /* 40 Hz .. 15 kHz */
        a1 = 1.0f / (1.0f + g * (g + 1.85f)); a2 = g * a1; a3 = g * a2;
        b1 = 1.0f / (1.0f + g * (g + r2)); b2 = g * b1; b3 = g * b2;
        d = b->inc;
        if (snd == BS_808) {                          /* it falls on its note from two octaves up: the punch */
            b->drop *= 0.9744f;                       /* 14 ms */
            d *= 1.0f + 3.2f * b->drop;
        }
        w = turns32(d);
        switch (snd) {
        case BS_TURBO:                                /* three saws */
            wu = turns32(d * (1.0f + 0.0006f + 0.010f * wid)); wd = turns32(d * (1.0f - 0.0004f - 0.009f * wid));
            c = 0.62f * 0.25f / d;
            y0 = sq(p0) + sq(p1) + sq(p2);
            for (j = 0; j < m; j++) {
                p0 += w; p1 += wu; p2 += wd;
                y = sq(p0) + sq(p1) + sq(p2);
                x[j] = (y - y0) * c;
                y0 = y;
            }
            break;
        case BS_SQUARE: {                             /* a square, WIDTH thins it */
            const uint32_t pw = turns32(0.5f + 0.42f * wid);
            c = 0.85f * 0.25f / d;
            y0 = sq(p0) - sq(p0 + pw);
            for (j = 0; j < m; j++) {
                p0 += w;
                y = sq(p0) - sq(p0 + pw);
                x[j] = (y - y0) * c;
                y0 = y;
            }
            break; }
        case BS_REESE:                                /* two saws pulling apart, one upside down: it breathes */
            wu = turns32(d * (1.0f + 0.002f + 0.016f * wid));
            c = 0.8f * 0.25f / d;
            y0 = sq(p0) - sq(p1);
            for (j = 0; j < m; j++) {
                p0 += w; p1 += wu;
                y = sq(p0) - sq(p1);
                x[j] = (y - y0) * c;
                y0 = y;
            }
            break;
        case BS_METAL: {                              /* two operators, the second falls with the envelope */
            const float md = (0.05f + (0.12f + 0.75f * wid) * b->env * b->env) * 1073741824.0f;
            for (j = 0; j < m; j++) {
                p0 += w; p1 += w; p2 += w << 1;
                x[j] = 1.1f * qsin(p0 + ((uint32_t)(int32_t)((0.6f * qsin(p1) + 0.4f * qsin(p2)) * md) << 2));
            }
            break; }
        case BS_808: {                                /* a sine, A POS turns it into its octave, B POS folds the two over as long as it is
                                                       * loud: it growls. WIDTH: the octave drifts */
            const float a = b->posn[0] += (b->pos[0] - b->posn[0]) * 0.03f, q = b->posn[1] += (b->pos[1] - b->posn[1]) * 0.03f;
            const float k1 = 1.0f - 0.50f * a, k2 = 0.95f * a, t = (0.30f + (0.12f + 1.05f * q) * b->env) * 268435456.0f, z = 0.045f * 268435456.0f;
            const uint32_t w2 = turns32(d * (2.0f + 0.016f * wid));
            for (j = 0; j < m; j++) {
                float y1;
                p0 += w; p1 += w2;
                y1 = k1 * qsin(p0) + k2 * qsin(p1);
                x[j] = 0.75f * y1 + (0.35f + 0.55f * q) * qsin((uint32_t)(int32_t)(y1 * t + z) << 4);
            }
            break; }
        default:                                      /* a saw, and WIDTH of another beside it */
            wu = turns32(d * 1.004f);
            c = 0.25f / d;
            y0 = sq(p0) + 0.6f * wid * sq(p1);
            for (j = 0; j < m; j++) {
                p0 += w; p1 += wu;
                y = sq(p0) + 0.6f * wid * sq(p1);
                x[j] = (y - y0) * c;
                y0 = y;
            }
            break;
        }
        b->ph[0] = p0; b->ph[1] = p1; b->ph[2] = p2;
        if (fo > 0.0f) {
            const float t = 0.23f + ft * (0.45f + 0.75f * b->env);
            uint32_t p = ps;
            for (j = 0; j < m; j++) {
                p += w;
                x[j] = fold(x[j], t, fm, 0.42f * fo * qsin(p));
            }
        }
        amp = b->amp;
        dg = 0.62f * b->drv;
        dc = 0.10f * (b->drv - 1.0f) / b->drv;
        for (j = 0; j < m; j++) {
            float v1, v2, v3, o;
            b->lp += (x[j] - b->lp) * 0.024f;         /* most of the fundamental goes round the drive (the sub has it): */
            o = 1.9f * sat((x[j] - 0.75f * b->lp) * dg + dc);   /* what is driven keeps its bite */
            v3 = o - b->s2; v1 = a1 * b->s1 + a2 * v3; v2 = b->s2 + a2 * b->s1 + a3 * v3;
            b->s1 = 2.0f * v1 - b->s1; b->s2 = 2.0f * v2 - b->s2;
            v3 = v2 - b->s4; v1 = b1 * b->s3 + b2 * v3; o = b->s4 + b2 * b->s3 + b3 * v3;
            b->s3 = 2.0f * v1 - b->s3; b->s4 = 2.0f * o - b->s4;
            b->dcy = o - b->dcx + 0.9975f * b->dcy;   /* the drive leaves DC: 18 Hz high-pass */
            b->dcx = o;
            amp += da;
            ps += w;                                  /* the sub: a sine on the note itself, clean, after everything */
            out[i + j] = sat((b->dcy * mk + b->sub * qsin(ps)) * amp) * b->vol;
        }
        b->amp = amp;
        if (!b->gate && b->amp < 5e-4f) {
            b->amp = b->env = 0.0f;
            b->s1 = b->s2 = b->s3 = b->s4 = b->dcx = b->dcy = b->lp = 0.0f;
            b->idle = !bass_pulsing(b) || !b->left;
            if (b->idle)
                return;
        }
    }
}
