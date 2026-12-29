/* SPDX-License-Identifier: GPL-3.0-only */
/* X0X audio engine; see engine.h. */
#include "engine.h"
#include "plat.h"
#include "../dsp/drum909.h"
#include "../dsp/drum808.h"
#include "../dsp/bass.h"
#include "../dsp/riff.h"
#include "../dsp/keys.h"
#include "../dsp/glitch.h"
#include "../dsp/ott.h"
#include "../dsp/breaks.h"
#include "../dsp/fxbus.h"
#include "../dsp/master.h"
#include "../dsp/fastmath.h"

#define POOL X0X_POOL

/* time per stage of the render, in plat_cycles() units (the CPU's cycles, or the 24 MHz timer):
 * running totals (wrapping; the PERF screen takes differences) and the frames rendered. */
volatile uint32_t eng_prof[ENG_PROF_N], eng_prof_frames;
#define PROF_T(v) uint32_t v = plat_cycles()
#define PROF_ADD(k, t0) (eng_prof[k] += plat_cycles() - (t0))

/* ---------------------------------------------------------------- state --- */
seq_t seq;
volatile uint8_t eng_step[NTRACKS];
volatile uint16_t eng_peak[NPARTS];
volatile uint8_t eng_hit[NKIT][NDRUM];
int16_t eng_scope[SCOPE_N];
volatile uint32_t eng_scope_w;

static drum909_t d909 POOL;
static drum808_t d808 POOL;
static bass_t bass POOL;                /* PocketBrut: BASS plays in 303 A's place, */
static keys_t keys POOL;                /* KEYS in 303 B's */
static struct { uint32_t i; float f; } lfo_beats;   /* time since the start, in beats: the LFOs, the arpeggiator */
static glitch_t glitch POOL;            /* on BASS */
/* a note recorded early onto the step to come has been heard: that step stays quiet once (engine_rec_skip) */
static volatile uint8_t bass_skip[NBASS], drum_skip[NKIT][NDRUM];   /* the step + 1 */
static uint8_t live_held[NBASS], live_own[NBASS];
static volatile int32_t count_left;     /* COUNT-IN: samples to the start */
static int32_t count_beat;
/* the LEAD and its arpeggiator: a held note, by a finger or the pattern, runs through its chord in time */
static keys_t lead POOL;
/* 0.9.29: KEYS has one too, [1]: UP to RAND, no acid line; its notes are single ones, chord by chord */
typedef struct { uint8_t held, acc, first; int root, idx; float left; uint32_t rng; uint8_t k[6], nk, x[2]; float off; } arp_t;
static arp_t arps[2];
#define ARP_OF(w) keys_t *const K = (w) ? &keys : &lead; arp_t *const A = &arps[w]
/* off: samples to the end of an acid line's note, 0 none */   /* held: bit 0 the pattern, 1 a finger */
static float arp_period(int w)
{
    const keys_t *const K = w ? &keys : &lead;
    static const float B[5] = {0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f};
    return B[K->pot[LEAD_RATE] % 5] * 60.0f * (float)FS / seq_tempo(&seq);
}
static void arp_fire(int w)
{
    ARP_OF(w);
    int c[6], n, len, k;
    A->off = 0.0f;
    K->ac = !w && K->pot[LEAD_PATTERN] > 3;
    K->one = 1;                                       /* (KEYS: a note, not its chord) */
    if (K->ac) {                 /* an acid line, on the last key: accents, slides, rests */
        const int r = K->pot[LEAD_PATTERN] - 4, s = A->idx++, a = riff_is(r, s, RA), d = K->acid[AC_SLIDE], pa = K->acid[AC_ACCENT];
        const int first = A->first;
        keys_layer_t *l;
        A->first = 0;
        if (!first && riff_is(r, s, R_)) {
            keys_note_off(K, 0);
            return;
        }
        keys_note_on(K, A->root + (riff_is(r, s, R_) ? 0 : riff_add(r, s)), a ? 1 : A->acc == 1 ? 0 : A->acc, !first && riff_slide(r, s, d), 0, 0);
        l = &K->l[K->cur[0]];                     /* the ACID page's ACCENT (64: as keys_note_on's own) */
        l->vel = a ? riff_level(1, pa) : l->vel * riff_level(0, pa);
        if (a)
            l->acc = (float)pa * (1.0f / 64.0f);
        l->acc += riff_open(r, (unsigned)s);
        if (!riff_slide(r, s + 1, d))
            A->off = arp_period(w) * 0.55f * riff_len(d);
        return;
    }
    if (A->nk > 1)                                   /* several keys held: those, low to high; one: its chord */
        for (n = 0; n < A->nk; n++)
            c[n] = A->k[n];
    else {
        n = keys_chord(K->pot[KEYS_CHORD], A->root, c);
        for (k = 0; k < 2; k++)                       /* KEYS' line: what was overdubbed on the step, over its chord */
            if (A->x[k]) {
                for (len = 0; len < n && c[len] != A->x[k]; len++)
                    ;
                if (len == n)
                    c[n++] = A->x[k];
            }
    }
    len = n * (K->pot[LEAD_OCTS] + 1);
    switch (K->pot[LEAD_PATTERN]) {
    case 1: k = len - 1 - A->idx % len; break;
    case 2: k = A->idx % (len > 1 ? 2 * len - 2 : 1); k = k < len ? k : 2 * len - 2 - k; break;
    case 3: A->rng = A->rng * 1664525u + 1013904223u; k = (int)((A->rng >> 16) % (uint32_t)len); break;
    default: k = A->idx % len; break;
    }
    keys_note_on(K, c[k % n] + 12 * (k / n), A->acc != 1 || !A->idx ? A->acc : 0, 0, 0, 0);
    A->idx++;
}
/* the keys held on the LEAD, sorted, for its ARP (note 0: none any more) */
static void lead_held(int w, int note, int down)
{
    arp_t *const A = &arps[w];
    int i, n = 0;
    if (!note) {
        A->nk = 0;
        return;
    }
    for (i = 0; i < A->nk; i++)
        if (A->k[i] != note)
            A->k[n++] = A->k[i];
    if (down && n < (int)sizeof A->k) {
        for (i = n++; i > 0 && A->k[i - 1] > note; i--)
            A->k[i] = A->k[i - 1];
        A->k[i] = (uint8_t)note;
    }
    A->nk = (uint8_t)n;
}
static void lead_on(int w, int note, int acc, int sl, int live, const int *x)
{
    ARP_OF(w);
    int n;
    if (!K->pot[LEAD_ARP]) {
        K->ac = K->one = 0;
        keys_note_on(K, note, acc, sl, live, x);
        return;
    }
    n = live && (A->held & 2) && A->nk;             /* another key joins, or one of them is let go: it runs on, in time */
    A->held |= (uint8_t)(1 << live);
    A->root = note;
    A->acc = (uint8_t)acc;
    A->x[0] = (uint8_t)(x ? x[0] : 0);
    A->x[1] = (uint8_t)(x ? x[1] : 0);
    if (n)
        return;
    A->idx = 0;
    A->first = 1;
    if (seq.playing && !w && K->pot[LEAD_PATTERN] > 3) {  /* an acid line comes in where the bar is: its accents stay on the beat */
        const float per = arp_period(w), at = ((float)(lfo_beats.i & 63u) + lfo_beats.f) * 60.0f * (float)FS / seq_tempo(&seq);
        A->idx = (int)(at / per + (live ? 0.4f : 0.5f));   /* (a finger past 0.6: the grid's next note is left out, below) */
    }
    arp_fire(w);
    A->left = arp_period(w);
    if (live && seq.playing) {                        /* a finger: heard at once, then on the beat's own grid */
        float per = arp_period(w), at = lfo_beats.f * 60.0f * (float)FS / seq_tempo(&seq);
        A->left = per - (at - per * fm_floorf(at / per));
        if (A->left < per * 0.4f)
            A->left += per;
    }
}
static void lead_off(int w, int live)
{
    ARP_OF(w);
    A->held &= (uint8_t)~(1 << live);
    if (!K->pot[LEAD_ARP])
        keys_note_off(K, live);
    else if (!A->held)
        keys_note_off(K, 0);
}
static void lead_arp_set(int w, int on)                /* switched while a note rings: it stops cleanly */
{
    ARP_OF(w);
    if (on == K->pot[LEAD_ARP])
        return;
    keys_note_off(K, 0);
    keys_note_off(K, 1);
    A->held = 0;
}
static int arp_runs(int w) { return arps[w].held && (w ? &keys : &lead)->pot[LEAD_ARP]; }

/* BASS and its ARP: pulsed on its own line's 16ths; under a finger with the transport stopped, on its own clock */
static struct { float left; int step, skip; } pulse_clk;   /* stopped: samples to the next 16th, and which it is */
static float len16(void) { return (float)seq_step_q8(&seq, RATE_16) * (1.0f / 256.0f); }
static void line_on(int note, int acc, int sl, int live)
{
    if (!seq.playing) {
        pulse_clk.step = 0;
        pulse_clk.left = len16();
    }
    /* a finger just before a 16th: that is the 16th it meant, it is not pulsed again on it */
    pulse_clk.skip = live && seq.playing && seq.t[TRK_BASS0].to_next < seq.t[TRK_BASS0].step_len * 2u / 5u;
    bass_note_on(&bass, note, acc, sl, live, seq.playing ? eng_step[TRK_BASS0] : 0, len16());
}
static void line_step(int p)                          /* a step of its line comes: a pulse, if a note goes on through it */
{
    const bpart_t *bp = &seq.pat[seq.ppat[PART_303A]].bass[0];
    const seq_track_t *t = &seq.t[TRK_BASS0];
    if (pulse_clk.skip) {
        pulse_clk.skip = 0;
        return;
    }
    bass_step(&bass, p, p < NSTEPS && t->sounding && !(seq.mute & (1u << MUTE_BASS0)) && bstep_gate(&bp->step[p]) == G_TIE, len16());
}
static int pulse_runs(void) { return !seq.playing && bass_pulsing(&bass); }

static void bass_on(int p, int note, int acc, int sl, int live, const int *x)
{
    /* played over a note still held: it glides if GLIDE is up, else it is struck like any other */
    if (live && !(p == 2 ? lead.fx[KFX_GLIDE] : p ? 0 : bass.pot[BASS_GLIDE]))
        sl = 0;
    if (p) lead_on(p == 1, note, acc, sl, live, p == 1 ? x : 0);
    else line_on(note, acc, sl, live);
}
static void bass_off(int p, int live)
{
    if (p) lead_off(p == 1, live);
    else bass_note_off(&bass, live);
}
static breaks_t brk POOL;
static fxbus_t fx POOL;
/* PocketBrut: STOP hushes the echoes: for a second the delay does not repeat and the reverb is short, so what was
 * ringing dies at once. A note, a knob of theirs or PLAY gives them back */
static int32_t hush_left;
static uint8_t hush_dec, hush_fb;
static void hush_end(void)
{
    if (hush_left) {
        hush_left = 0;
        fxbus_set(&fx, FX_RV_DECAY, hush_dec);
        fxbus_set(&fx, FX_DL_FDBK, hush_fb);
    }
}
static void hush_start(void)
{
    hush_end();
    hush_dec = (uint8_t)fxbus_get(&fx, FX_RV_DECAY);
    hush_fb = (uint8_t)fxbus_get(&fx, FX_DL_FDBK);
    hush_left = (int32_t)(1.6f * (float)FS);
    if (hush_dec > 8)
        fxbus_set(&fx, FX_RV_DECAY, 8);
    fxbus_set(&fx, FX_DL_FDBK, 0);
}
static master_t mst;
static ott_t ott;                       /* on the whole mix, before the master's own compressor */
#define BUILD_NOISE 0.08f
#define DLY_LEN 74000                   /* 1.68 s (X0X: 2 s): the room GLITCH and KEYS need */
static int16_t dly_buf[DLY_LEN] POOL;
static volatile uint8_t brk_hold;      /* main loop is rewriting the break loops: ISR leaves it alone */
static motion_t mot;
static const sound_t *mot_base_snd;    /* the knobs' own values (the project's mirror) */
static uint8_t mot_playing;
static volatile uint8_t mot_on = 1;
static uint8_t mot_was_on = 1;
void engine_motion_enable(int on) { mot_on = (uint8_t)(on != 0); }   /* the ISR releases the knobs */
static volatile uint8_t mot_release_req;
void engine_motion_reset(void) { mot_release_req = 1; }   /* lanes changed under it (undo): knobs back */

