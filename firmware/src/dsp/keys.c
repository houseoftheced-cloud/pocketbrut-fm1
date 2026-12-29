/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut KEYS (keys.h). Single precision only, no libm. */
#include "keys.h"
#include "fastmath.h"
#include "riff.h"
#include "wave_tab.h"

#define SR 44100.0f
static const char *const N_SOUND[] = {"JUNO", "SUPER", "PULSE", "FM", "WARM", "WAVE", "HOOVER", "RAVE", "ORCH", "VOICES"};
static const char *const N_CHORD[] = {"AUTO", "OFF", "OCT", "5TH", "MIN", "MAJ", "MIN7", "MAJ7", "SUS4", "OPEN7"};
/* AUTO: the chord that belongs on that white key (C major / A minor), so any white key fits the others */
static const uint8_t AUTO_CH[12] = {5, 5, 4, 5, 4, 5, 5, 5, 5, 4, 5, 4};   /* C .. B: 4 MIN, 5 MAJ */
static const int8_t CHORDS[10][4] = {
    {0, -1, -1, -1}, {0, -1, -1, -1}, {0, 12, -1, -1}, {0, 7, 12, -1}, {0, 3, 7, 12},
    {0, 4, 7, 12}, {0, 3, 7, 10}, {0, 4, 7, 11}, {0, 5, 7, 12},
    {0, 16, 19, 23}};                                 /* OPEN7: a MAJ7 let out, its root alone at the bottom */
static const x0x_param_t P[KEYS_NPARAMS] = {
    {"SOUND", KS_NUM - 1, KS_JUNO, N_SOUND}, {"CHORD", 9, 0, N_CHORD}, {"CUTOFF", 127, 62, 0}, {"RESO", 127, 25, 0},
    {"GRAIN", 127, 30, 0}, {"CRUSH", 127, 0, 0}, {"ENVMOD", 127, 50, 0}, {"WIDTH", 127, 60, 0},
    {"ATTACK", 127, 8, 0}, {"DECAY", 127, 80, 0}, {"RELEAS", 127, 60, 0}, {"VOLUME", 127, 100, 0},
    {"-", 127, 0, 0}, {"-", 127, 0, 0}, {"-", 127, 0, 0}, {"-", 127, 0, 0}};   /* (12..15: the LEAD's ARP) */

static const char *const N_OCTS[] = {"1", "2", "3"};
static const char *const N_OO[] = {"OFF", "ON"}, *const N_PAT[] = {"UP", "DOWN", "UPDN", "RAND", "ACID1", "ACID2", "ACID3", "ACID4", "ACID5", "BEAT1", "BEAT2", "BEAT3", "BEAT4", "BEAT5"};
static const char *const N_ARATE[] = {"1/8", "1/8T", "1/16", "1/16T", "1/32"};
static const x0x_param_t LP[4] = {{"ARP", 1, 1, N_OO}, {"PATTERN", 3 + NRIFF, 0, N_PAT}, {"RATE", 4, 2, N_ARATE}, {"OCTS", 2, 1, N_OCTS}};
const x0x_param_t *lead_param(int i) { return i >= LEAD_ARP && i <= LEAD_OCTS ? &LP[i - LEAD_ARP] : keys_param(i); }
/* KEYS' arpeggiator: the LEAD's, off at first, without the acid lines */
static const x0x_param_t KP[4] = {{"ARP", 1, 0, N_OO}, {"PATTERN", 3, 0, N_PAT}, {"RATE", 4, 2, N_ARATE}, {"OCTS", 2, 1, N_OCTS}};
static const x0x_param_t KVOL = {"VOLUME", 127, 95, 0};      /* (JUNO PAD's: a new project shows its name) */
const x0x_param_t *chord_param(int i) { return i == KEYS_VOLUME ? &KVOL : i >= LEAD_ARP && i <= LEAD_OCTS ? &KP[i - LEAD_ARP] : keys_param(i); }
int keys_nparams(void) { return KEYS_NPARAMS; }
const x0x_param_t *keys_param(int i) { return i >= 0 && i < KEYS_NPARAMS ? &P[i] : 0; }

void keys_set(keys_t *k, int i, int v)
{
    if (i < 0 || i >= KEYS_NPARAMS)
        return;
    k->pot[i] = (uint8_t)(v < 0 ? 0 : v > P[i].max ? P[i].max : v);
}

/* the oscillators' phases are whole 32-bit turns: they wrap by themselves (a branch costs the FM-1 7 cycles) */
static inline uint32_t turns32(float t) { return (uint32_t)(int32_t)(t * 2147483648.0f) << 1; }   /* 0 <= t < 1 */
static inline float adv(float *p, float d) { *p += d; if (*p >= 1.0f) *p -= 1.0f; return *p; }
static const x0x_param_t FXP[KEYS_NFX] = {{"PHASER", 127, 0, 0}, {"RATE", 127, 40, 0}, {"FEEDBK", 127, 70, 0}, {"GLIDE", 127, 0, 0}, {"VIBRATO", 127, 0, 0}, {"A POS", 127, 0, 0}, {"B POS", 127, 0, 0}, {"RISE", 127, 0, 0}, {"FALL", 127, 0, 0}};
int keys_fx_nparams(void) { return KEYS_NFX; }
const x0x_param_t *keys_fx_param(int i) { return i >= 0 && i < KEYS_NFX ? &FXP[i] : 0; }
void keys_fx_set(keys_t *k, int i, int v)
{
    if (i >= 0 && i < KEYS_NFX)
        k->fx[i] = (uint8_t)(v < 0 ? 0 : v > FXP[i].max ? FXP[i].max : v);
}

