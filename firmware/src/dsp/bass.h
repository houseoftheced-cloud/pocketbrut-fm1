/* SPDX-License-Identifier: GPL-3.0-only */
/* PocketBrut BASS: one voice, made for synthwave: an oscillator, a drive, a snappy 24 dB low-pass, a clean sub beside
 * them. With ARP on a held note is not held: it is pulsed, in time, by PATTERN (8ths, 16ths, octaves, a gallop...).
 * It takes the acid line's place in the sequencer (303 A) and has KEYS' sixteen pots' shape (x0x_param). */
#pragma once
#include <stdint.h>
#include "x0x_param.h"

enum { BASS_SOUND, BASS_CUTOFF, BASS_RESO, BASS_SUB,
       BASS_DRIVE, BASS_PUNCH, BASS_WIDTH, BASS_VOLUME,
       BASS_ATTACK, BASS_DECAY, BASS_RELEASE, BASS_GLIDE,
       BASS_ARP, BASS_PATTERN, BASS_OCTAVE, BASS_LENGTH, BASS_NPARAMS };
const x0x_param_t *acid_param(int i);   /* the ACID page (riff.h): BASS' and the LEAD's */
enum { BS_SAW, BS_TURBO, BS_SQUARE, BS_REESE, BS_METAL, BS_808, BS_NUM };
#define BASS_CTL 16

typedef struct {
    uint8_t pot[BASS_NPARAMS], slow, acid[4], last16, bar;      /* slow: an acid line's slide; acid: the ACID page (riff.h) */
    uint32_t ph[3];
    float inc, inc_t;                     /* turns a sample: now, and where a glide goes */
    float env, amp, vel, acc;             /* env: the filter's; amp: the level; vel, acc: the note's velocity, on both */
    float s1, s2, s3, s4, dcx, dcy, lp, drv, vol, sub;
    float pos[2], posn[2];                /* 808: A POS, B POS: where they go, and now */
    float drop;                           /* 808: how far over the note it still is, 1 .. 0 */
    int gate, stage, idle, quiet;
    int root[2], rvel[2];                 /* the note held: [0] the pattern's, [1] a finger's (it goes first) */
    float left;                           /* samples to the end of this pulse; 0: the note's own */
    float cut_mod;                        /* the part's LFO on the cutoff, octaves */
} bass_t;

int bass_nparams(void);
const x0x_param_t *bass_param(int i);
void bass_init(bass_t *b);
void bass_set(bass_t *b, int i, int v);
/* accent: the velocity, as keys_note_on's: 0 usual, 1 an accent, 10..100 %. live: 1 a finger, 0 the pattern. step: the
 * 16th it comes on (0..15); len16: a 16th, in samples */
void bass_note_on(bass_t *b, int note, int accent, int slide, int live, int step, float len16);
void bass_note_off(bass_t *b, int live);
/* ARP: a 16th comes. tie: the pattern's note goes on through it (else only a finger's note is pulsed here) */
void bass_step(bass_t *b, int step, int tie, float len16);
int bass_pulsing(const bass_t *b);           /* ARP on and a note is held: it wants its bass_step()s */
void bass_stop(bass_t *b);                /* the transport stopped */
void bass_render(bass_t *b, float *out, int n);   /* idle: zeros */