/* overload guard: past the CPU (a block over 92%, or 85% on average) the two 303s drop their
 * oversampling (~12% of the CPU: a little aliasing on bright notes) and the 808's voices end at
 * -50 dB instead of -90 (~2%); after 3 s back under 65% both return. The platform reports each
 * block's load after rendering it (engine_load, same context as engine_render); the change is
 * made at the start of the next block. Off during the PERF test, which measures the full cost. */
#define GUARD_ON_LAST 92u
#define GUARD_ON_AVG 85u
#define GUARD_OFF 65u
#define GUARD_CALM_FRAMES (3u * 44100u)
extern float drum808_quiet;
static uint8_t guard_on, guard_applied, guard_enabled = 1;
static uint32_t guard_avg_q8, guard_calm;
volatile uint32_t eng_guard_count;
void engine_guard_enable(int on) { guard_enabled = (uint8_t)(on != 0); }
int engine_guard_active(void) { return guard_on; }
float engine_fx_dl_wb(void) { return fx.dl_wb; }
int engine_fx_dl_ping(void) { return fx.dl_ping; }
void engine_load(uint32_t pct, uint32_t frames)
{
    guard_avg_q8 = (guard_avg_q8 * 15u + pct * 256u) / 16u;
    if (!guard_enabled) {
        guard_on = 0;
        guard_calm = 0;
    } else if (!guard_on) {
        if (pct > GUARD_ON_LAST || guard_avg_q8 > GUARD_ON_AVG * 256u) {
            guard_on = 1;
            guard_calm = 0;
            eng_guard_count++;
        }
    } else if (pct >= GUARD_OFF || guard_avg_q8 >= GUARD_OFF * 256u) {
        guard_calm = 0;
    } else if ((guard_calm += frames) >= GUARD_CALM_FRAMES) {
        guard_on = 0;
    }
}
static void guard_apply(void)
{
    if (guard_on == guard_applied)
        return;
    guard_applied = guard_on;
    drum808_quiet = guard_on ? 3.2e-3f : 3.2e-5f;
}

/* mixer: per part Level, Rev send, Dly send (a drum machine's add to its voices' own sends) */
static const char *const LRATE_N[] = {"4BAR", "2BAR", "1BAR", "1/2", "1/4", "1/8", "1/16", "1/8T", "1/32"};
static const char *const LSHAPE_N[] = {"SINE", "SAW", "SQR", "RAND"}, *const LDEST_N[] = {"FILT", "VOL", "PAN"};
static const x0x_param_t MIX_P[MX_NPARAMS] = {{"LEVEL", 127, 100, 0}, {"REV", 127, 0, 0}, {"DLY", 127, 0, 0},
                                               {"PAN", 127, 64, 0}, {"LOW", 127, 64, 0}, {"HIGH", 127, 64, 0},
                                               {"RATE", 8, 4, LRATE_N}, {"DEPTH", 127, 0, 0}, {"SHAPE", 3, 0, LSHAPE_N},
                                               {"ON", 2, 0, LDEST_N}};
static const char *const PART_NAMES[NPARTS] = {"909", "808", "BASS", "KEYS", "LEAD", ""};
static float mix_level[NPARTS], mix_rev[NPARTS], mix_dly[NPARTS];
/* pan: a balance law. Centre is full level on both sides (a centred mix is the mono one exactly);
 * turning toward a side fades the other out along a quarter cosine, the near side stays at 1 */
static float mix_pl[NPARTS] = {1, 1, 1, 1, 1, 1}, mix_pr[NPARTS] = {1, 1, 1, 1, 1, 1};

/* ------------------------------------------------------- command queue --- */
/* uint32 commands, single producer (main loop) / single consumer (audio ISR):
 * type:4 | a:8 | b:8 | c:12 */
enum { C_PARAM_T0 = 0, C_DRUM = 8, C_BON, C_BOFF, C_BRK, C_NOP, C_HOLD };
#define CQ 1024u
static uint32_t cq[CQ];
static volatile uint32_t cq_w, cq_r;

static void cq_put(uint32_t type, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t w = cq_w;
    if (w - cq_r >= CQ)
        return;                        /* full: drop (a param flood; the mirror still has it) */
    cq[w % CQ] = (type << 28) | ((a & 0xFFu) << 20) | ((b & 0xFFu) << 12) | (c & 0xFFFu);
    __asm__ volatile("" ::: "memory");
    cq_w = w + 1;
}

/* ------------------------------------------------------------ params --- */
/* Return fxbus.h's parameter at T_FX's voice v, index i (engine.h), or -1 if there is none. */
static int fx_param_at(int v, int i)
{
    const int k = v * NPARAMS_MAX + i;
    return v >= 0 && i >= 0 && i < NPARAMS_MAX && k < fxbus_nparams() ? k : -1;
}

int engine_nvoices(int t)
{
    switch (t) {
    case T_909: return DR_NUM + 1;
    case T_808: return D8_NUM + 1;
    case T_303: return 8;                                 /* BASS, KEYS, BASS' GLITCH, KEYS' PHASER, LEAD, its PHASER, BASS' ACID, the LEAD's */
    case T_FX: return (fxbus_nparams() + NPARAMS_MAX - 1) / NPARAMS_MAX;
    case T_MIX: return NPARTS;
    case T_MST: return 2;                                 /* the master, its OTT */
    default: return 1;
    }
}

int engine_nparams(int t, int v)
{
    switch (t) {
    case T_909: return v == DR_BD ? drum808_nparams(D8_BD) : drum909_nparams(v);   /* the kit's kick is the 808's */
    case T_808: return drum808_nparams(v);
    case T_303: return v >= 6 ? AC_NPARAMS : v == 4 ? keys_nparams() : v == 3 || v == 5 ? keys_fx_nparams() : v == 2 ? glitch_nparams() : v ? keys_nparams() : bass_nparams();
    case T_BRK: return 3;                                /* Level, Pitch, Filter (sends: the mixer's; the rest: the pattern's) */
    case T_FX: {
        const int n = fxbus_nparams() - v * NPARAMS_MAX;
        return v < 0 || n < 0 ? 0 : n > NPARAMS_MAX ? NPARAMS_MAX : n;
    }
    case T_MIX: return MX_NPARAMS;                       /* every part: Level, Rev send, Dly send */
    case T_MST: return v ? OTT_NPARAMS : master_nparams();
    default: return 0;
    }
}

const x0x_param_t *engine_param(int t, int v, int i)
{
    switch (t) {
    case T_909: return v == DR_BD ? drum808_param(D8_BD, i) : drum909_param(v, i);
    case T_808: return drum808_param(v, i);
    case T_303: return v >= 6 ? acid_param(i) : v == 4 ? lead_param(i) : v == 3 || v == 5 ? keys_fx_param(i) : v == 2 ? glitch_param(i) : v ? chord_param(i) : bass_param(i);
    case T_BRK: return breaks_param(BRK_NSET + i);
    case T_FX: return fxbus_param(fx_param_at(v, i));
    case T_MIX: return (i >= 0 && i < MX_NPARAMS) ? &MIX_P[i] : 0;
    case T_MST: return v ? ott_param(i) : master_param(i);
    default: return 0;
    }
}

static const char *const N909[DR_NUM + 1] = {"BD", "SD", "LT", "MT", "HT", "RS", "CP", "CH", "OH", "CR", "RD", "KIT"};
static const char *const N808[D8_NUM + 1] = {"BD", "SD", "LT", "MT", "HT", "RS", "CP", "CB", "CY", "OH", "CH", "KIT"};

const char *engine_voice_name(int t, int v)
{
    switch (t) {
    case T_909: return (v >= 0 && v <= DR_NUM) ? N909[v] : "";
    case T_808: return (v >= 0 && v <= D8_NUM) ? N808[v] : "";
    case T_303: return v >= 4 && v != 6 ? "LEAD" : v & 1 ? "KEYS" : "BASS";
    case T_MIX: return (v >= 0 && v < NPARTS) ? PART_NAMES[v] : "";
    case T_BRK: return "BREAK";
    case T_FX: return "FX";
    case T_MST: return "MASTER";
    default: return "";
    }
}

/* a part's EQ: two gentle shelves, LOW under ~150 Hz and HIGH over ~4 kHz, +-12 dB. Before the part's level
 * and its sends. Flat, it is skipped */
static float eq_lo[NPARTS] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f}, eq_hi[NPARTS] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
static float eq_gl[NPARTS][2][2] = {{{1.0f, 1.0f}, {1.0f, 1.0f}}, {{1.0f, 1.0f}, {1.0f, 1.0f}}, {{1.0f, 1.0f}, {1.0f, 1.0f}}, {{1.0f, 1.0f}, {1.0f, 1.0f}},
                                    {{1.0f, 1.0f}, {1.0f, 1.0f}}, {{1.0f, 1.0f}, {1.0f, 1.0f}}};
static float eq_z[NPARTS][2][2];
static float eq_gain(int v) { return v == 64 ? 1.0f : fm_db2lin((float)(v - 64) * (12.0f / 63.0f)); }
static void part_eq(int p, int side, float *x, uint32_t n)
{
    float *g = eq_gl[p][side], *z = eq_z[p][side], dl, dh, l, h, a, b;
    uint32_t i;
    if (eq_lo[p] == 1.0f && eq_hi[p] == 1.0f && g[0] == 1.0f && g[1] == 1.0f)
        return;
    l = g[0]; h = g[1]; a = z[0]; b = z[1];
    dl = x0x_glide_block(&g[0], eq_lo[p], (int)n);
    dh = x0x_glide_block(&g[1], eq_hi[p], (int)n);
    for (i = 0; i < n; i++) {
        float s = x[i];
        a += (s - a) * 0.02115f;                      /* 150 Hz */
        b += (s - b) * 0.43440f;                      /* 4 kHz */
        l += dl;
        h += dh;
        x[i] = s + (l - 1.0f) * a + (h - 1.0f) * (s - b);
    }
    z[0] = fm_flush(a);
    z[1] = fm_flush(b);
}