/* four all-passes swept together, 250 Hz .. 4 kHz, mixed half and half: two notches that travel */
static void phaser(keys_t *k, float *x, int n)
{
    const float wet = 0.5f * (float)k->fx[KFX_PHASER] / 127.0f, fb = 0.75f * (float)k->fx[KFX_FEEDB] / 127.0f;
    float tri, t, a1, da;
    int i, j;
    adv(&k->ph_lfo, 0.05f * fm_exp2f((float)k->fx[KFX_RATE] * (6.5f / 127.0f)) * (float)n / SR);
    if (wet == 0.0f)
        return;
    tri = k->ph_lfo < 0.5f ? 2.0f * k->ph_lfo : 2.0f - 2.0f * k->ph_lfo;
    t = fm_tanf(FM_PI * 250.0f / SR * fm_exp2f(4.0f * tri));
    a1 = (t - 1.0f) / (t + 1.0f);
    da = (a1 - k->ph_a) / (float)n;
    for (i = 0; i < n; i++) {
        float y = x[i] + k->ph_fb * fb, a;
        k->ph_a += da;
        a = k->ph_a;
        for (j = 0; j < 4; j++) {
            float o = a * y + k->ph_z[j];
            k->ph_z[j] = y - a * o;
            y = o;
        }
        k->ph_fb = fm_clampf(y, -4.0f, 4.0f);
        x[i] += (y - x[i]) * wet;
    }
}

void keys_init(keys_t *k)
{
    uint8_t *z = (uint8_t *)k;
    unsigned i;
    for (i = 0; i < sizeof *k; i++)
        z[i] = 0;
    for (i = 0; i < KEYS_NPARAMS; i++)
        k->pot[i] = P[i].def;
    for (i = 0; i < KEYS_NFX; i++)
        k->fx[i] = FXP[i].def;
    k->acid[AC_SQUELCH] = k->acid[AC_ACCENT] = k->acid[AC_SLIDE] = 64;
    k->rng = 0x2788u;
    for (i = 0; i < 32; i++)
        k->nz[i] = (int8_t)((k->rng = k->rng * 1664525u + 1013904223u) >> 24);
    k->idle = 1;
}

int keys_chord(int ch, int note, int *out)
{
    const int8_t *c = CHORDS[ch ? ch : AUTO_CH[note % 12]];
    int j, n = 0;
    for (j = 0; j < 4 && c[j] >= 0; j++)
        if (c[j] != 12 || ch == 2)                    /* (OCT is the octave itself) */
            out[n++] = note + c[j];
    return n;
}

void keys_note_on(keys_t *k, int note, int accent, int slide, int live, const int *x)
{
    const int ch = k->mono || k->one ? 1 : k->pot[KEYS_CHORD];
    const int8_t *c = CHORDS[ch ? ch : AUTO_CH[note % 12]];
    keys_layer_t *l = &k->l[live * 2 + k->cur[live]];
    int nt[KEYS_NOTES], n = 0, j, m, i, vp;
    float vg;
    for (j = 0; j < 4 && c[j] >= 0; j++)
        nt[n++] = note + c[j];
    for (i = 0; x && i < 2; i++) {                    /* the overdubbed ones, those the chord has not */
        for (j = 0; j < n && nt[j] != x[i]; j++)
            ;
        if (x[i] && j == n)
            nt[n == 4 && c[3] == 12 ? 3 : n < KEYS_NOTES ? n++ : n - 1] = x[i];   /* (the doubled root gives way first) */
    }
    slide = slide && l->on && l->gate;
    if (!slide) {
        l->gate = 0;
        l->cut = 1;
        k->cur[live] ^= 1;
        l = &k->l[live * 2 + k->cur[live]];
    }
    for (j = 0; j < n; j++) {
        l->inc_t[j] = 440.0f / SR * fm_exp2f((float)(nt[j] - 69) * (1.0f / 12.0f));
        if (!slide || j >= l->n) {
            l->inc[j] = k->mono && k->fx[KFX_GLIDE] && k->last > 0.0f ? k->last : l->inc_t[j];
            if (!l->on || j >= l->n)                 /* spread, so the notes do not start as one click */
                for (m = 0; m < 3; m++) {
                    float p = 0.13f + 0.271f * (float)j + 0.377f * (float)m;
                    l->ph[j][m] = turns32(p - fm_floorf(p)) + 0x80000000u;   /* (a parabola's saw starts half a turn on) */
                }
        }
    }
    l->n = n;
    l->gate = 1;
    /* PocketBrut: accent is the note's velocity: 0 the usual one (70 %), 1 an accent (100 %), or 10..100 % */
    vp = !accent ? 70 : accent == 1 ? 100 : accent;
    vg = vp >= 70 ? 1.0f + (float)(vp - 70) * (0.33f / 30.0f) : 0.2f + 0.8f * (float)vp * (1.0f / 70.0f);
    l->vel = k->one && !k->mono ? 0.75f * vg : vg;    /* (one note is louder than the chord it is of) */
    l->acc = (float)(vp - 70) * (vp >= 70 ? 1.0f / 30.0f : 1.0f / 75.0f);
    if (!slide) {
        l->stage = 0;
        l->age = 0.0f;
        l->cut = 0;
        l->bend = (float)k->fx[KFX_RISE] * (-14.0f / 127.0f);
        l->env = 0.0f;                               /* the filter opens again; the amp goes on from where it is */
    }
    l->on = 1;
    k->idle = 0;
    k->quiet = 0;
}

