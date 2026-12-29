/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut KEYS: a one-finger chord synth. It takes 303 B's place and speaks its interface (note on /
 * off, 12 pots), so the sequencer, the recording and the motion lanes drive it unchanged.
 *
 * A note plays a whole chord (CHORD). The chord's oscillators are summed, then share one envelope, one
 * GRAIN drive and one 24 dB filter: the notes growl against each other in the drive, and a chord costs
 * little more than a note. Two such layers alternate, so a chord rings out under the next. */
#pragma once
#include <stdint.h>
#include "x0x_param.h"

enum { KEYS_SOUND, KEYS_CHORD, KEYS_CUTOFF, KEYS_RESO,      /* page 1 */
       KEYS_GRAIN, KEYS_CRUSH, KEYS_ENVMOD, KEYS_WIDTH,     /* page 2 */
       KEYS_ATTACK, KEYS_DECAY, KEYS_RELEASE, KEYS_VOLUME,  /* page 3 */
       KEYS_ARP0,                                            /* 12..15: the LEAD's arpeggiator (LEAD_ARP) */
       KEYS_NPARAMS = KEYS_ARP0 + 4 };
enum { KS_JUNO, KS_SUPER, KS_PULSE, KS_FM, KS_WARM, KS_WAVE, KS_HOOVER, KS_RAVE, KS_ORCH, KS_VOICE, KS_NUM };
enum { KFX_PHASER, KFX_RATE, KFX_FEEDB, KFX_GLIDE, KFX_VIBR, KFX_APOS, KFX_BPOS, KFX_RISE, KFX_FALL, KEYS_NFX };   /* GLIDE, VIBRATO: the LEAD's; A POS, B POS: WAVE's; RISE, FALL: HOOVER's */
#define KEYS_NOTES 5
#define KEYS_LAYERS 4                      /* two take turns for the pattern, two for the fingers: playing over it cuts nothing */
#define KEYS_CTL 16                       /* control rate: envelope, cutoff */
#define KEYS_CHO 1024                     /* chorus line (a power of two) */

typedef struct {
    float inc[KEYS_NOTES], inc_t[KEYS_NOTES];   /* turns a sample: now, and where a slide goes */
    uint32_t ph[KEYS_NOTES][3], phx[2];         /* phases, 2^32 a turn; phx: WAVE's two more, on a single note */
    int n, gate, on, stage;               /* notes; key held; sounding; 0 attack, 1 decay */
    float env, amp, acc, g, vel;               /* acc: octaves of cutoff the velocity adds; vel: its level */
    float age;                            /* seconds since it was struck: the vibrato comes in late */
    float bend;                           /* HOOVER: semitones off its note */
    float hp;                             /* HOOVER: what is taken out of its lows; ORCH: the bow's softness */
    int cut;                              /* another note took its place: it does not fall */
    float s1, s2, s3, s4;                 /* two trapezoidal SVFs */
    float vz[2 * KEYS_NOTES][2];          /* VOICES: the resonators */
} keys_layer_t;

/* the same synth, one note at a time, is the LEAD; there the last four pots are its arpeggiator's (arp.h) */
enum { LEAD_ARP = KEYS_ARP0, LEAD_PATTERN, LEAD_RATE, LEAD_OCTS };

typedef struct {
    int mono, one;                        /* mono: the LEAD: no chord. one: KEYS under its arpeggiator: a note at a time */
    uint8_t pot[KEYS_NPARAMS], fx[KEYS_NFX];
    float pos[2];                         /* WAVE: where its two waves are, 0 .. 1, on their way to the pots */
    float ph_z[4], ph_fb, ph_lfo, ph_a;
    keys_layer_t l[KEYS_LAYERS];
    int cur[2], idle, quiet, cw;
    float last, vib;                      /* the LEAD: the pitch it was on (GLIDE starts there); the vibrato's phase */
    float cut_mod;                        /* the part's LFO on the cutoff, octaves */
    uint8_t acid[4], ac;                  /* the LEAD: the ACID page (riff.h); ac: an acid line plays */
    uint32_t rng;                         /* VOICES: the breath */
    int8_t nz[32];                        /* VOICES: the grain they tear into: a turn of it */
    float lfo, crush_ph, crush_h, dcx, dcy, vol, drv;
    float cho[KEYS_CHO];
} keys_t;

void keys_init(keys_t *k);
const x0x_param_t *lead_param(int i), *chord_param(int i);   /* the LEAD's, KEYS' */
int keys_chord(int ch, int note, int *out);           /* the CHORD's notes from `note`, no doubled root: how many */
int keys_nparams(void);
const x0x_param_t *keys_param(int i);
void keys_set(keys_t *k, int i, int v);
int keys_fx_nparams(void);
const x0x_param_t *keys_fx_param(int i);
void keys_fx_set(keys_t *k, int i, int v);
/* live: 1 = a finger, 0 = the pattern. x: overdubbed notes to add (KDUB_N of them, 0 = none), or 0 */
void keys_note_on(keys_t *k, int note, int accent, int slide, int live, const int *x);
void keys_note_off(keys_t *k, int live);
void keys_render(keys_t *k, float *out, int n);    /* idle: zeros */