/* a part's LFO, in time with the pattern: on its filter, its volume or its pan */
enum { LD_FILTER, LD_VOLUME, LD_PAN };
static uint8_t lfo_pot[NPARTS][4] = {{4, 0, 0, 0}, {4, 0, 0, 0}, {4, 0, 0, 0}, {4, 0, 0, 0}, {4, 0, 0, 0}, {4, 0, 0, 0}};   /* rate, depth, shape, dest */
static float lfo_gain[NPARTS] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f}, lfo_cut[NPARTS];   /* cut: 0 .. -1, how far the filter is closed */
static uint8_t mix_pan[NPARTS] = {64, 64, 64, 64, 64, 64}, lfo_was[NPARTS];
static float lfo_z[NPARTS][2][2];
static void mix_set(int v, int i, int val)
{
    switch (i) {
    case MX_LEVEL: mix_level[v] = (float)val * (float)val / (100.0f * 100.0f); break;     /* 100 = unity, square law */
    case MX_REV: mix_rev[v] = (float)val / 127.0f; break;
    case MX_DLY: mix_dly[v] = (float)val / 127.0f; break;
    case MX_PAN: mix_pan[v] = (uint8_t)val; x0x_pan_gains(val, &mix_pl[v], &mix_pr[v]); break;
    case MX_LOW: eq_lo[v] = eq_gain(val); break;
    case MX_HIGH: eq_hi[v] = eq_gain(val); break;
    default: if (i >= MX_LRATE && i <= MX_LDEST) lfo_pot[v][i - MX_LRATE] = (uint8_t)val; break;
    }
    if (v == PART_303B && i == MX_LEVEL)
        mix_level[v] *= 1.58f;                        /* KEYS: +4 dB, a little over BASS and LEAD at the same number */
    if (v == PART_808 && i == MX_LEVEL)
        mix_level[v] *= 2.23f;                        /* the two machines' own levels: the kick as loud as it was picked */
}
static void lfo_run(uint32_t n)                       /* before each stretch: where every LFO is */
{
    static const float PER[9] = {1.0f / 16.0f, 1.0f / 8.0f, 1.0f / 4.0f, 1.0f / 2.0f, 1.0f, 2.0f, 4.0f, 3.0f, 8.0f};   /* cycles a beat */
    static uint8_t ran;
    int p;
    if (seq.playing && !ran)
        lfo_beats.i = 0, lfo_beats.f = 0.0f;
    ran = seq.playing;
    lfo_beats.f += (float)n * seq_tempo(&seq) * (1.0f / (60.0f * (float)FS));
    while (lfo_beats.f >= 1.0f) {
        lfo_beats.f -= 1.0f;
        lfo_beats.i = (lfo_beats.i + 1u) & 0xFFFFu;
    }
    for (p = 0; p < NPARTS; p++) {
        const uint8_t *q = lfo_pot[p];
        float d = (float)q[1] * (1.0f / 127.0f), ph, v, k;
        if (!q[1]) {
            if (lfo_was[p]) {                         /* just turned off: everything back */
                lfo_was[p] = 0;
                lfo_gain[p] = 1.0f;
                lfo_cut[p] = 0.0f;
                x0x_pan_gains(mix_pan[p], &mix_pl[p], &mix_pr[p]);
                if (p == PART_303A) bass.cut_mod = 0.0f;
                if (p == PART_303B) keys.cut_mod = 0.0f;
                if (p == PART_LEAD) lead.cut_mod = 0.0f;
            }
            continue;
        }
        lfo_was[p] = 1;
        k = ((float)(lfo_beats.i & 15u) + lfo_beats.f) * PER[q[0] > 8 ? 8 : q[0]];
        ph = k - fm_floorf(k);
        switch (q[2]) {
        case 1: v = 1.0f - 2.0f * ph; break;                            /* SAW: opens, then closes */
        case 2: v = ph < 0.5f ? 1.0f : -1.0f; break;                    /* SQR */
        case 3: {                                                       /* RAND: a new value a cycle */
            uint32_t h = ((uint32_t)fm_floorf(k) + (lfo_beats.i >> 4) * 64u + 1u) * 2654435761u;
            v = (float)(h >> 16) * (1.0f / 32768.0f) - 1.0f;
            break; }
        default: v = fm_sin_turns(ph + 0.25f); break;                   /* SINE, from the top */
        }
        lfo_gain[p] = q[3] == LD_VOLUME ? 1.0f - d * (0.5f - 0.5f * v) : 1.0f;
        lfo_cut[p] = q[3] == LD_FILTER ? -d * (0.5f - 0.5f * v) : 0.0f;
        {
            int pan = mix_pan[p] + (q[3] == LD_PAN ? (int)(63.0f * d * v) : 0);
            x0x_pan_gains(pan < 0 ? 0 : pan > 127 ? 127 : pan, &mix_pl[p], &mix_pr[p]);
        }
        if (p == PART_303A)
            bass.cut_mod = 6.0f * lfo_cut[p];
        if (p == PART_303B)
            keys.cut_mod = 6.0f * lfo_cut[p];
        if (p == PART_LEAD)
            lead.cut_mod = 6.0f * lfo_cut[p];
    }
}
/* the drums' and the break's filter for the LFO: they have none of their own (18 kHz down to ~150 Hz) */
static void lfo_filter(int p, int side, float *x, uint32_t n)
{
    float *z = lfo_z[p][side], g, a1, a2, a3, v1, v2, v3;
    uint32_t i;
    if (!(lfo_pot[p][1] && lfo_pot[p][3] == LD_FILTER)) {
        z[0] = z[1] = 0.0f;
        return;
    }
    g = fm_tanf(FM_PI * 16000.0f / (float)FS * fm_exp2f(6.7f * lfo_cut[p]));
    a1 = 1.0f / (1.0f + g * (g + 1.0f)); a2 = g * a1; a3 = g * a2;
    for (i = 0; i < n; i++) {
        v3 = x[i] - z[1]; v1 = a1 * z[0] + a2 * v3; v2 = z[1] + a2 * z[0] + a3 * v3;
        z[0] = 2.0f * v1 - z[0]; z[1] = 2.0f * v2 - z[1];
        x[i] = v2;
    }
    z[0] = fm_flush(z[0]); z[1] = fm_flush(z[1]);
}

static void apply_param(int t, int v, int i, int val)    /* ISR */
{
    switch (t) {
    case T_909: if (v == DR_BD) drum808_set(&d808, D8_BD, i, val); else drum909_set(&d909, v, i, val); break;
    case T_808: if (v != D8_BD) drum808_set(&d808, v, i, val); break;
    case T_303:
        if (v >= 6) {                                 /* the ACID page */
            if (i >= 0 && i < AC_NPARAMS)
                (v == 6 ? bass.acid : lead.acid)[i] = (uint8_t)(val < 0 ? 0 : val > 127 ? 127 : val);
        } else if (v == 4) {
            if (i == LEAD_ARP) lead_arp_set(0, val);
            keys_set(&lead, i, val);
        } else if (v == 5) keys_fx_set(&lead, i, val);
        else if (v == 3) keys_fx_set(&keys, i, val); else if (v == 2) {
            glitch_set(&glitch, i, val);
            if (i >= GL_APOS)
                bass.pos[i - GL_APOS] = (float)val * (1.0f / 127.0f);
        }
        else if (v == 1) {
            if (i == LEAD_ARP) lead_arp_set(1, val);
            keys_set(&keys, i, val);
        } else if (v == 0) bass_set(&bass, i, val);
        break;
    case T_BRK: breaks_set(&brk, BRK_NSET + i, val); break;
    case T_FX: hush_end(); fxbus_set(&fx, fx_param_at(v, i), val); break;
    case T_MIX:
        if (v < 0 || v >= NPARTS || v == PART_808)
            break;
        mix_set(v, i, val);
        if (v == PART_909)                            /* the kick, on the old 808's channel, is the kit's */
            mix_set(PART_808, i, val);
        break;
    case T_MST: if (v) ott_set(&ott, i, val); else master_set(&mst, i, val); break;
    default: break;
    }
}

void engine_set(int t, int v, int i, int val) { cq_put((uint32_t)t, (uint32_t)v, (uint32_t)i, (uint32_t)val); }

/* the output's scale: Felucca's -6 dBFS ceiling of the 24-bit codec (2^22), or its full scale (LOUD); the
 * clamp keeps an over from wrapping (normal: the codec's own full scale, as before) */
static volatile float out_scale = 4194303.0f, out_lim = 2.0f;
void engine_out_loud(int on)
{
    out_scale = on ? 8388607.0f : 4194303.0f;
    out_lim = on ? 1.0f : 2.0f;
}

/* USB AUDIO FULL (#12): the render at full level, for the USB tap, and the MASTER knob after it, for
 * the speaker, headphones and line out (with the master's ~10 ms glide). The limiter then works at
 * full level too: turned down, the FM-1 plays what it sends, quieter. */
static volatile int usb_full;
static float vol_after = -1.0f;
void engine_usb_full(int on) { usb_full = on; }

void engine_volume(int32_t *out_lr, uint32_t n)
{
    float vol = (float)plat_master() / 4096.0f, v = vol_after < 0.0f ? vol : vol_after;
    uint32_t i;
    if (!usb_full) {
        vol_after = -1.0f;
        return;
    }
    for (i = 0; i < n; i++) {
        if (v != vol) {
            v += (vol - v) * 0.0022651f;
            if (fm_fabsf(vol - v) < 1e-5f)
                v = vol;
        }
        out_lr[2u * i] = (int32_t)((float)out_lr[2u * i] * v);
        out_lr[2u * i + 1u] = (int32_t)((float)out_lr[2u * i + 1u] * v);
    }
    vol_after = v;
}

void engine_sound_defaults(sound_t *s)
{
    int t, v, i;
    uint8_t *z = (uint8_t *)s;
    for (i = 0; i < (int)sizeof *s; i++)
        z[i] = 0;
    for (t = 0; t < NTARGETS; t++)
        for (v = 0; v < engine_nvoices(t) && v < NVOICES_MAX; v++)
            for (i = 0; i < engine_nparams(t, v) && i < NPARAMS_MAX; i++) {
                const x0x_param_t *p = engine_param(t, v, i);
                s->v[t][v][i] = p ? p->def : 0;
            }
    /* the factory mix: big beat (Chemical Brothers, Fatboy Slim), balanced by tools/mix_report.py
     * against a funk break, a 909 kick under it and a 303 line. The break leads, the kick sits
     * under it, the 303 screams through its RAT; the master squeezes and pumps. Each engine's
     * own voicing (its pot defaults) is left as its original; only these are X0X's. */
    s->v[T_MIX][PART_909][MX_LEVEL] = 70;            /* 9W9's kit is hot (it drives its own glue): -5 dB */
    {
        static const uint8_t BD[7] = {84, 42, 95, 64, 60, 38, 0};   /* the 808's kick: long, driven */
        for (i = 0; i < 7; i++)
            s->v[T_909][DR_BD][i] = BD[i];
    }
    s->v[T_909][DR_CH][1] = 105;
    s->v[T_909][DR_OH][0] = 118;                     /* the open hat up front */
    s->v[T_909][DR_OH][1] = 112;
    s->v[T_909][DR_OH][3] = 25;
    s->v[T_MIX][PART_808][MX_LEVEL] = 112;
    s->v[T_808][D8_KIT][0] = 127;                    /* kit level */
    s->v[T_BRK][0][0] = 127;                         /* the break: full level, part a little over unity */
    s->v[T_MIX][PART_BRK][MX_LEVEL] = 120;
    s->v[T_MIX][PART_BRK][MX_REV] = 25;
    s->v[T_MIX][PART_303A][MX_LEVEL] = 88;           /* BASS: up front and dry */
    s->v[T_MIX][PART_303B][MX_LEVEL] = 72;           /* KEYS: in the room, a touch of echo */
    s->v[T_MIX][PART_303B][MX_REV] = 45;
    s->v[T_MIX][PART_303B][MX_DLY] = 20;
    {
        static const uint8_t L[12] = {KS_SUPER, 0, 72, 30, 35, 0, 55, 70, 0, 62, 40, 100};
        for (i = 0; i < 12; i++)
            s->v[T_303][4][i] = L[i];
    }
    s->v[T_MIX][PART_LEAD][MX_LEVEL] = 72;
    s->v[T_MIX][PART_LEAD][MX_REV] = 40;
    s->v[T_MIX][PART_LEAD][MX_DLY] = 70;
    s->v[T_909][DR_CP][5] = 50;                      /* the clap in the room (90 drowned it) */
    s->v[T_909][DR_LT][1] = 92;                      /* the toms: shorter than 9W9's (its low tom rang */
    s->v[T_909][DR_MT][1] = 88;                      /* on for 1.7 s, which reads as reverb) */
    s->v[T_909][DR_HT][1] = 90;
    s->v[T_FX][0][FX_DL_TYPE] = 1;                   /* tape delay, dotted eighths */
    /* PocketBrut: X0X's big-beat squash (+16 dB into the limiter) crushed the drums and the chords together. A light
     * COMP leaves the limiter alone, even with the volume at full */
    s->v[T_MST][0][MST_COMP1] = 22;
    master_comp1_pots(22, &s->v[T_MST][0][MST_THRESH], &s->v[T_MST][0][MST_RATIO], &s->v[T_MST][0][MST_MAKEUP]);
    s->v[T_MST][0][MST_ATTACK] = 85;                 /* 10 ms: faster grabbed each kick hard enough to click */
    s->v[T_MST][0][MST_RELEASE] = 58;                /* 100 ms: it breathes with the beat */
    s->v[T_MST][0][MST_PUMP] = 21;                   /* 4 dB of 909-keyed pump */
    s->v[T_FX][1][0] = (uint8_t)(16 + s->v[T_FX][0][FX_DL_WEAR] * 111 / 127);   /* TAPE (ui.c R_TAPE): on, its wear */
}

void engine_sound_centre_drum_pans(sound_t *s)
{
    int t, v;
    for (t = T_909; t <= T_808; t++)
        for (v = 0; v < NDRUM && v < NVOICES_MAX; v++) {
            int i = engine_nparams(t, v) - 1;           /* PAN is every voice's last pot */
            const x0x_param_t *p = engine_param(t, v, i);
            if (p && p->def == 64 && p->max == 127)
                s->v[t][v][i] = 64;
        }
}

void engine_apply_sound(const sound_t *s)
{
    int t, v, i;
    engine_set(T_MST, 0, MST_COMP1, s->v[T_MST][0][MST_COMP1]);   /* the macros first: the pots they set */
    engine_set(T_MST, 0, MST_DJF, s->v[T_MST][0][MST_DJF]);       /* follow as saved (a project's own sound) */
    for (t = 0; t < NTARGETS; t++)
        for (v = 0; v < engine_nvoices(t) && v < NVOICES_MAX; v++)
            for (i = 0; i < engine_nparams(t, v) && i < NPARAMS_MAX; i++)
                if (t != T_MST || i < MST_COMP1)
                    engine_set(t, v, i, s->v[t][v][i]);
}