void keys_note_off(keys_t *k, int live)
{
    k->l[live * 2 + k->cur[live]].gate = 0;
}

/* a saw as the slope of its parabola (DPW): no edge to look for, so no branch. sq: the parabola at a phase; the
 * difference of two samples, times 1 / (4 dt), is the band-limited saw, -1 .. 1 */
static inline float sq(uint32_t p) { float x = (float)(int32_t)p * (1.0f / 2147483648.0f); return x * x; }
/* a cheap sine of a phase (two parabolas, ~0.1 %) */
static inline float qsin(uint32_t p)
{
    float x = (float)(int32_t)p * (1.0f / 4294967296.0f), y = x * (8.0f - 16.0f * fm_fabsf(x));
    return y + 0.225f * (y * fm_fabsf(y) - y);
}
/* tanh, as the ear has it (2 % off at most), one divide */
static inline float sat(float x)
{
    float z;
    x = x > 3.0f ? 3.0f : x < -3.0f ? -3.0f : x;
    z = x * x;
    return x * (27.0f + z) / (27.0f + 9.0f * z);
}

/* seconds of a pot, 2 ms .. 6 s, as a one-pole step a control tick */
static float rate(int pot)
{
    return 1.0f - fm_expf(-(float)KEYS_CTL / (SR * 0.002f * fm_exp2f((float)pot * (11.55f / 127.0f))));
}

/* WAVE: a place between two of a table's shapes, and what is there at a phase (s: 32 - the length's bits) */
typedef struct { const int8_t *a, *b; float u; } wv_t;
static void wv_at(wv_t *v, int t, int at, int s, float pos)
{
    const float x = (pos < 0.0f ? 0.0f : pos > 1.0f ? 1.0f : pos) * (float)(WAVE_FRAMES - 1);
    int k = (int)x;
    if (k > WAVE_FRAMES - 2)
        k = WAVE_FRAMES - 2;
    v->u = x - (float)k;
    v->a = WAVE_TAB[t] + at + (k << (32 - s));
    v->b = v->a + (1 << (32 - s));
}
static inline float wv(const wv_t *v, int s, uint32_t p)
{
    const uint32_t i = p >> s, i1 = (p + (1u << s)) >> s;
    const float f = (float)((p >> (s - 8)) & 255u) * (1.0f / 256.0f);
    const float x = (float)v->a[i] + (float)(v->a[i1] - v->a[i]) * f, y = (float)v->b[i] + (float)(v->b[i1] - v->b[i]) * f;
    return x + (y - x) * v->u;
}