void engine_drum(int kit, int voice, float vel)
{
    cq_put(C_DRUM, (uint32_t)kit, (uint32_t)voice, (uint32_t)(vel * 4095.0f));
}
void engine_bass_on(int part, int note, int accent, int slide)
{
    cq_put(C_BON, (uint32_t)part, (uint32_t)note, (uint32_t)(accent | (slide ? 128 : 0)));
}
/* the step a note played now belongs to, on a grid of `grid` steps: the nearest, not the last one passed.
 * *ahead: that step has not played yet (engine_rec_skip) */
int engine_rec_step(int track, int grid, int *ahead)
{
    const seq_track_t *t = &seq.t[track];
    int s = eng_step[track], len = seq_part_len(&seq, track), base = s - s % grid;
    float in = !seq.ext && t->step_len && t->to_next < t->step_len ? 1.0f - (float)t->to_next / (float)t->step_len : 0.0f;
    *ahead = 0;
    if ((float)(s - base) + in >= 0.5f * (float)grid) {
        *ahead = 1;
        base += grid;
    }
    return base >= len ? 0 : base;
}
void engine_rec_skip(int track, int voice, int step)    /* step -1: play it after all */
{
    if (track < NKIT) drum_skip[track][voice] = (uint8_t)(step + 1);
    else bass_skip[track - TRK_BASS0] = (uint8_t)(step + 1);
}
void engine_count_in(int on)
{
    int32_t beat = (int32_t)(seq_step_q8(&seq, RATE_16) >> 6);
    count_left = 0;
    count_beat = 0;
    if (on)
        count_left = 4 * beat;
}
int engine_count(void) { return count_left > 0 ? 1 + (int)(count_left / (int32_t)(seq_step_q8(&seq, RATE_16) >> 6)) : 0; }
int engine_count_near(void) { return count_left > 0 && count_left < (int32_t)(seq_step_q8(&seq, RATE_16) >> 8); }
void engine_lead_held(int keys_too, int note, int down) { cq_put(C_HOLD, (uint32_t)note, (uint32_t)(down != 0), (uint32_t)(keys_too != 0)); }
void engine_bass_off(int part) { cq_put(C_BOFF, (uint32_t)part, 0, 0); }
void engine_brk_live(int key, int down) { cq_put(C_BRK, (uint32_t)key, (uint32_t)(down != 0), 0); }

/* ------------------------------------------------------- sequencer sink --- */
/* probability: each part's (and drum track's) chance on the step playing now, set by its T_PROB lane
 * before the step fires (motion_step runs first); 100 = always */
static uint8_t prob[NPARTS][NDRUM];
static uint32_t prob_rng = 0x2545F491u;
static int prob_skip(int part, int v)                 /* ISR: 1 = this hit does not play */
{
    uint32_t p = prob[part][v];
    if (p > 100u && p < PROB_COND + PROB_NCOND) {      /* A:B: the A-th of every B passes (seq_track_t.bars) */
        int a, b;
        prob_cond((int)p - PROB_COND, &a, &b);
        return (int)(seq.t[part].bars % (uint32_t)b) != a - 1;
    }
    if (p >= 100u)
        return 0;
    prob_rng ^= prob_rng << 13;
    prob_rng ^= prob_rng >> 17;
    prob_rng ^= prob_rng << 5;
    return prob_rng % 100u >= p;
}
static void s_drum(void *x, int kit, int v, float vel);
static int s_drum_seq(void *x, int kit, int v, float vel)
{
    if (prob_skip(kit, v))
        return 0;
    if (drum_skip[kit][v]) {
        int own = drum_skip[kit][v] == eng_step[kit] + 1;
        drum_skip[kit][v] = 0;
        if (own)
            return 0;
    }
    {   /* PocketBrut: the hit's own velocity, 10..100 % (a T_PROB lane, index 1) */
        int k = motion_find(mot.lane, seq.ppat[kit], kit, T_PROB, kit << 4 | v, 1), s = eng_step[kit];
        if (k >= 0 && s < NSTEPS && mot.lane[k].val[s] != MOT_NONE)
            vel = (float)mot.lane[k].val[s] * 0.01f;
    }
    s_drum(x, kit, v, vel);
    return 1;
}
static void s_drum(void *x, int kit, int v, float vel)
{
    (void)x;
    if (v == 0)                          /* BD (both kits' track 1): the master's PUMP key */
        master_key(&mst, kit, vel);
    if ((unsigned)kit < NKIT && (unsigned)v < NDRUM)   /* MIX's drum pages: the track's meter jumps */
        eng_hit[kit][v] = (uint8_t)(vel >= 1.0f ? 255 : (int)(vel * 255.0f));
    if (kit == 0 && v == DR_BD)
        drum808_trigger(&d808, D8_BD, vel >= 0.999f ? 1.0f : vel * (D8_VEL_NORMAL / (88.0f / 127.0f)));
    else if (kit == 0)
    {
        if (v == DR_OH)                               /* open for an 8th, in time; Decay low: a 16th */
            drum909_foot(&d909, (int)(seq_step_q8(&seq, RATE_16) >> 8) * (d909.pots[DR_OH][0] < 48 ? 1 : 2) - 1058);   /* (they meet on the beat) */
        drum909_trigger(&d909, v, vel);
    }
    else                                 /* the 808's unaccented hit sits at D8_VEL_NORMAL, not at our 909 level */
        drum808_trigger(&d808, v, vel >= 0.999f ? 1.0f : vel * (D8_VEL_NORMAL / (88.0f / 127.0f)));
}
static void s_bon(void *x, int p, int note, int acc, int sl)
{
    (void)x;
    live_own[p] = 0;
    if (bass_skip[p]) {
        int own = bass_skip[p] == eng_step[TRK_BASS0 + p] + 1;
        bass_skip[p] = 0;
        if (own) {
            live_own[p] = live_held[p];              /* still under the finger: the finger ends it */
            bass_off(p, 0);                          /* (what the pattern still held from before ends here) */
            return;
        }
    }
    if (prob_skip(PART_303A + p, 0))                  /* skipped: a rest */
        bass_off(p, 0);
    else
    {
        int x[KDUB_N] = {0}, i, st = eng_step[TRK_BASS0 + p];
        if (p == 1) {                                 /* KEYS: the step's overdubbed notes, moved as its own is */
            const pattern_t *pt = &seq.pat[seq.ppat[PART_303B]];
            for (i = 0; i < KDUB_N; i++)
                if ((x[i] = kdub_get(&pt->drum[1], st, i)) != 0)
                    x[i] += note - pt->bass[1].step[st].note;
        }
        {                                             /* the note's own velocity */
            i = motion_find(mot.lane, seq.ppat[PART_303A + p], PART_303A + p, T_PROB, (PART_303A + p) << 4, 1);
            if (i >= 0 && st < NSTEPS && mot.lane[i].val[st] != MOT_NONE)
                acc = mot.lane[i].val[st];
        }
        bass_on(p, note, acc, sl, 0, x);
    }
}
static void s_boff(void *x, int p) { (void)x; if (!live_own[p]) bass_off(p, 0); }
static uint8_t brk_applied[BRK_NSET];  /* the pattern settings the break was last given */
static void s_brk(void *x, int s16, int bar, float spb, int en)
{
    const brkpart_t *bp = &seq.pat[seq.ppat[TRK_BRK]].brk;
    int i;
    if (en && prob_skip(PART_BRK, 0))
        en = 0;
    (void)x;
    if (brk_hold)
        return;
    breaks_set_quiet(&brk, bp->steps == 0 || (seq.mute & (1u << MUTE_BRK)));   /* unheard: stop decoding */
    for (i = 0; i < BRK_NSET; i++)       /* follow the playing pattern's settings (12 compares) */
        if (bp->set[i] != brk_applied[i]) {
            brk_applied[i] = bp->set[i];
            breaks_set(&brk, i, bp->set[i]);
        }
    breaks_pin(&brk, (int)bp->slice[s16 & 15] - 1);   /* the step's own slice, if it has one */
    breaks_step(&brk, s16, bar, spb, en);
}
static void s_brkstop(void *x) { (void)x; breaks_stop(&brk); bass_stop(&bass); }
static void s_midi(void *x, uint8_t st, uint8_t d1, uint8_t d2)
{
    uint32_t cin = st >= 0xF0 ? 0x0Fu : (uint32_t)(st >> 4);
    (void)x;
    plat_midi_out(cin | ((uint32_t)st << 8) | ((uint32_t)d1 << 16) | ((uint32_t)d2 << 24));
}
/* BUILD: a high-pass climbs over the whole mix (the kick and the bass go first), a breath of noise rises with it, and the
 * snare rolls: beats, 8ths, 16ths, 32nds. The drop, on a bar's first beat: all of it gone at once, and a crash */
static struct { volatile uint8_t val, armed; float a, wet, z[2][2], n1, n2, half, boom; uint32_t rng; } bld = {0, 0, 0.0f, 0.0f, {{0.0f, 0.0f}, {0.0f, 0.0f}}, 0.0f, 0.0f, 0.0f, 0.0f, 0x1D872B41u};
void engine_build(int v)
{
    if (!seq.playing)
        v = 0;
    bld.val = (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
    bld.armed = 0;
}
void engine_build_drop(void) { if (seq.playing && bld.val) bld.armed = 1; }
int engine_build_now(void) { return bld.armed ? 0 : bld.val; }
int engine_build_val(void) { return bld.val; }
int engine_build_armed(void) { return bld.armed; }
static void build_snare(float k) { s_drum(0, 0, DR_SD, (0.30f + 0.5f * bld.a) * k); }
static void build_step(int p)                         /* a step of the drums' line, before its hits */
{
    bld.half = 0.0f;
    if (bld.armed && !(p & 15)) {
        bld.armed = 0;
        bld.val = 0;
        bld.a = 0.0f;
        bld.boom = 1.0f;                              /* the breath bursts and dies away: the crash's long tail */
        s_drum(0, 0, DR_CR, 1.0f);
        return;
    }
    if (bld.armed && (p & 15) > 13)                   /* the last 8th before the drop: a breath, no roll */
        return;
    if (bld.a < 0.2f || (bld.a < 0.45f && (p & 3)) || (bld.a < 0.68f && (p & 1)))
        return;
    build_snare(p & 3 ? 0.8f : 1.0f);
    if (bld.a > 0.88f)
        bld.half = (float)seq_step_q8(&seq, RATE_16) * (0.5f / 256.0f);
}
static void build_run(float *l, float *r, uint32_t n)
{
    const float tgt = (float)bld.val * (1.0f / 127.0f);
    float g, k, a1, a2, a3, w = bld.wet, ns, f, q, *x[2];
    uint32_t i, c;
    if (!seq.playing) {
        bld.val = bld.armed = 0;
        bld.half = 0.0f;
    }
    if (tgt == 0.0f && bld.a < 0.004f) {
        bld.a = 0.0f;
        if (w < 0.001f && bld.boom < 0.002f) {
            bld.boom = 0.0f;
            bld.wet = bld.z[0][0] = bld.z[0][1] = bld.z[1][0] = bld.z[1][1] = bld.n1 = bld.n2 = 0.0f;
            return;
        }
    } else
        bld.a += (tgt - bld.a) * (1.0f - fm_expf(-(float)n * (1.0f / (0.07f * (float)FS))));
    g = fm_tanf(FM_PI * 24.0f / (float)FS * fm_exp2f(bld.a * 5.3f));     /* 24 Hz .. 950 Hz */
    k = 1.25f;
    a1 = 1.0f / (1.0f + g * (g + k)); a2 = g * a1; a3 = g * a2;
    x[0] = l; x[1] = r;
    for (c = 0; c < 2; c++) {
        float s1 = bld.z[c][0], s2 = bld.z[c][1], *y = x[c], ww = w;
        const float to = bld.a > 0.0f ? 1.0f : 0.0f;
        for (i = 0; i < n; i++) {
            const float v0 = y[i], v3 = v0 - s2, v1 = a1 * s1 + a2 * v3, v2 = s2 + a2 * s1 + a3 * v3;
            s1 = 2.0f * v1 - s1;
            s2 = 2.0f * v2 - s2;
            ww += (to - ww) * 0.02f;                  /* ~1 ms: the drop's kick comes through whole */
            y[i] = v0 - (k * v1 + v2) * ww;
        }
        bld.z[c][0] = fm_flush(s1);
        bld.z[c][1] = fm_flush(s2);
        if (c)
            bld.wet = ww;
    }
    /* the breath: noise through a band that climbs from 500 Hz to 8 kHz */
    if (bld.boom > 0.0f) {
        bld.boom *= fm_expf(-(float)n * (1.0f / (0.42f * (float)FS)));
        if (!seq.playing)
            bld.boom *= 0.6f;
    }
    ns = bld.armed && (eng_step[TRK_DRUM] & 15) > 13 ? 0.0f : bld.a * bld.a * BUILD_NOISE + bld.boom * 0.11f;
    f = 2.0f * fm_sin_turns(0.5f * 500.0f / (float)FS * fm_exp2f(bld.boom > 0.01f && bld.a < 0.6f ? 3.4f : bld.a * 3.9f));
    q = 0.55f;
    for (i = 0; i < n && ns > 0.0f; i++) {
        float e;
        bld.rng = bld.rng * 1664525u + 1013904223u;
        e = (float)(int32_t)bld.rng * (1.0f / 2147483648.0f) - bld.n2 - q * bld.n1;
        bld.n1 += f * e;
        bld.n2 += f * bld.n1;
        e = bld.n1 * ns;
        l[i] += e;
        r[i] += e;
    }
}
/* STUTTER, by itself: started, it waits for the bar, then takes two: the bar's first beat is kept (in the delay's line: it is
 * silent meanwhile) and struck again four times, in halves four times, in quarters four times, in eighths four times, thinner and
 * thinner under a riser, half a beat of nothing, and the drop, BUILD's. The patterns run on underneath, unheard */
#define STUT_CAP (DLY_LEN / 2)
#define STUT_RISE 0.14f
#define STUT_LEN 32                      /* 16ths, the drop's bar not in it */
static struct { volatile uint8_t go; uint8_t on, mute; int t, rec, pos, cap, len; float st, at, wet, a, g, h[2], rz, rg, n1, n2; uint32_t p0, p1, p2; } stt;
void engine_stut(int on)
{
    if (!on || !seq.playing)
        stt.go = 0;
    else if (!stt.go)
        stt.go = 1;
}
int engine_stut_now(void) { return stt.go; }
int engine_stut_beats(void)                           /* to its start, to its drop */
{
    return stt.go == 1 ? 4 - ((eng_step[TRK_DRUM] & 15) >> 2) : stt.go ? (STUT_LEN + 4 - stt.t) / 4 : 0;
}
int engine_stut_pct(void) { return stt.go == 2 ? (stt.t * 100) / STUT_LEN : 0; }
int engine_delay_lent(void) { return fx.dl_lent; }
static void stut_step(int p)
{
    static const uint8_t EVERY[4] = {4, 2, 1, 1};
    static const float LEN[4] = {4.0f, 2.0f, 1.0f, 0.5f};
    int z, t;
    if (!stt.go) {
        stt.on = 0;
        return;
    }
    if (stt.go == 1) {
        if ((p & 15) || stt.wet > 0.001f)
            return;
        stt.go = 2;
        stt.on = 1;
        stt.t = stt.rec = stt.pos = 0;
        stt.mute = 0;
        stt.st = (float)seq_step_q8(&seq, RATE_16) * (1.0f / 256.0f);
        stt.cap = (int)(4.0f * stt.st) + 64;
        stt.cap = stt.cap > STUT_CAP ? STUT_CAP : stt.cap;
        stt.a = stt.rz = stt.at = stt.h[0] = stt.h[1] = 0.0f;
        fx.dl_lent = 1;
    }
    t = stt.t++;
    if (t >= STUT_LEN) {
        stt.go = stt.on = stt.mute = 0;
        stt.rg = 0.0f;
        bld.boom = 1.0f;
        s_drum(0, 0, DR_CR, 1.0f);
        return;
    }
    stt.mute = t >= STUT_LEN - 2;
    z = t < 16 ? 0 : t < 24 ? 1 : t < 28 ? 2 : 3;
    if (t % EVERY[z] == 0) {
        stt.pos = 0;
        stt.len = (int)(stt.st * LEN[z]);
    }
}
/* its riser: three saws and a breath that climb three octaves, in one line from the start to the silence */
static void stut_riser(float *l, float *r, uint32_t n)
{
    const float to = stt.mute || stt.go != 2 ? 0.0f : 1.0f;
    float f, q, w;
    uint32_t i, d0;
    if (stt.go != 2 && stt.rg < 0.001f) {
        stt.rg = stt.rz = stt.n1 = stt.n2 = 0.0f;
        return;
    }
    if (stt.go == 2)
        stt.rz = stt.a;
    d0 = (uint32_t)(110.0f / (float)FS * fm_exp2f(stt.rz * 3.2f) * 4294967296.0f);
    f = 2.0f * fm_sin_turns(0.5f * 600.0f / (float)FS * fm_exp2f(stt.rz * 3.7f));
    q = 0.6f;
    w = (0.2f + 0.8f * stt.rz) * STUT_RISE;
    for (i = 0; i < n; i++) {
        float s, e;
        stt.rg += (to - stt.rg) * 0.01f;
        stt.p0 += d0;
        stt.p1 += d0 + (d0 >> 7);
        stt.p2 += (d0 >> 1) - (d0 >> 9);
        bld.rng = bld.rng * 1664525u + 1013904223u;
        s = ((float)(int32_t)stt.p0 + (float)(int32_t)stt.p1 + (float)(int32_t)stt.p2) * (0.46f / 2147483648.0f);
        e = (float)(int32_t)bld.rng * (1.25f / 2147483648.0f) * stt.rz + s - stt.n2 - q * stt.n1;   /* both through the band that climbs */
        stt.n1 += f * e;
        stt.n2 += f * stt.n1;
        e = (stt.n1 + 0.5f * stt.n2) * w * stt.rg;
        l[i] += e;
        r[i] += e;
    }
}
static void stut_run(float *l, float *r, uint32_t n)
{
    uint32_t i;
    float w = stt.wet, lo;
    if (!seq.playing)
        stt.go = stt.on = stt.mute = 0;
    if (!stt.on && w <= 0.001f) {
        if (fx.dl_lent == 1)
            fx.dl_lent = DLY_LEN + 1;                 /* the delay has its line back */
        stt.wet = 0.0f;
        return;
    }
    stt.at += (float)n;
    stt.a = stt.at / (stt.st * (float)(STUT_LEN - 2));
    stt.a = stt.a > 1.0f ? 1.0f : stt.a;
    lo = (stt.a - 0.15f) * 1.35f;                     /* the lows go, one line too */
    lo = lo < 0.0f ? 0.0f : lo > 1.0f ? 1.0f : lo;
    for (i = 0; i < n; i++) {
        const int live = stt.pos >= stt.rec - 1 && stt.rec < stt.cap;
        int c;
        float g = 1.0f, *y[2];
        y[0] = l + i;
        y[1] = r + i;
        if (stt.on && stt.rec < stt.cap) {
            for (c = 0; c < 2; c++) {
                const float v = *y[c] * 8192.0f;
                dly_buf[2 * stt.rec + c] = (int16_t)(v > 32767.0f ? 32767.0f : v < -32767.0f ? -32767.0f : v);
            }
            stt.rec++;
        }
        if (!(live && stt.pos == stt.rec - 1)) {      /* a piece's ends are rounded: no click */
            const int a = stt.pos, b = stt.len - stt.pos;
            const float e = (float)(a < b ? a : b) * (1.0f / 110.0f);
            g = e < 0.0f ? 0.0f : e > 1.0f ? 1.0f : e;
        }
        stt.g += ((stt.mute ? 0.0f : g) - stt.g) * 0.12f;
        w += ((stt.on ? 1.0f : 0.0f) - w) * 0.03f;
        for (c = 0; c < 2; c++) {
            float x = stt.pos < stt.rec ? (float)dly_buf[2 * stt.pos + c] * (1.0f / 8192.0f) : 0.0f;
            stt.h[c] += (x - stt.h[c]) * 0.075f;      /* 550 Hz: the lows go as it closes in */
            x = (x - stt.h[c] * lo) * stt.g * (1.0f + 0.20f * stt.a);
            *y[c] += (x - *y[c]) * w;
        }
        if (++stt.pos >= stt.len && stt.len > 0 && !(live && stt.pos == stt.rec))
            stt.pos = 0;
    }
    stt.wet = w;
}
static void s_step(void *x, int t, int p)
{
    (void)x;
    eng_step[t] = (uint8_t)p;
    if (t == TRK_DRUM) {
        build_step(p);
        stut_step(p);
    }
    if (t == PART_303A)
        line_step(p);
    if (t == PART_303A)
        glitch_step(&glitch, (float)seq_step_q8(&seq, RATE_16) * (1.0f / 256.0f));
    if (mot_on)
        motion_step(&mot, t, seq.ppat[t], p, seq_next_step(&seq, t, p), seq_part_len(&seq, t));
}

/* --------------------------------------------------------------- motion --- */
static int mot_base(void *x, int t, int v, int i)
{
    (void)x;
    if (t >= NTARGETS)
        return 100;                                   /* T_PROB: always */
    return mot_base_snd ? mot_base_snd->v[t][v][i] : 0;
}
static void cc_motion(int t, int v, int i, int val);
static void mot_apply(void *x, int t, int v, int i, int val)
{
    (void)x;
    if (t == T_PROB) {
        if (i == 0 && (v >> 4) < NPARTS && (v & 15) < NDRUM)   /* (1: a drum hit's velocity, read as it fires) */
            prob[v >> 4][v & 15] = (uint8_t)val;
    } else if (t < NTARGETS) {
        apply_param(t, v, i, val);
        cc_motion(t, v, i, val);                      /* CC OUT ALL: what the lane plays goes out too */
    }
}

int engine_motion_part(int t, int v)
{
    switch (t) {
    case T_909: return PART_909;
    case T_808: return PART_808;
    case T_303: return v >= 4 && v != 6 ? PART_LEAD : PART_303A + (v & 1);
    case T_BRK: return PART_BRK;
    case T_MIX: return v < NPARTS ? v : PART_909;
    case T_PROB: return (v >> 4) < NPARTS ? v >> 4 : PART_909;
    default: return PART_909;                     /* FX, master: the bar */
    }
}
int engine_motion_value(int k) { return motion_value(&mot, k); }
void engine_motion_rec(int k) { motion_req_rec(&mot, k); }
void engine_motion_hold(int k) { motion_req_hold(&mot, k); }
static const seq_sink_t SINK = {s_drum_seq, s_bon, s_boff, s_brk, s_brkstop, s_midi, s_step, 0};

/* ------------------------------------------------------------- MIDI CC --- */
/* The fixed CC map (engine.h). A part's CCs on its own channel, the mixer's, the FX's and the master's on
 * MIX MIDI CH. In: the ISR passes each CC to the main loop through a ring (ui.c midicc.c sets it as its
 * knob). Out: the main loop sends what is changed by hand, the ISR what the lanes play (ALL), notes first. */
#define NBASS_CC 12
static const uint8_t BASS_CC[NBASS_CC] = {16, 17, 18, 19, 20, 21, 24, 25, 22, 26, 23, 27};
/* each drum voice's Level, Tune and Decay pots (255: none); tests/host/midicc_test.c checks them by name */
#define NO_POT 255u
static const uint8_t DRUM_POT[NKIT][NDRUM][3] = {
    {{0, 3, 2}, {4, 0, 3}, {2, 0, 1}, {2, 0, 1}, {2, 0, 1}, {0, 1, NO_POT}, {0, 1, 2}, {1, 2, 0}, {1, 2, 0},
     {1, 0, 2}, {1, 0, 2}},
    {{0, 3, 2}, {0, 3, 4}, {0, 1, 2}, {0, 1, 2}, {0, 1, 2}, {0, 1, 2}, {0, 1, 2}, {0, 1, 2}, {0, 2, 1},
     {0, 2, 1}, {0, 1, 2}}};
static const uint8_t DRUM_CC0[3] = {102, 20, 70};       /* voice 1's Level, Tune, Decay; voice k: + k */
static const uint8_t KIT_ACCENT[NKIT] = {0, 1};         /* the kit's Accent pot */
static const uint8_t MIX_CC[MX_NCC] = {7, 91, 93, 10};   /* a part's level, sends, pan */
#define MIX_LEVEL_CC 102                                /* MIX MIDI CH: the parts' levels, 102-106 */
static const struct { uint8_t cc, t, v, i; } MIXCH_MAP[] = {   /* MIX MIDI CH; the aliases last */
    {16, T_FX, 0, FX_DRIVE},       {17, T_MST, 0, MST_COMP1},    {18, T_MST, 0, MST_PUMP},
    {19, T_MST, 0, MST_DJF},       {71, T_MST, 0, MST_RESO},     {20, T_FX, 0, FX_RV_DECAY},
    {21, T_FX, 0, FX_RV_TONE},     {22, T_FX, 0, FX_DL_TIME},    {23, T_FX, 0, FX_DL_FDBK},
    {24, T_FX, 0, FX_DL_TONE},     {25, T_FX, 1, 0},             {74, T_MST, 0, MST_DJF}};
#define MIXCH_SENT 11                                   /* the entries before the aliases */
static volatile uint8_t cc_mode POOL, cc_mix POOL;      /* CC OUT; MIX MIDI CH 0-15 (SEQ_CH_OFF: none) */
void engine_cc_config(int mode, int mix_ch)
{
    cc_mode = (uint8_t)mode;
    cc_mix = (uint8_t)mix_ch;
}
int engine_cc_chan(int role) { return role < NPARTS ? seq.ch[role] : cc_mix; }

int engine_cc_param(int role, int cc, int *t, int *v, int *i)
{
    uint32_t k;
    int p = -1, kit;
    *v = 0;
    if (role < NPARTS)
        for (k = 0; k < MX_NCC; k++)
            if (MIX_CC[k] == cc) {
                *t = T_MIX;
                *v = role;
                *i = (int)k;
                return 1;
            }
    switch (role) {
    case PART_909:
    case PART_808:
        kit = role == PART_808;
        *t = kit ? T_808 : T_909;
        if (cc == 12) {
            *v = NDRUM;
            *i = KIT_ACCENT[kit];
            return 1;
        }
        for (k = 0; k < 3; k++)
            if (cc >= DRUM_CC0[k] && cc < DRUM_CC0[k] + NDRUM && DRUM_POT[kit][cc - DRUM_CC0[k]][k] != NO_POT) {
                *v = cc - DRUM_CC0[k];
                *i = DRUM_POT[kit][*v][k];
                return 1;
            }
        return 0;
    case PART_303A:
    case PART_303B:
        *t = T_303;
        *v = role - PART_303A;
        p = cc == 74 ? (*v ? (int)KEYS_CUTOFF : (int)BASS_CUTOFF) : cc == 71 ? (*v ? (int)KEYS_RESO : (int)BASS_RESO) : cc == 75 ? (*v ? (int)KEYS_DECAY : (int)BASS_DECAY) : -1;   /* the aliases */
        for (k = 0; p < 0 && k < NBASS_CC; k++)
            if (BASS_CC[k] == cc)
                p = (int)k;
        *i = p;
        return p >= 0;
    case PART_LEAD: return 0;
    case PART_BRK:
        *t = T_BRK;
        *i = cc == 16 || cc == 74 ? 2 : cc == 17 ? 0 : cc == 18 ? 1 : -1;   /* Filter, Level, Pitch */
        return *i >= 0;
    default:
        if (cc >= MIX_LEVEL_CC && cc < MIX_LEVEL_CC + NPARTS) {
            *t = T_MIX;
            *v = cc - MIX_LEVEL_CC;
            *i = MX_LEVEL;
            return 1;
        }
        for (k = 0; k < sizeof MIXCH_MAP / sizeof MIXCH_MAP[0]; k++)
            if (MIXCH_MAP[k].cc == cc) {
                *t = MIXCH_MAP[k].t;
                *v = MIXCH_MAP[k].v;
                *i = MIXCH_MAP[k].i;
                return 1;
            }
        return 0;
    }
}

int engine_cc_of(int t, int v, int i, int *role)
{
    uint32_t k;
    switch (t) {
    case T_MIX:
        *role = v;
        return v >= 0 && v < NPARTS && i >= 0 && i < MX_NCC ? MIX_CC[i] : -1;
    case T_303:
        *role = v >= 4 && v != 6 ? PART_LEAD : PART_303A + (v & 1);
        return v < 2 && i >= 0 && i < NBASS_CC ? BASS_CC[i] : -1;
    case T_909:
    case T_808: {
        int kit = t == T_808;
        *role = kit;
        if (v == NDRUM)
            return i == KIT_ACCENT[kit] ? 12 : -1;
        if (v < 0 || v >= NDRUM)
            return -1;
        for (k = 0; k < 3; k++)
            if (DRUM_POT[kit][v][k] == i)
                return DRUM_CC0[k] + v;
        return -1;
    }
    case T_BRK:
        *role = PART_BRK;
        return i == 0 ? 17 : i == 1 ? 18 : i == 2 ? 16 : -1;
    default:
        *role = NPARTS;
        for (k = 0; k < MIXCH_SENT; k++)
            if (MIXCH_MAP[k].t == t && MIXCH_MAP[k].v == v && MIXCH_MAP[k].i == i)
                return MIXCH_MAP[k].cc;
        return -1;
    }
}

static int cc_scaled(int t, int v, int i, int val)       /* a pot's value as 0..127 */
{
    const x0x_param_t *d = engine_param(t, v, i);
    int max = d && d->max ? d->max : 127;
    return (val * 127 + max / 2) / max;
}
static void cc_put(int ch, int cc, int val, int isr)
{
    uint32_t pkt = 0x0Bu | (uint32_t)(0xB0 | ch) << 8 | (uint32_t)cc << 16 | (uint32_t)val << 24;
    if (isr)
        plat_midi_out(pkt);
    else
        plat_midi_out_main(pkt);
}
/* a parameter's CC out, on its part's channel or MIX MIDI CH (a part's level also on MIX MIDI CH's 102-106):
 * the packets sent, 0 none */
static int cc_out(int t, int v, int i, int val, uint32_t *key, int isr)
{
    int role, cc = engine_cc_of(t, v, i, &role), ch, x, n = 0;
    if (cc < 0)
        return 0;
    x = cc_scaled(t, v, i, val);
    x = x < 0 ? 0 : x > 127 ? 127 : x;
    ch = engine_cc_chan(role);
    if (ch < 16) {
        cc_put(ch, cc, x, isr);
        *key = (uint32_t)ch << 16 | (uint32_t)cc << 8 | (uint32_t)x;
        n++;
    }
    if (t == T_MIX && i == MX_LEVEL && cc_mix < 16) {
        cc_put(cc_mix, MIX_LEVEL_CC + v, x, isr);
        if (!n)
            *key = (uint32_t)cc_mix << 16 | (uint32_t)(MIX_LEVEL_CC + v) << 8 | (uint32_t)x;
        n++;
    }
    return n;
}
#define CC_ROOM 16                                      /* the out queue keeps this much for the notes */
int engine_cc_send(int t, int v, int i, int val)
{
    uint32_t key;
    if (cc_mode == CC_OUT_OFF || plat_midi_out_room() < CC_ROOM + 2)
        return 0;
    return cc_out(t, v, i, val, &key, 0);
}

/* ALL: the lanes' CCs, at most CC_LANES_BLOCK a block and only with room for the notes left; the last
 * CC_ECHO_N sent, so a DAW sending them back is not taken for a hand on the knob */
#define CC_LANES_BLOCK 4
#define CC_ECHO_N 16u
static uint8_t cc_lanes_sent POOL;
static volatile uint32_t cc_echo[CC_ECHO_N] POOL;
static uint8_t cc_echo_w POOL;
static void cc_motion(int t, int v, int i, int val)    /* ISR */
{
    uint32_t key = 0;
    int n;
    if (cc_mode != CC_OUT_ALL || cc_lanes_sent + (t == T_MIX && i == MX_LEVEL ? 2 : 1) > CC_LANES_BLOCK ||
        plat_midi_out_room() < CC_ROOM + 2)
        return;                                         /* (a level goes out twice: its part's 7 and 102-106) */
    n = cc_out(t, v, i, val, &key, 1);
    if (n) {
        cc_lanes_sent = (uint8_t)(cc_lanes_sent + n);
        cc_echo[cc_echo_w++ % CC_ECHO_N] = key | 1u << 24;
    }
}
int engine_cc_echo(uint32_t pkt)
{
    uint32_t key = (pkt >> 8 & 15u) << 16 | (pkt >> 16 & 0x7Fu) << 8 | (pkt >> 24 & 0x7Fu) | 1u << 24, k;
    if (cc_mode != CC_OUT_ALL)
        return 0;
    for (k = 0; k < CC_ECHO_N; k++)
        if (cc_echo[k] == key)
            return 1;
    return 0;
}

/* the CCs that came in, for the main loop (raw USB-MIDI packets); full, the newest is dropped */
#define CC_INQ 32u
static volatile uint32_t cc_inq[CC_INQ] POOL;
static volatile uint8_t cc_in_w POOL, cc_in_r POOL;
static void cc_in_put(uint32_t pkt)
{
    uint8_t w = cc_in_w;
    if ((uint8_t)(w - cc_in_r) >= CC_INQ)
        return;
    cc_inq[w % CC_INQ] = pkt;
    __asm__ volatile("" ::: "memory");
    cc_in_w = (uint8_t)(w + 1u);
}
int engine_cc_take(uint32_t *pkt)
{
    uint8_t r = cc_in_r;
    if (r == cc_in_w)
        return 0;
    *pkt = cc_inq[r % CC_INQ];
    __asm__ volatile("" ::: "memory");
    cc_in_r = (uint8_t)(r + 1u);
    return 1;
}

/* ---------------------------------------------------------------- MIDI in --- */
static volatile uint8_t bass_held[NBASS];   /* note held from MIDI, for legato = slide */
static uint8_t brk_held POOL;          /* the break's slices held from MIDI (bit: key) */
int engine_midi_held(int b) { return bass_held[b]; }

/* the notes that came in, for the main loop to record (ui.c note_in_drain), with the step they fell on: by
 * the time the main loop looks, the next one may play. Full, the newest is dropped */
#define NOTE_INQ 32u
static volatile uint32_t note_inq[NOTE_INQ] POOL;
static volatile uint8_t note_in_w POOL, note_in_r POOL;
static void note_in_put(int part, int note, int vel, int legato)
{
    uint8_t w = note_in_w;
    if ((uint8_t)(w - note_in_r) >= NOTE_INQ)
        return;
    note_inq[w % NOTE_INQ] = (uint32_t)part | (uint32_t)note << 3 | (uint32_t)vel << 10 | (eng_step[part] & 63u) << 17 |
                             (seq.ppat[part] & 31u) << 23 | (seq.playing ? 1u << 28 : 0u) | (legato ? 1u << 29 : 0u);
    __asm__ volatile("" ::: "memory");
    note_in_w = (uint8_t)(w + 1u);
}
int engine_note_take(uint32_t *n)
{
    uint8_t r = note_in_r;
    if (r == note_in_w)
        return 0;
    *n = note_inq[r % NOTE_INQ];
    __asm__ volatile("" ::: "memory");
    note_in_r = (uint8_t)(r + 1u);
    return 1;
}

static void midi_in(uint32_t pkt)
{
    uint8_t st = (uint8_t)(pkt >> 8), d1 = (uint8_t)(pkt >> 16) & 0x7F, d2 = (uint8_t)(pkt >> 24) & 0x7F;
    uint8_t ch = st & 0x0F, ty = st & 0xF0;
    int k, v;
    switch (st) {
    case 0xF8: seq_ext_clock(&seq); return;
    case 0xFA: seq_start(&seq); return;
    case 0xFB: seq_continue(&seq); return;
    case 0xFC: seq_stop(&seq); return;
    default: break;
    }
    if (ty == 0xB0) {
        if (d1 == 120 || d1 == 123) {                   /* all sound / notes off: the part's MIDI-held notes */
            for (k = 0; k < NBASS; k++)
                if (seq.ch[TRK_BASS0 + k] == ch && bass_held[k]) {
                    bass_off(k, 1);
                    bass_held[k] = 0;
                }
            if (seq.ch[TRK_BRK] == ch) {
                for (k = 0; k < 8; k++)
                    if (brk_held >> k & 1u)
                        breaks_live(&brk, k, 0);
                brk_held = 0;
            }
        } else
            cc_in_put(pkt);                             /* the main loop's (ui.c midicc.c) */
        return;
    }
    if (ty == 0x90 && d2 == 0)
        ty = 0x80;
    for (k = 0; k < 1; k++)                             /* each part on its own channel (GLO): the drum */
        if (seq.ch[k] == ch && ty == 0x90) {             /* machines on GM drum notes */
            static const uint8_t GM[NDRUM] = {36, 38, 41, 45, 50, 37, 39, 42, 46, 49, 51};
            static const uint8_t GM8[NDRUM] = {36, 38, 41, 45, 50, 37, 39, 56, 49, 46, 42};
            for (v = 0; v < NDRUM; v++)
                if ((k ? GM8 : GM)[v] == d1) {
                    s_drum(0, k, v, (float)d2 / 127.0f);
                    note_in_put(PART_909 + k, v, d2, 0);
                }
        }
    for (k = 0; k < NBASS; k++)                         /* the 303s: overlapping notes slide */
        if (seq.ch[TRK_BASS0 + k] == ch) {
            if (ty == 0x90) {
                bass_on(k, d1, VEL_PCT(d2), bass_held[k] != 0, 1, 0);
                note_in_put(PART_303A + k, d1, d2, bass_held[k] != 0);
                bass_held[k] = d1;
            } else if (ty == 0x80 && bass_held[k] == d1) {
                bass_off(k, 1);
                bass_held[k] = 0;
            }
        }
    if (seq.ch[TRK_BRK] == ch && (ty == 0x90 || ty == 0x80) && d1 >= 36 && d1 <= 43) {   /* the break's slices */
        breaks_live(&brk, d1 - 36, ty == 0x90);
        brk_held = (uint8_t)(ty == 0x90 ? brk_held | 1u << (d1 - 36) : brk_held & ~(1u << (d1 - 36)));
    }
}

/* ---------------------------------------------------------------- render --- */
static void drain(void)
{
    uint32_t r = cq_r, pkt;
    int guard = 64;
    while (r != cq_w) {
        uint32_t c = cq[r % CQ], type = c >> 28, a = (c >> 20) & 0xFFu, b = (c >> 12) & 0xFFu, v = c & 0xFFFu;
        r++;
        if (type < 8u)
            apply_param((int)type, (int)a, (int)b, (int)v);
        else if (type == C_DRUM)
            s_drum(0, (int)a, (int)b, (float)v / 4095.0f);
        else if (type == C_BON && a < NBASS) {
            hush_end();
            live_held[a] = 1; live_own[a] = 0;
            bass_on(a, (int)b, (int)(v & 127u), (int)((v >> 7) & 1u), 1, 0);
        } else if (type == C_BOFF && a < NBASS) {
            live_held[a] = live_own[a] = 0;
            bass_off(a, 1);
        } else if (type == C_HOLD)
            lead_held((int)(v & 1u), (int)a, (int)b);
        else if (type == C_BRK && !brk_hold)
            breaks_live(&brk, (int)a, (int)b);
    }
    cq_r = r;
    while (guard-- && plat_midi_in(&pkt))
        midi_in(pkt);
}

static float part_peak[NPARTS];
__attribute__((noinline)) static void meter(int p, const float *x, float g, uint32_t n)
{
    uint32_t i;
    float pk = part_peak[p];
    for (i = 0; i < n; i++) {
        float a = fm_fabsf(x[i]) * g;
        if (a > pk)
            pk = a;
    }
    part_peak[p] = pk;
}

/* dry into L and R by the part's pan; the sends stay mono (the reverb and delay make the width) */
/* a mix gain that glides to its target (one pole, ~10 ms) instead of stepping each block, which
 * zippered on quick turns of LEVEL, PAN or a send. cur < 0: never used, takes the target at once
 * (no fade-in at boot); settled, cur IS the target, so the product is the unsmoothed one exactly */
typedef struct { float cur, tgt; } glide_t;
#define GLIDE_A 0.0022651f                                /* 1 - exp(-1 / (10 ms * 44.1 kHz)) */
static void glide_set(glide_t *g, float t)
{
    g->tgt = t;
    if (g->cur < 0.0f)
        g->cur = t;
}
__attribute__((noinline)) static void add_glide(float *dst, const float *src, glide_t *g, uint32_t n)
{
    uint32_t i;
    float c = g->cur, t = g->tgt;
    if (c == t) {
        if (c != 0.0f)
            for (i = 0; i < n; i++)
                dst[i] += src[i] * c;
        return;
    }
    for (i = 0; i < n; i++) {
        c += (t - c) * GLIDE_A;
        dst[i] += src[i] * c;
    }
    if (fm_fabsf(t - c) < 1e-5f)
        c = t;
    g->cur = c;
}
/* each part's gains: dry left and right, its reverb and delay sends, and (drums) the voices' own sends */
enum { GL_L, GL_R, GL_REV, GL_DLY, GL_VREV, GL_VDLY, GL_N };
static glide_t mix_glide[NPARTS][GL_N] = {
    {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}},
    {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}}, {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}},
    {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}}, {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}},
    {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}}};