static void layer(keys_t *k, keys_layer_t *l, float *out, int n, float pwm, float ra, float rd, float rr)
{
    const int snd = k->pot[KEYS_SOUND];
    const float wid = (float)k->pot[KEYS_WIDTH] / 127.0f, det = 0.0002f + 0.009f * wid;
    const float drv0 = k->drv, norm = l->n > 4 ? 0.32f : l->n > 2 ? 0.36f : l->n == 2 ? 0.46f : 0.62f;
    /* the ACID page: SQUELCH closes the filter, opens it harder with the envelope and lets it whistle; FOLD bends the wave */
    const float sq0 = k->ac ? (float)(k->acid[AC_SQUELCH] - 64) * (1.0f / 63.0f) : 0.0f, up = sq0 > 0.0f ? sq0 : 0.0f, dn = sq0 < 0.0f ? -sq0 : 0.0f;
    const float fo = k->ac ? (float)k->acid[AC_FOLD] * (1.0f / 127.0f) : 0.0f;
    const float base = (float)k->pot[KEYS_CUTOFF] * (9.0f / 127.0f) - 1.5f * up - 1.1f * dn + 0.7f * fo, em = (float)k->pot[KEYS_ENVMOD] * (5.0f / 127.0f) * (1.0f - 0.55f * dn);
    float r2 = 1.31f / (1.0f + (float)k->pot[KEYS_RESO] * (8.0f / 127.0f)) * fm_exp2f(2.6f * dn - 1.8f * up);
    /* KEYS: a whole chord goes into the drive at once, and SUPER's three saws a note twice as hot as the others: with
     * GRAIN low it goes in lower and comes out as loud, so the chord stays clean; GRAIN up brings all the dirt back */
    const float gr = (float)k->pot[KEYS_GRAIN] / 127.0f, h0 = snd == KS_SUPER ? 0.36f : 0.6f, h = k->mono ? 1.0f : h0 + (1.0f - h0) * gr;
    const float dg = 0.36f * drv0 * norm * h, dc = 0.12f * (drv0 - 1.0f) / drv0 * h, dl = 2.1f / h * (k->mono ? 1.0f : 1.0f - 0.5f * gr * (1.0f - gr));
    float oct, g, a1, a2, a3, b1, b2, b3, amp, damp, tgt, mixb[KEYS_CTL];
    int i, j;
    const float gl = k->mono && k->fx[KFX_GLIDE] ? 1.0f - fm_expf(-(float)KEYS_CTL / (SR * 0.010f * fm_exp2f((float)k->fx[KFX_GLIDE] * (5.2f / 127.0f)))) :
                     k->ac ? 0.012f * fm_exp2f((float)(k->acid[AC_SLIDE] - 64) * (k->acid[AC_SLIDE] > 64 ? -1.8f / 63.0f : -3.0f / 63.0f)) : 0.012f;
    float vb = 1.0f;
    r2 = r2 > 1.31f ? 1.31f : sq0 > 0.0f && r2 < 0.045f ? 0.045f : r2;
    for (j = 0; j < l->n; j++)
        l->inc[j] += (l->inc_t[j] - l->inc[j]) * gl;          /* the slide */
    if (k->mono) {
        if (l->gate)
            k->last = l->inc[0];
        if (k->fx[KFX_VIBR]) {                        /* a finger's: a third of a second straight, then it comes in */
            float in = (l->age - 0.28f) * 1.6f;
            l->age += (float)n / SR;
            in = in < 0.0f ? 0.0f : in > 1.0f ? 1.0f : in;
            vb = 1.0f + in * (float)k->fx[KFX_VIBR] * (0.030f / 127.0f) * fm_sin_turns(k->vib);
        }
    }
    if (snd == KS_HOOVER || snd == KS_RAVE) {                           /* sucked up to its note, and down when it is let go */
        if (l->gate) {
            if (snd == KS_HOOVER)
                l->bend -= l->bend * 0.0073f;         /* 50 ms */
            else {                                    /* RAVE's is a straight line, 160 ms: it is heard climbing */
                l->bend += (float)k->fx[KFX_RISE] * (14.0f / 127.0f / 0.16f / SR) * (float)n;
                l->bend = l->bend > 0.0f ? 0.0f : l->bend;
            }
        } else if (!l->cut)
            l->bend += ((float)k->fx[KFX_FALL] * (-28.0f / 127.0f) - l->bend) * 0.0014f;   /* 260 ms */
        vb *= fm_exp2f(l->bend * (1.0f / 12.0f));
        if (!k->mono)
            l->age += (float)n / SR;                  /* (the LEAD's is counted above) */
    }
    if (snd == KS_ORCH && !(k->mono && k->fx[KFX_VIBR]))
        l->age += (float)n / SR;
    if (l->stage == 0) {
        l->env += (1.15f - l->env) * ra;
        if (l->env >= 1.0f) { l->env = 1.0f; l->stage = 1; }
    } else
        l->env += ((l->gate ? 0.35f : 0.0f) - l->env) * (l->gate ? rd : rr);
    tgt = l->gate ? 0.5f + 0.5f * l->env : 0.0f;
    if (l->stage == 0 && l->gate)
        tgt = l->env;
    tgt *= l->vel;
    amp = l->amp;
    damp = (tgt - amp) * (l->gate ? 0.35f : rr) / (float)n;
    l->amp += damp * (float)n;
    oct = base + em * l->env + 5.5f * up * l->env * l->env + l->acc * 0.8f + k->cut_mod;
    if (oct < 0.0f) oct = 0.0f;
    if (oct > 9.4f) oct = 9.4f;
    g = fm_tanf(FM_PI * 25.0f / SR * fm_exp2f(oct));          /* 25 Hz .. 17 kHz */
    if (snd == KS_WARM)                                       /* CUTOFF opens it from the note up: it never shuts the note out */
        g += FM_PI * 4.0f * (l->inc[0] < 0.03f ? l->inc[0] : 0.03f);
    a1 = 1.0f / (1.0f + g * (g + 1.85f)); a2 = g * a1; a3 = g * a2;
    b1 = 1.0f / (1.0f + g * (g + r2)); b2 = g * b1; b3 = g * b2;
    for (i = 0; i < n; i++)
        mixb[i] = 0.0f;
    for (j = 0; j < l->n; j++) {                      /* a note at a time, each with one difference at its end */
        const float d = l->inc[j] * vb;
        const uint32_t w = turns32(d);
        uint32_t p0 = l->ph[j][0], p1 = l->ph[j][1], p2 = l->ph[j][2];
        float y0, y;
        switch (snd) {
        case KS_JUNO: {                               /* a DCO: its saw, its swept pulse, its sub */
            const uint32_t pw = turns32(0.5f + pwm * 0.4f * wid);
            const float c = 0.25f / d;
            y0 = 1.05f * sq(p0) - 0.45f * sq(p0 + pw);
            for (i = 0; i < n; i++) {
                p0 += w;
                y = 1.05f * sq(p0) - 0.45f * sq(p0 + pw);
                mixb[i] += (y - y0) * c;
                y0 = y;
            }
            if (j == 0)
                for (i = 0; i < n; i++) {
                    fm_bits_t b;
                    p1 += w >> 1;
                    b.u = 0x3F000000u | (~p1 & 0x80000000u);   /* +-0.5 */
                    mixb[i] += b.f;
                }
            break; }
        case KS_SUPER: {
            const uint32_t wu = turns32(d * (1.0f + det)), wd = turns32(d * (1.0f - det));
            const float c = 0.55f * 0.25f / d;
            y0 = sq(p0) + sq(p1) + sq(p2);
            for (i = 0; i < n; i++) {
                p0 += w; p1 += wu; p2 += wd;
                y = sq(p0) + sq(p1) + sq(p2);
                mixb[i] += (y - y0) * c;
                y0 = y;
            }
            break; }
        case KS_PULSE: {
            const uint32_t wu = turns32(d * (1.0f + det * 0.6f)), pa = turns32(0.5f + 0.35f * pwm), pb = turns32(0.8f - 0.25f * pwm);
            const float c = 0.5f * 0.25f / d;
            y0 = sq(p0) - sq(p0 + pa) + sq(p1) - sq(p1 + pb);
            for (i = 0; i < n; i++) {
                p0 += w; p1 += wu;
                y = sq(p0) - sq(p0 + pa) + sq(p1) - sq(p1 + pb);
                mixb[i] += (y - y0) * c;
                y0 = y;
            }
            break; }
        case KS_WAVE: {                               /* two waves, each a row of nine shapes: A POS and B POS slide along them */
            static const uint16_t AT[5] = {0, 512 * WAVE_FRAMES, 1024 * WAVE_FRAMES, 1280 * WAVE_FRAMES, 1408 * WAVE_FRAMES};
            const int lv = d < 0.0045f ? 0 : d < 0.009f ? 1 : d < 0.018f ? 2 : d < 0.036f ? 3 : 4;   /* its harmonics stay under 19 kHz */
            const int s = lv < 2 ? 23 : 22 + lv;
            wv_t a, b;
            wv_at(&a, 0, AT[lv], s, k->pos[0] + 0.10f * l->env);
            wv_at(&b, 1, AT[lv], s, k->pos[1] + 0.10f * l->env);
            if (l->n < 2) {                           /* one note: five of them, pulling apart with WIDTH */
                const float dt = 0.0012f + 0.0085f * wid;
                const uint32_t w1 = turns32(d * (1.0f + dt)), w2 = turns32(d * (1.0f - dt)), w3 = turns32(d * (1.0f + 0.6f * dt)), w4 = turns32(d * (1.0f - 0.7f * dt));
                uint32_t p3 = l->phx[0], p4 = l->phx[1];
                for (i = 0; i < n; i++) {
                    p0 += w; p1 += w1; p2 += w2; p3 += w3; p4 += w4;
                    mixb[i] += (wv(&a, s, p0) + wv(&a, s, p1) + wv(&a, s, p2) + 1.25f * (wv(&b, s, p3) + wv(&b, s, p4))) * (0.78f / 127.0f);
                }
                l->phx[0] = p3; l->phx[1] = p4;
            } else {
                const uint32_t w1 = turns32(d * (1.0015f + 0.006f * wid));
                for (i = 0; i < n; i++) {
                    p0 += w; p1 += w1;
                    mixb[i] += (wv(&a, s, p0) + wv(&b, s, p1)) * (0.95f / 127.0f);
                }
            }
            break; }
        case KS_HOOVER: {                             /* three saws and their shifted copies, two on the note and one an octave under, the shifts
                                                       * swaying fast, each on its own: it rumbles. No lower than that: it stays clean */
            const float a = l->age * 5.3f, dt = 0.0025f + 0.0085f * wid, c = 0.90f * 0.25f / d;
            const uint32_t w1 = turns32(d * (1.0f + dt)), w2 = turns32(d * 0.5f * (1.0f - 0.6f * dt));
            const uint32_t s0 = turns32(0.27f + 0.19f * fm_sin_turns(a - fm_floorf(a)));
            const uint32_t s1 = turns32(0.27f + 0.19f * fm_sin_turns(a * 1.07f + 0.27f - fm_floorf(a * 1.07f + 0.27f)));
            const uint32_t s2 = turns32(0.27f + 0.19f * fm_sin_turns(a * 0.91f + 0.61f - fm_floorf(a * 0.91f + 0.61f)));
            y0 = sq(p0) - 0.85f * sq(p0 + s0) + sq(p1) - 0.85f * sq(p1 + s1) + 0.26f * (sq(p2) - 0.95f * sq(p2 + s2));
            for (i = 0; i < n; i++) {
                p0 += w; p1 += w1; p2 += w2;
                y = sq(p0) - 0.85f * sq(p0 + s0) + sq(p1) - 0.85f * sq(p1 + s1) + 0.26f * (sq(p2) - 0.95f * sq(p2 + s2));
                mixb[i] += (y - y0) * c;
                y0 = y;
            }
            if (j == l->n - 1) {                      /* its lows out, from over the lowest note: clean, and out of the BASS's way */
                const float g = l->inc[0] * 14.0f;
                float h = l->hp;
                for (i = 0; i < n; i++) {
                    h += (mixb[i] - h) * (g > 0.5f ? 0.5f : g);
                    mixb[i] = (mixb[i] - 0.85f * h) * 1.7f;
                }
                l->hp = h;
            }
            break; }
        case KS_ORCH: {                               /* a string section, not a violin: two desks on each note, one an octave over it, cellos
                                                       * under the lowest, every one with its own hand (vibrato, drift) and its own moment to
                                                       * come in. A POS: from the cellos to the high desks; B POS: how hard they bow */
            static const float VR[5] = {4.7f, 5.6f, 5.1f, 4.3f, 4.9f}, DR[5] = {0.23f, 0.31f, 0.19f, 0.27f, 0.13f};
            const float t = l->age, a = k->pos[0], vin = t > 0.9f ? 1.0f : t * 1.1f, sp = 0.0008f + 0.0030f * wid;
            const float c = 0.50f * 0.25f / d, hi = 0.5f * (0.08f + 1.9f * a * a), mid = 1.0f - 0.55f * a * a, lo = j == 0 ? 1.7f * (1.0f - a) : 0.0f;
            float in = (t - 0.045f * (float)((j * 3) & 3)) * 7.0f;
            uint32_t ww[5], p3 = l->phx[0], p4 = l->phx[1];
            int q;
            in = in < 0.0f ? 0.0f : in > 1.0f ? 1.0f : in;
            for (q = 0; q < 5; q++) {
                static const float OF[5] = {-0.6f, 1.0f, 0.3f, -0.8f, 0.7f}, ML[5] = {1.0f, 1.0f, 2.0f, 0.5f, 0.5f};
                const float u = t * (VR[q] + 0.17f * (float)j) + 0.21f * (float)q + 0.37f * (float)j, v = t * (DR[q] + 0.02f * (float)j) + 0.43f * (float)q + 0.29f * (float)j;
                ww[q] = turns32(d * ML[q] * (1.0f + sp * OF[q] + vin * (q > 2 ? 0.0018f : 0.0036f) * fm_sin_turns(u - fm_floorf(u)) + 0.0022f * fm_sin_turns(v - fm_floorf(v))));
            }
            y0 = mid * (sq(p0) + sq(p1)) + hi * sq(p2) + lo * (1.4f * sq(p3) + 0.6f * sq(p4));
            for (i = 0; i < n; i++) {
                p0 += ww[0]; p1 += ww[1]; p2 += ww[2]; p3 += ww[3]; p4 += ww[4];
                y = mid * (sq(p0) + sq(p1)) + hi * sq(p2) + lo * (1.4f * sq(p3) + 0.6f * sq(p4));
                mixb[i] += (y - y0) * c * in;
                y0 = y;
            }
            if (j == 0) { l->phx[0] = p3; l->phx[1] = p4; }
            if (j == l->n - 1) {                      /* the wood: the edge of the saws goes, B POS brings the bow back */
                const float br = 0.08f + 1.5f * k->pos[1] * k->pos[1];
                float h = l->hp;
                for (i = 0; i < n; i++) {
                    h += (mixb[i] - h) * 0.115f;      /* 860 Hz */
                    mixb[i] = 1.25f * (h + br * (mixb[i] - h));
                }
                l->hp = h;
            }
            break; }
        case KS_RAVE: {                               /* saws on the note and on its octave, as loud, all a little apart */
            const float dt = 0.0015f + 0.0115f * wid, c = 0.66f * 0.25f / d, o = 0.52f;
            const uint32_t w1 = turns32(d * (1.0f + dt)), w2 = turns32(d * 2.0f * (1.0f - 0.55f * dt));
            if (l->n < 2) {
                const uint32_t w3 = turns32(d * (1.0f - 0.83f * dt)), w4 = turns32(d * 2.0f * (1.0f + 0.71f * dt));
                uint32_t p3 = l->phx[0], p4 = l->phx[1];
                y0 = sq(p0) + sq(p1) + sq(p3) + o * (sq(p2) + sq(p4));
                for (i = 0; i < n; i++) {
                    p0 += w; p1 += w1; p2 += w2; p3 += w3; p4 += w4;
                    y = sq(p0) + sq(p1) + sq(p3) + o * (sq(p2) + sq(p4));
                    mixb[i] += (y - y0) * c;
                    y0 = y;
                }
                l->phx[0] = p3; l->phx[1] = p4;
            } else {
                y0 = sq(p0) + sq(p1) + o * sq(p2);
                for (i = 0; i < n; i++) {
                    p0 += w; p1 += w1; p2 += w2;
                    y = sq(p0) + sq(p1) + o * sq(p2);
                    mixb[i] += (y - y0) * c;
                    y0 = y;
                }
            }
            break; }
        case KS_VOICE: {                              /* a breath through resonators tuned to the note: A POS takes it from wind to voices that
                                                       * come out of it, and in its last third they tear: a grain on the same note; B POS opens their mouths, from ooh to aah */
            static const float R[5] = {2.0f, 4.0f, 2.9966f, 6.0f, 8.0f}, OO[5] = {1.0f, 0.60f, 0.45f, 0.28f, 0.10f}, AA[5] = {0.70f, 0.90f, 0.35f, 0.50f, 0.36f};
            const int np = l->n < 2 ? 5 : 2;
            const float vo = k->pos[0] < 0.62f ? k->pos[0] * (1.0f / 0.62f) : 1.0f, te = k->pos[0] > 0.66f ? (k->pos[0] - 0.66f) * (1.0f / 0.34f) : 0.0f;
            const float q = 3.0f * fm_exp2f(4.9f * vo), ri = 1.0f / q, qg = 1.45f * fm_exp2f(2.45f * vo) * ri, lv = (l->n < 2 ? 1.0f : 1.25f) * 0.29f / fm_sqrtf(d);      /* (a low note as loud as a high one) */
            int o;
            uint32_t rn = k->rng;
            for (o = 0; o < np; o++) {
                float *z = l->vz[j * 2 + o], z1 = z[0], z2 = z[1], f = d * R[o] * (1.0f + (o & 1 ? 0.0025f : -0.0015f) * wid);
                const float a0 = lv * qg * (OO[o] + (AA[o] - OO[o]) * k->pos[1]) * (1.0f / 2147483648.0f), gg = fm_tanf(FM_PI * (f > 0.3f ? 0.3f : f));
                const float c1 = 1.0f / (1.0f + gg * (gg + ri)), c2 = gg * c1;
                for (i = 0; i < n; i++) {
                    float v1, v3;
                    rn = rn * 1664525u + 1013904223u;
                    v3 = (float)(int32_t)rn - z2;
                    v1 = c1 * z1 + c2 * v3;
                    v3 = z2 + gg * v1;
                    z1 = 2.0f * v1 - z1;
                    z2 = 2.0f * v3 - z2;
                    mixb[i] += v1 * a0;
                }
                z[0] = z1; z[1] = z2;
            }
            if (te > 0.0f) {                          /* the grain: 32 random steps a turn, an octave up as the voices; some of them change as they go by */
                const uint32_t w2 = turns32(d), re = (uint32_t)(te * te * 0.22f * 4294967040.0f);
                const float gb = te * (l->n < 2 ? 0.0085f : 0.0048f), gv = 1.0f - 0.18f * te;
                int was = (int)(p0 >> 27);
                for (i = 0; i < n; i++) {
                    float b;
                    p0 += w2;
                    if ((int)(p0 >> 27) != was) {
                        was = (int)(p0 >> 27);
                        rn = rn * 1664525u + 1013904223u;
                        if (rn <= re)
                            k->nz[was] = (int8_t)((rn * 2654435761u) >> 24);
                    }
                    b = (float)k->nz[was];
                    /* torn: the voices gate it, so it breathes as they do */
                    mixb[i] = mixb[i] * gv + b * gb * (0.35f + 0.65f * (fm_fabsf(mixb[i]) > 1.0f ? 1.0f : fm_fabsf(mixb[i])));
                }
            }
            k->rng = rn;
            break; }
        case KS_WARM: {                               /* a sine bent by itself, and a saw under it for the small speaker; WIDTH opens it */
            const float md = (0.16f + 0.24f * wid) * 1073741824.0f, c = (0.45f + 0.35f * wid) * 0.25f / d;
            y0 = sq(p0);
            for (i = 0; i < n; i++) {
                p0 += w;
                y = sq(p0);
                mixb[i] += 0.8f * qsin(p0 + ((uint32_t)(int32_t)(qsin(p0) * md) << 2)) - (y - y0) * c;   /* (the saw falls: in step with the sine) */
                y0 = y;
            }
            break; }
        default: {                                    /* two operators: a clavinet, a glassy piano */
            const float md = (0.06f + (0.15f + 0.45f * wid) * l->env * l->env) * 1073741824.0f;
            for (i = 0; i < n; i++) {
                p0 += w; p1 += w;
                mixb[i] += 1.1f * qsin(p0 + ((uint32_t)(int32_t)(qsin(p1) * md) << 2));
            }
            break; }
        }
        l->ph[j][0] = p0; l->ph[j][1] = p1; l->ph[j][2] = p2;
    }
    if (fo > 0.0f) {                                  /* the wave folded back on itself, further while the envelope is up */
        const float t = 0.23f + fo * (0.45f + 0.55f * fo) * (0.45f + 0.75f * l->env), m = fo > 0.3f ? 1.0f : fo * (1.0f / 0.3f), q = 0.42f * fo * 268435456.0f;
        const uint32_t w = turns32(l->inc[0] * vb);
        uint32_t p = l->ph[0][0] - (uint32_t)n * w;   /* the note's own sine leans on it: a flat pulse would fold into silence */
        for (i = 0; i < n; i++) {
            p += w;
            mixb[i] += m * (0.98f * qsin((uint32_t)(int32_t)(mixb[i] * t * 268435456.0f + q * qsin(p)) << 4) - mixb[i]);
        }
    }
    for (i = 0; i < n; i++) {
        float x = mixb[i], v1, v2, v3;
        x = dl * sat(x * dg + dc);   /* GRAIN: a little lopsided, for even harmonics */
        v3 = x - l->s2; v1 = a1 * l->s1 + a2 * v3; v2 = l->s2 + a2 * l->s1 + a3 * v3;
        l->s1 = 2.0f * v1 - l->s1; l->s2 = 2.0f * v2 - l->s2;
        v3 = v2 - l->s4; v1 = b1 * l->s3 + b2 * v3; x = l->s4 + b2 * l->s3 + b3 * v3;
        l->s3 = 2.0f * v1 - l->s3; l->s4 = 2.0f * x - l->s4;
        amp += damp;
        out[i] += x * amp;
    }
    if (!l->gate && l->amp < 6e-4f) {
        l->on = 0; l->amp = 0.0f; l->env = 0.0f;
        l->s1 = l->s2 = l->s3 = l->s4 = 0.0f;
    }
}