static void mix_targets(int p, float g)                     /* g: the part level */
{
    g *= lfo_gain[p];
    glide_set(&mix_glide[p][GL_L], g * mix_pl[p]);
    glide_set(&mix_glide[p][GL_R], g * mix_pr[p]);
    glide_set(&mix_glide[p][GL_REV], g * mix_rev[p]);
    glide_set(&mix_glide[p][GL_DLY], g * mix_dly[p]);
    glide_set(&mix_glide[p][GL_VREV], g);
    glide_set(&mix_glide[p][GL_VDLY], g);
}

#if X0X_DEBUG
/* development: what one block cost, for the worst-block record (main_fm1.c render_block) */
volatile uint32_t eng_dbg_wait, eng_dbg_nsub;  /* 24 MHz ticks waiting for core 1, stretches */
#endif

/* the mix of one stretch between two events: dry left and right, the reverb and delay sends;
 * t0..tr the 808's scratch, mono the 909's kit send */
static float dry_l[256], dry_r[256], rev[256], dly[256], t0[256], t1[256], t2[256], tr[256], mono[256];

/* a glide applied in place to a buffer that started at zero: buf * c is 0 + buf * c exactly, so this
 * is add_glide(zeros, buf) to the bit (the same steps of c) */
__attribute__((noinline)) static void scale_glide(float *buf, glide_t *g, uint32_t n)
{
    uint32_t i;
    float c = g->cur, t = g->tgt;
    if (c == t) {
        for (i = 0; i < n; i++)
            buf[i] *= c;
        return;
    }
    for (i = 0; i < n; i++) {
        c += (t - c) * GLIDE_A;
        buf[i] *= c;
    }
    if (fm_fabsf(t - c) < 1e-5f)
        c = t;
    g->cur = c;
}