void keys_render(keys_t *k, float *out, int n)
{
    /* (a pad that swells would never be heard a 16th at a time) */
    const float ra = rate(k->one && !k->mono && k->pot[KEYS_ATTACK] > 14 ? 14 : k->pot[KEYS_ATTACK]), rd = rate(k->pot[KEYS_DECAY]), rr = rate(k->pot[KEYS_RELEASE]);
    const float gr = (float)k->pot[KEYS_GRAIN] / 127.0f, cr = (float)k->pot[KEYS_CRUSH] / 127.0f;
    const float dt = fm_exp2f(gr * 5.6f), vt = (float)k->pot[KEYS_VOLUME] * (float)k->pot[KEYS_VOLUME] * (1.0f / 16129.0f);
    const float cinc = fm_exp2f(-4.3f * cr), lev = fm_exp2f(8.0f - 4.5f * cr), ilev = 1.0f / lev;
    const float mix = 0.35f * (float)k->pot[KEYS_WIDTH] / 127.0f, mk = fm_exp2f(-1.9f * gr);                              /* GRAIN adds dirt, not level */
    int i, j, m;
    for (i = 0; i < n; i++)
        out[i] = 0.0f;
    if (k->idle)
        return;
    if (k->drv < 1.0f) { k->drv = dt; k->vol = vt; }
    for (i = 0; i < n; i += m) {
        float tri, d1, d2;
        m = n - i < KEYS_CTL ? n - i : KEYS_CTL;
        k->drv += (dt - k->drv) * 0.05f;
        adv(&k->lfo, 0.6f * (float)m / SR);
        adv(&k->vib, 5.3f * (float)m / SR);
        k->pos[0] += ((float)k->fx[KFX_APOS] * (1.0f / 127.0f) - k->pos[0]) * 0.03f;
        k->pos[1] += ((float)k->fx[KFX_BPOS] * (1.0f / 127.0f) - k->pos[1]) * 0.03f;
        tri = k->lfo < 0.5f ? 2.0f * k->lfo : 2.0f - 2.0f * k->lfo;
        for (j = 0; j < KEYS_LAYERS; j++)
            if (k->l[j].on)
                layer(k, &k->l[j], out + i, m, tri, ra, rd, rr);
        d1 = 90.0f + 130.0f * tri;
        d2 = 330.0f - 130.0f * tri;
        {
        const int c1 = (int)d1, c2 = (int)d2;
        const float f1 = d1 - (float)c1, f2 = d2 - (float)c2;
        for (j = 0; j < m; j++) {
            float x = out[i + j], w, a;
            k->dcy = x - k->dcx + 0.994f * k->dcy;            /* the drive and the FM leave DC: 40 Hz high-pass */
            k->dcx = x;
            x = k->dcy;
            if (cr > 0.0f) {                                  /* CRUSH: fewer samples, fewer levels */
                k->crush_ph += cinc;
                if (k->crush_ph >= 1.0f) {
                    k->crush_ph -= 1.0f;
                    k->crush_h = fm_floorf(x * lev + 0.5f) * ilev;
                }
                x = k->crush_h;
            }
            k->cho[k->cw] = x;
            a = k->cho[(k->cw - c1) & (KEYS_CHO - 1)];
            w = a + (k->cho[(k->cw - c1 - 1) & (KEYS_CHO - 1)] - a) * f1;
            a = k->cho[(k->cw - c2) & (KEYS_CHO - 1)];
            w += a + (k->cho[(k->cw - c2 - 1) & (KEYS_CHO - 1)] - a) * f2;
            k->cw = (k->cw + 1) & (KEYS_CHO - 1);
            k->vol += (vt - k->vol) * 0.002f;
            out[i + j] = (x + w * mix) * mk * k->vol;
        }
        }
        phaser(k, out + i, m);
    }
    if (!k->l[0].on && !k->l[1].on && !k->l[2].on && !k->l[3].on) {                         /* the chorus line runs out, then nothing */
        k->quiet += n;
        if (k->quiet > KEYS_CHO) {
            for (i = 0; i < KEYS_CHO; i++)
                k->cho[i] = 0.0f;
            k->crush_h = k->dcx = k->dcy = k->ph_fb = 0.0f;
            for (i = 0; i < 4; i++)
                k->ph_z[i] = 0.0f;
            k->idle = 1;
        }
    }
}