/* the second core's job (or the first's, after its own part, with one core): PocketBrut: the BASS and its GLITCH,
 * KEYS and the LEAD, into their own buffers; arg bit 8: not timed (the cycle counter is the first core's).
 * Nothing here is mixed: the first core does that afterwards */
static float bass_out[256], keys_out[256], lead_out[256];
static int line_idle[NBASS];
static uint8_t d808_was_active;
static void core2_job(uint32_t arg)
{
    int n = (int)(arg & 0xFFu ? arg & 0xFFu : 256u);
    uint32_t timed = !(arg & 0x100u), pt = timed ? plat_cycles() : 0;
    line_idle[0] = bass.idle;                      /* idle: the render writes zeros */
    bass_render(&bass, bass_out, n);
    if (glitch.pot[GL_AMOUNT] || glitch_active(&glitch)) {
        glitch_process(&glitch, bass_out, n);
        line_idle[0] = 0;
    }
    if (timed) {
        PROF_ADD(2, pt);
        pt = plat_cycles();
    }
    line_idle[1] = keys.idle;
    keys_render(&keys, keys_out, n);
    if (timed) {
        PROF_ADD(3, pt);
        pt = plat_cycles();
    }
    line_idle[2] = lead.idle;
    keys_render(&lead, lead_out, n);
    if (timed)
        PROF_ADD(4, pt);
}
/* the kick (the 808's) into t0..tr, on the first core */
static void kick_render(uint32_t n)
{
    uint32_t i;
    d808_was_active = (uint8_t)drum808_active(&d808);
    if (d808_was_active) {                                /* silent, it does nothing (and is not mixed) */
        for (i = 0; i < n; i++)
            t0[i] = t1[i] = t2[i] = tr[i] = 0.0f;
        drum808_render_st(&d808, t0, tr, t1, t2, (int)n);
    } else
        drum808_pan_settle(&d808);
}

/* a drum machine's mix, from its render (L, R, voice sends; mono, its kit send) */
__attribute__((noinline)) static void kit_sends(int b, const float *m, uint32_t n)
{
    add_glide(rev, m, &mix_glide[b][GL_REV], n);
    add_glide(dly, m, &mix_glide[b][GL_DLY], n);
    meter(b, m, mix_level[b], n);
}

/* one stretch: the 909 (into the mix, in place) and the 303s here while the second core renders the
 * 808 and the break; then those are mixed in, in the order one core always used (909, 808, 303 A,
 * 303 B, break): the same sums either way */
static void render_sub(float *out_l, float *out_r, uint32_t n)
{
    float *const bb[NBASS] = {bass_out, keys_out, lead_out};
    const int *idle = line_idle;
    int b;
    uint32_t arg = n & 0xFFu, i, pt;
    int on2 = plat_cpu2_run(core2_job, arg | 0x100u);
    for (i = 0; i < n; i++)
        dry_l[i] = dry_r[i] = rev[i] = dly[i] = 0.0f;
    {   /* the 909, straight into the mix: L, R and its voices' sends, then scaled in place */
        PROF_T(p9);
        if (!drum909_active(&d909)) {
            drum909_render(&d909, mono, mono, mono, (int)n);   /* writes nothing; advances the noise */
            drum909_pan_settle(&d909);                    /* silent: pans move at once, no glide */
        } else {
            drum909_render_st(&d909, dry_l, dry_r, rev, dly, (int)n);
            lfo_filter(PART_909, 0, dry_l, n);
            lfo_filter(PART_909, 1, dry_r, n);
            part_eq(PART_909, 0, dry_l, n);
            part_eq(PART_909, 1, dry_r, n);
            mix_targets(PART_909, mix_level[PART_909]);
            for (i = 0; i < n; i++)                       /* the kit send: the whole machine, both sides */
                mono[i] = (dry_l[i] + dry_r[i]) * 0.5f;   /* (centred: L exactly) */
            scale_glide(dry_l, &mix_glide[PART_909][GL_L], n);   /* then the part's PAN over the kit */
            scale_glide(dry_r, &mix_glide[PART_909][GL_R], n);
            scale_glide(rev, &mix_glide[PART_909][GL_VREV], n);
            scale_glide(dly, &mix_glide[PART_909][GL_VDLY], n);
            kit_sends(PART_909, mono, n);
        }
        PROF_ADD(PR_909, p9);
    }
    {
        PROF_T(pk);
        kick_render(n);
        PROF_ADD(PR_808, pk);
    }
    pt = plat_cycles();
#if X0X_DEBUG
    eng_dbg_nsub++;
    {
        uint32_t w0 = plat_ticks24();
        int failed = on2 && plat_cpu2_wait();
        eng_dbg_wait += plat_ticks24() - w0;
        if (failed)
            on2 = 0;
    }
    if (!on2)
#else
    if (!on2 || plat_cpu2_wait())
#endif
        core2_job(arg);                                   /* one core (or the second failed): here */
    else
        PROF_ADD(PR_808, pt);                             /* what the first core waited for the second */
    if (d808_was_active) {
        lfo_filter(PART_808, 0, t0, n);
        lfo_filter(PART_808, 1, tr, n);
        part_eq(PART_808, 0, t0, n);
        part_eq(PART_808, 1, tr, n);
        mix_targets(PART_808, mix_level[PART_808]);
        add_glide(dry_l, t0, &mix_glide[PART_808][GL_L], n);
        add_glide(dry_r, tr, &mix_glide[PART_808][GL_R], n);
        add_glide(rev, t1, &mix_glide[PART_808][GL_VREV], n);
        add_glide(dly, t2, &mix_glide[PART_808][GL_VDLY], n);
        for (i = 0; i < n; i++)
            t0[i] = (t0[i] + tr[i]) * 0.5f;
        kit_sends(PART_808, t0, n);
    }
    for (b = 0; b < NBASS; b++) {
        int p = PART_303A + b;
        if (idle[b])
            continue;
        part_eq(p, 0, bb[b], n);
        mix_targets(p, mix_level[p]);
        add_glide(rev, bb[b], &mix_glide[p][GL_REV], n);
        add_glide(dly, bb[b], &mix_glide[p][GL_DLY], n);
        add_glide(dry_l, bb[b], &mix_glide[p][GL_L], n);
        add_glide(dry_r, bb[b], &mix_glide[p][GL_R], n);
        meter(p, bb[b], mix_level[p], n);
    }
    {
        PROF_T(pf);
        fxbus_process_st(&fx, dry_l, dry_r, rev, dly, out_l, out_r, (int)n);
        PROF_ADD(5, pf);
    }
}

void engine_render(int32_t *out_lr, uint32_t n)
{
    static float out_l[256], out_r[256];
    uint32_t done = 0, i;
    float vol = usb_full ? 1.0f : (float)plat_master() / 4096.0f;   /* (FULL: engine_volume) */
    int p;
    if (n > 256u)
        n = 256u;
    eng_prof_frames += n;
    cc_lanes_sent = 0;
    if ((mot_was_on && !mot_on) || mot_release_req) {   /* motion off, or its lanes replaced: knobs back */
        mot_release_req = 0;
        motion_release(&mot);
    }
    mot_was_on = mot_on;
    guard_apply();
    {
        PROF_T(pt);
        drain();
        if (mot_on)
            motion_tick(&mot, n);
        if (count_left > 0) {                            /* COUNT-IN: a rimshot a beat, the first one higher */
            if (count_beat <= 0) {
                s_drum(0, 0, DR_RS, count_left > 3 * (int32_t)(seq_step_q8(&seq, RATE_16) >> 6) ? 1.0f : 0.6f);
                count_beat += (int32_t)(seq_step_q8(&seq, RATE_16) >> 6);
            }
            count_beat -= (int32_t)n;
            count_left -= (int32_t)n;
            if (count_left <= 0) {
                count_left = 0;
                seq_start(&seq);
            }
        }
        fxbus_set_bpm(&fx, seq_tempo_steady(&seq));   /* (an external clock's, held steady: #51) */
        seq_advance(&seq, 0, &SINK);
        PROF_ADD(7, pt);
    }
    while (done < n) {
        uint32_t k = seq_until_event(&seq, n - done);
        int w;
        for (w = 0; w < 2; w++) {                     /* stop where an arpeggiator's next note is */
            if (arp_runs(w) && (float)k > arps[w].left)
                k = arps[w].left < 1.0f ? 1u : (uint32_t)arps[w].left;
            if (arp_runs(w) && arps[w].off > 0.0f && (float)k > arps[w].off)
                k = arps[w].off < 1.0f ? 1u : (uint32_t)arps[w].off;
        }
        if (pulse_runs() && (float)k > pulse_clk.left)
            k = pulse_clk.left < 1.0f ? 1u : (uint32_t)pulse_clk.left;
        if (bld.half > 0.0f && (float)k > bld.half)
            k = bld.half < 1.0f ? 1u : (uint32_t)bld.half;
        lfo_run(k);
        render_sub(out_l + done, out_r + done, k);
        stut_run(out_l + done, out_r + done, k);
        stut_riser(out_l + done, out_r + done, k);
        build_run(out_l + done, out_r + done, k);
        if (bld.half > 0.0f && (bld.half -= (float)k) < 1.0f) {
            bld.half = 0.0f;
            build_snare(0.7f);
        }
        for (w = 0; w < 2; w++) {
            if (arp_runs(w) && arps[w].off > 0.0f && (arps[w].off -= (float)k) < 1.0f) {
                arps[w].off = 0.0f;
                keys_note_off(w ? &keys : &lead, 0);
            }
            if (arp_runs(w) && (arps[w].left -= (float)k) < 1.0f) {
                arps[w].left += arp_period(w);
                arp_fire(w);
            }
        }
        if (pulse_runs() && (pulse_clk.left -= (float)k) < 1.0f) {
            pulse_clk.left += len16();
            pulse_clk.step = (pulse_clk.step + 1) & 15;
            bass_step(&bass, pulse_clk.step, 1, len16());
        }
        {
            PROF_T(pt);
            seq_advance(&seq, k, &SINK);
            PROF_ADD(7, pt);
        }
        done += k;
    }
    if (mot_playing && !seq.playing) {                   /* stopped: every knob back to its own value */
        motion_release(&mot);
        hush_start();
    } else if (hush_left && (seq.playing || (hush_left -= (int32_t)n) <= 0)) {
        hush_left = 1;
        hush_end();
    }
    mot_playing = seq.playing;
    {
        PROF_T(pt);
        ott_process(&ott, out_l, out_r, (int)n);
        master_process_st(&mst, out_l, out_r, (int)n, vol);
        PROF_ADD(6, pt);
    }
    for (i = 0; i < n; i++) {
        float l = out_l[i], r = out_r[i];            /* (out_scale: NORMAL 2^22, Felucca's; LOUD 2^23) */
        l = l > out_lim ? out_lim : l < -out_lim ? -out_lim : l;
        r = r > out_lim ? out_lim : r < -out_lim ? -out_lim : r;
        out_lr[2u * i] = (int32_t)(l * out_scale);
        out_lr[2u * i + 1u] = (int32_t)(r * out_scale);
        if (i & 1u)
            eng_scope[eng_scope_w++ & (SCOPE_N - 1u)] = (int16_t)((out_l[i] + out_r[i]) * 16383.5f);
    }
    for (p = 0; p < NPARTS; p++) {                      /* meters: peak hold, ~300 ms decay at the UI */
        uint32_t q = (uint32_t)(fm_minf(part_peak[p], 1.0f) * 32767.0f);
        if (q > eng_peak[p])
            eng_peak[p] = (uint16_t)q;
        part_peak[p] = 0.0f;
    }
}

/* -------------------------------------------------------------- loops --- */
/* a user loop's length in bars: 1, 2, 4 or 8, whichever puts its tempo nearest 120 BPM
 * inside 80..180 (breaks are recorded at their own tempo; the player stretches to ours) */
static uint8_t loop_bars(uint32_t ns, uint32_t rate)
{
    float sec = (float)ns / (float)(rate ? rate : 22050u), best = 1e9f;
    uint8_t bars = 1, b;
    for (b = 1; b <= 8; b = (uint8_t)(b * 2)) {
        float bpm = (float)b * 240.0f / sec, d = bpm > 120.0f ? bpm - 120.0f : 120.0f - bpm;
        if (bpm >= 80.0f && bpm <= 180.0f && d < best) {
            best = d;
            bars = b;
        }
    }
    return bars;
}

#include "x0x_break_bank.h"              /* tools/gen_break_bank.py: the built-in loops */

static const brk_loop_t *brk_builtin(int k)
{
    static brk_loop_t L[2];
    static int which;
    brk_loop_t *l = &L[which ^= 1];      /* two: A and B are set one after the other */
    if (k < 0 || k >= X0X_NBREAKS)
        return 0;
    l->adpcm = X0X_BREAKS[k].adpcm;
    l->nsamples = X0X_BREAKS[k].n;
    l->rate = X0X_BREAK_RATE;
    l->bars = X0X_BREAKS[k].bars;
    return l;
}

/* the LOOP choices: the built-in bank, then every loop (zone) of the user slots, in order.
 * The list follows uploads: engine_brk_loops() rescans it. */
#define NLOOPS_MAX (X0X_NBREAKS + PLAT_NSLOTS * PLAT_SLOT_ZONES)
static const char *loop_names[NLOOPS_MAX];
static char user_names[PLAT_NSLOTS * PLAT_SLOT_ZONES][8];
static uint8_t loop_slot[NLOOPS_MAX], loop_zone[NLOOPS_MAX];
static int nloops;

static void scan_loops(void)
{
    int i, k, z, u = 0;
    nloops = 0;
    for (i = 0; i < X0X_NBREAKS; i++)
        loop_names[nloops++] = X0X_BREAKS[i].name;
    for (k = 0; k < PLAT_NSLOTS; k++) {                 /* yours: BR1, BR2 ... in order, whatever slot */
        int nz = plat_slot_zones(k);                    /* holds them (the break page packs the list) */
        for (z = 0; z < nz && z < PLAT_SLOT_ZONES; z++) {
            char *n = user_names[k * PLAT_SLOT_ZONES + z];
            int j = 2;
            u++;
            n[0] = 'B';
            n[1] = 'R';
            if (u >= 10)
                n[j++] = (char)('0' + u / 10);
            n[j++] = (char)('0' + u % 10);
            n[j] = 0;
            loop_slot[nloops] = (uint8_t)k;
            loop_zone[nloops] = (uint8_t)z;
            loop_names[nloops++] = n;
        }
    }
}

int engine_brk_nslots(void)
{
    if (!nloops)
        scan_loops();
    return nloops;
}
const char *const *engine_brk_slot_names(void)
{
    if (!nloops)
        scan_loops();
    return loop_names;
}

int engine_brk_slice(void) { return brk.running ? brk.st_slice : -1; }

void engine_brk_state(int *slice, int *bank, int *div, int *running)
{
    *slice = brk.st_slice;
    *bank = brk.st_bank;
    *div = brk.st_div;
    *running = brk.running;
}

/* the loop's outline for the screen: n columns of peak level 0..255 (main loop: decodes the
 * whole loop once, ~20k IMA steps; called when the loop changes, never per frame) */
static const int16_t ISTEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
    4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
    22385, 24623, 27086, 29794, 32767};
static const int8_t IIDX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
int engine_brk_outline(int which, uint8_t *peaks, int n)
{
    const brk_bank_t *bk = &brk.bank[which & 1];
    uint32_t i, ns = bk->n;
    int32_t pred = 0, idx = 0, col = 0, pk = 0;
    uint32_t per;
    if (!bk->adpcm || !ns || n <= 0)
        return 0;
    per = (ns + (uint32_t)n - 1u) / (uint32_t)n;       /* samples per column (32-bit: no __udivdi3) */
    for (i = 0; i < ns; i++) {
        uint32_t code = (bk->adpcm[i >> 1] >> ((i & 1u) * 4u)) & 15u;
        int32_t st = ISTEP[idx], vd = st >> 3, c;
        if (code & 4u) vd += st;
        if (code & 2u) vd += st >> 1;
        if (code & 1u) vd += st >> 2;
        pred += (code & 8u) ? -vd : vd;
        pred = pred < -32768 ? -32768 : pred > 32767 ? 32767 : pred;
        idx += IIDX[code & 7u];
        idx = idx < 0 ? 0 : idx > 88 ? 88 : idx;
        c = (int32_t)(i / per);
        if (c != col) {
            peaks[col] = (uint8_t)(pk >> 7);
            col = c;
            pk = 0;
        }
        if ((pred < 0 ? -pred : pred) > pk)
            pk = pred < 0 ? -pred : pred;
    }
    peaks[col] = (uint8_t)(pk >> 7);
    for (col++; col < n; col++)
        peaks[col] = 0;
    return 1;
}
float engine_gr_db(void) { return mst.gr_view; }
void engine_master_format(int i, char *buf) { master_format(&mst, i, buf); }

void engine_brk_loops(void)
{
    const brkpart_t *bp = &seq.pat[seq.ppat[TRK_BRK]].brk;
    brk_loop_t L[2];
    int w;
    scan_loops();                                       /* an upload may have changed the user loops */
    brk_hold = 1;                                       /* the ISR skips the break while we rewrite it */
    for (w = 0; w < 2; w++) {
        int slot = w ? bp->slot_b : bp->slot_a;
        uint32_t ns = 0, rate = 0;
        char name[9];
        const uint8_t *d = (slot >= X0X_NBREAKS && slot < nloops)
                               ? plat_slot(loop_slot[slot], loop_zone[slot], &ns, &rate, name) : 0;
        if (d) {
            L[w].adpcm = d;
            L[w].nsamples = ns;
            L[w].rate = rate;
            L[w].bars = loop_bars(ns, rate);
            breaks_set_loop(&brk, w, &L[w]);
        } else {
            breaks_set_loop(&brk, w, brk_builtin(slot < X0X_NBREAKS ? slot : 0));   /* built-in (or an empty user slot: the first) */
        }
    }
    brk_hold = 0;
}

void engine_init(pattern_t *patterns, song_t *song, lane_t *lanes, const sound_t *base)
{
    int p;
    for (p = 0; p < NPARTS * NDRUM; p++)
        prob[p / NDRUM][p % NDRUM] = 100;             /* every step plays, until a lane says */
    drum909_init(&d909);
    drum808_init(&d808);
    bass_init(&bass);
    keys_init(&keys);
    keys_init(&lead);
    lead.mono = 1;
    lead.pot[LEAD_ARP] = 1;
    arps[0].rng = arps[1].rng = 12345u;
    glitch_init(&glitch);
    ott_init(&ott);
    breaks_init(&brk);
    fxbus_init(&fx, dly_buf, DLY_LEN);
    master_init(&mst);
    seq_init(&seq, patterns);
    seq.song = song;
    motion_init(&mot, lanes);
    mot.base = mot_base;
    mot.apply = mot_apply;
    mot_base_snd = base;
    for (p = 0; p < NPARTS; p++) {
        mix_level[p] = 1.0f;
        mix_rev[p] = mix_dly[p] = 0.0f;
    }
}
