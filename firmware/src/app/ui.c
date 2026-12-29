/* SPDX-License-Identifier: GPL-3.0-only */
/* X0X user interface v2 (docs/plans/2026-10-03-ui.md): panel input, screens, the knob strip,
 * lists, questions, the readout, and the key lights.
 *
 * Grammar: ALGORITHM = part, PRESETS = pattern, SELECT = move (page / list row), KNOB 1-4 =
 * the four values in the knob strip (on every screen), SEL = open / run / yes, HOME = back.
 *
 * The screen is four bands (header, main top, main bottom, knob strip), each drawn into
 * Felucca's canvas and blitted only when its pixels changed: SPI time is the scarce thing.
 *
 * Keys: F3..G5; the 16 white keys are steps (HOME: patterns), the 11 black keys a drum
 * machine's tracks or the break's slice pads (HOME: part mutes). */
#include "x0x.h"
#include "../dsp/fastmath.h"
#include "../dsp/master.h"
#include "../dsp/keys.h"
#include "../dsp/riff.h"
#include "../dsp/glitch.h"
#include "../dsp/ott.h"
#include "../dsp/bass.h"
#include "presets.h"
#include "undo.c"

/* ================================================================ model === */
static const int8_t KEY_WHITE[NKEYS] = {0, -1, 1, -1, 2, -1, 3, 4, -1, 5, -1, 6, 7, -1, 8, -1, 9, -1, 10, 11, -1, 12, -1, 13, 14, -1, 15};
static const int8_t KEY_BLACK[NKEYS] = {-1, 0, -1, 1, -1, 2, -1, -1, 3, -1, 4, -1, -1, 5, -1, 6, -1, 7, -1, -1, 8, -1, 9, -1, -1, 10, -1};
static uint8_t WHITE_KEY[16], BLACK_KEY[11];

enum { V_HOME, V_PART, V_FX, V_MIX, V_GLO, V_SONG, V_PERF, V_SEQ, NVIEWS };
static const char *const VIEW_N[NVIEWS] = {"HOME", "", "FX", "MIX", "GLOBAL", "SONG", "PERF", "SEQ"};
static const char *const PART_N[NPARTS] = {"909", "808", "BASS", "KEYS", "LEAD", ""};
static const char *const PART_S[NPARTS] = {"909", "808", "BASS", "KEY", "LEAD", ""};   /* 4 chars: lane labels */

/* overlays drawn over the main area */
enum { O_NONE, O_LIST, O_ASK };
enum { ACT_NONE, ACT_SAVE, ACT_CLEAR_PART, ACT_CLEAR_PAT, ACT_COPY, ACT_RESET, ACT_ABOUT, ACT_SONG_INS,
       ACT_SONG_DEL, ACT_SONG_CLR, ACT_PERF, ACT_PERF_TEST, ACT_SONG };

typedef struct {
    uint8_t view, part, prev_view;
    uint8_t sel[NKIT];
    uint8_t page[NVIEWS][NPARTS];
    uint8_t pre[NPARTS];               /* the PRESETS sound last picked */
    uint8_t sec;                       /* the part's pages on screen: EDIT's, ENV's or FX's (SEC_*) */
    uint8_t spage;                     /* the 16 steps the white keys show: 0 = 1-16 .. 3 = 49-64 */
    uint8_t pbank;                     /* the 16 patterns HOME's white keys choose: 0 = 1-16, 1 = 17-32 */
    uint8_t mixsel;                    /* MIX's PARTS: the part the knobs set (black keys 1-5) */
    int8_t oct;
    uint8_t rec;
    uint8_t freeplay[NBASS];           /* SEQ > FREE PLAY: the keys play the 303, nothing written (not saved) */
    uint8_t wpos[NBASS];
    int8_t held_step;
    uint8_t step_edited;
    uint8_t step_preview;              /* the held step is sounding (only while stopped) */
    uint8_t step_created;              /* the press turned the held step on (its release keeps it) */
    int8_t brk_held;                   /* BREAK: the white key (16th) held, -1 none */
    int8_t hold_step;                  /* a drum machine: the step (white key) held, -1 none */
    uint8_t hold_created, hold_used;   /* drums / BREAK: the press turned the step on; a knob or a slice used it */
    uint16_t brk_pinkeys;              /* BREAK: black keys used to give a held step its slice (their release is not live) */
    uint32_t btn, keys, btn_used;
    int8_t chain_first;
    uint32_t enc_t[NE];
    uint8_t enc_run[NE];               /* quick detents in a row (acceleration waits for a spin) */
    char msg[28];
    uint32_t msg_until;
    int8_t touched;                    /* knob cell being turned (4 = tempo), -1 none */
    uint32_t touch_until;
    uint8_t overlay;
    uint8_t list_sel, list_top, list_n;
    uint8_t ask_act;
    uint16_t ask_arg;
    char ask_q[2][28];
    uint32_t frame;
    uint32_t dirty;
    uint32_t act_t;                    /* the last time anything was touched (autosave waits for quiet) */
    uint32_t saved_t;                  /* the last autosave */
    uint8_t last_autosave;             /* AUTOSAVE was just switched off: one more, which keeps that */
    uint8_t help;                      /* the help card on screen: its button + 1, 0 none */
    uint32_t down_t[NB];               /* when each button went down */
    uint32_t turn_t;                   /* the last encoder turn */
    uint8_t outline[232];              /* the break loop's outline */
    uint8_t outline_ok, outline_slot;
    uint8_t song_sel;                  /* the SONG screen's bar */
} ui_t;
static ui_t ui;
static uint32_t splash_t0;             /* the boot picture (splash) */
static uint8_t splash_on;
static uint8_t any_button;             /* a button has been pressed since power-on (the footer's first line) */
#define FOOT_GAP 7                     /* between the footer's parts */
static uint16_t footer_text(const char **a, const char **b, const char **c);

/* something the project keeps changed: SAVE (or the autosave) has work to do */
static void mark_dirty(void) { ui.dirty = 1; }

/* the encoders, read for the UI: a turn counts as being touched (the autosave waits for quiet) */
static int32_t enc(int role)
{
    int32_t v = plat_enc(role);
    if (v) {
        ui.act_t = ui.turn_t = plat_ms();
        ui.btn_used |= ui.btn;                        /* PocketBrut: a button held meanwhile was not a press of its own */
    }
    return v;
}

/* PERF (the performance screen and its test; see "performance" below) */
enum { PT_IDLE = -1, PT_DONE = 3 };
static struct {
    uint32_t t_ms, ticks, cyc, frames, prof[ENG_PROF_N], st[3];
    uint16_t mhz10;                    /* the CPU clock x 10; 0 = not known (no cycle counter) */
    uint8_t load, peak, stalls_on, have;
    uint16_t stage[ENG_PROF_N];        /* each stage's share of the CPU, x 10 (%) */
    uint16_t cps;                      /* the render's cycles per sample (cycle counter only) */
    uint8_t stall[3];                  /* fetch / read / write stall cycles, % */
    int8_t test, phase;                /* test: PT_IDLE, a scenario 0..2, PT_DONE (when phase is 4);
                                        * phase: 0 stop, 1 settle, 2 measure, 3 put back, 4 done */
    uint32_t test_t0;
    uint16_t res_load[3], res_cps[3];  /* per scenario: the render's share x 10, cycles per sample */
    uint8_t res_peak[3];
    pattern_t *pat;                    /* what the test changes, to put back */
    uint8_t ppat[NPARTS], song_on, ca, cb;
    uint32_t mute;
    float bpm;
} perf = {.test = PT_IDLE};

static pattern_t *pat_of(int part) { return &proj.pat[seq.ppat[part]]; }
static pattern_t *cur_pat(void) { return pat_of(ui.part); }    /* the pattern the part on screen plays */
static int part_view(void) { return ui.view == V_PART || ui.view == V_SEQ; }
static int steps_view(void) { return ui.view == V_PART || ui.view == V_SEQ; }   /* the keys are the part's steps */
static song_t *song(void) { return &proj.arr.song; }
/* PocketBrut's instruments, in the order of the black keys and ALGORITHM. The old 808's place is empty: its bits
 * hold KEYS' overdub (kdub_get), its channel the kick */
#define NVIS 4
static const uint8_t VIS[NVIS] = {PART_909, PART_303A, PART_303B, PART_LEAD};
static int vis_of(int p) { return p <= PART_808 ? 0 : p - 1; }
static int is_303(void) { return ui.part >= PART_303A && ui.part <= PART_LEAD; }
static int is_drum(void) { return ui.part == PART_909 || ui.part == PART_808; }
static int bidx(void) { return is_303() ? ui.part - PART_303A : 0; }
static int line_view(void) { return ui.view == V_SEQ; }
/* SEQ held on its own screen: the white keys are the line's steps, until the step's key is let go */
static int step_keys(void) { return line_view() && (ui.held_step >= 0 || (ui.btn & (1u << B_SEQ))); }
static int kbd_on(void) { return is_303() && (ui.rec || (ui.freeplay[bidx()] && !step_keys())); }   /* the keys a keyboard (PocketBrut: on SEQ and ARP too) */
static uint8_t cur_pos[NBASS];         /* NOTES: the step under the cursor, one an instrument */
#define cur_step cur_pos[bidx()]
static uint32_t heard_until;           /* a note the cursor sounds ends by itself */
static int hits_page(void);
static void note_vel_set(int b, bpart_t *bp, int s, int pct);
static int note_vel(int b, const bpart_t *bp, int s);
static void vel_set(int pat, int k, int v, int s, int pct);
static uint8_t kbd_held_note[NBASS], kbd_held_key[NBASS];   /* the note sounding, and the key it is under */
static uint8_t step_heard;             /* the line whose held step sounds + 1 */
static int held_note_of(const bpart_t *bp, int s);
static void sp_step(int s, int accent);       /* a step put on / off, to a screen reader */

/* ============================================================ text helpers === */
static char *put_s(char *b, const char *s)
{
    while (*s)
        *b++ = *s++;
    *b = 0;
    return b;
}
static char *put_i(char *b, int v)
{
    char t[12];
    int n = 0, neg = v < 0;
    uint32_t u = (uint32_t)(neg ? -v : v);
    do {
        t[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u);
    if (neg)
        *b++ = '-';
    while (n)
        *b++ = t[--n];
    *b = 0;
    return b;
}
static const char *const NOTE_N[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
static char *put_note(char *b, int n)
{
    b = put_s(b, NOTE_N[(n % 12 + 12) % 12]);
    return put_i(b, n / 12 - 1);
}
static char *put_hex(char *b, uint32_t v, int digits)
{
    int i;
    for (i = digits - 1; i >= 0; i--)
        *b++ = "0123456789ABCDEF"[(v >> (4 * i)) & 15u];
    *b = 0;
    return b;
}

static void say_as(const char *a, const char *b, uint32_t flags)
{
    char *q = put_s(ui.msg, a);
    if (b)
        put_s(q, b);
    ui.msg_until = plat_ms() + 1300u;
    ann_say(a, b, flags);                         /* and to a screen reader (announce.c) */
}
static void say(const char *a, const char *b) { say_as(a, b, ANN_NOW); }
/* something did not happen: a screen reader says it whole (what follows does not cut it off) */
static void warn(const char *a, const char *b) { say_as(a, b, ANN_NOW | ANN_KEEP); }

/* =============================================================== param refs === */
enum { R_NONE, R_ENG, R_SWING, R_DLEN, R_DRATE, R_BLEN, R_BRATE, R_BDIR, R_BTRANS, R_BRKSET,
       R_BRKSLOT, R_TEMPO, R_ACCENT, R_CLKOUT, R_NOTEOUT, R_PALETTE, R_KEYLED, R_KEYSOUND, R_AUTOSAVE, R_ACT, R_SBAR, R_SPAT,
       R_SLEN, R_STALLS, R_HDR, R_TAPE, R_MIDICH, R_OUTLOUD, R_SREP, R_BATT, R_USBFULL, R_FREEPLAY, R_QUANT, R_COUNTIN, R_OVERDUB, R_BARS, R_CORES, R_LINE, R_TRIP, R_CCOUT,
       R_MIXCH };   /* R_TAPE: FX's one-knob TAPE (DIGI .. worn tape) */          /* R_HDR: a list's section header (a = its group), never selected */
typedef struct { uint8_t kind, a, b, c; } pref_t;
#define PR(k, a, b, c) ((pref_t){(k), (a), (b), (c)})
#define NONE PR(R_NONE, 0, 0, 0)
/* MIDI CC (midicc.c) */
static uint8_t cc_hand X0X_POOL;       /* a knob or a list row is turning: what it changes goes out (CC OUT) */
static void cc_out_pref(pref_t r);
static void cc_in_drain(void);
static void cc_snapshot(void);
static void cc_snap_tick(void);

static const char *const RATE_N[] = {"1/16", "1/16T", "1/32", "1/8T"};
static const char *const DIR_N[] = {"FWD", "REV", "PING", "RND"};
static const char *const ONOFF_N[] = {"OFF", "ON"};
static const char *const ROOT_N[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

static const char *const THEME_N[] = {"HARDWARE", "DARKSYNTH", "CHROME", "AMBER"};
enum { SQ_SWING, SQ_DLEN, SQ_DRATE, SQ_BLEN, SQ_BRATE, SQ_BDIR, SQ_BTRANS, SQ_TEMPO, SQ_ACCENT, SQ_CLK, SQ_NOTES,
       SQ_THEME, SQ_KEYLED, SQ_KEYSOUND, SQ_AUTOSAVE, NSQ };
static const char *const KEYSOUND_N[] = {"STOPPED", "ALWAYS"};
static const char *const LIGHTS_N[] = {"OFF", "ON", "KEYS"};   /* ON: the keys, and the unlit buttons glow */
static const x0x_param_t SEQ_P[NSQ] = {
    {"SWING", 100, 0, 0}, {"LENGTH", NSTEPS - 1, 15, 0}, {"RATE", 3, 0, RATE_N}, {"LENGTH", NSTEPS - 1, 15, 0},
    {"RATE", 3, 0, RATE_N}, {"DIR", 3, 0, DIR_N}, {"TRANSP", 48, 24, 0}, {"TEMPO", 255, 105, 0},
    {"ACCENT", 127, 88, 0}, {"CLOCK OUT", 1, 1, ONOFF_N}, {"NOTES OUT", 1, 0, ONOFF_N}, {"THEME", 3, 0, THEME_N},
    {"LIGHTS", 2, 1, LIGHTS_N}, {"KEY SOUND", 1, 0, KEYSOUND_N},
    {"AUTOSAVE", 1, 1, ONOFF_N},
};
static const x0x_param_t ACT_P[] = {
    {"", 0, 0, 0}, {"SAVE PROJECT", 0, 0, 0}, {"CLEAR THIS PART", 0, 0, 0}, {"CLEAR PATTERN", 0, 0, 0},
    {"COPY PATTERN", 0, 0, 0}, {"FACTORY RESET", 0, 0, 0}, {"ABOUT", 0, 0, 0}, {"INSERT BAR", 0, 0, 0},
    {"DELETE BAR", 0, 0, 0}, {"CLEAR SONG", 0, 0, 0}, {"PERFORMANCE", 0, 0, 0}, {"RUN PERF TEST", 0, 0, 0},
    {"SONG", 0, 0, 0},
};
static const x0x_param_t STALLS_P = {"STALLS", 1, 0, ONOFF_N};
static const x0x_param_t MIDICH_P[NPARTS] = {   /* 0 = OFF (no notes in or out), 1-16 */
    {"909 MIDI CH", 16, 10, 0}, {"808 MIDI CH", 16, 11, 0}, {"BASS MIDI CH", 16, 2, 0}, {"KEYS MIDI CH", 16, 3, 0},
    {"LEAD MIDI CH", 16, 4, 0}, {"", 16, 0, 0}};
static const char *const OUT_N[] = {"NORMAL", "LOUD"};
static const x0x_param_t OUT_P = {"OUTPUT", 1, 0, OUT_N};
static const char *const USBA_N[] = {"FOLLOWS KNOB", "FULL"};
static const x0x_param_t USBA_P = {"USB AUDIO", 1, 0, USBA_N};
static const char *const CORES_N[] = {"ON", "OFF"};
static const x0x_param_t CORES_P = {"2ND CORE", 1, 0, CORES_N};   /* proj.set.one_core: at the next power-on */
static const char *const CCOUT_N[] = {"OFF", "KNOBS", "ALL"};
static const x0x_param_t CCOUT_P = {"CC OUT", 2, 0, CCOUT_N};       /* proj.set.cc_out: CC_OUT_* */
static const x0x_param_t MIXCH_P = {"MIX MIDI CH", 16, 1, 0};       /* 0 = OFF, 1-16 */
static const char *const QUANT_N[] = {"16TH", "8TH", "BEAT"};
static const char *const BARS_N[] = {"1", "2", "4", "8", "12", "16"};
static const x0x_param_t BARS_P = {"BARS", 5, 0, BARS_N};
static int bars_get(void);
static const char *const LINE_N[NRIFF] = {"ACID1", "ACID2", "ACID3", "ACID4", "ACID5", "BEAT1", "BEAT2", "BEAT3", "BEAT4", "BEAT5"};
static const x0x_param_t LINE_P = {"LINE", NRIFF - 1, 0, LINE_N};
/* an acid line is what the part's ARP plays: which, from 1; 0: none */
static int acid_line(void)
{
    const uint8_t *q = proj.sound.v[T_303][ui.part == PART_LEAD ? 4 : 0];
    if (ui.part == PART_LEAD)
        return q[LEAD_ARP] && q[LEAD_PATTERN] > 3 ? q[LEAD_PATTERN] - 3 : 0;
    return ui.part == PART_303A && q[BASS_ARP] && q[BASS_PATTERN] > 7 ? q[BASS_PATTERN] - 7 : 0;
}
static void bars_set(int i);
static const x0x_param_t QUANT_P = {"QUANT", 2, 0, QUANT_N}, COUNTIN_P = {"COUNT", 1, 1, ONOFF_N}, OVERDUB_P = {"OVERDUB", 1, 1, ONOFF_N};
static const x0x_param_t TRIP_P = {"ACID TRIP", 1, 1, ONOFF_N};   /* the ACID page's moving picture */
static const x0x_param_t FREEPLAY_P = {"FREE PLAY", 1, 0, ONOFF_N};
static const x0x_param_t SREP_P = {"REPEAT", 7, 0, 0};    /* the bar plays 1-8 times */
static const char *const BATT_N[] = {"EMPTY", "1/3", "2/3", "FULL", "USB POWER", "..."};
static const x0x_param_t BATT_P = {"BATTERY", 5, 0, BATT_N};   /* read only (plat_battery) */
static const x0x_param_t SONG_P[] = {
    {"909", NPAT - 1, 0, 0}, {"808", NPAT - 1, 0, 0}, {"BASS", NPAT - 1, 0, 0}, {"KEYS", NPAT - 1, 0, 0},
    {"LEAD", NPAT - 1, 0, 0}, {"", NPAT - 1, 0, 0},
    {"LENGTH", NSONG, 0, 0},
};

/* the song's bar k exists from here on: a new bar repeats the one before (the first: what plays) */
static void song_fill(int k)
{
    song_t *sg = song();
    while (sg->len <= k && sg->len < NSONG) {
        song_bar_t *b = &sg->bar[sg->len];
        int p;
        if (sg->len)
            *b = sg->bar[sg->len - 1];
        else {
            for (p = 0; p < NPARTS; p++)
                b->pat[p] = seq.ppat[p];
            b->mute = 0;
        }
        sg->len++;
    }
}

static const x0x_param_t *pref_desc(pref_t r)
{
    switch (r.kind) {
    case R_ENG: return engine_param(r.a, r.b, r.c);
    case R_BRKSET: return breaks_param(r.c);
    case R_SWING: return &SEQ_P[SQ_SWING];
    case R_DLEN: return &SEQ_P[SQ_DLEN];
    case R_DRATE: return &SEQ_P[SQ_DRATE];
    case R_BLEN: return &SEQ_P[SQ_BLEN];
    case R_BRATE: return &SEQ_P[SQ_BRATE];
    case R_BDIR: return &SEQ_P[SQ_BDIR];
    case R_BTRANS: return &SEQ_P[SQ_BTRANS];
    case R_BRKSLOT: {
        static x0x_param_t d = {"LOOP", 0, 0, 0};
        d.max = (uint8_t)(engine_brk_nslots() - 1);
        d.names = engine_brk_slot_names();
        return &d;
    }
    case R_TEMPO: return &SEQ_P[SQ_TEMPO];
    case R_ACCENT: return &SEQ_P[SQ_ACCENT];
    case R_CLKOUT: return &SEQ_P[SQ_CLK];
    case R_NOTEOUT: return &SEQ_P[SQ_NOTES];
    case R_PALETTE: return &SEQ_P[SQ_THEME];
    case R_KEYLED: return &SEQ_P[SQ_KEYLED];
    case R_KEYSOUND: return &SEQ_P[SQ_KEYSOUND];
    case R_AUTOSAVE: return &SEQ_P[SQ_AUTOSAVE];
    case R_ACT: return &ACT_P[r.a];
    case R_SBAR: {
        static x0x_param_t d = {"BAR", 0, 0, 0};
        d.max = (uint8_t)(song()->len < NSONG ? song()->len : NSONG - 1);
        return &d;
    }
    case R_SPAT: return &SONG_P[r.a % NPARTS];
    case R_MIDICH: return &MIDICH_P[r.a % NPARTS];
    case R_OUTLOUD: return &OUT_P;
    case R_USBFULL: return &USBA_P;
    case R_CORES: return &CORES_P;
    case R_CCOUT: return &CCOUT_P;
    case R_MIXCH: return &MIXCH_P;
    case R_FREEPLAY: return &FREEPLAY_P;
    case R_QUANT: return &QUANT_P;
    case R_COUNTIN: return &COUNTIN_P;
    case R_LINE: return &LINE_P;
    case R_TRIP: return &TRIP_P;
    case R_OVERDUB: return &OVERDUB_P;
    case R_BARS: return &BARS_P;
    case R_SREP: return &SREP_P;
    case R_BATT: return &BATT_P;
    case R_SLEN: return &SONG_P[5];
    case R_STALLS: return &STALLS_P;
    case R_TAPE: {
        static const x0x_param_t d = {"TAPE", 127, 72, 0};
        return &d;
    }
    default: return 0;
    }
}

static int pref_get(pref_t r)
{
    pattern_t *p = cur_pat();
    switch (r.kind) {
    case R_ENG: return proj.sound.v[r.a][r.b][r.c];
    case R_SWING: return pat_of(PART_909)->swing;
    case R_DLEN: return pat_of(r.a)->drum[r.a].len - 1;
    case R_DRATE: return pat_of(r.a)->drum[r.a].rate;
    case R_BLEN: return pat_of(NKIT + r.a)->bass[r.a].len - 1;
    case R_BRATE: return pat_of(NKIT + r.a)->bass[r.a].rate;
    case R_BDIR: return pat_of(NKIT + r.a)->bass[r.a].dir;
    case R_BTRANS: return pat_of(NKIT + r.a)->bass[r.a].transpose;
    case R_BRKSET: return p->brk.set[r.c];
    case R_BRKSLOT: return r.a ? p->brk.slot_b : p->brk.slot_a;
    case R_TEMPO: return (int)(seq.bpm + 0.5f) - 20;
    case R_ACCENT: return seq.accent_q7;
    case R_CLKOUT: return seq.send_clock;
    case R_NOTEOUT: return seq.send_notes;
    case R_PALETTE: return proj.set.palette;
    case R_KEYLED: return proj.set.keyled;
    case R_KEYSOUND: return proj.set.keysound;
    case R_AUTOSAVE: return !proj.set.autosave_off;
    case R_SBAR: return ui.song_sel;
    case R_SPAT: {
        const song_t *sg = song();
        int k = ui.song_sel < sg->len ? ui.song_sel : sg->len - 1;
        return k >= 0 ? sg->bar[k].pat[r.a] : seq.ppat[r.a];
    }
    case R_MIDICH: return seq.ch[r.a % NPARTS] == SEQ_CH_OFF ? 0 : seq.ch[r.a % NPARTS] + 1;
    case R_OUTLOUD: return proj.set.out_loud;
    case R_USBFULL: return proj.set.usb_full;
    case R_CORES: return proj.set.one_core;
    case R_CCOUT: return proj.set.cc_out <= CC_OUT_ALL ? proj.set.cc_out : CC_OUT_OFF;
    case R_MIXCH: return !proj.set.mix_ch ? 1 : proj.set.mix_ch > 16 ? 0 : proj.set.mix_ch;
    case R_FREEPLAY: return ui.freeplay[r.a];
    case R_QUANT: return proj.set.rec_set & 3;
    case R_COUNTIN: return !(proj.set.rec_set >> 2 & 1);
    case R_TRIP: return !proj.set.trip_off;
    case R_LINE: return acid_line() ? acid_line() - 1 : 0;
    case R_OVERDUB: return !(proj.set.rec_set >> 3 & 1);
    case R_BARS: return bars_get();
    case R_SREP: return ui.song_sel < song()->len ? song()->bar[ui.song_sel].mute >> 5 : 0;
    case R_BATT: return plat_battery() < 0 ? 5 : plat_battery();
    case R_SLEN: return song()->len;
    case R_STALLS: return perf.stalls_on;
    case R_TAPE: return proj.sound.v[T_FX][1][0];       /* (fxbus's FX_DL_TAPE, which plays nothing) */
    default: return 0;
    }
}

static void blit_hash_reset(void);
static int chain_lo(void), chain_hi(void), in_chain(int p);
static void pref_set(pref_t r, int v)
{
    pattern_t *p = cur_pat();
    const x0x_param_t *d = pref_desc(r);
    if (!d || r.kind == R_ACT)
        return;
    v = v < 0 ? 0 : v > d->max ? d->max : v;
    mark_dirty();
    switch (r.kind) {
    case R_ENG:
        proj.sound.v[r.a][r.b][r.c] = (uint8_t)v;
        engine_set(r.a, r.b, r.c, v);
        if (r.a == T_303 && (((r.b == 4 || r.b == 1) && r.c >= LEAD_PATTERN && r.c <= LEAD_OCTS) || (r.b == 0 && (r.c == BASS_PATTERN || r.c == BASS_LENGTH)))) {
            const int k = r.b ? (int)LEAD_ARP : (int)BASS_ARP;      /* a knob of the ARP's: off, it would do nothing. It comes on */
            if (!proj.sound.v[T_303][r.b][k]) {
                proj.sound.v[T_303][r.b][k] = 1;
                engine_set(T_303, r.b, k, 1);
                say("ARP ON", 0);
            }
        }
        if (r.a == T_MST && r.c == MST_COMP1)          /* the macros: the details they set, for the list */
            master_comp1_pots(v, &proj.sound.v[T_MST][0][MST_THRESH], &proj.sound.v[T_MST][0][MST_RATIO],
                              &proj.sound.v[T_MST][0][MST_MAKEUP]);
        else if (r.a == T_MST && r.c == MST_DJF)
            master_djf_pots(v, &proj.sound.v[T_MST][0][MST_MODE], &proj.sound.v[T_MST][0][MST_CUTOFF]);
        break;
    case R_SWING: pat_of(PART_909)->swing = (uint8_t)v; break;
    case R_DLEN: pat_of(r.a)->drum[r.a].len = (uint8_t)(v + 1); break;
    case R_DRATE: pat_of(r.a)->drum[r.a].rate = (uint8_t)v; break;
    case R_BLEN: pat_of(NKIT + r.a)->bass[r.a].len = (uint8_t)(v + 1); break;
    case R_BRATE: pat_of(NKIT + r.a)->bass[r.a].rate = (uint8_t)v; break;
    case R_BDIR: pat_of(NKIT + r.a)->bass[r.a].dir = (uint8_t)v; break;
    case R_BTRANS: {                                  /* the whole take: one bar alone would sound wrong */
        int own = seq.ppat[NKIT + r.a], q = in_chain(own) ? chain_lo() : own, z = in_chain(own) ? chain_hi() : own;
        for (; q <= z; q++)
            proj.pat[q].bass[r.a].transpose = (uint8_t)v;
        break;
    }
    case R_BRKSET: p->brk.set[r.c] = (uint8_t)v; break;
    case R_BRKSLOT:
        if (r.a)
            p->brk.slot_b = (uint8_t)v;
        else
            p->brk.slot_a = (uint8_t)v;
        engine_brk_loops();
        ui.outline_ok = 0;
        break;
    case R_TEMPO: seq.bpm = (float)(v + 20); break;
    case R_ACCENT: seq.accent_q7 = (uint8_t)v; break;
    case R_CLKOUT: seq.send_clock = (uint8_t)v; break;
    case R_NOTEOUT: seq.send_notes = (uint8_t)v; break;
    case R_PALETTE: proj.set.palette = (uint8_t)v; palette_set((uint32_t)v); break;
    case R_KEYLED: proj.set.keyled = (uint8_t)v; break;
    case R_KEYSOUND: proj.set.keysound = (uint8_t)v; break;
    case R_AUTOSAVE: proj.set.autosave_off = (uint8_t)!v; ui.last_autosave = (uint8_t)!v; break;
    case R_SBAR: ui.song_sel = (uint8_t)v; break;
    case R_SPAT:
        song_fill(ui.song_sel);
        song()->bar[ui.song_sel].pat[r.a] = (uint8_t)v;
        break;
    case R_MIDICH: seq.ch[r.a % NPARTS] = (uint8_t)(v ? v - 1 : SEQ_CH_OFF); break;
    case R_OUTLOUD: proj.set.out_loud = (uint8_t)v; engine_out_loud(v); break;
    case R_USBFULL: proj.set.usb_full = (uint8_t)v; engine_usb_full(v); break;
    case R_CORES:
        proj.set.one_core = (uint8_t)v;
        say("AT THE NEXT POWER-ON", 0);
        break;
    case R_CCOUT: proj.set.cc_out = (uint8_t)v; project_apply_cc(); break;
    case R_MIXCH: proj.set.mix_ch = (uint8_t)(v ? v : 17); project_apply_cc(); break;
    case R_QUANT: proj.set.rec_set = (uint8_t)((proj.set.rec_set & 28) | v); break;
    case R_COUNTIN: proj.set.rec_set = (uint8_t)((proj.set.rec_set & 27) | (v ? 0 : 4)); break;
    case R_TRIP: proj.set.trip_off = (uint8_t)!v; blit_hash_reset(); break;
    case R_LINE:                                      /* the part's PATTERN, among its acid lines */
        if (acid_line()) {
            const int b = ui.part == PART_LEAD ? 4 : 0, k = b ? (int)LEAD_PATTERN : (int)BASS_PATTERN;
            v += b ? 4 : 8;
            proj.sound.v[T_303][b][k] = (uint8_t)v;
            engine_set(T_303, b, k, v);
        }
        break;
    case R_OVERDUB: proj.set.rec_set = (uint8_t)((proj.set.rec_set & 23) | (v ? 0 : 8)); break;
    case R_BARS: bars_set(v); break;
    case R_FREEPLAY:
        ui.freeplay[r.a] = (uint8_t)v;
        if (!v && kbd_held_note[r.a]) {                /* a key still down: let it go */
            engine_bass_off(r.a);
            kbd_held_note[r.a] = 0;
        }
        break;
    case R_SREP:
        if (ui.song_sel < NSONG) {
            song_bar_t *b;
            song_fill(ui.song_sel);
            b = &song()->bar[ui.song_sel];
            b->mute = (uint8_t)((b->mute & 0x1Fu) | v << 5);
        }
        break;
    case R_TAPE: {                                    /* 0..15 the clean digital delay; above, tape, wearing */
        uint8_t ty = (uint8_t)(v >= 16), we = (uint8_t)(ty ? (v - 16) * 127 / 111 : proj.sound.v[T_FX][0][FX_DL_WEAR]);
        proj.sound.v[T_FX][1][0] = (uint8_t)v;
        proj.sound.v[T_FX][0][FX_DL_TYPE] = ty;
        proj.sound.v[T_FX][0][FX_DL_WEAR] = we;
        engine_set(T_FX, 0, FX_DL_TYPE, ty);
        engine_set(T_FX, 0, FX_DL_WEAR, we);
        break;
    }
    case R_STALLS:
        perf.stalls_on = (uint8_t)v;
        plat_stalls_enable(v);
        perf.have = 0;                                /* the next window starts the counts again */
        break;
    case R_SLEN:
        if (v > song()->len)
            song_fill(v - 1);
        else
            song()->len = (uint16_t)v;
        if (ui.song_sel > song()->len)
            ui.song_sel = (uint8_t)(song()->len < NSONG ? song()->len : NSONG - 1);
        break;
    default: break;
    }
    cc_out_pref(r);
}

/* a name in capitals (the engines' own are mixed case): two at a time */
static const char *caps_of(const char *n)
{
    static char t[2][24];
    static int w;
    char *q = t[w ^= 1];
    int i;
    for (i = 0; n[i] && i < 23; i++)
        q[i] = n[i] >= 'a' && n[i] <= 'z' ? (char)(n[i] - 32) : n[i];
    q[i] = 0;
    return q;
}

/* the value belongs to the pattern (it changes when the pattern does), not to the sound */
static int in_pattern(pref_t r)
{
    switch (r.kind) {
    case R_SWING: case R_DLEN: case R_DRATE: case R_BLEN: case R_BRATE: case R_BDIR: case R_BTRANS:
    case R_BRKSET: case R_BRKSLOT:
        return 1;
    default:
        return 0;
    }
}

/* a knob's label: mixer refs name their part */
static int cur_page(void);
static const char *pref_name(pref_t r)
{
    static const char *const MIXN[NPARTS][MX_NPARAMS] = {{"909", "909 RV", "909 DL", "909 PAN", "LOW", "HIGH"},
                                                         {"808", "808 RV", "808 DL", "808 PAN", "LOW", "HIGH"},
                                                         {"BASS", "BS RV", "BS DL", "BS PAN", "LOW", "HIGH"},
                                                         {"KEYS", "KEY RV", "KEY DL", "KEY PAN", "LOW", "HIGH"},
                                                         {"LEAD", "LD RV", "LD DL", "LD PAN", "LOW", "HIGH"}, {"", "", "", "", "", ""}};
    static const char *const PATN[6][3] = {{"909 LEN", ""}, {"909 RATE", ""}, {"BS LEN", "KEY LEN", "LD LEN"},
                                           {"BS RATE", "KEY RATE", "LD RATE"}, {"BS DIR", "KEY DIR", "LD DIR"},
                                           {"BS TRSP", "KEY TRSP", "LD TRSP"}};
    static const char *const CHN[MX_NPARAMS] = {"LEVEL", "REVERB", "DELAY", "PAN", "LOW", "HIGH"};
    const x0x_param_t *d = pref_desc(r);
    static const char *const SEQN[6] = {"LENGTH", "RATE", "LENGTH", "RATE", "DIRECTION", "TRANSP"};
    if (r.kind >= R_DLEN && r.kind <= R_BTRANS)       /* SEQ: the part's own; a list elsewhere: whose */
        return ui.view == V_SEQ ? SEQN[r.kind - R_DLEN] : PATN[r.kind - R_DLEN][r.a % 3];
    if (r.kind == R_ENG && r.a == T_MIX && r.c >= MX_LOW)
        return d ? d->name : "";
    if (r.kind == R_ENG && r.a == T_MIX && ui.view == V_MIX && cur_page() == 0)   /* LEVELS: whose */
        return PART_N[r.b % NPARTS];
    if (r.kind == R_ENG && r.a == T_MIX && (ui.view == V_MIX || ui.view == V_PART) && r.c < MX_NPARAMS)
        return CHN[r.c];                               /* MIX's PARTS: the picked part's */
    if (r.kind == R_ENG && (r.a == T_909 || r.a == T_808) && r.b == NDRUM && r.c == 1)
        return "ACCENT";                               /* the kits' depth of accents */
    if (r.kind == R_ENG && r.a == T_MIX && r.b < NPARTS && r.c < MX_NPARAMS)
        return MIXN[r.b][r.c];
    if (r.kind == R_ENG && r.a == T_FX) {               /* the page says which effect: the knob, what */
        switch (r.b * NPARAMS_MAX + r.c) {               /* (fxbus.h's parameter: engine.h) */
        case FX_RV_DECAY: return "DECAY";
        case FX_RV_TONE: case FX_DL_TONE: return "TONE";
        case FX_DL_TIME: return "TIME";
        case FX_DL_FDBK: return "FEEDBACK";
        case FX_RV_HPF: return "REV LOW CUT";
        case FX_DL_HPF: return "DLY LOW CUT";
        case FX_RV_LEVEL: return "REV RETURN";
        case FX_DL_LEVEL: return "DLY RETURN";
        case FX_DL_WIDTH: return "PING WIDTH";
        case FX_COMP: return "GLUE";
        default: break;
        }
    }
    if (r.kind == R_BRKSET && r.c == BRK_BCHANCE)
        return "B CHANCE";
    if (r.kind == R_ENG && (r.a == T_909 || r.a == T_808) && r.b < NDRUM && ui.view == V_MIX && ui.overlay == O_LIST) {
        static char t[24];                             /* MIX's list: whose track ("909 BD LEVEL") */
        put_s(put_s(put_s(put_s(t, r.a == T_909 ? "909 " : "808 "), engine_voice_name(r.a, r.b)), " "), d ? d->name : "");
        return t;
    }
    if (r.kind == R_BRKSLOT)
        return r.a ? "LOOP B" : "LOOP A";
    return d ? d->name : "";
}

/* a pan: a part's (MIX) or a drum voice's ("Pan", its last pot): drawn L / C / R, its arc from the middle */
static int is_pan(pref_t r)
{
    const x0x_param_t *d;
    if (r.kind != R_ENG)
        return 0;
    if (r.a == T_MIX)
        return r.c >= MX_PAN && r.c <= MX_HIGH;                      /* PAN, LOW, HIGH: from the middle */
    d = pref_desc(r);
    return (r.a == T_909 || r.a == T_808) && d && d->name[0] == 'P' && d->name[1] == 'a' && d->name[2] == 'n' &&
           !d->name[3];
}

/* the value, as a number and a unit ("-6" "dB"); a switch gives its name and no unit */
static void pref_value_of(pref_t r, int v, char *num, char *unit)
{
    const x0x_param_t *d = pref_desc(r);
    *num = *unit = 0;
    if (!d || r.kind == R_ACT)
        return;
    if (d->names) {                                      /* (a value past the list, from a damaged or newer
                                                          * save, shows as the list's last) */
        put_s(num, d->names[v < 0 ? 0 : v > d->max ? d->max : v]);
        return;
    }
    if (r.kind == R_ENG && r.a == T_MIX && (r.c == MX_LOW || r.c == MX_HIGH)) {      /* the EQ: -12 .. +12 dB */
        int t = ((v - 64) * 240 + (v < 64 ? -63 : 63)) / 126, a = t < 0 ? -t : t;
        char *q = num;
        if (t)
            *q++ = t < 0 ? '-' : '+';
        q = put_i(q, a / 10);
        if (a < 100 && a % 10) {
            *q++ = '.';
            put_i(q, a % 10);
        }
        put_s(unit, "dB");
        return;
    }
    if (r.kind == R_TAPE) {
        if (v < 16)
            put_s(num, "DIGI");
        else {
            put_i(num, (v - 16) * 100 / 111);
            put_s(unit, "%");
        }
        return;
    }
    if (is_pan(r)) {                                     /* L64 .. C .. R63 */
        if (v == 64)
            put_s(num, "C");
        else
            put_i(put_s(num, v < 64 ? "L" : "R"), v < 64 ? 64 - v : v - 64);
        return;
    }
    switch (r.kind) {
    case R_ENG:
        if (r.a == T_MST && r.b == 0) {                              /* the master formats itself: "-12dB" */
            char t[16], *q = t;
            engine_master_format(r.c, t);
            while (*q && (*q == '-' || *q == '.' || (*q >= '0' && *q <= '9')))
                q++;
            put_s(unit, q);
            *q = 0;
            put_s(num, t);
            return;
        }
        if (r.a == T_BRK && r.c == 2) {                  /* the break's FILTER, as the master's: OFF, LP 40%, HP 20% */
            int a = v < 60 ? (60 - v) * 100 / 60 : v > 68 ? (v - 68) * 100 / 59 : 0;
            if (!a)
                put_s(num, "OFF");
            else {
                put_i(put_s(num, v < 60 ? "LP " : "HP "), a);
                put_s(unit, "%");
            }
            return;
        }
        if (r.a == T_MIX) {
            if (r.c == 0) {                              /* level: 100 = 0 dB, square law */
                if (!v)
                    put_s(num, "OFF");
                else {
                    float db = 12.0412f * fm_log2f((float)v / 100.0f);
                    int t10 = (int)(db * 10.0f + (db < 0 ? -0.5f : 0.5f));
                    char *q = num;
                    if (t10 > 0)
                        *q++ = '+';
                    else if (t10 < 0)
                        *q++ = '-';
                    t10 = t10 < 0 ? -t10 : t10;
                    q = put_i(q, t10 / 10);
                    if (t10 < 100 && t10 % 10) {
                        *q++ = '.';
                        put_i(q, t10 % 10);
                    }
                    put_s(unit, "dB");
                }
                return;
            }
            put_i(num, v * 100 / 127);
            put_s(unit, "%");
            return;
        }
        put_i(num, v);
        return;
    case R_DLEN:
    case R_BLEN: put_i(num, v + 1); put_s(unit, "st"); return;
    case R_BTRANS: {
        char *q = num;
        if (v > 24)
            *q++ = '+';
        put_i(q, v - 24);
        put_s(unit, "st");
        return;
    }
    case R_SWING: put_i(num, 50 + v / 4); put_s(unit, "%"); return;
    case R_BRKSET: put_i(num, v); put_s(unit, "%"); return;
    case R_TEMPO: put_i(num, v + 20); put_s(unit, "bpm"); return;
    case R_SBAR: put_i(num, v + 1); return;
    case R_SPAT: num[0] = 'P'; put_i(num + 1, v + 1); return;
    case R_MIDICH:
    case R_MIXCH: if (v) put_i(num, v); else put_s(num, "OFF"); return;
    case R_SREP: num[0] = 'x'; put_i(num + 1, v + 1); return;
    case R_SLEN: put_i(num, v); put_s(unit, "bar"); return;
    default: put_i(num, v); return;
    }
}
static void pref_value(pref_t r, char *num, char *unit) { pref_value_of(r, pref_get(r), num, unit); }

/* ===================================================================== pages === */
#define MAXPAGES 14
/* page groups: whose values a page holds (the SEL list's headers, the header's colour) */
enum { GR_NONE, GR_TRACK, GR_TMIX, GR_KIT, GR_PAT, GR_SOUND, GR_MORE,
       GR_MIDI, GR_AUDIO, GR_KEYS, GR_PROJECT, GR_SYSTEM };   /* (the last five: GLO's sections) */
#define MAXMORE 14
typedef struct {
    pref_t r[MAXPAGES][4];
    char title[MAXPAGES][12];
    uint8_t group[MAXPAGES], sec[MAXPAGES];   /* sec: which button's page it is (SEC_*) */
    int n;
    pref_t more[MAXMORE];              /* the screen's other knobs: only in SEL's list, under MORE */
    int nmore;
} pages_t;
static pages_t pg;
enum { SEC_SOUND, SEC_ENV, SEC_LFO, SEC_FX };   /* PocketBrut: a part's pages, by button: EDIT, ENV, FX */
static uint8_t pg_sec;
static uint8_t pg_grp;                 /* the group pages added now belong to */
static void more(pref_t r)
{
    if (r.kind != R_NONE && pg.nmore < MAXMORE)
        pg.more[pg.nmore++] = r;
}

static void title(int i, const char *s)
{
    int k = 0;
    while (s[k] && k < 11) {
        pg.title[i][k] = s[k];
        k++;
    }
    pg.title[i][k] = 0;
}

static void add_page(const char *t, pref_t a, pref_t b, pref_t c, pref_t d)
{
    if (pg.n >= MAXPAGES)
        return;
    pg.r[pg.n][0] = a;
    pg.r[pg.n][1] = b;
    pg.r[pg.n][2] = c;
    pg.r[pg.n][3] = d;
    title(pg.n, t);
    pg.group[pg.n] = pg_grp;
    pg.sec[pg.n] = pg_sec;
    pg.n++;
}

static void add_eng_pages(int t, int v, int from, int to, const char *name)
{
    int n = engine_nparams(t, v), i;
    if (to > n)
        to = n;
    for (i = from; i < to && pg.n < MAXPAGES; i += 4) {
        int k;
        for (k = 0; k < 4; k++)
            pg.r[pg.n][k] = (i + k < to) ? PR(R_ENG, t, v, i + k) : NONE;
        title(pg.n, name);
        pg.group[pg.n] = pg_grp;
        pg.n++;
    }
}

static int name_is(const x0x_param_t *d, const char *n)
{
    const char *a = d ? d->name : "";
    while (*a && *a == *n) {
        a++;
        n++;
    }
    return !*a && !*n;
}
static pref_t find_ref(int t, int v, const char *n)
{
    int i;
    for (i = 0; i < engine_nparams(t, v); i++)
        if (name_is(engine_param(t, v, i), n))
            return PR(R_ENG, t, v, i);
    return NONE;
}

/* a drum track, by button. EDIT: its sound; ENV: how it strikes and how long it lasts; FX: its drive and its sends */
static int is_env(const x0x_param_t *d) { return name_is(d, "Attack") || name_is(d, "Decay") || name_is(d, "Snappy"); }
static int is_fx(const x0x_param_t *d)
{
    return name_is(d, "Drive") || name_is(d, "Dist") || name_is(d, "Rev") || name_is(d, "Dly");
}
static void add_track_pages(int t, int v)
{
    const char *nm = engine_voice_name(t, v);
    pref_t k[NPARAMS_MAX];
    int n = 0, i, sec = pg_sec;
    for (i = 0; i < engine_nparams(t, v) && n < NPARAMS_MAX; i++) {
        const x0x_param_t *d = engine_param(t, v, i);
        if (!name_is(d, "Pan") && (is_env(d) ? SEC_ENV : is_fx(d) ? SEC_FX : SEC_SOUND) == sec)
            k[n++] = PR(R_ENG, t, v, i);
    }
    pg_grp = GR_TRACK;
    for (i = 0; i < n; i += 4)
        add_page(nm, k[i], i + 1 < n ? k[i + 1] : NONE, i + 2 < n ? k[i + 2] : NONE, i + 3 < n ? k[i + 3] : NONE);
}

static void add_lfo(int p)
{
    pg_sec = SEC_LFO;
    pg_grp = GR_SOUND;
    add_page("LFO", PR(R_ENG, T_MIX, p, MX_LDEPTH), PR(R_ENG, T_MIX, p, MX_LRATE), PR(R_ENG, T_MIX, p, MX_LSHAPE),
             PR(R_ENG, T_MIX, p, MX_LDEST));
}

/* every part's FX end the same way: its EQ, then the room and the echo all the parts share */
static void add_fx_tail(int p)
{
    pg_grp = GR_SOUND;
    if (is_303())                                     /* (their sends are on their first FX page) */
        add_page("EQ", PR(R_ENG, T_MIX, p, MX_LOW), PR(R_ENG, T_MIX, p, MX_HIGH), NONE, NONE);
    else
        add_page("EQ + SENDS", PR(R_ENG, T_MIX, p, MX_LOW), PR(R_ENG, T_MIX, p, MX_HIGH), PR(R_ENG, T_MIX, p, MX_DLY),
                 PR(R_ENG, T_MIX, p, MX_REV));
    pg_grp = GR_NONE;
    add_page("ALL REVERB", PR(R_ENG, T_FX, 0, FX_RV_DECAY), PR(R_ENG, T_FX, 0, FX_RV_TONE), NONE, NONE);
    add_page("ALL DELAY", PR(R_ENG, T_FX, 0, FX_DL_TIME), PR(R_ENG, T_FX, 0, FX_DL_FDBK),
             PR(R_ENG, T_FX, 0, FX_DL_TONE), PR(R_TAPE, 0, 0, 0));
    more(PR(R_ENG, T_FX, 0, FX_RV_HPF));
    more(PR(R_ENG, T_FX, 0, FX_RV_LEVEL));
    more(PR(R_ENG, T_FX, 0, FX_DL_HPF));
    more(PR(R_ENG, T_FX, 0, FX_DL_LEVEL));
    more(PR(R_ENG, T_FX, FX_VOICE(FX_DL_WIDTH), FX_INDEX(FX_DL_WIDTH)));
}

/* where a screen's page is kept: per part on the part's screens, else one per screen */
static uint8_t *page_of(int view)
{
    return &ui.page[view][view == V_PART || view == V_SEQ ? ui.part : 0];
}

/* PocketBrut: the sounds one plays with the knobs (WAVE, HOOVER, RAVE, the BASS' 808): their two own pots are on the first page,
 * under the right hand, beside CUTOFF; what they push out of it goes to a page more, the last of EDIT. SOUND stays on KNOB 1: it
 * does not change under the finger that turns it. v: 0 BASS, 1 KEYS, 4 LEAD */
static int own_pots(int v)
{
    const int snd = proj.sound.v[T_303][v][KEYS_SOUND];
    return v ? snd >= KS_WAVE : snd == BS_808;
}
static void add_first_page(int v)
{
#define EV(i) PR(R_ENG, T_303, v, i)
    const int snd = proj.sound.v[T_303][v][KEYS_SOUND], x = !v ? (int)GL_APOS : snd == KS_WAVE || snd == KS_ORCH || snd == KS_VOICE ? (int)KFX_APOS : (int)KFX_RISE;
    if (own_pots(v))
        add_page("SOUND", EV(KEYS_SOUND), EV(v ? (int)KEYS_CUTOFF : (int)BASS_CUTOFF), PR(R_ENG, T_303, v == 4 ? 5 : v ? 3 : 2, x), PR(R_ENG, T_303, v == 4 ? 5 : v ? 3 : 2, x + 1));
    else if (v == 4)
        add_page("SOUND", EV(KEYS_SOUND), EV(KEYS_CUTOFF), EV(KEYS_RESO), EV(KEYS_WIDTH));
    else if (v)
        add_page("SOUND", EV(KEYS_SOUND), EV(KEYS_CHORD), EV(KEYS_CUTOFF), EV(KEYS_RESO));
    else
        add_page("SOUND", EV(BASS_SOUND), EV(BASS_CUTOFF), EV(BASS_RESO), EV(BASS_SUB));
}
static void add_more_page(int v)                      /* it comes and goes with SOUND: the page on show stays the same one */
{
    static uint8_t had[5];
    const int on = own_pots(v);
    uint8_t *pp = page_of(V_PART);
    if (on != had[v]) {
        had[v] = (uint8_t)on;
        if (on && *pp >= pg.n)
            ++*pp;
        else if (!on && *pp >= pg.n)
            *pp = *pp == pg.n ? 0 : (uint8_t)(*pp - 1);
    }
    if (on && v == 4)
        add_page("TONE", EV(KEYS_RESO), EV(KEYS_WIDTH), EV(KEYS_GRAIN), NONE);
    else if (on && v)
        add_page("TONE", EV(KEYS_CHORD), EV(KEYS_RESO), EV(KEYS_GRAIN), NONE);
    else if (on)
        add_page("TONE", EV(BASS_RESO), EV(BASS_SUB), EV(BASS_DRIVE), NONE);
#undef EV
}

static void build_pages(void)
{
    int p = ui.part, b = bidx();
    pg.n = pg.nmore = 0;
    pg_grp = GR_NONE;
    pg_sec = SEC_SOUND;
    switch (ui.view) {
    case V_HOME:                                       /* the pattern: how the parts run through it */
    case V_GLO:
        add_page("PERFORM", PR(R_TEMPO, 0, 0, 0), PR(R_SWING, 0, 0, 0), PR(R_ENG, T_MST, 0, MST_DJF),
                 PR(R_ENG, T_MST, 0, MST_PUMP));
        break;
    case V_SEQ:                                        /* the part's steps: how its pattern runs */
        pg_grp = GR_PAT;
        if (is_drum())
            add_page("HITS", NONE, NONE, NONE, NONE),       /* PocketBrut: a cursor on the grid (hit_turn) */
            add_page("SEQUENCE", PR(R_DLEN, p, 0, 0), PR(R_DRATE, p, 0, 0), PR(R_QUANT, 0, 0, 0), PR(R_COUNTIN, 0, 0, 0)),   /* (the swing: on HOME) */
            add_page("RECORD", PR(R_BARS, 0, 0, 0), NONE, NONE, NONE);
        else if (is_303())
        {
            add_page("NOTES", NONE, NONE, NONE, NONE);    /* PocketBrut: the cursor's knobs first (cur_turn) */
            add_page("SEQUENCE", PR(R_BLEN, b, 0, 0), PR(R_BRATE, b, 0, 0), PR(R_BDIR, b, 0, 0), PR(R_BTRANS, b, 0, 0));
            pg_grp = GR_NONE;                          /* (not the pattern's: no P1 in its name) */
            add_page("RECORD", PR(R_BARS, 0, 0, 0), PR(R_QUANT, 0, 0, 0), PR(R_COUNTIN, 0, 0, 0), b == 1 ? PR(R_OVERDUB, 0, 0, 0) : NONE);
        }
        else {
            add_page("GROOVE", PR(R_BRKSET, 0, 0, BRK_COMPLEX), PR(R_BRKSET, 0, 0, BRK_ANCHOR),
                     PR(R_BRKSET, 0, 0, BRK_ROLL), PR(R_BRKSET, 0, 0, BRK_FILL));
            add_page("RETRIG", PR(R_BRKSET, 0, 0, BRK_R2), PR(R_BRKSET, 0, 0, BRK_R3), PR(R_BRKSET, 0, 0, BRK_R4),
                     PR(R_BRKSET, 0, 0, BRK_R8));
            more(PR(R_BRKSET, 0, 0, BRK_PHRASE));
            more(PR(R_BRKSET, 0, 0, BRK_ALEN));
            more(PR(R_BRKSET, 0, 0, BRK_BLEN));
        }
        break;
    case V_PART:                                       /* the part: EDIT its sound, ENV its envelope, FX its effects */
#define E303(i) PR(R_ENG, T_303, b, i)
#define EMIX(i) PR(R_ENG, T_MIX, p, i)
        if (is_drum()) {
            int t = p == PART_909 ? T_909 : T_808;
            add_track_pages(t, ui.sel[p]);
            pg_grp = GR_KIT;                           /* (the kit's gain: the mixer's level does it) */
            add_page("KIT", PR(R_ENG, t, NDRUM, 1), EMIX(MX_LEVEL), NONE, NONE);
            pg_sec = SEC_ENV;
            add_track_pages(t, ui.sel[p]);
            add_lfo(p);
            pg_sec = SEC_FX;
            add_track_pages(t, ui.sel[p]);
        } else if (is_303() && b == 2) {               /* LEAD: the ARP button is its arpeggiator's switch */
#define ELEAD(i) PR(R_ENG, T_303, 4, i)
            pg_grp = GR_SOUND;
            add_first_page(4);
            add_page("ARP", ELEAD(LEAD_PATTERN), ELEAD(LEAD_RATE), ELEAD(LEAD_OCTS), ELEAD(KEYS_CHORD));
            more(ELEAD(LEAD_ARP));
            add_page("GLIDE", PR(R_ENG, T_303, 5, KFX_GLIDE), PR(R_ENG, T_303, 5, KFX_VIBR), ELEAD(KEYS_VOLUME), NONE);
            add_more_page(4);
            pg_sec = SEC_ENV;
            add_page("ENV", ELEAD(KEYS_ATTACK), ELEAD(KEYS_DECAY), ELEAD(KEYS_RELEASE), ELEAD(KEYS_ENVMOD));
            add_lfo(p);
            pg_sec = SEC_FX;
            if (acid_line())
                add_page("ACID", PR(R_ENG, T_303, 7, 0), PR(R_ENG, T_303, 7, 1), PR(R_ENG, T_303, 7, 2), PR(R_ENG, T_303, 7, 3));
            add_page("GRAIN", ELEAD(KEYS_GRAIN), ELEAD(KEYS_CRUSH), EMIX(MX_DLY), EMIX(MX_REV));
            add_page("PHASER", PR(R_ENG, T_303, 5, KFX_PHASER), PR(R_ENG, T_303, 5, KFX_RATE),
                     PR(R_ENG, T_303, 5, KFX_FEEDB), acid_line() ? PR(R_LINE, 0, 0, 0) : NONE);
        } else if (is_303() && b) {                    /* KEYS */
            pg_grp = GR_SOUND;
            add_first_page(1);
            add_page("ARP", E303(LEAD_PATTERN), E303(LEAD_RATE), E303(LEAD_OCTS), E303(KEYS_CHORD));
            more(E303(LEAD_ARP));
            add_page("BODY", E303(KEYS_WIDTH), E303(KEYS_VOLUME), NONE, NONE);
            add_more_page(1);
            pg_sec = SEC_ENV;
            add_page("ENV", E303(KEYS_ATTACK), E303(KEYS_DECAY), E303(KEYS_RELEASE), E303(KEYS_ENVMOD));
            add_lfo(p);
            pg_sec = SEC_FX;
            add_page("GRAIN", E303(KEYS_GRAIN), E303(KEYS_CRUSH), EMIX(MX_DLY), EMIX(MX_REV));
            add_page("PHASER", PR(R_ENG, T_303, 3, KFX_PHASER), PR(R_ENG, T_303, 3, KFX_RATE),
                     PR(R_ENG, T_303, 3, KFX_FEEDB), NONE);
        } else if (is_303()) {                         /* BASS: the ARP button is its pulse's switch */
            pg_grp = GR_SOUND;
            add_first_page(0);
            add_page("ARP", E303(BASS_PATTERN), E303(BASS_LENGTH), NONE, NONE);
            more(E303(BASS_ARP));
            add_page("BODY", E303(BASS_WIDTH), E303(BASS_GLIDE), E303(BASS_OCTAVE), E303(BASS_VOLUME));
            add_more_page(0);
            pg_sec = SEC_ENV;
            add_page("ENV", E303(BASS_ATTACK), E303(BASS_DECAY), E303(BASS_RELEASE), E303(BASS_PUNCH));
            add_lfo(p);
            pg_sec = SEC_FX;
            if (acid_line())
                add_page("ACID", PR(R_ENG, T_303, 6, 0), PR(R_ENG, T_303, 6, 1), PR(R_ENG, T_303, 6, 2), PR(R_ENG, T_303, 6, 3));
            add_page("DRIVE", E303(BASS_DRIVE), EMIX(MX_DLY), EMIX(MX_REV), NONE);
            add_page("GLITCH", PR(R_ENG, T_303, 2, GL_AMOUNT), PR(R_ENG, T_303, 2, GL_MODE),
                     PR(R_ENG, T_303, 2, GL_SIZE), acid_line() ? PR(R_LINE, 0, 0, 0) : NONE);
        } else {
            pg_grp = GR_PAT;                           /* (its groove and retrigs: SEQ) */
            add_page("LOOPS", PR(R_BRKSLOT, 0, 0, 0), PR(R_BRKSLOT, 1, 0, 0), PR(R_BRKSET, 0, 0, BRK_BCHANCE),
                     PR(R_ENG, T_BRK, 0, 1));
            pg_grp = GR_SOUND;
            add_page("SOUND", PR(R_ENG, T_BRK, 0, 0), NONE, NONE, NONE);
            add_lfo(p);
            pg_sec = SEC_FX;
            add_page("FILTER", PR(R_ENG, T_BRK, 0, 2), NONE, NONE, NONE);
        }
        add_fx_tail(p);
        break;
    case V_FX:                                         /* (each part's sends: MIX's PARTS) */
        add_page("REVERB", PR(R_ENG, T_FX, 0, FX_RV_DECAY), PR(R_ENG, T_FX, 0, FX_RV_TONE), NONE, NONE);
        add_page("DELAY", PR(R_ENG, T_FX, 0, FX_DL_TIME), PR(R_ENG, T_FX, 0, FX_DL_FDBK),
                 PR(R_ENG, T_FX, 0, FX_DL_TONE), PR(R_TAPE, 0, 0, 0));
        more(PR(R_ENG, T_FX, 0, FX_RV_HPF));
        more(PR(R_ENG, T_FX, 0, FX_RV_LEVEL));
        more(PR(R_ENG, T_FX, 0, FX_DL_HPF));
        more(PR(R_ENG, T_FX, 0, FX_DL_LEVEL));
        more(PR(R_ENG, T_FX, FX_VOICE(FX_DL_WIDTH), FX_INDEX(FX_DL_WIDTH)));
        break;
    case V_MIX:                                        /* a channel picked with a black key, its four knobs */
        add_page("LEVELS", PR(R_ENG, T_MIX, PART_909, MX_LEVEL), PR(R_ENG, T_MIX, PART_303A, MX_LEVEL),
                 PR(R_ENG, T_MIX, PART_303B, MX_LEVEL), PR(R_ENG, T_MIX, PART_LEAD, MX_LEVEL));
        add_page("PARTS", PR(R_ENG, T_MIX, ui.mixsel, MX_LEVEL), PR(R_ENG, T_MIX, ui.mixsel, MX_PAN),
                 PR(R_ENG, T_MIX, ui.mixsel, MX_REV), PR(R_ENG, T_MIX, ui.mixsel, MX_DLY));
        for (p = 0; p < 1; p++) {                       /* each drum machine's tracks: LEVEL, PAN, REV, DLY */
            int t = p ? T_808 : T_909, v = ui.sel[p];
            add_page(p ? "808 MIX" : "909 MIX", find_ref(t, v, "Level"), find_ref(t, v, "Pan"), find_ref(t, v, "Rev"),
                     find_ref(t, v, "Dly"));
        }
        add_page("OTT", PR(R_ENG, T_MST, 1, OTT_DEPTH), PR(R_ENG, T_MST, 1, OTT_LOW), PR(R_ENG, T_MST, 1, OTT_MID),
                 PR(R_ENG, T_MST, 1, OTT_HIGH));
        add_page("MASTER", PR(R_ENG, T_FX, 0, FX_DRIVE), PR(R_ENG, T_MST, 0, MST_COMP1), PR(R_ENG, T_MST, 0, MST_PUMP),
                 PR(R_ENG, T_MST, 0, MST_DJF));
        more(PR(R_ENG, T_MST, 0, MST_THRESH));
        more(PR(R_ENG, T_MST, 0, MST_RATIO));
        more(PR(R_ENG, T_MST, 0, MST_ATTACK));
        more(PR(R_ENG, T_MST, 0, MST_RELEASE));
        more(PR(R_ENG, T_MST, 0, MST_MAKEUP));
        more(PR(R_ENG, T_MST, 0, MST_MIX));
        more(PR(R_ENG, T_MST, 0, MST_PUMPSRC));
        more(PR(R_ENG, T_MST, 0, MST_RESO));
        more(PR(R_ENG, T_MST, 0, MST_LIMIT));
        more(PR(R_ENG, T_FX, 0, FX_DIST));
        more(PR(R_ENG, T_FX, 0, FX_COMP));
        more(PR(R_ENG, T_FX, 0, FX_VOLUME));
        break;
    case V_PERF:
        add_page("PERF", PR(R_STALLS, 0, 0, 0), NONE, NONE, NONE);
        break;
    case V_SONG:
        add_page("BAR", PR(R_SBAR, 0, 0, 0), PR(R_SPAT, PART_909, 0, 0), PR(R_SPAT, PART_303A, 0, 0),
                 PR(R_SPAT, PART_303B, 0, 0));
        add_page("BAR", PR(R_SBAR, 0, 0, 0), PR(R_SPAT, PART_LEAD, 0, 0), PR(R_SREP, 0, 0, 0), NONE);
        break;
    default: break;
    }
    if (pg.n == 0)
        add_page("", NONE, NONE, NONE, NONE);
    if (*page_of(ui.view) >= pg.n)
        *page_of(ui.view) = 0;
    if (ui.view == V_PART && pg.sec[*page_of(V_PART)] != ui.sec) {   /* another part, another drum: the same button's */
        int i;
        for (i = 0; i < pg.n && pg.sec[i] != ui.sec; i++)
            ;
        *page_of(V_PART) = (uint8_t)(i < pg.n ? i : 0);
    }
}

static int cur_page(void) { return *page_of(ui.view); }

static int mix_parts(void) { return ui.view == V_MIX && cur_page() <= 1; }   /* LEVELS, PARTS */

/* the part's pages of one button: from the first, or the next one round. 0: it has none (the break's ENV) */
static int sec_first(int sec)
{
    int i;
    for (i = 0; i < pg.n; i++)
        if (pg.sec[i] == sec)
            return i;
    return -1;
}
static int cur_sec(void) { return ui.view == V_PART ? pg.sec[cur_page()] : -1; }

/* MIX's page of a drum machine's tracks: which machine (0 / 1), -1 = not one */
static int drum_mix_page(void)
{
    const char *t = pg.title[cur_page()];
    return ui.view == V_MIX && t[4] == 'M' && t[5] == 'I' && t[6] == 'X' ? (t[0] == '8') : -1;
}

/* a drum machine's page of the selected track's own sound (not the whole kit's: SENDS, PART, KIT) */
static int track_page(void)
{
    int g = pg.group[cur_page()];
    return ui.view == V_PART && is_drum() && (g == GR_TRACK || g == GR_TMIX);
}

/* ===================================================================== lists === */
/* A list is rows of refs. SEL on a page opens the list of every page's knobs (the deep view);
 * GLOBAL is a list of its own. SELECT moves, ALGORITHM changes, SEL runs an action. */
#define LIST_MAX 64
static pref_t list_rows[LIST_MAX];
static char list_title[16];

static void list_add(pref_t r)
{
    int i;
    if (r.kind == R_NONE || ui.list_n >= LIST_MAX)
        return;
    for (i = 0; i < ui.list_n; i++)                   /* a ref on two pages (LEVEL) lists once */
        if (list_rows[i].kind == r.kind && list_rows[i].a == r.a && list_rows[i].b == r.b && list_rows[i].c == r.c)
            return;
    list_rows[ui.list_n++] = r;
}

/* a list section's name: whose values follow */
static void hdr_name(int g, char *t)
{
    const char *who = is_drum() ? engine_voice_name(ui.part == PART_909 ? T_909 : T_808, ui.sel[ui.part]) : PART_N[ui.part];
    switch (g) {
    case GR_TRACK: put_s(put_s(t, who), ": THIS TRACK"); break;
    case GR_TMIX: put_s(put_s(t, who), ": TRACK MIX"); break;
    case GR_KIT: put_s(put_s(t, PART_N[ui.part]), ": ALL TRACKS"); break;
    case GR_PAT: put_s(put_i(put_s(t, "P"), seq.ppat[ui.part] + 1), ": THE PATTERN"); break;
    case GR_MORE: put_s(t, "MORE"); break;
    case GR_MIDI: put_s(t, "MIDI"); break;
    case GR_AUDIO: put_s(t, "AUDIO"); break;
    case GR_KEYS: put_s(t, "KEYS AND SCREEN"); break;
    case GR_PROJECT: put_s(t, "PROJECT"); break;
    case GR_SYSTEM: put_s(t, "SYSTEM"); break;
    default: put_s(put_s(t, PART_N[ui.part]), ": THE SOUND"); break;
    }
}

static int list_skip(int i) { return i < ui.list_n && list_rows[i].kind == R_HDR; }

static void open_list_of_pages(void)
{
    int p, k, last = -1, groups = 0;
    ui.list_n = 0;
    for (p = 0; p < pg.n; p++)
        if (pg.group[p] != (p ? pg.group[p - 1] : GR_NONE))
            groups++;
    for (p = 0; p < pg.n; p++) {
        if (groups > 1 && pg.group[p] != last && ui.list_n < LIST_MAX)
            list_rows[ui.list_n++] = PR(R_HDR, pg.group[p], 0, 0);
        last = pg.group[p];
        for (k = 0; k < 4; k++)
            list_add(pg.r[p][k]);
    }
    if (pg.nmore && ui.list_n < LIST_MAX)              /* the knobs no page has */
        list_rows[ui.list_n++] = PR(R_HDR, GR_MORE, 0, 0);
    for (k = 0; k < pg.nmore; k++)
        list_add(pg.more[k]);
    if (ui.view == V_PERF)
        list_add(PR(R_ACT, ACT_PERF_TEST, 0, 0));
    if (ui.view == V_SONG) {
        list_add(PR(R_SLEN, 0, 0, 0));
        list_add(PR(R_ACT, ACT_SONG_INS, 0, 0));
        list_add(PR(R_ACT, ACT_SONG_DEL, 0, 0));
        list_add(PR(R_ACT, ACT_SONG_CLR, 0, 0));
    }
    if (ui.view == V_SEQ)
        put_s(put_s(list_title, PART_N[ui.part]), " SEQ");
    else
        put_s(list_title, ui.view == V_PART ? PART_N[ui.part] : VIEW_N[ui.view]);
    ui.list_sel = ui.list_top = 0;
    while (list_skip(ui.list_sel))
        ui.list_sel++;
    ui.overlay = ui.list_n ? O_LIST : O_NONE;
}

/* a black key picked another track with a list open: its rows name the old track's pots, so the
 * list is made again for the new one, at the same place (#54) */
static void refresh_list(void)
{
    uint8_t s = ui.list_sel, t = ui.list_top;
    if (ui.overlay != O_LIST || ui.view == V_GLO)
        return;
    open_list_of_pages();
    if (ui.overlay == O_LIST && s < ui.list_n && !list_skip(s)) {
        ui.list_sel = s;
        ui.list_top = t;
    }
}

static void open_global(void)
{
    ui.list_n = 0;
    list_rows[ui.list_n++] = PR(R_HDR, GR_PROJECT, 0, 0);   /* PocketBrut: what is used the most first */
    list_add(PR(R_ACT, ACT_SAVE, 0, 0));          /* (first, so that SEL twice by mistake harms nothing) */
    list_add(PR(R_ACT, ACT_CLEAR_PAT, 0, 0));
    list_add(PR(R_ACT, ACT_SONG, 0, 0));
    list_add(PR(R_AUTOSAVE, 0, 0, 0));
    list_rows[ui.list_n++] = PR(R_HDR, GR_MIDI, 0, 0);
    list_add(PR(R_CLKOUT, 0, 0, 0));
    list_add(PR(R_NOTEOUT, 0, 0, 0));
    for (int p = 0; p < NPARTS; p++)
        if (p != PART_808 && p != PART_BRK)
            list_add(PR(R_MIDICH, p, 0, 0));
    list_add(PR(R_CCOUT, 0, 0, 0));
    list_add(PR(R_MIXCH, 0, 0, 0));
    list_rows[ui.list_n++] = PR(R_HDR, GR_AUDIO, 0, 0);
    list_add(PR(R_OUTLOUD, 0, 0, 0));
    list_add(PR(R_USBFULL, 0, 0, 0));
    list_rows[ui.list_n++] = PR(R_HDR, GR_KEYS, 0, 0);
    list_add(PR(R_KEYLED, 0, 0, 0));
    list_add(PR(R_KEYSOUND, 0, 0, 0));
    list_add(PR(R_PALETTE, 0, 0, 0));
    list_add(PR(R_TRIP, 0, 0, 0));
    list_rows[ui.list_n++] = PR(R_HDR, GR_SYSTEM, 0, 0);
    list_add(PR(R_ACT, ACT_PERF, 0, 0));
    list_add(PR(R_CORES, 0, 0, 0));
    list_add(PR(R_ACT, ACT_ABOUT, 0, 0));
    list_add(PR(R_ACT, ACT_RESET, 0, 0));
    list_add(PR(R_BATT, 0, 0, 0));
    put_s(list_title, "GLOBAL");
    ui.list_sel = ui.list_top = 0;
    while (list_skip(ui.list_sel))
        ui.list_sel++;
    ui.overlay = O_LIST;
}

/* ================================================================ questions === */
static void ask(int act, int arg, const char *q1, const char *q2)
{
    ui.ask_act = (uint8_t)act;
    ui.ask_arg = (uint16_t)arg;
    put_s(ui.ask_q[0], q1);
    put_s(ui.ask_q[1], q2 ? q2 : "");
    ui.overlay = O_ASK;
}

/* part `part` of a pattern has something to play */
static int part_used(const pattern_t *pt, int part)
{
    int v, s;
    if (part == PART_808)
        return 0;
    if (part < NKIT) {
        for (v = 0; v < NDRUM; v++)
            if (sm_any(pt->drum[part].hit[v]))
                return 1;
        return 0;
    }
    if (part == PART_BRK)
        return pt->brk.steps != 0;
    for (s = 0; s < NSTEPS; s++)
        if (bstep_gate(&pt->bass[part - NKIT].step[s]) != G_REST)
            return 1;
    return 0;
}

static int pattern_used(const pattern_t *pt)
{
    int v, s, used = pt->brk.steps != 0;
    for (v = 0; v < NDRUM; v++)
        used |= sm_any(pt->drum[0].hit[v]) | sm_any(pt->drum[1].hit[v]);
    for (s = 0; s < NSTEPS; s++)
        used |= bstep_gate(&pt->bass[0].step[s]) != G_REST || bstep_gate(&pt->bass[1].step[s]) != G_REST ||
                bstep_gate(&pt->bass[2].step[s]) != G_REST;
    return used;
}

/* motion lanes of one part pattern: gone, and the knobs back to their own values */
static void clear_lanes(int pat, int part)
{
    int k;
    for (k = 0; k < NLANE; k++) {
        lane_t *l = &proj.arr.lane[k];
        if (l->used && l->pat == pat && l->part == part) {
            motion_clear(proj.arr.lane, k);
            if (l->t < NTARGETS)                      /* (T_PROB: no knob) */
                engine_set(l->t, l->v, l->i, proj.sound.v[l->t][l->v][l->i]);
        }
    }
}

/* part `part` of pattern src onto pattern dst, its lanes too; 0 = done, -1 = lanes did not fit */
static int copy_part(int dst, int src, int part)
{
    pattern_t *d = &proj.pat[dst];
    const pattern_t *a = &proj.pat[src];
    int k, rc = 0;
    if (part == PART_808)
        return 0;                                     /* (KEYS' overdub: it goes with KEYS) */
    if (part == PART_303B)
        d->drum[1] = a->drum[1];
    if (part < NKIT) {
        d->drum[part] = a->drum[part];
        if (part == PART_909)
            d->swing = a->swing;                      /* the 909 is the bar: its groove goes with it */
    } else if (part < PART_BRK)
        d->bass[part - NKIT] = a->bass[part - NKIT];
    else
        d->brk = a->brk;
    clear_lanes(dst, part);
    for (k = 0; k < NLANE; k++) {                     /* a copy lands on pattern dst: never copied again */
        const lane_t *l = &proj.arr.lane[k];
        int n, i;
        if (!l->used || l->pat != src || l->part != part)
            continue;
        if ((n = motion_alloc(proj.arr.lane, dst, part, l->t, l->v, l->i)) < 0) {
            rc = -1;
            break;
        }
        for (i = 0; i < NSTEPS; i++)
            proj.arr.lane[n].val[i] = l->val[i];
    }
    return rc;
}

/* PocketBrut: BARS, how long the take is, for every part. Up to 4: this pattern's length. 8, 12, 16: that many patterns of 4 bars in a
 * row (the sequencer's chain), all parts 4 bars long. What gets longer goes on repeating what it had; a pattern
 * joined on that is empty starts as a copy of the first */
static int chain_on(void) { return seq.chain_a != seq.chain_b && !seq.song_on; }
static int chain_lo(void) { return seq.chain_a < seq.chain_b ? seq.chain_a : seq.chain_b; }
static int chain_hi(void) { return seq.chain_a < seq.chain_b ? seq.chain_b : seq.chain_a; }
static int in_chain(int p) { return chain_on() && p >= chain_lo() && p <= chain_hi(); }
static void goto_pattern(int p)                       /* stopped: every part, now */
{
    int t;
    if (seq.playing || engine_count()) {
        seq_cue(&seq, p);
        return;
    }
    for (t = 0; t < NPARTS; t++) {
        seq.ppat[t] = (uint8_t)p;
        seq.pcue[t] = 0xFF;
    }
    ui.outline_ok = 0;
}
/* PocketBrut: PLAY, and REC's first key, on SEQ: from the bar on screen (the cursor's); anywhere else from the start */
static uint8_t from_bar;                              /* the last start's */
static void play_from(void)
{
    int l = is_drum() ? cur_pat()->drum[0].len : cur_pat()->bass[bidx()].len;
    from_bar = ui.view == V_SEQ && ui.overlay == O_NONE && !seq.song_on && !seq.ext && ui.spage * 16 < l ? ui.spage : 0;
    if (chain_on() && !(ui.view == V_SEQ && in_chain(seq.ppat[ui.part])))
        goto_pattern(chain_lo());
    seq.start_bar = from_bar;
    seq.song_start = ui.song_sel < song()->len ? ui.song_sel : 0;
}
static pattern_t *rec_pat(int s, int ahead)           /* where a note played now goes: ahead on step 1 is the next pattern's */
{
    int p = seq.ppat[ui.part];
    if (ahead && s == 0 && in_chain(p))
        p = p >= chain_hi() ? chain_lo() : p + 1;
    return &proj.pat[p];
}
/* the steps from l to end: 0 empty, 1 only the loop again, 2 notes of their own */
static int part_tail(pattern_t *pt, int part, int l, int end)
{
    int s, i, on = 0, own = 0;
    for (s = l; s < end; s++) {
        if (part < NKIT) {
            dpart_t *d = &pt->drum[part];
            for (i = 0; i <= NDRUM; i++) {
                uint32_t *m = i < NDRUM ? d->hit[i] : d->accent;
                on |= sm_get(m, s) != 0;
                own |= !sm_get(m, s) != !sm_get(m, s - l);
            }
        } else {
            bstep_t *x = &pt->bass[part - NKIT].step[s], *y = x - l;
            int g = bstep_gate(x);
            on |= g != G_REST;
            own |= g != bstep_gate(y) || (g != G_REST && (x->note != y->note || x->flags != y->flags));
            for (i = 0; i < KDUB_N && part == PART_303B; i++) {
                on |= kdub_get(&pt->drum[1], s, i) != 0;
                own |= kdub_get(&pt->drum[1], s, i) != kdub_get(&pt->drum[1], s - l, i);
            }
        }
    }
    return !on ? 0 : own ? 2 : 1;
}
static void part_cut(pattern_t *pt, int part, int len)    /* shorter: notes past the end stay for later, a mere repeat goes */
{
    int s, i, old;
    if (part == PART_808 || part == PART_BRK)
        return;
    old = part < NKIT ? pt->drum[part].len : pt->bass[part - NKIT].len;
    if (part_tail(pt, part, len, old) == 1)
        for (s = len; s < old; s++) {
            if (part < NKIT) {
                for (i = 0; i <= NDRUM; i++) {
                    uint32_t *m = i < NDRUM ? pt->drum[part].hit[i] : pt->drum[part].accent;
                    if (sm_get(m, s))
                        sm_flip(m, s);
                }
            } else {
                pt->bass[part - NKIT].step[s].flags = G_REST;
                for (i = 0; i < KDUB_N && part == PART_303B; i++)
                    kdub_set(&pt->drum[1], s, i, 0);
            }
        }
    if (part < NKIT)
        pt->drum[part].len = (uint8_t)len;
    else
        pt->bass[part - NKIT].len = (uint8_t)len;
}
static void part_grow(pattern_t *pt, int part, int len)   /* its loop repeats to fill len steps */
{
    int s, i, l;
    if (part == PART_808 || part == PART_BRK)
        return;
    l = part < NKIT ? pt->drum[part].len : pt->bass[part - NKIT].len;
    l = l ? l : 16;
    if (l < len && part_tail(pt, part, l, NSTEPS) == 2)
        l = len;                                          /* (notes left there by a longer take: they come back) */
    for (s = l; s < len; s++) {
        if (part < NKIT) {
            dpart_t *d = &pt->drum[part];
            for (i = 0; i <= NDRUM; i++) {
                uint32_t *m = i < NDRUM ? d->hit[i] : d->accent;
                if (sm_get(m, s) != sm_get(m, s - l))
                    sm_flip(m, s);
            }
        } else {
            pt->bass[part - NKIT].step[s] = pt->bass[part - NKIT].step[s - l];
            for (i = 0; i < KDUB_N && part == PART_303B; i++)
                kdub_set(&pt->drum[1], s, i, kdub_get(&pt->drum[1], s - l, i));
        }
        for (i = 0; i < NLANE; i++) {                     /* the velocities of its hits, its notes */
            lane_t *n = &proj.arr.lane[i];
            if (n->used && n->t == T_PROB && n->i == 1 && n->part == part && n->pat == (int)(pt - proj.pat))
                n->val[s] = n->val[s - l];
        }
    }
    if (part < NKIT)
        pt->drum[part].len = (uint8_t)len;
    else
        pt->bass[part - NKIT].len = (uint8_t)len;
}
static int pattern_used(const pattern_t *pt);
static int bars_get(void)
{
    int l;
    if (in_chain(seq.ppat[ui.part])) {
        l = chain_hi() - chain_lo() + 1;
        return l >= 4 ? 5 : l == 3 ? 4 : 3;
    }
    l = is_drum() ? cur_pat()->drum[0].len : cur_pat()->bass[bidx()].len;
    return l > 32 ? 2 : l > 16 ? 1 : 0;
}
static void clear_part(pattern_t *p, int part);
static void bars_set(int i)
{
    static const uint8_t NP[6] = {1, 1, 1, 2, 3, 4}, ST[3] = {16, 32, 64};
    int a = in_chain(seq.ppat[ui.part]) ? chain_lo() : seq.ppat[ui.part], old = in_chain(a) ? chain_hi() - a + 1 : 1;
    int n = NP[i], k, p, l, was = proj.arr.song.rsv[0] == a ? proj.arr.song.rsv[1] : 0, other = 0;
    was = (was & 15) > was >> 4 ? was & 15 : was >> 4;    /* how many patterns this take ever had */
    if (n == 1) {
        for (p = 0; p < NPARTS; p++) {                /* every part: they all last the same time */
            if (p == PART_808 || p == PART_BRK)
                continue;
            l = p < NKIT ? proj.pat[a].drum[p].len : proj.pat[a].bass[p - NKIT].len;
            if (l < ST[i])
                part_grow(&proj.pat[a], p, ST[i]);
            else if (l > ST[i])
                part_cut(&proj.pat[a], p, ST[i]);
        }
    } else if (a + n > NPAT) {
        warn("NOT ENOUGH PATTERNS LEFT", 0);
        return;
    } else {
        for (p = 0; p < NPARTS; p++)
            part_grow(&proj.pat[a], p, NSTEPS);
        for (k = 1; k < n; k++) {
            if (k >= old && !pattern_used(&proj.pat[a + k]))
                proj.pat[a + k] = proj.pat[a];
            else if (k >= old && k < was) {           /* left from when it was longer: what was cleared since stays so */
                for (p = 0; p < NPARTS; p++)
                    if (!part_used(&proj.pat[a], p) && part_used(&proj.pat[a + k], p)) {
                        clear_part(&proj.pat[a + k], p);
                        clear_lanes(a + k, p);
                    }
            } else if (k >= old && !other)
                other = a + k + 1;                    /* notes that were never this take's: say so */
            for (p = 0; p < NPARTS; p++)
                part_grow(&proj.pat[a + k], p, NSTEPS);
        }
    }
    for (k = n; k < old; k++)                         /* shorter: a copy nobody touched goes away again */
    {
        const uint8_t *x = (const uint8_t *)&proj.pat[a + k], *y = (const uint8_t *)&proj.pat[a];
        uint32_t q = 0;
        while (q < sizeof(pattern_t) && x[q] == y[q])
            q++;
        if (q == sizeof(pattern_t))
            pattern_init(&proj.pat[a + k], 0x3B0u + (uint32_t)(a + k) * 977u, 0x5A1u + (uint32_t)(a + k) * 613u);
    }
    seq_chain(&seq, n > 1 ? a : 0, n > 1 ? a + n - 1 : 0);
    proj.arr.song.rsv[0] = (uint8_t)a;                /* (kept with the project) */
    proj.arr.song.rsv[1] = (uint8_t)(n | (n > was ? n : was) << 4);
    if (other) {
        char t[20];
        put_i(put_s(t, "NOTES IN P"), other);
        warn(t, 0);
    }
    if (n < old && seq.ppat[ui.part] >= a + n)
        goto_pattern(a);
    if (ui.spage * 16 >= (n > 1 ? NSTEPS : ST[i]))
        ui.spage = 0;
    ui.outline_ok = 0;
    mark_dirty();
}
static void bars_restore(void)                        /* a project loaded: its chain */
{
    int a = proj.arr.song.rsv[0], n = proj.arr.song.rsv[1] & 15;
    if (n >= 2 && n <= 4 && a + n <= NPAT)
        seq_chain(&seq, a, a + n - 1);
}

static void clear_part(pattern_t *p, int part)
{
    int i;
    if (part == PART_808)
        return;
    if (part == PART_303B)
        for (i = 0; i < NSTEPS * KDUB_N; i++)
            kdub_set(&p->drum[1], i / KDUB_N, i % KDUB_N, 0);
    if (part < NKIT) {
        int w;
        for (w = 0; w < NSW; w++) {
            for (i = 0; i < NDRUM; i++)
                p->drum[part].hit[i][w] = 0;
            p->drum[part].accent[w] = 0;
        }
    } else if (part < PART_BRK) {
        for (i = 0; i < NSTEPS; i++)
            p->bass[part - NKIT].step[i].flags = G_REST;
        p->bass[part - NKIT].transpose = 24;          /* (left moved, what is played next would come back moved) */
    } else {
        p->brk.steps = 0;
        for (i = 0; i < 16; i++)
            p->brk.slice[i] = 0;
    }
}

/* ============================================================ help cards === */
/* Hold one button for HELP_HOLD ms without using it with anything: a card says what it does here,
 * its combinations included. A key, a turn or another button puts the card away (and the
 * combination works as always); letting go of the button after its card does nothing else. */
#define HELP_HOLD 900u
#define HELP_HOLD_SAVE 400u                    /* SAVE is held to copy: its card says what will be copied */
static int perf_testing(void);
#define HELP_LINES 6
static const char *const BTN_LABEL[NB] = {"FX", "SEL", "ENV", "LFO", "EDIT", "GLO", "HOME", "SAVE", "ARP", "SEQ",
                                          "PLAY / STOP", "REC", "OCT-", "OCT+"};

static int help_lines(int b, const char *l[HELP_LINES])
{
    int n = 0, kbd = is_303() && ui.rec;
#define L(s) (l[n++] = (s))
    switch (b) {
    case B_FX: L("THIS PART'S EFFECTS"); L("THEN THE REVERB AND DELAY"); L("AGAIN: THE NEXT PAGE"); break;
    case B_SEL: L("THIS SCREEN AS A LIST"); L("IN A LIST: RUN THE ACTION"); L("IN A QUESTION: YES"); break;
    case B_ENV:
        L("THIS PART'S ENVELOPE");
        if (is_303()) { L("HOLD + KEY: AN ACCENT"); if (kbd) L("WRITING: + OCT: A REST"); }
        else if (is_drum()) { L("HOLD + WHITE KEY: ACCENT"); L("HOLD + BLACK KEY: LOUD HIT"); }
        else L("HOLD + KEY: AN ACCENT");
        L("HOLD + KNOB: ITS DEFAULT");
        break;
    case B_LFO:
        L("THIS PART'S LFO");
        if (is_303()) { L("HOLD + KEY: A SLIDE"); if (kbd) L("HOLD + OCT: A TIE"); }
        break;
    case B_EDIT: L("THE PART'S SOUND"); L("AGAIN: THE NEXT PAGE"); L("HOLD A STEP + KNOB: P-LOCK");
        L("HOLD A STEP + SELECT: ITS CHANCE"); break;
    case B_GLO: L("SETTINGS, SAVE, CLEAR,"); L("FACTORY RESET, PERFORMANCE"); L("AGAIN: CLOSE"); break;
    case B_HOME:
        L("THEN BLACK 1-4: GO TO A PART"); L("+ BLACK 1-4: MUTE A PART"); L("AGAIN: THE MIXER   + SELECT: TEMPO"); L("+ WHITE KEY: PATTERN   + SEQ: TAP");
        L("+ REC: UNDO   + PLAY: REDO"); L("+ KNOB 2: BUILD  KNOB 3: STUTTER");
        break;
    case B_SAVE: {                                   /* the pattern a copy takes */
        static char cp[40], cl[32];
        put_s(put_i(put_s(cp, "+ WHITE KEY: PASTE P"), seq.ppat[PART_909] + 1), " THERE");
        put_s(put_s(cl, "+ REC: CLEAR "), PART_N[ui.part]);
        L("TAP: SAVE EVERYTHING"); L(cp); L(ui.pbank ? "    TO P17-32 (+ OCT-: P1-16)" : "    TO P1-16 (+ OCT+: P17-32)"); L(cl);
        L("+ KNOB: FORGET ITS MOTION"); L(proj.set.autosave_off ? "AUTOSAVE IS OFF" : "STOPPED: SAVES BY ITSELF");
        break;
    }
    case B_ARP:
        L(ui.part == PART_LEAD || ui.part == PART_303B ? "THE ARPEGGIATOR: ON, OFF" : ui.part == PART_303A ? "THE NOTE HELD IS PULSED: ON, OFF" :
          "BASS: ITS PULSE. KEYS, LEAD: ARPEGGIO");
        break;
    case B_SEQ:
        L(is_303() ? "ITS NOTES: A CURSOR, FOUR KNOBS" : "THE PART'S STEPS: LENGTH, RATE"); L("AGAIN: THE NEXT PAGE"); L(is_303() ? "SEQ + WHITE KEY: ITS STEP" : "HOLD A STEP + SELECT: ITS CHANCE");
        L("HOME + SEQ, IN TIME: TAP TEMPO");
        break;
    case B_PLAY: L("START / STOP"); L("ON SEQ: FROM THE BAR SHOWN"); L("HOME + PLAY: REDO"); break;
    case B_REC:
        L("RECORD ON / OFF:"); L(is_303() ? "THE KEYS PLAY AND WRITE NOTES" : "BLACK KEYS, KNOB MOVES");
        L("HOME + REC: THE LAST NOTE OFF"); L("SAVE + REC: CLEAR PART");
        break;
    case B_OCTDN:
    case B_OCTUP:
        if (kbd) { L("THE KEYBOARD'S OCTAVE"); }
        else if (ui.view == V_HOME || ui.view == V_SONG) L(b == B_OCTUP ? "PATTERNS 17-32" : "PATTERNS 1-16");
        else {
            L(b == B_OCTUP ? "THE NEXT 16 STEPS" : "THE 16 STEPS BEFORE"); L("PAGES: 1-16 17-32 33-48 49-64");
            if (is_303()) L("HOLDING A STEP: ITS OCTAVE");
        }
        break;
    default: break;
    }
#undef L
    return n;
}

/* SAVE held on its own a moment: the pattern is on the clipboard ("P1 COPIED"); a white key pastes it */
#define COPY_HOLD 250u
static void copy_tick(uint32_t btn, uint32_t keys)
{
    static uint8_t said;
    uint32_t m = 1u << B_SAVE;
    if (!(btn & m)) {
        said = 0;
        return;
    }
    if (!said && btn == m && !keys && !(ui.btn_used & m) && ui.overlay != O_ASK &&
        plat_ms() - ui.down_t[B_SAVE] >= COPY_HOLD && (int32_t)(ui.turn_t - ui.down_t[B_SAVE]) <= 0) {
        char t[16];
        put_s(put_i(put_s(t, "P"), seq.ppat[PART_909] + 1), " COPIED");
        say(t, 0);
        said = 1;
    }
}

static void help_tick(uint32_t btn, uint32_t keys)
{
    uint32_t now = plat_ms();
    int i;
    if (ui.help) {
        uint32_t m = 1u << (ui.help - 1);
        if (btn != m || keys || (int32_t)(ui.turn_t - ui.down_t[ui.help - 1]) > 0 || ui.overlay == O_ASK)
            ui.help = 0;                                 /* used with something, or let go */
        return;
    }
    if (!btn || (btn & (btn - 1u)) || keys || ui.overlay == O_ASK || perf_testing())
        return;                                          /* exactly one button, nothing else */
    for (i = 0; i < NB; i++)
        if (btn == 1u << i && !(ui.btn_used & btn) && now - ui.down_t[i] >= (i == B_SAVE ? HELP_HOLD_SAVE : HELP_HOLD) &&
            (int32_t)(ui.turn_t - ui.down_t[i]) <= 0) {
            ui.help = (uint8_t)(i + 1);
            ui.btn_used |= btn;                          /* its release now does nothing */
        }
}

/* ================================================================ undo === */
/* HOME + REC undoes, HOME + PLAY redoes (undo.c): everything after the settings is undoable, the
 * sound, the patterns, the song and the knob motion. A step is one gesture: what changed between
 * two quiet moments (UNDO_QUIET ms with nothing touched or held), or a whole recording pass. */
#define UNDO_QUIET 400u
#define UNDO_OFF __builtin_offsetof(project_t, sound)
static undo_t undo X0X_POOL;
static uint8_t undo_shadow[sizeof(project_t) - UNDO_OFF] X0X_POOL;
static uint8_t undo_lanes;             /* the last undo / redo touched the knob motion */

static void undo_start(void) { undo_init(&undo, (uint8_t *)&proj + UNDO_OFF, undo_shadow, sizeof undo_shadow); }

/* PocketBrut: a recorded note is a step of its own: what came before it is closed just before it is written, so
 * HOME + REC takes the notes back one by one, the last first */
static void undo_note(void) { if (!perf_testing()) undo_commit(&undo); }
static void kbd_rec_drop(void);

static void undo_tick(void)
{
    if (perf_testing() || (ui.rec && seq.playing) || ui.btn || ui.keys || plat_ms() - ui.act_t < UNDO_QUIET ||
        (ui.frame & 3u))
        return;
    undo_commit(&undo);
}

/* a run of the project changed under the engine: the sound's pots go to the engine again */
static void undo_changed(uint32_t off, uint32_t len)
{
    const uint32_t s0 = __builtin_offsetof(project_t, sound), s1 = s0 + sizeof(sound_t);
    const uint32_t l0 = __builtin_offsetof(project_t, arr) + __builtin_offsetof(arrange_t, lane);
    uint32_t a = off + UNDO_OFF, k;
    for (k = a; k < a + len; k++) {
        if (k >= s0 && k < s1) {
            uint32_t x = k - s0, t = x / (NVOICES_MAX * NPARAMS_MAX), v = (x / NPARAMS_MAX) % NVOICES_MAX,
                     i = x % NPARAMS_MAX;
            if ((int)v < engine_nvoices((int)t) && (int)i < engine_nparams((int)t, (int)v))
                engine_set((int)t, (int)v, (int)i, proj.sound.v[t][v][i]);
        } else if (k >= l0) {
            undo_lanes = 1;
        }
    }
}

/* what an undo step touched, in words: "909 P3", "SOUND", "SONG", "MOTION" */
static void undo_name(uint32_t lo, uint32_t hi, char *t)
{
    const uint32_t p0 = __builtin_offsetof(project_t, pat), a0 = __builtin_offsetof(project_t, arr),
                   l0 = a0 + __builtin_offsetof(arrange_t, lane);
    uint32_t a = lo + UNDO_OFF, b = hi + UNDO_OFF;
    if (b < p0) {
        put_s(t, "SOUND");
    } else if (a >= p0 && b < a0 && (a - p0) / sizeof(pattern_t) == (b - p0) / sizeof(pattern_t)) {
        uint32_t pi = (a - p0) / sizeof(pattern_t), x = (a - p0) % sizeof(pattern_t), y = (b - p0) % sizeof(pattern_t);
        int pa = (int)(x < __builtin_offsetof(pattern_t, bass) ? x / sizeof(dpart_t)
                       : x < __builtin_offsetof(pattern_t, brk) ? NKIT + (x - __builtin_offsetof(pattern_t, bass)) / sizeof(bpart_t)
                       : PART_BRK);
        int pb = (int)(y < __builtin_offsetof(pattern_t, bass) ? y / sizeof(dpart_t)
                       : y < __builtin_offsetof(pattern_t, brk) ? NKIT + (y - __builtin_offsetof(pattern_t, bass)) / sizeof(bpart_t)
                       : PART_BRK);
        char *q = put_s(t, pa == pb ? PART_N[pa] : "PATTERN");
        put_i(put_s(q, " P"), (int)pi + 1);
    } else if (a >= p0 && b < a0) {
        put_s(t, "PATTERNS");
    } else if (a >= a0 && b < l0) {
        put_s(t, "SONG");
    } else if (a >= l0) {
        put_s(t, "MOTION");
    } else {
        put_s(t, "CHANGES");
    }
}

static void do_undo(int redo)
{
    uint32_t lo, hi;
    char t[24];
    undo_commit(&undo);                              /* what was just done is a step too */
    undo_lanes = 0;
    if (!(redo ? undo_redo : undo_undo)(&undo, undo_changed, &lo, &hi)) {
        say(redo ? "NOTHING TO REDO" : "NOTHING TO UNDO", 0);
        return;
    }
    kbd_rec_drop();                                  /* a note under a finger: no more ties into what was undone */
    if (!redo && ui.rec && !seq.playing && is_303()) {   /* written step by step: the next note goes back there */
        uint32_t b0 = (uint32_t)((uint8_t *)cur_pat()->bass[bidx()].step - (uint8_t *)&proj) - UNDO_OFF;
        if (lo >= b0 && lo < b0 + NSTEPS * sizeof(bstep_t))
            ui.wpos[bidx()] = (uint8_t)((lo - b0) / sizeof(bstep_t));
    }
    if (undo_lanes)
        engine_motion_reset();
    engine_brk_loops();
    ui.outline_ok = 0;
    if (ui.song_sel > song()->len)
        ui.song_sel = song()->len;
    build_pages();
    mark_dirty();
    cc_snapshot();                                   /* a controller's rings: the values as they are now */
    undo_name(lo, hi, t);
    say(redo ? "REDO " : "UNDO ", t);
}

/* SAVE while playing waits for the stop: writing the flash stops the audio (the code and the samples
 * are read from it, and a 4 KB erase takes tens of ms) */
static uint8_t save_wait;
static uint8_t save_hold;              /* a backup over USB is reading the flash (backup.c): saves wait */
static void save_project(void)
{
    int rc;
    if (seq.playing || seq.req_stop || save_hold) {
        save_wait = 1;
        say(save_hold ? "SAVES AFTER THE BACKUP" : "SAVES WHEN STOPPED", 0);
        return;
    }
    save_wait = 0;
    rc = project_save();
    if (rc)
        warn(rc == -7 ? "MEMORY FULL: NOT SAVED" : "SAVE FAILED", 0);
    else
        say("SAVED", 0);
    if (!rc)
        ui.dirty = 0;
}

/* ============================================================ performance === */
/* PERF: what the FM-1 measures of itself, a window a second: the clock (the core's cycle counter
 * against the 24 MHz timer), the audio load and its peak, dropouts, stall cycles (when switched on),
 * and each stage's share of the CPU (the engine times them: engine.h ENG_PROF_N). PERF TEST plays
 * three patterns of its own (the factory loop, all five parts, a dense worst case) on the factory
 * sound, 1 s to settle and 3 s measured each, and keeps the table; then it puts back the project's
 * patterns, sound, tempo, mutes, chain and song mode. The project itself is never written. */
static const char *const PT_N[3] = {"FACTORY LOOP", "ALL FIVE", "WORST CASE"};
static pattern_t perf_bench[3];
static sound_t perf_snd;

static void perf_window(int force)
{
    uint32_t now = plat_ms(), t = plat_ticks24(), c = plat_cycles(), f = eng_prof_frames, st[3];
    uint32_t dt = t - perf.ticks, dc = c - perf.cyc, df = f - perf.frames, sum = 0;
    float ups;
    int k;
    if (!force && now - perf.t_ms < 1000u)
        return;
    perf.t_ms = now;
    if (perf.have && df) {
        if (plat_cycles_cpu() && dt >= 240u)
            perf.mhz10 = (uint16_t)(dc / (dt / 240u));          /* cycles per (dt / 24) us, x 10 */
        ups = plat_cycles_cpu() ? (float)perf.mhz10 * (100000.0f / 44100.0f) : (float)plat_cycles_hz() / 44100.0f;
        for (k = 0; k < ENG_PROF_N; k++) {
            uint32_t d = eng_prof[k] - perf.prof[k];
            sum += d;
            perf.stage[k] = (uint16_t)((float)d * 1000.0f / ((float)df * ups) + 0.5f);
        }
        perf.cps = plat_cycles_cpu() ? (uint16_t)(sum / df) : 0;
        perf.load = (uint8_t)plat_cpu_pct();
        perf.peak = (uint8_t)plat_cpu_peak_pct();
        if (plat_stalls(st) == 0 && dc)
            for (k = 0; k < 3; k++)
                perf.stall[k] = (uint8_t)((float)(st[k] - perf.st[k]) * 100.0f / (float)dc + 0.5f);
    } else {
        plat_cpu_peak_pct();
    }
    perf.ticks = t;
    perf.cyc = c;
    perf.frames = f;
    for (k = 0; k < ENG_PROF_N; k++)
        perf.prof[k] = eng_prof[k];
    if (plat_stalls(st) == 0)
        for (k = 0; k < 3; k++)
            perf.st[k] = st[k];
    perf.have = 1;
}

/* the test's patterns: 0 the factory loop (909 kick, clap, open hats; 303 A; the break), 1 all five,
 * 2 everything dense */
static void perf_build(void)
{
    /* the tracks in key order (pattern.h): 909 BD SD LT MT HT RS CP CH OH CR RD, 808 ... CB CY OH CH */
    enum { DR_BD, DR_SD, DR_LT, DR_MT, DR_HT, DR_RS, DR_CP, DR_CH, DR_OH, DR_CR, DR_RD };
    enum { D8_BD, D8_SD, D8_LT, D8_MT, D8_HT, D8_RS, D8_CP, D8_CB, D8_CY, D8_OH, D8_CH };
    int i;
    for (i = 0; i < 3; i++) {
        pattern_t *p = &perf_bench[i];
        dpart_t *a = &p->drum[0], *b = &p->drum[1];
        pattern_init(p, 0x3B0u + 977u * (uint32_t)i, 0x5A1u + 613u * (uint32_t)i);
        tb3po_generate(&p->bass[0]);
        if (i)
            tb3po_generate(&p->bass[1]);
        p->brk.steps = 0xFFFFu;
        a->hit[DR_BD][0] = 0x1111u;
        a->hit[DR_CP][0] = 0x1010u;
        a->hit[DR_OH][0] = 0x4444u;
        a->accent[0] = 0x0101u;
        if (i >= 1) {
            b->hit[D8_BD][0] = 0x1111u;
            b->hit[D8_CP][0] = 0x1010u;
            b->hit[D8_CH][0] = 0x1111u;
            b->hit[D8_OH][0] = 0x4444u;
            b->hit[D8_CB][0] = 0x0808u;
        }
        if (i == 2) {
            a->hit[DR_SD][0] = 0x1010u;
            a->hit[DR_CH][0] = 0xFFFFu;
            a->hit[DR_CR][0] = 0x0001u;
            a->hit[DR_RD][0] = 0x1111u;
            a->hit[DR_LT][0] = 0x4000u;
            a->accent[0] = 0x1111u;
            b->hit[D8_SD][0] = 0x1010u;
            b->hit[D8_CH][0] = 0xFFFFu;
            b->hit[D8_CY][0] = 0x0101u;
            b->hit[D8_LT][0] = 0x8080u;
        }
    }
}

static void perf_restore(void)
{
    int p;
    seq.pat = perf.pat;
    for (p = 0; p < NPARTS; p++) {
        seq.ppat[p] = perf.ppat[p];
        seq.pcue[p] = 0xFF;
    }
    seq.mute = perf.mute;
    seq.song_on = perf.song_on;
    seq_chain(&seq, perf.ca, perf.cb);
    seq.bpm = perf.bpm;
    engine_apply_sound(&proj.sound);
    engine_motion_enable(1);
    engine_guard_enable(1);
    engine_brk_loops();
}

static void perf_test_start(void)
{
    int p;
    if (perf.test >= 0 && perf.phase != 4)
        return;
    perf.pat = seq.pat;
    for (p = 0; p < NPARTS; p++)
        perf.ppat[p] = seq.ppat[p];
    perf.mute = seq.mute;
    perf.song_on = seq.song_on;
    perf.ca = seq.chain_a;
    perf.cb = seq.chain_b;
    perf.bpm = seq.bpm;
    perf_build();
    if (seq.playing)
        seq_stop(&seq);
    perf.test = 0;
    perf.phase = 0;
    for (p = 0; p < 3; p++)
        perf.res_load[p] = perf.res_cps[p] = perf.res_peak[p] = 0;
}

static void perf_test_abort(void)
{
    seq_stop(&seq);
    perf.phase = 3;
    perf.test = 0;
    say("PERF TEST STOPPED", 0);
}

/* the test, one step a frame (the main loop): the transport changes take a block to land */
static void perf_test_tick(void)
{
    uint32_t now = plat_ms();
    int p;
    if (perf.test < 0 || perf.phase == 4)
        return;
    switch (perf.phase) {
    case 0:                                           /* stopped: swap in the test's patterns and sound */
        if (seq.playing || seq.req_stop)              /* (a pending stop would cancel the start below) */
            return;
        for (p = 0; p < NPARTS; p++) {
            seq.ppat[p] = 0;
            seq.pcue[p] = 0xFF;
        }
        seq.pat = perf_bench;
        seq.mute = 0;
        seq.song_on = 0;
        seq_chain(&seq, 0, 0);
        seq.bpm = 125.0f;
        engine_sound_defaults(&perf_snd);
        engine_apply_sound(&perf_snd);
        engine_motion_enable(0);
        engine_guard_enable(0);
        engine_brk_loops();
        seq_start(&seq);
        perf.phase = 1;
        perf.test_t0 = now;
        break;
    case 1:                                           /* settle on the scenario's pattern */
        if (!seq.playing && now - perf.test_t0 > 200u) {
            perf_test_abort();
            return;
        }
        if (now - perf.test_t0 >= 1000u && seq.ppat[PART_909] == perf.test) {
            perf_window(1);
            perf.phase = 2;
            perf.test_t0 = now;
        }
        break;
    case 2:                                           /* measure 3 s */
        if (!seq.playing) {
            perf_test_abort();
            return;
        }
        if (now - perf.test_t0 >= 3000u) {
            int k;
            uint32_t sum = 0;
            perf_window(1);
            for (k = 0; k < ENG_PROF_N; k++)
                sum += perf.stage[k];
            perf.res_load[perf.test] = (uint16_t)sum;
            perf.res_peak[perf.test] = perf.peak;
            perf.res_cps[perf.test] = perf.cps;
            if (++perf.test < 3) {
                seq_cue(&seq, perf.test);
                perf.phase = 1;
                perf.test_t0 = now;
            } else {
                seq_stop(&seq);
                perf.phase = 3;
            }
        }
        break;
    default:                                          /* put everything back once stopped */
        if (seq.playing || seq.req_stop)
            return;
        perf_restore();
        perf.phase = 4;
        if (perf.test == 3) {
            perf.test = PT_DONE;
            say("PERF TEST DONE", 0);
        } else {
            perf.test = PT_IDLE;
        }
        break;
    }
}

static void set_view(int v);

static void run_action(int act, int arg)
{
    char t[28], *q;
    switch (act) {
    case ACT_SAVE: save_project(); break;
    case ACT_CLEAR_PART:
        clear_part(pat_of(arg), arg);
        if (in_chain(seq.ppat[arg]))                  /* a take of several patterns: all of it */
            for (int q = chain_lo(); q <= chain_hi(); q++) {
                clear_part(&proj.pat[q], arg);
                clear_lanes(q, arg);
            }
        clear_lanes(seq.ppat[arg], arg);
        mark_dirty();
        say("CLEARED ", PART_N[arg]);
        break;
    case ACT_CLEAR_PAT: {
        int i;
        for (i = 0; i < NPARTS; i++) {
            clear_part(pat_of(i), i);
            clear_lanes(seq.ppat[i], i);
            if (in_chain(seq.ppat[i]))                /* all of the loop: the later bars used to keep theirs, and it came back */
                for (int q = chain_lo(); q <= chain_hi(); q++) {
                    clear_part(&proj.pat[q], i);
                    clear_lanes(q, i);
                }
        }
        mark_dirty();
        say("PATTERN CLEARED", 0);
        break;
    }
    case ACT_COPY: {                                  /* arg: the pattern to paste onto (all five parts, */
        int dst = arg & 0xFF, i, rc = 0;              /* each as it plays now) */
        for (i = 0; i < NPARTS; i++)
            if (seq.ppat[i] != dst)
                rc |= copy_part(dst, seq.ppat[i], i);
        mark_dirty();
        q = put_i(put_s(t, "P"), seq.ppat[PART_909] + 1);
        put_i(put_s(q, " PASTED TO P"), dst + 1);
        if (rc)
            warn("MOTION FULL: NOT ALL PASTED", 0);
        else
            say(t, 0);
        break;
    }
    case ACT_SONG_INS:
    case ACT_SONG_DEL: {
        song_t *sg = song();
        int k = ui.song_sel, i;
        if (k >= sg->len)
            break;
        if (act == ACT_SONG_INS && sg->len < NSONG) {
            for (i = sg->len; i > k; i--)
                sg->bar[i] = sg->bar[i - 1];
            sg->len++;
        } else if (act == ACT_SONG_DEL) {
            for (i = k; i + 1 < sg->len; i++)
                sg->bar[i] = sg->bar[i + 1];
            sg->len--;
        }
        mark_dirty();
        say(act == ACT_SONG_INS ? "BAR INSERTED" : "BAR DELETED", 0);
        break;
    }
    case ACT_SONG_CLR:
        song()->len = 0;
        ui.song_sel = 0;
        mark_dirty();
        say("SONG CLEARED", 0);
        break;
    case ACT_RESET:
        project_defaults();
        engine_apply_sound(&proj.sound);
        engine_brk_loops();
        palette_set(proj.set.palette);
        mark_dirty();
        ui.outline_ok = 0;
        cc_snapshot();
        say("FACTORY SOUND + PATTERNS", 0);
        break;
    case ACT_PERF:
        set_view(V_PERF);
        break;
    case ACT_SONG:
        set_view(V_SONG);
        break;
    case ACT_PERF_TEST:
        ui.overlay = O_NONE;                          /* the table is under the list */
        perf_test_start();
        say("PERF TEST: 15 SECONDS", 0);
        break;
    case ACT_ABOUT:
        q = put_s(t, "POCKETBRUT " X0X_VERSION "  MEM ");
        q = put_s(put_i(q, project_mem_pct()), "%  CPU ");
        put_s(put_i(q, (int)plat_cpu_pct()), "%");
        say(t, 0);
        break;
    default: break;
    }
}

/* ===================================================================== input === */
/* knob acceleration by speed: a slow turn is one step a detent (fine detail), a quick one up to 8,
 * so a fast half turn sweeps 0-127. Several detents in one read are a fast turn too. Small ranges
 * stay gentler; switches and lists never get here (turn_ref steps them one at a time). */
static uint8_t accel_off;              /* the host simulator's "spin": exact steps */
static int32_t accel(int role, int32_t s, int range)
{
    uint32_t now = plat_ms(), dt = now - ui.enc_t[role], a = (uint32_t)(s < 0 ? -s : s), m;
    ui.enc_t[role] = now;
    if (!a)
        return s;
    if (a > 1)
        dt /= a;                                      /* per detent */
    ui.enc_run[role] = (uint8_t)(dt < 60u ? (ui.enc_run[role] + a > 255u ? 255u : ui.enc_run[role] + a) : a);
    if (range <= 24 || accel_off || ui.enc_run[role] < 4u)
        return s;                                     /* a few clicks, however quick: one each */
    m = dt < 12u ? 8u : dt < 25u ? 5u : dt < 45u ? 3u : 1u;
    if (range < 100 && m > 3u)
        m = 3u;
    if (range > 150 && m > 1u)
        m *= 2u;                                      /* tempo and the other wide ones, when quick */
    return s * (int32_t)m;
}

static void set_view(int v)
{
    if (v != ui.view)
        ui.prev_view = ui.view;
    ui.view = (uint8_t)v;
    ui.held_step = -1;
    ui.brk_held = -1;
    ui.hold_step = -1;
    ui.overlay = O_NONE;
    build_pages();
}

/* a sound knob turned: record its lane (REC, playing), or let the knob win over the lane for a pass */
static void motion_touch(pref_t r)
{
    int part, k;
    if (r.kind != R_ENG || !seq.playing)
        return;
    part = engine_motion_part(r.a, r.b);
    k = motion_find(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c);
    if (ui.rec) {
        if (k < 0 && (k = motion_alloc(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c)) < 0) {
            warn("MOTION FULL", 0);
            return;
        }
        engine_motion_rec(k);
    } else if (k >= 0) {
        engine_motion_hold(k);
    }
}

/* SAVE held + a sound knob: forget its motion in this pattern */
static void motion_forget(pref_t r)
{
    int part, k;
    if (r.kind != R_ENG)
        return;
    part = engine_motion_part(r.a, r.b);
    k = motion_find(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c);
    if (k < 0) {
        warn("NO MOTION ON ", pref_name(r));
        return;
    }
    motion_clear(proj.arr.lane, k);
    engine_set(r.a, r.b, r.c, proj.sound.v[r.a][r.b][r.c]);
    mark_dirty();
    say("MOTION CLEARED: ", pref_name(r));
}

/* what a knob's lane plays now in this pattern, -1 none (the knob strip draws it) */
static int motion_now(pref_t r)
{
    int part;
    if (r.kind != R_ENG)
        return -1;
    part = engine_motion_part(r.a, r.b);
    return engine_motion_value(motion_find(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c));
}
static int has_motion(pref_t r)
{
    int part;
    if (r.kind != R_ENG)
        return 0;
    part = engine_motion_part(r.a, r.b);
    return motion_find(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c) >= 0;
}

/* p-locks: on EDIT, a step held (one already there: a tap still toggles it) and a sound knob turned
 * give that step its own value, one step of the knob's lane (motion.h: the other steps keep the knob's) */
static int lock_step(void)
{
    if (ui.view != V_PART || ui.overlay != O_NONE)
        return -1;
    if (is_303())
        return ui.rec ? -1 : ui.held_step;
    return is_drum() ? ui.hold_step : ui.brk_held;
}
static int lockable(pref_t r) { return r.kind == R_ENG && engine_motion_part(r.a, r.b) == ui.part; }
static int lock_of(pref_t r, int s)                  /* step s's own value of r, -1 none */
{
    int k;
    if (s < 0 || !lockable(r))
        return -1;
    k = motion_find(proj.arr.lane, seq.ppat[ui.part], ui.part, r.a, r.b, r.c);
    return k >= 0 && proj.arr.lane[k].val[s] != MOT_NONE ? proj.arr.lane[k].val[s] : -1;
}
static void lock_turn(pref_t r, int e, int role)
{
    int s = lock_step(), part = ui.part, k, cur, nv;
    const x0x_param_t *d = pref_desc(r);
    lane_t *l;
    if (!d)
        return;
    if (!lockable(r)) {
        warn("NO P-LOCK: ", caps_of(pref_name(r)));
        return;
    }
    if (is_303())
        ui.step_edited = 1;                           /* its release keeps the step */
    else
        ui.hold_used = 1;
    k = motion_find(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c);
    if (ui.btn & (1u << B_SAVE)) {                    /* SAVE + the knob: the step's lock goes */
        int j, any = 0;
        ui.btn_used |= 1u << B_SAVE;
        if (k < 0 || proj.arr.lane[k].val[s] == MOT_NONE)
            return;
        l = &proj.arr.lane[k];
        l->val[s] = MOT_NONE;
        for (j = 0; j < NSTEPS; j++)
            any |= l->val[j] != MOT_NONE;
        if (!any)
            motion_clear(proj.arr.lane, k);
        if (!seq.playing)
            engine_set(r.a, r.b, r.c, proj.sound.v[r.a][r.b][r.c]);
        mark_dirty();
        say("P-LOCK CLEARED: ", caps_of(pref_name(r)));
        return;
    }
    if (k < 0 && (k = motion_alloc(proj.arr.lane, seq.ppat[part], part, r.a, r.b, r.c)) < 0) {
        warn("MOTION FULL", 0);
        return;
    }
    l = &proj.arr.lane[k];
    cur = l->val[s] != MOT_NONE ? l->val[s] : proj.sound.v[r.a][r.b][r.c];
    e = d->names || d->max < 24 ? (e > 0 ? 1 : -1) : accel(role, e, d->max);
    nv = cur + e;
    nv = nv < 0 ? 0 : nv > d->max ? d->max : nv;
    l->val[s] = (uint8_t)nv;
    if (!seq.playing)                                 /* stopped: heard at once, until the step is let go */
        engine_set(r.a, r.b, r.c, nv);
    mark_dirty();
    ui.touched = (int8_t)(role - EN_K1);
    ui.touch_until = plat_ms() + 900u;
}
static void lock_release(void)                        /* the held step let go: stopped, the knobs' own back */
{
    int i;
    if (seq.playing)
        return;
    for (i = 0; i < 4; i++) {
        pref_t r = pg.r[cur_page()][i];
        if (lockable(r))
            engine_set(r.a, r.b, r.c, proj.sound.v[r.a][r.b][r.c]);
    }
}
/* probability: SEQ or EDIT, a step held, SELECT sets its chance (5..100 %, a T_PROB lane: motion.h's
 * MOT_NONE = always). Drums: the selected track's step; the 303s and the break: the step */
static int held_any_step(void)
{
    if (!steps_view() || ui.overlay != O_NONE)
        return -1;
    if (is_303())
        return ui.rec ? -1 : ui.held_step;
    return is_drum() ? ui.hold_step : ui.brk_held;
}
static void prob_turn(int e)
{
    int s = held_any_step(), part = ui.part, v = part << 4 | (is_drum() ? ui.sel[part] : 0), k, nv, j, any = 0;
    char t[24], *q;
    lane_t *l;
    if (is_303())
        ui.step_edited = 1;
    else
        ui.hold_used = 1;
    k = motion_find(proj.arr.lane, seq.ppat[part], part, T_PROB, v, 0);
    nv = k >= 0 && proj.arr.lane[k].val[s] != MOT_NONE ? proj.arr.lane[k].val[s] : 100;
    {   /* one line, turned down from 100 %: 95 .. 5 %, then 1:2 2:2 1:3 .. 8:8 */
        int pos = nv > 100 ? 20 + nv - PROB_COND : (100 - nv) / 5;
        pos += e > 0 ? -1 : 1;
        pos = pos < 0 ? 0 : pos > 19 + PROB_NCOND ? 19 + PROB_NCOND : pos;
        nv = pos < 20 ? 100 - 5 * pos : PROB_COND + pos - 20;
    }
    if (nv != 100 && k < 0 && (k = motion_alloc(proj.arr.lane, seq.ppat[part], part, T_PROB, v, 0)) < 0) {
        warn("MOTION FULL", 0);
        return;
    }
    if (k >= 0) {
        l = &proj.arr.lane[k];
        l->val[s] = (uint8_t)(nv != 100 ? nv : MOT_NONE);
        for (j = 0; j < NSTEPS; j++)
            any |= l->val[j] != MOT_NONE;
        if (!any)
            motion_clear(proj.arr.lane, k);
    }
    mark_dirty();
    q = put_s(put_i(put_s(t, "STEP "), s + 1), ": ");
    if (nv > 100) {
        int a, b;
        prob_cond(nv - PROB_COND, &a, &b);
        put_i(put_s(put_i(q, a), ":"), b);
    } else
        put_s(put_i(q, nv), "%");
    say(t, 0);
}

/* the 16 steps on the keys that have values of their own (p-locks, recorded motion) for part's lanes
 * of target t (-1: any), voice v (-1: any) */
static uint32_t lock_marks(int t, int v, int base)
{
    uint32_t m = 0;
    int k, c;
    for (k = 0; k < NLANE; k++) {
        const lane_t *l = &proj.arr.lane[k];
        if (!l->used || l->part != ui.part || l->pat != seq.ppat[ui.part] || (t >= 0 && l->t != t) ||
            (v >= 0 && l->v != v))
            continue;
        for (c = 0; c < 16; c++)
            if (base + c < NSTEPS && l->val[base + c] != MOT_NONE)
                m |= 1u << c;
    }
    return m;
}

static void turn_ref(pref_t r, int e, int knob)
{
    const x0x_param_t *d = pref_desc(r);
    if (!d || r.kind == R_ACT)
        return;
    if (d->names || d->max < 24)
        e = e > 0 ? 1 : -1;                          /* a switch: one detent, one position */
    else
        e = accel(knob, e, d->max);
    cc_hand = 1;
    pref_set(r, pref_get(r) + e);
    cc_hand = 0;
    motion_touch(r);
}

/* QUANT: a note goes to the nearest line of the grid; if that is a step still to come, it has just been heard,
 * so the step stays quiet this once */
static int rec_step(int track, int voice, int *ahead)
{
    static const uint8_t GRID[4] = {1, 2, 4, 4};
    int s = engine_rec_step(track, GRID[proj.set.rec_set & 3], ahead);
    if (*ahead)
        engine_rec_skip(track, voice, s);
    return s;
}

static void drum_key(int v, int down)
{
    int k = ui.part;
    if (!down)
        return;
    ui.sel[k] = (uint8_t)v;
    build_pages();
    refresh_list();
    /* KEY SOUND STOPPED (the default): while the pattern plays a black key only selects its track,
     * so choosing one to edit does not add a hit to the groove; stopped, it plays it, and with REC
     * on it always does (that is how drums are recorded) */
    if (proj.set.keysound || !seq.playing || ui.rec)
        engine_drum(k, v, (ui.btn & (1u << B_ENV)) ? 1.0f : (float)seq.accent_q7 / 127.0f)   /* (as the pattern plays it) */;
    if (ui.btn & (1u << B_ENV))
        ui.btn_used |= 1u << B_ENV;
    if (ui.rec)
        undo_note();
    if (ui.rec && engine_count_near()) {
        engine_rec_skip(k, v, from_bar * 16);
        sm_set(cur_pat()->drum[k].hit[v], from_bar * 16);
        mark_dirty();
    }
    if (ui.rec && seq.playing) {
        int ahead, s = rec_step(TRK_DRUM + k, v, &ahead);
        pattern_t *pt = rec_pat(s, ahead);
        sm_set(pt->drum[k].hit[v], s);
        vel_set((int)(pt - proj.pat), k, v, s, 0);
        if (ui.btn & (1u << B_ENV))
            sm_set(pt->drum[k].accent, s);
        mark_dirty();
    }
}

#define STEP_TAP_MS 300u
static uint32_t key_tap_ms;                            /* the key event's key: held this long (plat_key_tap_ms) */
/* a white key: a step. An empty one is on at once; one already on comes off on a tap (a quick
 * release), and stays when held (EDIT: its p-locks) */
/* PocketBrut: a drum hit's own velocity, in % by tens: a lane like the chances' (T_PROB, index 1), MOT_NONE = the
 * usual one (100 on an accented step) */
static int vel_usual(const pattern_t *pt, int k, int s)
{
    if (k >= PART_303A && k < PART_303A + NBASS)          /* a line's note */
        return pt->bass[k - PART_303A].step[s].flags & BS_ACCENT ? 100 : 70;
    return sm_get(pt->drum[k].accent, s) ? 100 : (seq.accent_q7 * 100 / 127 + 5) / 10 * 10;
}
static int vel_get(int pat, int k, int v, int s)
{
    int l = motion_find(proj.arr.lane, pat, k, T_PROB, k << 4 | v, 1);
    return l >= 0 && proj.arr.lane[l].val[s] != MOT_NONE ? proj.arr.lane[l].val[s] : vel_usual(&proj.pat[pat], k, s);
}
static void vel_set(int pat, int k, int v, int s, int pct)   /* pct 0: the usual one */
{
    int l = motion_find(proj.arr.lane, pat, k, T_PROB, k << 4 | v, 1), j, any = 0;
    if (pct == vel_usual(&proj.pat[pat], k, s))
        pct = 0;
    if (l < 0 && (!pct || (l = motion_alloc(proj.arr.lane, pat, k, T_PROB, k << 4 | v, 1)) < 0)) {
        if (pct)
            warn("MOTION FULL", 0);
        return;
    }
    proj.arr.lane[l].val[s] = (uint8_t)(pct ? pct : MOT_NONE);
    for (j = 0; j < NSTEPS; j++)
        any |= proj.arr.lane[l].val[j] != MOT_NONE;
    if (!any)
        motion_clear(proj.arr.lane, l);
}
/* the same for a note of BASS, KEYS or LEAD, wherever its line is */
static int bp_pat(const bpart_t *bp) { return (int)(((const uint8_t *)bp - (const uint8_t *)proj.pat) / (int)sizeof(pattern_t)); }
static void note_vel_set(int b, bpart_t *bp, int s, int pct)
{
    vel_set(bp_pat(bp), PART_303A + b, 0, s, pct);
}
static int note_vel(int b, const bpart_t *bp, int s)      /* as engine_bass_on() takes it */
{
    return vel_get(bp_pat(bp), PART_303A + b, 0, s);
}
/* SEQ on the drums, its first page: a cursor. KNOB 1 goes to a step, 2 picks the sound, 3 moves the hit, 4 is its
 * velocity: up from OFF puts one there, all the way down takes it off */
static void hit_turn(int knob, int e)
{
    int k = ui.part, len = cur_pat()->drum[k].len, v = ui.sel[k], pat = seq.ppat[k], s, n, t;
    uint32_t *bits;
    len = len ? len : 16;
    s = cur_step >= len ? len - 1 : cur_step;
    e = knob ? (e > 0 ? 1 : -1) : e;
    if (knob == 0) {
        n = s + e;
        if (!seq.playing && in_chain(pat)) {
            if (n >= len && pat < chain_hi()) {
                goto_pattern(pat + 1);
                n = 0;
            } else if (n < 0 && pat > chain_lo()) {
                goto_pattern(pat - 1);
                n = len - 1;
            }
        }
        s = n < 0 ? 0 : n >= len ? len - 1 : n;
    } else if (knob == 1) {
        v += e;
        ui.sel[k] = (uint8_t)(v < 0 ? 0 : v >= NDRUM ? NDRUM - 1 : v);
        if (!seq.playing)
            engine_drum(k, ui.sel[k], (float)seq.accent_q7 / 127.0f);
        refresh_list();
    } else {
        bits = cur_pat()->drum[k].hit[v];
        if (knob == 2) {
            for (t = s + e; t >= 0 && t < len && sm_get(bits, t); t += e)
                ;
            if (sm_get(bits, s) && t >= 0 && t < len) {   /* to the next free step; its velocity goes along */
                n = vel_get(pat, k, v, s);
                vel_set(pat, k, v, s, 0);
                sm_flip(bits, s);
                sm_flip(bits, t);
                vel_set(pat, k, v, t, n);
                s = t;
            }
        } else {
            n = sm_get(bits, s) ? vel_get(pat, k, v, s) + 10 * e : e > 0 ? vel_usual(cur_pat(), k, s) : 0;
            n = n > 100 ? 100 : n;
            if ((n > 0) != (sm_get(bits, s) != 0))
                sm_flip(bits, s);
            vel_set(pat, k, v, s, n > 0 ? n : 0);
            if (n > 0 && !seq.playing)
                engine_drum(k, v, (float)n * 0.01f);
        }
        mark_dirty();
    }
    cur_step = (uint8_t)s;
    ui.spage = (uint8_t)(s / 16);
}

static void drum_step(int white, int down)
{
    int k = ui.part, s = ui.spage * 16 + white;
    dpart_t *d = &cur_pat()->drum[k];
    uint32_t *bits = d->hit[ui.sel[k]];
    if (s >= NSTEPS)
        return;
    if (!down) {
        if (ui.hold_step == s) {
            if (!ui.hold_created && !ui.hold_used && key_tap_ms < STEP_TAP_MS) {
                vel_set(seq.ppat[k], k, ui.sel[k], s, 0);
                sm_flip(bits, s);
                mark_dirty();
                sp_step(s, 0);
            }
            if (ui.hold_used)
                lock_release();
            ui.hold_step = -1;
        }
        return;
    }
    if (ui.btn & (1u << B_ENV)) {
        sm_flip(d->accent, s);
        for (k = 0; k < NDRUM; k++)                   /* its hits: accented or not, no velocity of their own */
            vel_set(seq.ppat[ui.part], ui.part, k, s, 0);
        ui.btn_used |= 1u << B_ENV;
        mark_dirty();
        sp_step(s, 1);
        return;
    }
    if (hits_page() && s < d->len)
        cur_step = (uint8_t)s;                         /* the cursor comes along */
    ui.hold_step = (int8_t)s;
    ui.hold_used = 0;
    ui.hold_created = !sm_get(bits, s);
    if (ui.hold_created) {
        sm_flip(bits, s);
        mark_dirty();
        sp_step(s, 0);
    }
}

static int kbd_note(int k) { return 41 + k + 12 * ui.oct; }

static void dub_clear(pattern_t *pt, int s);
/* what to write for a note that was played n: the line's TRANSP moves it back to n when it plays */
static int rec_pitch(const bpart_t *bp, int n)
{
    n -= bp->transpose - 24;
    return n < 0 ? 0 : n > 127 ? 127 : n;
}
static void bass_write(int b, int note, int gate)
{
    bpart_t *bp = &cur_pat()->bass[b];
    int len = bp->len ? bp->len : 16, w = ui.wpos[b] % len;
    uint8_t f = (uint8_t)gate;                        /* (MIDI in: with its accent) */
    if ((gate & BS_GATE_MASK) == G_NOTE) {
        if (ui.btn & (1u << B_ENV)) {
            f |= BS_ACCENT;
            ui.btn_used |= 1u << B_ENV;
        }
        if (ui.btn & (1u << B_LFO)) {
            f |= BS_SLIDE;
            ui.btn_used |= 1u << B_LFO;
        }
        bp->step[w].note = (uint8_t)rec_pitch(bp, note);
    }
    bp->step[w].flags = f;
    note_vel_set(b, bp, w, 0);
    if (b == 1)
        dub_clear(cur_pat(), w);
    ui.wpos[b] = (uint8_t)((w + 1) % len);
    mark_dirty();
}

/* live recording (REC, playing): the note a key holds lasts as long as the key, as ties on the steps
 * the playhead reaches while it is down; a key played while another is held slides into it (the
 * held note's last step slides, as on SEQ). Stopped, a key played over another slides from the
 * step written before it. */
static struct {
    bpart_t *bp;                                      /* the line being written (none: 0) */
    uint8_t first, last;                              /* the note's step, its last tie so far */
    uint8_t wait;                                     /* its step is still to come */
    uint8_t midi;                                     /* held from MIDI: this note + 1; 0: by a key */
    uint8_t shown;                                    /* the step of the last one, for the screen */
} kbd_rec[NBASS];

static void kbd_rec_end(int b)
{
    bpart_t *bp = kbd_rec[b].bp;
    int len, s;
    if (!bp)
        return;
    len = bp->len ? bp->len : 16;                     /* the old ties after the new end: rests */
    for (s = (kbd_rec[b].last + 1) % len; s != kbd_rec[b].first && bstep_gate(&bp->step[s]) == G_TIE;
         s = (s + 1) % len)
        bp->step[s].flags = G_REST;
    kbd_rec[b].bp = 0;
}

static void kbd_rec_drop(void)
{
    int b;
    for (b = 0; b < NBASS; b++)
        kbd_rec[b].bp = 0;
}

static int keys_dub(pattern_t *pt, int s, int n);
static void bass_rec(int b, bpart_t *bp, int s, int n, int acc, int legato, int midi);
static uint8_t count_held;                             /* bit b: line b's key went down in the count-in and is still down */
static void count_tick(int b)                          /* it is written on step 1 once the take starts */
{
    uint8_t m = (uint8_t)(1u << b);
    if (!ui.rec || !kbd_held_note[b])
        count_held &= (uint8_t)~m;
    else if (engine_count()) {
        if (!kbd_rec[b].bp)
            count_held |= m;
    } else if ((count_held & m) && seq.playing) {
        pattern_t *pt = pat_of(PART_303A + b);
        count_held &= (uint8_t)~m;
        if (!kbd_rec[b].bp && !(b == 1 && keys_dub(pt, from_bar * 16, kbd_held_note[b]))) {
            if (b == 1)
                dub_clear(pt, from_bar * 16);
            bass_rec(b, &pt->bass[b], from_bar * 16, kbd_held_note[b], 0, 0, 0);
        }
    }
}
static void kbd_rec_tick(void)                         /* each pass of the main loop */
{
    int b;
    for (b = 0; b < NBASS; b++) {
        bpart_t *bp;
        count_tick(b);
        bp = kbd_rec[b].bp;
        int s, len, held = kbd_rec[b].midi ? engine_midi_held(b) + 1 == kbd_rec[b].midi : kbd_held_note[b] != 0;
        if (!bp)
            continue;
        if (ui.rec && held && engine_count())
            continue;
        if (ui.rec && held && kbd_rec[b].wait && seq.playing && bp != &pat_of(PART_303A + b)->bass[b] &&
            in_chain(seq.ppat[PART_303A + b]))
            continue;                                 /* written into the next pattern: soon */
        if (ui.rec && held && seq.playing && !kbd_rec[b].wait && kbd_rec[b].last + 1 == bp->len &&
            bp != &pat_of(PART_303A + b)->bass[b] && in_chain(seq.ppat[PART_303A + b])) {
            pattern_t *np = pat_of(PART_303A + b);    /* held across the patterns: it goes on in the next, legato */
            bstep_t *to = &np->bass[b].step[0];
            if (!((b == 1 ? !(proj.set.rec_set & 8) : (int)(np - proj.pat) == chain_lo()) && bstep_gate(to) != G_REST)) {
                bp->step[bp->len - 1].flags |= BS_SLIDE;
                to->note = bp->step[kbd_rec[b].first].note;
                to->flags = G_NOTE;
                if (b == 1)
                    dub_clear(np, 0);
                kbd_rec[b].bp = &np->bass[b];
                kbd_rec[b].first = kbd_rec[b].last = 0;
                mark_dirty();
                continue;
            }
        }
        if (!ui.rec || (!seq.playing && !kbd_rec[b].wait) || !held || bp != &pat_of(PART_303A + b)->bass[b]) {
            kbd_rec_end(b);
            continue;
        }
        len = bp->len ? bp->len : 16;
        s = eng_step[TRK_BASS0 + b] % len;
        if (kbd_rec[b].wait) {                        /* written ahead of the playhead: its ties start there */
            if (!seq.playing || s != kbd_rec[b].first)   /* (REC starting the take: the step reads 1 before it runs) */
                continue;
            kbd_rec[b].wait = 0;
        }
        if (s == kbd_rec[b].first && kbd_rec[b].last != s && kbd_rec[b].last == (s + len - 1) % len) {
            kbd_rec[b].bp = 0;                        /* held round the whole line: all of it, it stays */
            continue;
        }
        if (s == kbd_rec[b].last || s == kbd_rec[b].first)
            continue;
        if (s < kbd_rec[b].first && bstep_gate(&bp->step[s]) != G_REST) {   /* round the end of the line: its first note stays */
            kbd_rec[b].bp = 0;
            continue;
        }
        if (b == 1 && !(proj.set.rec_set & 8) && bstep_gate(&bp->step[s]) != G_REST) {   /* OVERDUB: a chord is there already */
            kbd_rec[b].bp = 0;
            continue;
        }
        bp->step[s].flags = G_TIE;
        kbd_rec[b].last = (uint8_t)s;
        mark_dirty();
    }
}

static int note_fold(int n) { while (n < 36) n += 12; while (n > 98) n -= 12; return n; }
/* OVERDUB: a note played into KEYS where a chord already is joins it. A step inside a held chord strikes it again with
 * the note in, without a new attack (it slides). 1 = joined; 0 = the step is free: write it as ever */
static int keys_dub(pattern_t *pt, int s, int n)
{
    bpart_t *bp = &pt->bass[1];
    dpart_t *x = &pt->drum[1];
    int len = bp->len ? bp->len : 16, h = s % len, i, k;
    s = h;
    if ((proj.set.rec_set & 8) || bstep_gate(&bp->step[s]) == G_REST)
        return 0;
    for (k = 0; k < len && bstep_gate(&bp->step[h]) == G_TIE; k++)      /* where the chord started */
        h = (h + len - 1) % len;
    if (bstep_gate(&bp->step[h]) != G_NOTE)
        return 0;
    n = note_fold(rec_pitch(bp, n));
    if (bp->step[h].note == n || kdub_get(x, h, 0) == n || kdub_get(x, h, 1) == n)
        return 1;
    if (h != s) {
        bp->step[s].note = bp->step[h].note;
        bp->step[s].flags = G_NOTE;
        bp->step[(s + len - 1) % len].flags |= BS_SLIDE;
        for (i = 0; i < KDUB_N; i++)
            kdub_set(x, s, i, kdub_get(x, h, i));
    }
    i = !kdub_get(x, s, 0) ? 0 : !kdub_get(x, s, 1) ? 1 : -1;
    if (i < 0)
        warn("CHORD FULL: 3 NOTES", 0);
    else
        kdub_set(x, s, i, n);
    mark_dirty();
    return 1;
}

/* a note played into line bp of 303 b while the pattern plays, at step s; midi: the MIDI note + 1, 0 by a key */
static void bass_rec(int b, bpart_t *bp, int s, int n, int acc, int legato, int midi)
{
    int len = bp->len ? bp->len : 16, p;
    s %= len;
    p = (s + len - 1) % len;
    if (kbd_rec[b].bp == bp && kbd_rec[b].last == s && kbd_rec[b].first != s)
        kbd_rec[b].last = (uint8_t)p;                 /* (its tie on this step: this note's now) */
    if (legato && kbd_rec[b].bp == bp && kbd_rec[b].last == p)
        bp->step[p].flags |= BS_SLIDE;                /* the held note glides into this one */
    kbd_rec_end(b);
    bp->step[s].note = (uint8_t)rec_pitch(bp, n);
    bp->step[s].flags = (uint8_t)(G_NOTE | (acc == 1 || acc == 100 ? BS_ACCENT : 0));
    note_vel_set(b, bp, s, acc > 1 ? acc : 0);
    kbd_rec[b].bp = bp;
    kbd_rec[b].first = kbd_rec[b].last = kbd_rec[b].shown = (uint8_t)s;
    kbd_rec[b].wait = 0;
    kbd_rec[b].midi = (uint8_t)midi;
    mark_dirty();
}

/* a note played while stopped: the next step of the 303 on screen */
static void bass_rec_step(int b, int n, int acc, int legato)
{
    bpart_t *bp = &cur_pat()->bass[b];
    int len = bp->len ? bp->len : 16, p = (ui.wpos[b] % len + len - 1) % len;
    if (legato && bstep_gate(&bp->step[p]) != G_REST)
        bp->step[p].flags |= BS_SLIDE;                /* the step written before slides into this one */
    len = ui.wpos[b] % len;
    bass_write(b, n, G_NOTE | (acc == 1 || acc == 100 ? BS_ACCENT : 0));
    note_vel_set(b, bp, len, acc > 1 ? acc : 0);
}

/* the notes that came in over MIDI, with REC on: recorded as the keys are (the engine has played them). Every
 * part on its own channel, whatever part is on screen; stopped, only the 303 on screen, step by step. On
 * SONG, REC writes the song: the patterns are left alone. The break has no notes to record. A drum's velocity is only
 * its level, so it writes no accent (that would raise the whole step); ENV held does, as with the keys */
static void note_in_drain(void)
{
    uint32_t e;
    while (engine_note_take(&e)) {
        int part = NI_PART(e), n = NI_NOTE(e), s = NI_STEP(e), acc = VEL_PCT((int)NI_VEL(e)), gl = part == PART_LEAD ? proj.sound.v[T_303][5][KFX_GLIDE] : part == PART_303A ? proj.sound.v[T_303][0][BASS_GLIDE] : 0;
        pattern_t *pt = &proj.pat[NI_PAT(e)];
        if (!ui.rec || ui.view == V_SONG || perf_testing())
            continue;
        if (part != ui.part)                          /* PocketBrut: only the instrument on screen is ever written */
            continue;
        undo_note();
        ui.act_t = plat_ms();                         /* (stopped: an undo step once it is quiet) */
        if (part < NKIT) {
            if (!NI_PLAYING(e) || !seq.playing)
                continue;
            sm_set(pt->drum[part].hit[n], s);
            vel_set(NI_PAT(e), part, n, s, VEL_PCT((int)NI_VEL(e)));   /* as hard as it was played */
            if (ui.btn & (1u << B_ENV)) {
                sm_set(pt->drum[part].accent, s);
                vel_set(NI_PAT(e), part, n, s, 0);
                ui.btn_used |= 1u << B_ENV;
            }
            mark_dirty();
        } else {
            int b = part - PART_303A, held = n;
            while (n < 12)                            /* (the notes a step can have) */
                n += 12;
            while (n > 108)
                n -= 12;
            if (b == 1 && NI_PLAYING(e) && seq.playing && keys_dub(pt, s, n))
                continue;
            if (NI_PLAYING(e) && seq.playing)
                bass_rec(b, &pt->bass[b], s, n, acc, NI_LEGATO(e) && gl, held + 1);
            else if (!seq.playing && ui.part == part)
                bass_rec_step(b, n, acc, NI_LEGATO(e) && gl);
        }
    }
}

static void remind_key(int n);
/* PocketBrut: the keys held on BASS and LEAD, in the order they went down: let go of the last, the one before is back */
static uint8_t kbd_stack[8], stack_note[8], n_held;
static void held_drop(int key)
{
    int i, n = 0, was = n_held, note = 0;
    for (i = 0; i < n_held; i++)
        if (kbd_stack[i] != key) {
            stack_note[n] = stack_note[i];
            kbd_stack[n++] = kbd_stack[i];
        } else
            note = stack_note[i];                     /* (by its note then: OCT may have moved since) */
    n_held = (uint8_t)n;
    if (n != was && (ui.part == PART_LEAD || ui.part == PART_303B))
        engine_lead_held(ui.part == PART_303B, note, 0);
}
static void bass_kbd(int key, int down)
{
    int b = bidx(), n = kbd_note(key), legato = kbd_held_note[b] != 0 && (b == 2 ? proj.sound.v[T_303][5][KFX_GLIDE] : b ? 0 : proj.sound.v[T_303][0][BASS_GLIDE]) != 0, acc = (ui.btn & (1u << B_ENV)) != 0;
    if (down) {
        held_drop(key);
        if ((b != 1 || (!ui.rec && proj.sound.v[T_303][1][LEAD_ARP])) && n_held < sizeof kbd_stack) {   /* (KEYS: for its ARP) */
            stack_note[n_held] = (uint8_t)n;
            kbd_stack[n_held++] = (uint8_t)key;
        }
        if (!ui.rec && (b == 2 || (b == 1 && proj.sound.v[T_303][1][LEAD_ARP])))                        /* (REC: the line holds one note a step: that is what is heard) */
            engine_lead_held(b == 1, n, 1);
        engine_bass_on(b, n, acc, legato);
        remind_key(n);
        if (!ui.rec) {                                 /* PocketBrut: the name of the note, for keys that bear none */
            char t[8];
            put_note(t, n);
            say(t, 0);
        }
        kbd_held_note[b] = (uint8_t)n;
        kbd_held_key[b] = (uint8_t)key;
        if (ui.rec)
            undo_note();
        if (ui.rec && engine_count()) {                /* the count: playing along; just before the start, step 1 */
            int s0 = from_bar * 16;
            if (engine_count_near() && !(b == 1 && keys_dub(cur_pat(), s0, n))) {
                if (b == 1)
                    dub_clear(cur_pat(), s0);
                engine_rec_skip(TRK_BASS0 + b, 0, s0);
                bass_rec(b, &cur_pat()->bass[b], s0, n, acc, 0, 0);
                kbd_rec[b].wait = 1;
            }
        } else if (ui.rec && !seq.playing && !seq.ext) {   /* PocketBrut: REC armed, the first key starts the take, on step 1 */
            int s0;
            play_from();
            s0 = from_bar * 16;
            if (!(b == 1 && keys_dub(cur_pat(), s0, n))) {
                if (b == 1)
                    dub_clear(cur_pat(), s0);
                engine_rec_skip(TRK_BASS0 + b, 0, s0);
                bass_rec(b, &cur_pat()->bass[b], s0, n, acc, 0, 0);
                kbd_rec[b].wait = 1;
            }
            seq_start(&seq);
        } else if (ui.rec && !seq.playing)
            bass_rec_step(b, n, acc, legato);
        else if (ui.rec)
        {
            int ahead, s = rec_step(TRK_BASS0 + b, 0, &ahead);
            pattern_t *pt = rec_pat(s, ahead);
            if (b == 1 && keys_dub(pt, s, n)) {
                engine_rec_skip(TRK_BASS0 + b, 0, -1);
                kbd_rec_end(b);
            } else {
                if (b == 1)
                    dub_clear(pt, s % NSTEPS);
                bass_rec(b, &pt->bass[b], s, n, acc, legato && b != 1, 0);
                kbd_rec[b].wait = (uint8_t)ahead;
            }
        }
    } else if (kbd_held_note[b] && kbd_held_key[b] == key && n_held && !(ui.rec && !seq.playing)) {
        bass_kbd(kbd_stack[n_held - 1], 1);           /* the key still held under it is back */
    } else if (kbd_held_note[b] && kbd_held_key[b] == key) {   /* (by its key: OCT may have moved since) */
        engine_bass_off(b);
        kbd_held_note[b] = 0;
        if (!kbd_rec[b].midi) {
            int ahead, len = kbd_rec[b].bp && kbd_rec[b].bp->len ? kbd_rec[b].bp->len : 16, l = kbd_rec[b].last;
            engine_rec_step(TRK_BASS0 + b, 1, &ahead);
            if (kbd_rec[b].bp && seq.playing && !kbd_rec[b].wait && l != kbd_rec[b].first && !ahead &&
                eng_step[TRK_BASS0 + b] == l && bstep_gate(&kbd_rec[b].bp->step[l]) == G_TIE) {
                kbd_rec[b].bp->step[l].flags = G_REST;     /* let go just after a step came: it ended there */
                kbd_rec[b].last = (uint8_t)((l + len - 1) % len);
            }
            kbd_rec_end(b);
        }
    }
}

/* how many steps the note at step s lasts: itself and the TIEs after it */
static int bass_note_len(const bpart_t *bp, int s)
{
    int len = bp->len ? bp->len : 16, n = 1;
    while (n < len && bstep_gate(&bp->step[(s + n) % len]) == G_TIE)
        n++;
    return n;
}

/* a step held, another pressed after it: the note lasts up to and including that one (TIEs in
 * between, the TIEs after it rests). Pressing its current last step again: back to one step. Only
 * forward, within the pattern. */
static void bass_tie_to(bpart_t *bp, int from, int to)
{
    int len = bp->len ? bp->len : 16, s, n;
    if (to <= from || to >= len || bstep_gate(&bp->step[from]) == G_REST)
        return;
    n = bass_note_len(bp, from);
    if (from + n - 1 == to)                           /* already ends there: one step */
        to = from;
    for (s = from + 1; s <= to; s++)
        bp->step[s].flags = G_TIE;
    for (; s < len && bstep_gate(&bp->step[s]) == G_TIE; s++)
        bp->step[s].flags = G_REST;
    ui.step_edited = 1;                               /* (releasing the held step keeps it) */
    mark_dirty();
    {
        char t[16];
        put_i(put_s(t, "LENGTH "), bass_note_len(bp, from));
        say(t, 0);
    }
}

/* the held step's GATE knob walks REST, NOTE, a note 2, 3, ... steps long, TIE, and wraps.
 * State k: 0 REST, 1 NOTE, 2 and up a note k steps long, BASS_GS_TIE a tie. A length that would reach the
 * next note instead ties up to the step before it and sets SLIDE there, so it glides into that note
 * (the last length offered; a lower one clears that slide). Lengths stop at the pattern's end; TIE is
 * offered only after a step that sounds (a NOTE or a TIE) to tie to. */
#define BASS_GS_TIE 1000                              /* above any length */

/* steps from s to the next NOTE after it, or a large number when none is left in the pattern */
static int bass_next_note(const bpart_t *bp, int s)
{
    int len = bp->len ? bp->len : 16, d;
    for (d = 1; s + d < len; d++)
        if (bstep_gate(&bp->step[s + d]) == G_NOTE)
            return d;
    return 99;
}

/* the note at s, a NOTE, slides into the next note at its tail's end */
static int bass_slides_on(const bpart_t *bp, int s)
{
    int n = bass_note_len(bp, s);
    return bass_next_note(bp, s) == n && (bp->step[s + n - 1].flags & BS_SLIDE);
}

/* the states step s may take, in knob order; returns how many */
static int bass_gate_states(const bpart_t *bp, int s, int *k)
{
    int len = bp->len ? bp->len : 16, m = 0, n, d = bass_next_note(bp, s);
    k[m++] = 0;
    k[m++] = 1;
    for (n = 2; n <= d + 1 && (n <= d ? s + n - 1 < len : 1); n++)
        k[m++] = n;                                   /* n == d + 1: the slide into the next note */
    if (s > 0 && bstep_gate(&bp->step[s - 1]) != G_REST)
        k[m++] = BASS_GS_TIE;
    return m;
}

static int bass_gate_state(const bpart_t *bp, int s)
{
    int g = bstep_gate(&bp->step[s]);
    if (g == G_TIE)
        return BASS_GS_TIE;
    if (g == G_REST)
        return 0;
    return bass_note_len(bp, s) + bass_slides_on(bp, s);
}

static void bass_set_gate_state(bpart_t *bp, int s, int k)
{
    int len = bp->len ? bp->len : 16, i, n = k >= 2 && k != BASS_GS_TIE ? k : 1, d;
    bstep_t *st = &bp->step[s];
    if (bstep_gate(st) == G_NOTE && bass_slides_on(bp, s))      /* its old slide into the next note */
        bp->step[s + bass_note_len(bp, s) - 1].flags &= (uint8_t)~BS_SLIDE;
    for (i = s + 1; i < len && bstep_gate(&bp->step[i]) == G_TIE; i++)   /* its old tail: rests */
        bp->step[i].flags = G_REST;
    if (k == 0 || k == BASS_GS_TIE)
        note_vel_set((int)(bp - proj.pat[bp_pat(bp)].bass), bp, s, 0);
    st->flags = (uint8_t)((st->flags & ~BS_GATE_MASK) | (k == BASS_GS_TIE ? G_TIE : k == 0 ? G_REST : G_NOTE));
    d = bass_next_note(bp, s);
    for (i = 1; i < n && i < d && s + i < len; i++)
        bp->step[s + i].flags = G_TIE;
    if (n > d)                                        /* reaches the next note: glide into it */
        bp->step[s + d - 1].flags |= BS_SLIDE;
}

/* the GATE knob turned by e on step s */
static void bass_gate_turn(bpart_t *bp, int s, int e)
{
    int k[NSTEPS + 3], m =bass_gate_states(bp, s, k), cur = bass_gate_state(bp, s), j = 0, i;
    for (i = 0; i < m; i++)                           /* its place in the list, or the last one below it */
        if (k[i] <= cur)
            j = i;
    bass_set_gate_state(bp, s, k[(j + (e > 0 ? 1 : m - 1)) % m]);
}

/* an edit sounds as the drum keys do (KEY SOUND): while stopped or recording, or always */
static int key_sounds(void) { return proj.set.keysound || !seq.playing || ui.rec; }
static void dub_clear(pattern_t *pt, int s) { kdub_set(&pt->drum[1], s, 0, 0); kdub_set(&pt->drum[1], s, 1, 0); }
/* PocketBrut: SEQ (BASS, KEYS, LEAD): a cursor on the line, no key to hold. KNOB 1 STEP walks it, KNOB 2 NOTE tunes the note there
 * (an empty step gets one), KNOB 3 MOVE carries it to the next free place, KNOB 4 LENGTH: off, 1, 2 ... */
static int notes_page(void) { return line_view() && is_303() && ui.overlay == O_NONE && pg.title[cur_page()][0] == 'N'; }
static int hits_page(void) { return ui.view == V_SEQ && is_drum() && ui.overlay == O_NONE && pg.title[cur_page()][0] == 'H'; }
static int cur_head(const bpart_t *bp)                /* the note the cursor is on, from any of its steps */
{
    int s = cur_step, len = bp->len ? bp->len : 16;
    if (s >= len)
        s = cur_step = (uint8_t)(len - 1);
    while (s > 0 && bstep_gate(&bp->step[s]) == G_TIE)
        s--;
    return bstep_gate(&bp->step[s]) == G_NOTE ? s : cur_step;
}
static void cur_note_on(bpart_t *bp, int s)           /* an empty step: a note, as high as the one before it */
{
    int len = bp->len ? bp->len : 16, i;
    if (bstep_gate(&bp->step[s]) == G_NOTE)
        return;
    for (i = 1; i < len; i++)
        if (bstep_gate(&bp->step[(s + len - i) % len]) == G_NOTE) {
            bp->step[s].note = bp->step[(s + len - i) % len].note;
            break;
        }
    if (bidx() == 1)
        dub_clear(cur_pat(), s);
    bp->step[s].flags = G_NOTE;
    note_vel_set(bidx(), bp, s, 0);
}
static void cur_turn(int knob, int e)
{
    int b = bidx(), len, s, n, i, t;
    bpart_t *bp = &cur_pat()->bass[b];
    len = bp->len ? bp->len : 16;
    s = cur_head(bp);
    if (knob == 0) {
        n = cur_step + e;
        if (!seq.playing && in_chain(seq.ppat[ui.part])) {
            int q = seq.ppat[ui.part];
            if (n >= len && q < chain_hi()) {
                goto_pattern(q + 1);
                n = 0;
            } else if (n < 0 && q > chain_lo()) {
                goto_pattern(q - 1);
                n = len - 1;
            }
            bp = &cur_pat()->bass[b];
        }
        cur_step = (uint8_t)(n < 0 ? 0 : n >= len ? len - 1 : n);
        s = cur_head(bp);
    } else if (knob == 1) {
        if (bstep_gate(&bp->step[s]) != G_NOTE)
            cur_note_on(bp, s);                       /* (the first detent only puts it there) */
        else {
            n = bp->step[s].note + e;
            bp->step[s].note = (uint8_t)(n < 12 ? 12 : n > 108 ? 108 : n);
            for (i = 0; i < KDUB_N && b == 1; i++)    /* KEYS: what was played over it goes along */
                if ((t = kdub_get(&cur_pat()->drum[1], s, i)) != 0)
                    kdub_set(&cur_pat()->drum[1], s, i, t + e < 36 ? 36 : t + e > 98 ? 98 : t + e);
        }
    } else if (knob == 2) {
        bstep_t a = bp->step[s];
        int dub[KDUB_N] = {0}, vel;
        if (bstep_gate(&a) != G_NOTE)
            return;
        vel = note_vel(b, bp, s);
        note_vel_set(b, bp, s, 0);
        n = bass_note_len(bp, s);
        if (s + n > len)
            n = len - s;
        for (i = 0; i < KDUB_N && b == 1; i++)
            dub[i] = kdub_get(&cur_pat()->drum[1], s, i);
        if (b == 1)
            dub_clear(cur_pat(), s);
        for (i = 0; i < n; i++)
            bp->step[s + i].flags = G_REST;
        for (t = s + (e > 0 ? 1 : -1); t >= 0 && t + n <= len; t += e > 0 ? 1 : -1) {
            for (i = 0; i < n && bstep_gate(&bp->step[t + i]) == G_REST; i++)
                ;
            if (i == n)
                break;
        }
        if (t < 0 || t + n > len)
            t = s;                                    /* no room that way: it stays */
        bp->step[t] = a;
        note_vel_set(b, bp, t, vel);
        for (i = 0; i < KDUB_N && b == 1; i++)
            kdub_set(&cur_pat()->drum[1], t, i, dub[i]);
        for (i = 1; i < n; i++)
            bp->step[t + i].flags = G_TIE;
        s = t;
        cur_step = (uint8_t)t;
    } else {
        if (bstep_gate(&bp->step[s]) != G_NOTE) {
            if (e > 0)
                cur_note_on(bp, s);
        } else {
            n = bass_note_len(bp, s) + (e > 0 ? 1 : -1);
            cur_step = (uint8_t)s;
            if (n == 0) {
                note_vel_set(b, bp, s, 0);
                bp->step[s].flags = G_REST;
                if (b == 1)
                    dub_clear(cur_pat(), s);
            }
            else if (e > 0 && s + n <= len && bstep_gate(&bp->step[s + n - 1]) == G_REST)
                bp->step[s + n - 1].flags = G_TIE;
            else if (e < 0 && s + n < len)
                bp->step[s + n].flags = G_REST;
        }
    }
    ui.spage = (uint8_t)(cur_step / 16);
    if (knob)
        mark_dirty();
    if (knob < 2 && bstep_gate(&bp->step[s]) == G_NOTE && key_sounds()) {    /* stopped: hear it */
        engine_bass_on(b, bp->step[s].note + bp->transpose - 24, note_vel(b, bp, s), 0);
        step_heard = (uint8_t)(b + 1);
        heard_until = plat_ms() + 180u;
    }
}
static void bass_step_key(int white, int down)
{
    int b = bidx(), s = ui.spage * 16 + white;
    bpart_t *bp = &cur_pat()->bass[b];
    if (s >= NSTEPS)
        return;
    if (down)
        cur_step = (uint8_t)s;                        /* (the cursor goes where the finger does) */
    heard_until = 0;
    if (down && ui.view == V_SEQ && ui.held_step >= 0 && ui.held_step != s) {   /* a later step: the note's length */
        bass_tie_to(bp, ui.held_step, s);
        return;
    }
    if (down) {                                       /* an empty step is on at once: hold it to edit it */
        ui.held_step = (int8_t)s;
        ui.step_edited = 0;
        ui.step_created = bstep_gate(&bp->step[s]) == G_REST;
        if (ui.step_created) {
            bp->step[s].flags = G_NOTE;
            if (b == 1)
                dub_clear(cur_pat(), s);
            note_vel_set(b, bp, s, 0);
            mark_dirty();
            sp_step(s, 0);
        }
        ui.step_preview = key_sounds();               /* as the drum keys */
        if (ui.step_preview) {
            engine_bass_on(b, bp->step[s].note + bp->transpose - 24, note_vel(b, bp, s), 0);
            step_heard = (uint8_t)(b + 1);
        }
    } else if (ui.held_step == s) {
        if (!ui.step_created && !ui.step_edited && key_tap_ms < STEP_TAP_MS) {   /* a tap takes it off */
            bp->step[s].flags = G_REST;
            mark_dirty();
            sp_step(s, 0);
        }
        if (ui.step_preview) {
            engine_bass_off(b);
            step_heard = 0;
        }
        if (ui.step_edited && lock_step() >= 0)
            lock_release();
        ui.step_preview = 0;
        ui.held_step = -1;
    }
}

static int all_on(int w)                               /* every part plays pattern w */
{
    int p;
    for (p = 0; p < NPARTS; p++)
        if (seq.ppat[p] != w)
            return 0;
    return 1;
}

#define MUTE_MASK(p) seq_part_mask(p)                  /* (the sequencer's own: one list, not two) */
static int part_muted(int p) { return (seq.mute & MUTE_MASK(p)) == MUTE_MASK(p); }

static int perf_testing(void) { return perf.test >= 0 && perf.phase != 4; }

/* the held 303 step's note, moved by `by` semitones (KNOB 1: one; OCT: twelve); a rest or a tie
 * becomes a note of its own */
static void held_note_by(int by)
{
    bpart_t *bp = &cur_pat()->bass[bidx()];
    bstep_t *st = &bp->step[ui.held_step];
    int n = held_note_of(bp, ui.held_step) + by;
    st->note = (uint8_t)(n < 12 ? 12 : n > 108 ? 108 : n);
    if (bstep_gate(st) != G_NOTE)
        st->flags = (uint8_t)((st->flags & ~BS_GATE_MASK) | G_NOTE);
    ui.step_edited = 1;
    mark_dirty();
    if (key_sounds()) {                                /* as the drum keys: playing, the line is heard */
        engine_bass_on(bidx(), st->note + bp->transpose - 24, 0, 1);
        step_heard = (uint8_t)(bidx() + 1);
        ui.step_preview = 1;
    }
}

static void mute_part(int p)                         /* a whole part on / off (HOME, MIX's PARTS) */
{
    seq.mute = part_muted(p) ? seq.mute & ~MUTE_MASK(p) : seq.mute | MUTE_MASK(p);
    if (seq.song_rec && seq.playing && seq.song_pos < song()->len) {   /* song recording: this bar too */
        song_bar_t *b = &song()->bar[seq.song_pos];
        b->mute = (uint8_t)(part_muted(p) ? b->mute | 1u << p : b->mute & ~(1u << p));
    }
    say(part_muted(p) ? "MUTED " : "UNMUTED ", PART_N[p]);
}
static int track_muted(int km, int v) { return (int)(seq.vmute >> (km * NDRUM + v) & 1u); }
static void mute_track(int km, int v)                /* one drum track on / off */
{
    seq.vmute ^= 1u << (km * NDRUM + v);
    say(track_muted(km, v) ? "MUTED " : "UNMUTED ", engine_voice_name(km ? T_808 : T_909, v));
}

static void pre_set(int t, int v, int i, int val)
{
    proj.sound.v[t][v][i] = (uint8_t)val;
    engine_set(t, v, i, val);
}

/* go to a part, from anywhere: its sound. What a finger holds on the part before is let go */
static void leave_part(void)
{
    int b;
    if (n_held) {
        n_held = 0;
        engine_lead_held(0, 0, 0);
        engine_lead_held(1, 0, 0);
    }
    for (b = 0; b < NBASS; b++)
        if (kbd_held_note[b]) {
            engine_bass_off(b);
            kbd_held_note[b] = 0;
            if (!kbd_rec[b].midi)
                kbd_rec_end(b);
        }
}
/* PocketBrut: no finger on the keys, no note held, whatever took the release (a question on screen, another view) */
static void keys_let_go(void)
{
    if (ui.keys)
        return;
    leave_part();
    if (step_heard && (!heard_until || (int32_t)(plat_ms() - heard_until) >= 0)) {
        heard_until = 0;
        engine_bass_off(step_heard - 1);
        step_heard = 0;
    }
}
static void goto_part(int p)
{
    leave_part();
    ui.part = (uint8_t)p;
    ui.mixsel = (uint8_t)p;
    ui.outline_ok = 0;
    ui.sec = SEC_SOUND;
    set_view(V_PART);
    *page_of(V_PART) = 0;
    say(PART_N[p], 0);
}

/* BUILD or STUTTER turned since HOME went down: its keys play on, they pick no pattern and mute nothing (played over a BUILD, the
 * LEAD went to an empty pattern: the drums, the bass, all of it gone) */
static uint8_t home_gest;

static void key_event(int k, int down)
{
    key_tap_ms = plat_key_tap_ms(k);
    const int gest = home_gest && (ui.btn & (1u << B_HOME)) && is_303(), home = !gest && (ui.btn & (1u << B_HOME));
    int w = KEY_WHITE[k], bl = KEY_BLACK[k], wp = w >= 0 ? ui.pbank * 16 + w : -1;   /* wp: a white key's pattern */
    if (!down)
        held_drop(k);
    if (!down && is_303() && kbd_held_note[bidx()] && kbd_held_key[bidx()] == k) {
        bass_kbd(k, 0);                                /* it was playing: it ends, whatever the screen or HOME are now */
        return;
    }
    if (!down && w >= 0 && ui.chain_first == wp)
        ui.chain_first = -1;
    if (ui.overlay == O_ASK || ui.view == V_PERF || perf_testing())
        return;
    if (down && w >= 0 && (ui.btn & (1u << B_SAVE))) {     /* SAVE held + white key: paste the pattern here */
        ui.btn_used |= 1u << B_SAVE;
        if (all_on(wp))
            return;
        if (pattern_used(&proj.pat[wp])) {
            char t[24];
            put_s(put_i(put_s(t, "PASTE OVER P"), wp + 1), "?");
            ask(ACT_COPY, wp, t, "IT HAS NOTES");
        } else
            run_action(ACT_COPY, wp);
        return;
    }
    /* PocketBrut: two gestures, the same on every screen. HOME held + black 1-5: that part's mute. HOME
     * tapped, then black 1-5: that part */
    if (bl >= 0 && home && drum_mix_page() < 0) {
        ui.btn_used |= 1u << B_HOME;
        if (down && bl < NVIS)
            mute_part(VIS[bl]);
        return;
    }
    if (gest) {                                        /* the hand on the knob holds HOME: the other goes on playing */
        bass_kbd(k, down);
        return;
    }
    if (bl >= 0 && ui.view == V_HOME) {
        if (down && bl < NVIS)
            goto_part(VIS[bl]);
        return;
    }
    if (ui.view == V_SONG && !home) {   /* SONG: white = the bar's pattern, black = its mutes */
        int k = ui.song_sel;
        if (!down || k >= NSONG || (w < 0 && bl >= NVIS))
            return;
        song_fill(k);
        if (w >= 0) {
            int p;
            for (p = 0; p < NPARTS; p++)
                song()->bar[k].pat[p] = (uint8_t)wp;
            if (k + 1 < NSONG)
                ui.song_sel = (uint8_t)(k + 1);
        } else {
            song()->bar[k].mute ^= (uint8_t)(1u << VIS[bl]);
        }
        mark_dirty();
        return;
    }
    if (w >= 0 && (ui.view == V_HOME || ui.view == V_GLO) && !home && is_drum())
        return;                                        /* (no drum steps from a screen that does not show them) */
    /* PocketBrut: HOME held, on every screen. (On HOME a white key alone went to its pattern too: trying sounds there
     * with PRESETS sent you to an empty one. Now it plays the instrument) */
    if (w >= 0 && home) {
        if (home)
            ui.btn_used |= 1u << B_HOME;
        if (down) {
            if (ui.chain_first >= 0 && ui.chain_first != wp) {
                char t[16], *q = t;
                seq_chain(&seq, ui.chain_first, wp);
                q = put_i(q, (ui.chain_first < wp ? ui.chain_first : wp) + 1);
                *q++ = '-';
                put_i(q, (ui.chain_first < wp ? wp : ui.chain_first) + 1);
                say("CHAIN P", t);
            } else {
                static int8_t want = -1;               /* 0.9.27: playing, an empty one is asked twice: everything would stop */
                static uint32_t want_t;
                if (seq.playing && !pattern_used(&proj.pat[wp]) && pattern_used(&proj.pat[seq.ppat[PART_909]]) &&
                    (want != wp || plat_ms() - want_t > 2500u)) {
                    char t[24];
                    want = (int8_t)wp;
                    want_t = plat_ms();
                    put_s(put_i(put_s(t, "P"), wp + 1), " IS EMPTY:");
                    say(t, " AGAIN TO GO");
                    return;
                }
                want = -1;
                ui.chain_first = (int8_t)wp;
                seq_chain(&seq, 0, 0);
                proj.arr.song.rsv[1] = 0;
                seq_cue(&seq, wp);
                if (!pattern_used(&proj.pat[wp])) {    /* PocketBrut: nothing was lost, there is nothing there */
                    char t[16];
                    put_i(put_s(t, "P"), wp + 1);
                    say(t, " IS EMPTY");
                }
            }
        } else if (ui.chain_first == wp) {
            ui.chain_first = -1;
        }
        return;
    }
    if (bl >= 0 && home && (drum_mix_page() >= 0 || mix_parts())) {
        ui.btn_used |= 1u << B_HOME;                  /* MIX + HOME + black key: mute that channel */
        if (down && drum_mix_page() >= 0)
            mute_track(drum_mix_page(), bl);
        else if (down && bl < NPARTS)
            mute_part(bl);
        return;
    }
    if (bl >= 0 && mix_parts()) {   /* MIX's PARTS: black keys 1-5 pick the part */
        if (down && bl < NVIS) {
            ui.mixsel = VIS[bl];
            build_pages();
            refresh_list();
        }
        return;
    }
    if (bl >= 0 && drum_mix_page() >= 0) {            /* MIX, a drum machine's page: black keys pick the track */
        if (down) {
            int km = drum_mix_page();
            ui.sel[km] = (uint8_t)bl;
            if (proj.set.keysound || !seq.playing)
                engine_drum(km, bl, (float)seq.accent_q7 / 127.0f);
            build_pages();
            refresh_list();
        }
        return;
    }
    if (ui.view == V_HOME && bl >= 0) {
        if (down && bl < NPARTS)
            mute_part(bl);
        return;
    }
    if (ui.view == V_FX || (ui.view == V_MIX && (is_drum() || bl >= 0)))   /* MIX: the white keys play the instrument; else nothing (they used to */
        return;                                       /* play the part's steps or the break's slices) */
    if (is_drum() && bl >= 0 && home) {   /* HOME + black key: mute that track */
        ui.btn_used |= 1u << B_HOME;
        if (down)
            mute_track(ui.part, bl);
        return;
    }
    if (is_drum()) {
        if (bl >= 0)
            drum_key(bl, down);
        else if (w >= 0)
            drum_step(w, down);
    } else if (is_303()) {
        if (!down && kbd_held_note[bidx()] && kbd_held_key[bidx()] == k)
            bass_kbd(k, 0);                            /* (it was playing, whatever is held since) */
        else if (kbd_on())                             /* REC: the keys play and write notes; FREE PLAY: play */
            bass_kbd(k, down);
        else if (w >= 0) {
            ui.btn_used |= ui.btn & (1u << B_SEQ);
            bass_step_key(w, down);
        }
    } else {
        brkpart_t *bp = &cur_pat()->brk;
        if (bl >= 0 && bl < 8 && down && ui.brk_held >= 0) {     /* a step held + black 1-8: its own slice */
            int st = ui.brk_held;
            bp->slice[st] = (uint8_t)(bp->slice[st] == bl + 1 ? 0 : bl + 1);
            bp->steps |= 1u << st;
            ui.hold_used = 1;                          /* its release keeps the step */
            ui.brk_pinkeys |= (uint16_t)(1u << bl);
            mark_dirty();
            if (bp->slice[st]) {
                char t[24];
                put_i(put_s(put_i(put_s(t, "STEP "), st + 1), ": SLICE "), bl + 1);
                say(t, 0);
            } else
                say("STEP: THE GENERATOR'S SLICE", 0);
        } else if (bl >= 0 && !down && (ui.brk_pinkeys & (1u << bl))) {
            ui.brk_pinkeys &= (uint16_t)~(1u << bl);
        } else if (bl >= 0)
            engine_brk_live(bl, down);
        else if (w >= 0 && down) {                     /* as the drums: empty on at once, a tap takes it off */
            ui.brk_held = (int8_t)w;
            ui.hold_used = 0;
            ui.hold_created = !((bp->steps >> w) & 1u);
            if (ui.hold_created) {
                bp->steps |= 1u << w;
                mark_dirty();
            }
        } else if (w >= 0 && ui.brk_held == w) {
            if (!ui.hold_created && !ui.hold_used && key_tap_ms < STEP_TAP_MS) {
                bp->steps &= ~(1u << w);
                mark_dirty();
            }
            if (ui.hold_used)
                lock_release();
            ui.brk_held = -1;
        }
    }
}

static void list_move(int d)
{
    int s = ui.list_sel, step = d < 0 ? -1 : 1, t;
    for (; d; d -= step) {                             /* a row at a time, over the section headers */
        for (t = s + step; t >= 0 && t < ui.list_n && list_skip(t); t += step)
            ;
        if (t < 0 || t >= ui.list_n)
            break;
        s = t;
    }
    ui.list_sel = (uint8_t)s;
    if (ui.list_sel < ui.list_top)
        ui.list_top = ui.list_sel;
    if (ui.list_sel >= ui.list_top + 6)
        ui.list_top = (uint8_t)(ui.list_sel - 5);
}

static void list_enter(void)
{
    pref_t r = list_rows[ui.list_sel];
    if (r.kind != R_ACT)
        return;
    if (r.a == ACT_CLEAR_PAT) {
        char t[24];
        if (in_chain(seq.ppat[ui.part]))
            put_s(put_i(put_s(put_i(put_s(t, "CLEAR P"), chain_lo() + 1), " TO P"), chain_hi() + 1), "?");
        else
            put_s(t, "CLEAR THIS PATTERN?");
        ask(ACT_CLEAR_PAT, 0, t, "ALL THE INSTRUMENTS");
    }
    else if (r.a == ACT_RESET)
        ask(ACT_RESET, 0, "FACTORY RESET?", "SOUND, PATTERNS, SONG");
    else if (r.a == ACT_SONG_CLR)
        ask(ACT_SONG_CLR, 0, "CLEAR THE SONG?", 0);
    else
        run_action(r.a, 0);
}

static void close_overlay(void)
{
    if (ui.view == V_GLO) {
        ui.overlay = O_NONE;
        set_view(ui.prev_view == V_GLO ? V_PART : ui.prev_view);
        return;
    }
    ui.overlay = O_NONE;
}

static void button_tap(int b)
{
    if (perf_testing()) {                             /* the test owns the transport: HOME or PLAY stop it */
        if ((b == B_HOME || b == B_PLAY) && perf.phase != 3)
            perf_test_abort();
        return;
    }
    if (ui.overlay == O_ASK) {                        /* a question takes SEL or HOME only */
        if (b == B_SEL) {
            ui.overlay = O_NONE;
            run_action(ui.ask_act, ui.ask_arg);
        } else if (b == B_HOME) {
            ui.overlay = O_NONE;
            say("CANCELLED", 0);
        } else
            return;
        if (ui.view == V_GLO)
            ui.overlay = O_LIST;
        return;
    }
    switch (b) {
    case B_PLAY:
        if (ui.btn & (1u << B_HOME)) {               /* HOME + PLAY: redo */
            ui.btn_used |= 1u << B_HOME;
            do_undo(1);
            break;
        }
        if (engine_count()) {                          /* PLAY during the count: never mind */
            engine_count_in(0);
            seq.start_bar = 0;
            ui.rec = 0;
            say("STOPPED", 0);
        } else if (seq.playing) {                      /* (PocketBrut: STOP ends the recording too) */
            seq_stop(&seq);
            ui.rec = 0;
        } else {
            play_from();
            if (ui.rec && !seq.ext && !(proj.set.rec_set & 4))
                engine_count_in(1);
            else
                seq_start(&seq);
        }
        break;
    case B_REC:
        if (ui.btn & (1u << B_HOME)) {               /* HOME + REC: undo */
            ui.btn_used |= 1u << B_HOME;
            do_undo(0);
            break;
        }
        if (ui.btn & (1u << B_SAVE)) {               /* SAVE + REC: clear this part (asks) */
            char t[24];
            ui.btn_used |= 1u << B_SAVE;
            put_s(put_s(t, "CLEAR "), PART_N[ui.part]);
            ask(ACT_CLEAR_PART, ui.part, t, in_chain(seq.ppat[ui.part]) ? "IN ALL THE BARS?" : "IN THIS PATTERN?");
            break;
        }
        ui.rec = !ui.rec;
        if (ui.rec && is_303())
            ui.wpos[bidx()] = 0;
        say(ui.rec ? "RECORD ON: KEYS + KNOBS" : "RECORD OFF", 0);
        break;
    case B_HOME:                                      /* the pattern; again: the song (a list: back) */
        if (ui.overlay != O_NONE || ui.view == V_GLO)
            close_overlay();
        else {
            if (ui.view == V_HOME)
                *page_of(V_MIX) = 0;                  /* 0.9.28: always the four instruments' LEVELS, not the page left last */
            set_view(ui.view == V_HOME ? V_MIX : V_HOME);     /* the overview, the mixer (PocketBrut: the song is in GLO) */
        }
        break;
    case B_SEL:
        if (ui.overlay == O_LIST)
            list_enter();
        else
            open_list_of_pages();
        break;
    case B_EDIT:
    case B_ENV:
    case B_LFO:
    case B_FX: {                                      /* the part's own; again: that button's next page */
        int sec = b == B_ENV ? SEC_ENV : b == B_LFO ? SEC_LFO : b == B_FX ? SEC_FX : SEC_SOUND, q;
        if (cur_sec() == sec && ui.overlay == O_NONE) {
            q = cur_page() + 1;
            if (q >= pg.n || pg.sec[q] != sec)
                q = sec_first(sec);
        } else {
            set_view(V_PART);
            q = sec_first(sec);
        }
        if (q >= 0)
            ui.sec = (uint8_t)sec;
        if (q < 0)
            warn("NO ENVELOPE ON ", PART_N[ui.part]);
        else
            *page_of(V_PART) = (uint8_t)q;
        break;
    }
    case B_ARP:
        if (is_303()) {                                /* the LEAD's and KEYS' arpeggiator, the BASS' pulse: on or off */
            int v = ui.part == PART_LEAD ? 4 : ui.part == PART_303B ? 1 : 0, a = v ? (int)LEAD_ARP : (int)BASS_ARP, on = !proj.sound.v[T_303][v][a], q;
            pre_set(T_303, v, a, on);
            ui.sec = SEC_SOUND;
            set_view(V_PART);
            for (q = 0; q < pg.n; q++)
                if (pg.sec[q] == SEC_SOUND && pg.title[q][0] == 'A')
                    *page_of(V_PART) = (uint8_t)q;
            say(on ? "ARP ON" : "ARP OFF", 0);
            mark_dirty();
            break;
        }
        if (is_drum()) {                               /* PocketBrut */
            say("NO ARP ON THE DRUMS", 0);
            break;
        }
        break;
    case B_GLO:
        if (ui.view == V_GLO)
            close_overlay();
        else {
            set_view(V_GLO);
            open_global();
        }
        break;
    case B_SEQ:                                       /* the part's steps; again: the next page */
        if (ui.view == V_SEQ && ui.overlay == O_NONE)
            *page_of(V_SEQ) = (uint8_t)((cur_page() + 1) % pg.n);
        else
            set_view(V_SEQ);
        break;
    case B_SAVE: save_project(); break;
    case B_OCTUP:
    case B_OCTDN: {
        int up = b == B_OCTUP;
        if (ui.btn & (1u << B_SAVE)) {               /* SAVE + OCT: the bank a copy goes to */
            ui.btn_used |= 1u << B_SAVE;
            ui.pbank = (uint8_t)up;
            say(up ? "COPY TO P17-32" : "COPY TO P1-16", 0);
            ui.help = 0;
        } else if (steps_view() && is_303() && !ui.rec && ui.held_step >= 0) {   /* a held step: its octave */
            held_note_by(up ? 12 : -12);
        } else if (kbd_on() && steps_view()) {        /* the keyboard's octave */
            {
                char t[12];
                ui.oct = (int8_t)(ui.oct + (up ? 1 : -1));
                ui.oct = ui.oct < -2 ? -2 : ui.oct > 3 ? 3 : ui.oct;
                put_i(put_s(t, "OCTAVE "), ui.oct);
                say(t, 0);
            }
        } else if (ui.view == V_HOME || ui.view == V_SONG) {   /* the pattern bank: 1-16, 17-32 */
            ui.pbank = (uint8_t)up;
            say(up ? "PATTERNS 17-32" : "PATTERNS 1-16", 0);
        } else {
            char t[20];
            int pg_ = ui.spage + (up ? 1 : -1);
            ui.spage = (uint8_t)(pg_ < 0 ? 0 : pg_ > NSTEPS / 16 - 1 ? NSTEPS / 16 - 1 : pg_);
            put_i(put_s(put_i(put_s(t, "STEPS "), ui.spage * 16 + 1), "-"), ui.spage * 16 + 16);
            say(t, 0);
        }
        break;
    }
    default: break;
    }
}

/* HOME + SEQ tapped in time: from the third tap in a row, the tempo, from the last four gaps; a pause
 * of two seconds starts over. Playing, each of those taps also takes every part to the nearest
 * quarter (seq_sync), so the beat lands on the tap. One or two taps change nothing: a stray press, or
 * the first two of a count-in, leave the tempo and the beat alone. Acts on the press, for timing. */
#define TAP_MIN 3
#define TAP_RESET 2000u
#define TAP_N 5
static void tap_tempo(void)
{
    static uint32_t t[TAP_N];
    static uint8_t n;
    uint32_t now = plat_ms();
    int i;
    if (seq.ext) {
        warn("TEMPO: FOLLOWING MIDI CLOCK", 0);
        return;
    }
    if (n && now - t[n - 1] > TAP_RESET)
        n = 0;
    if (n == TAP_N) {
        for (i = 1; i < TAP_N; i++)
            t[i - 1] = t[i];
        n--;
    }
    t[n++] = now;
    ui.touched = 4;                                   /* the TEMPO readout */
    ui.touch_until = now + 900u;
    if (n < TAP_MIN)
        return;
    if (seq.playing)
        seq_sync(&seq);
    if (now > t[0]) {
        float bpm = 60000.0f * (float)(n - 1) / (float)(now - t[0]);
        bpm = bpm < 20.0f ? 20.0f : bpm > 275.0f ? 275.0f : bpm;
        seq.bpm = (float)(int)(bpm + 0.5f);
        mark_dirty();
    }
}

/* BUILD: HOME held, KNOB 2 up: the tension, down: it goes back as it came. HOME let go: the drop, on the next bar, counted
 * down on the screen. Under BUILD_MIN it was only a touch: it goes back, no drop */
#define BUILD_MIN 32
static void build_turn(int e)
{
    int v;
    if (!seq.playing) {
        warn("PLAY FIRST: THEN BUILD", 0);
        return;
    }
    if (engine_build_armed() && e < 0)
        return;
    v = engine_build_val() + 2 * accel(EN_K2, e, 127);   /* (armed: changed one's mind, on from where it was) */
    engine_build(v < 0 ? 0 : v > 127 ? 127 : v);
}
/* STUTTER: HOME held, KNOB 3 to the right: it goes, by itself, to its drop; to the left: it stops */
static void stut_turn(int e)
{
    static uint32_t last;
    static int n;
    if (!seq.playing) {
        warn("PLAY FIRST: THEN STUTTER", 0);
        return;
    }
    n = plat_ms() - last > 400u || (e > 0) != (n > 0) ? e : n + e;   /* (two clicks: one is a hand that brushed it) */
    last = plat_ms();
    if (n >= 2)
        engine_stut(1);
    else if (e < 0)
        engine_stut(0);
}
static void build_let_go(void)
{
    const int v = engine_build_now();
    if (v >= BUILD_MIN)
        engine_build_drop();
    else if (v)
        engine_build(0);
}

/* PRESETS on an instrument: the next sound, heard at once */
/* the name of the line's sound, if it is still one of the PRESETS' as they come (0: it was changed) */
static const char *preset_name(void)
{
    int k, i, ok, n = ui.part == PART_303A ? NOF(BASS_PRE) : ui.part == PART_LEAD ? NOF(LEAD_PRE) : NOF(KEYS_PRE);
    for (k = 0; k < n; k++) {
        ok = 1;
        if (ui.part == PART_303A) {
            for (i = 0; i < BASS_NPARAMS; i++)        /* (the ARP is a button) */
                ok &= i == BASS_ARP || proj.sound.v[T_303][0][i] == BASS_PRE[k].v[i];
            if (ok)
                return BASS_PRE[k].name;
        } else {
            const keys_preset_t *q = ui.part == PART_LEAD ? &LEAD_PRE[k] : &KEYS_PRE[k];
            for (i = 0; i < KEYS_ARP0; i++)   /* (the ARP is a button) */
                ok &= proj.sound.v[T_303][ui.part == PART_LEAD ? 4 : 1][i] == q->v[i];
            if (ok)
                return q->name;
        }
    }
    return 0;
}
/* which of the PRESETS an instrument's sound came from, + 1 (0: not known, a project from before this). It is kept with
 * the sound, in places of the ACID page's that no pot uses: new sounds go at the end of their list */
static uint8_t *preset_from(void) { return &proj.sound.v[T_303][6][12 + bidx()]; }
/* its name for the screen: with a star once it was changed */
static const char *sound_name(void)
{
    static char t[20];
    const char *nm = preset_name();
    const int k = *preset_from() - 1, n = ui.part == PART_303A ? NOF(BASS_PRE) : ui.part == PART_LEAD ? NOF(LEAD_PRE) : NOF(KEYS_PRE);
    if (k < 0 || k >= n)
        return nm ? nm : "YOUR OWN";
    if (nm) {                                         /* its pots are the preset's: its ARP, its PHASER, its ACID page too? */
        const int v = ui.part == PART_303A ? 0 : ui.part == PART_LEAD ? 4 : 1, fx = v == 4 ? 5 : 3, ac = v == 4 ? 7 : 6;
        int i, same = 1;
        for (i = LEAD_PATTERN; i <= LEAD_OCTS && v == 4; i++)
            same &= proj.sound.v[T_303][v][i] == LEAD_PRE[k].v[i];
        for (i = 0; i < KEYS_NFX && v; i++)
            same &= proj.sound.v[T_303][fx][i] == (v == 4 ? LEAD_PRE[k].fx[i] : KEYS_PRE[k].fx[i]);
        for (i = 0; i < AC_NPARAMS && v != 1; i++)
            same &= proj.sound.v[T_303][ac][i] == engine_param(T_303, ac, i)->def;
        if (same)
            return nm;
    }
    put_s(put_s(t, ui.part == PART_303A ? BASS_PRE[k].name : ui.part == PART_LEAD ? LEAD_PRE[k].name : KEYS_PRE[k].name), " *");
    return t;
}
static void preset_turn(int by)
{
    int n = ui.part == PART_909 ? NOF(KIT_PRE) : ui.part == PART_303A ? NOF(BASS_PRE) : ui.part == PART_303B ? NOF(KEYS_PRE) : ui.part == PART_LEAD ? NOF(LEAD_PRE) : 0;
    int k = (is_303() && *preset_from() ? *preset_from() - 1 : ui.pre[ui.part]) + by, i, was_k;
    char t[28];
    const char *nm;
    if (!n) {
        warn("NO SOUNDS HERE", 0);
        return;
    }
    was_k = is_303() && *preset_from() ? *preset_from() - 1 : -1;
    k = k < 0 ? n - 1 : k >= n ? 0 : k;
    ui.pre[ui.part] = (uint8_t)k;
    if (is_303())
        *preset_from() = (uint8_t)(k + 1);
    if (ui.part == PART_LEAD) {
        const keys_preset_t *q = &LEAD_PRE[k];
        static uint8_t dly;                            /* the delay HOOVER or RAVE found: it comes back with the next preset */
        const int was = proj.sound.v[T_303][4][KEYS_SOUND], hv = was == KS_HOOVER || was == KS_RAVE,
                  dry = q->v[KEYS_SOUND] == KS_HOOVER || q->v[KEYS_SOUND] == KS_RAVE, send = proj.sound.v[T_MIX][PART_LEAD][MX_DLY];
        uint8_t *lf = &proj.sound.v[T_MIX][PART_LEAD][MX_LRATE];
        static uint8_t lfo_own[4], own;                /* the LFO VOICE CHOP found: it comes back with the next preset */
        const int chopped = lf[1] == CHOP_LFO[1] && lf[2] == CHOP_LFO[2] && lf[3] == CHOP_LFO[3];   /* (RATE is played with) */
        nm = q->name;
        if (k == LEAD_CHOP && was_k != LEAD_CHOP) {
            for (i = 0; i < 4; i++) {
                lfo_own[i] = lf[i];
                pre_set(T_MIX, PART_LEAD, MX_LRATE + i, CHOP_LFO[i]);
            }
            own = 1;
        } else if (k != LEAD_CHOP && was_k == LEAD_CHOP && chopped)
            for (i = 0; i < 4; i++)
                pre_set(T_MIX, PART_LEAD, MX_LRATE + i, own ? lfo_own[i] : engine_param(T_MIX, PART_LEAD, MX_LRATE + i)->def);
        if (dry && !hv) {    /* its fall, repeated, is a mess: it starts dry (DLY turns it up) */
            dly = (uint8_t)(send + 1);
            pre_set(T_MIX, PART_LEAD, MX_DLY, 0);
        } else if (hv && !dry && !send)
            pre_set(T_MIX, PART_LEAD, MX_DLY, dly ? dly - 1 : 70);
        for (i = 0; i < KEYS_NPARAMS; i++)
            pre_set(T_303, 4, i, q->v[i]);
        for (i = 0; i < KEYS_NFX; i++)
            pre_set(T_303, 5, i, q->fx[i]);
        for (i = 0; i < AC_NPARAMS; i++)
            pre_set(T_303, 7, i, engine_param(T_303, 7, i)->def);
    } else if (ui.part == PART_303B) {
        const keys_preset_t *q = &KEYS_PRE[k];
        nm = q->name;
        for (i = 0; i < KEYS_ARP0; i++)
            pre_set(T_303, 1, i, q->v[i]);
        for (i = 0; i < KEYS_NFX; i++)
            pre_set(T_303, 3, i, q->fx[i]);
    } else if (ui.part == PART_303A) {
        const bass_preset_t *q = &BASS_PRE[k];
        nm = q->name;
        for (i = 0; i < BASS_NPARAMS; i++)
            pre_set(T_303, 0, i, q->v[i]);
        if (q->v[BASS_SOUND] == BS_808)
            for (i = 0; i < 2; i++)
                pre_set(T_303, 2, GL_APOS + i, q->pos[i]);
        for (i = 0; i < AC_NPARAMS; i++)
            pre_set(T_303, 6, i, engine_param(T_303, 6, i)->def);
    } else {
        const kit_preset_t *q = &KIT_PRE[k];
        nm = q->name;
        for (i = 0; i < 7; i++)
            pre_set(T_909, 0, i, q->bd[i]);
        for (i = 0; i < 6; i++)
            pre_set(T_909, 1, i, q->sd[i]);
        pre_set(T_909, 1, 10, q->sd[6]);              /* its TYPE */
        for (i = 0; i < 2; i++) {
            pre_set(T_909, 7, i, q->ch[i]);
            pre_set(T_909, 8, i, q->oh[i]);
        }
        pre_set(T_909, 7, 8, q->ch[2]);
        pre_set(T_909, 8, 8, q->oh[2]);
        {
            pref_t r = find_ref(T_909, 6, "Rev");
            if (r.kind)
                pre_set(T_909, 6, r.c, q->cp_rev);
        }
    }
    build_pages();
    put_s(put_s(put_i(part_view() ? t : put_s(put_s(t, PART_N[ui.part]), " "), k + 1), "  "), nm);
    say(t, 0);
    mark_dirty();
}

static void input(void)
{
    uint32_t btn = plat_buttons(), keys = plat_keys(), ch, i;
    int e;
    cc_in_drain();                                     /* MIDI in's CCs: as their knobs (midicc.c) */
    note_in_drain();                                   /* MIDI in's notes: recorded (REC) */
    kbd_rec_tick();                                    /* live recording: a held 303 note's ties */
    ch = btn ^ ui.btn;
    for (i = 0; i < NB; i++) {
        uint32_t m = 1u << i;
        if (!(ch & m))
            continue;
        if (i == B_HOME)
            home_gest = 0;
        if (i == B_HOME && !(btn & m))
            build_let_go();
        if (btn & m) {
            any_button = 1;
            ui.btn_used &= ~m;
            ui.btn_used |= btn & ui.btn & ~m;         /* PocketBrut: held under another button, or a knob: not a press of its own */
            undo_note();                              /* PocketBrut: each press is a step of its own to undo */
            ui.down_t[i] = plat_ms();
            if (i == B_SEQ && (btn & (1u << B_HOME)) && ui.overlay != O_ASK && !perf_testing()) {
                ui.btn_used |= m | 1u << B_HOME;      /* HOME + SEQ: tap tempo (its release does nothing) */
                tap_tempo();
            } else if (i == B_REC || i == B_PLAY)             /* transport acts on the press: timing */
                button_tap((int)i);
        } else if (!(ui.btn_used & m) && i != B_REC && i != B_PLAY) {
            button_tap((int)i);
        }
    }
    if (btn || keys || btn != ui.btn || keys != ui.keys)
        ui.act_t = plat_ms();                         /* held or changed: being played */
    copy_tick(btn, keys);
    help_tick(btn, keys);
    ui.btn = btn;
    ch = keys ^ ui.keys;
    ui.keys = keys;
    for (i = 0; i < NKEYS; i++)
        if (ch & (1u << i))
            key_event((int)i, (keys >> i) & 1u);
    build_pages();
    if (!seq.playing) {                                /* PLAY plays what is on screen: the song on SONG, */
        static uint8_t before[NPARTS];                 /* else the patterns; playing, it keeps going */
        int on = ui.view == V_SONG;
        if (on != seq.song_on)                         /* PocketBrut: out of the song, back on the patterns that were there */
            for (i = 0; i < NPARTS; i++) {
                if (on)
                    before[i] = seq.ppat[i];
                else
                    seq.ppat[i] = before[i];
            }
        seq.song_on = (uint8_t)on;
    }
    seq.song_rec = (uint8_t)(seq.song_on && ui.rec);  /* the song + REC: the song is being written */
    if (ui.overlay == O_ASK) {                         /* a question: the knobs wait */
        for (i = 0; i < NE; i++)
            enc((int)i);
        return;
    }
    if (perf_testing()) {                              /* the test owns the knobs too */
        for (i = 0; i < NE; i++)
            enc((int)i);
        return;
    }
    if ((e = enc(EN_SELECT)) != 0) {             /* SELECT: move; with HOME held: tempo */
        if (held_any_step() >= 0 && !(ui.btn & (1u << B_HOME))) {
            prob_turn(e);                             /* a step held: its chance */
        } else if (ui.btn & (1u << B_HOME)) {
            float bpm = seq.bpm + (float)accel(EN_SELECT, e, 200);
            seq.bpm = bpm < 20.0f ? 20.0f : bpm > 275.0f ? 275.0f : bpm;
            ui.btn_used |= 1u << B_HOME;
            ui.touched = 4;
            ui.touch_until = plat_ms() + 900u;
            mark_dirty();
        } else if (ui.overlay == O_LIST) {
            list_move(e > 0 ? 1 : -1);
        } else {
            int p = cur_page() + (e > 0 ? 1 : -1);
            if (p >= 0 && p < pg.n && (ui.view != V_PART || pg.sec[p] == cur_sec()))   /* a button's pages: SELECT stays in them */
                *page_of(ui.view) = (uint8_t)p;
        }
    }
    if ((e = enc(EN_ALGO)) != 0) {               /* ALGORITHM: the part; in a list, the value */
        if (ui.overlay == O_LIST) {
            turn_ref(list_rows[ui.list_sel], e, EN_ALGO);
        } else {
            int p = vis_of(ui.part) + (e > 0 ? 1 : -1);
            p = VIS[p < 0 ? 0 : p >= NVIS ? NVIS - 1 : p];
            leave_part();
            if (ui.view == V_HOME)                    /* HOME shows no part: turning goes to one */
                set_view(V_PART);
            ui.part = ui.mixsel = (uint8_t)p;
            ui.outline_ok = 0;
            build_pages();
            if (drum_mix_page() >= 0 && !is_drum()) { /* off the 909's own mix, to an instrument: the LEVELS */
                *page_of(V_MIX) = 0;
                build_pages();
            }
            if (0) {                                  /* MIX follows: a drum machine's tracks, else that part on PARTS */
                int k;
                ui.mixsel = ui.part;
                build_pages();
                for (k = 0; k < pg.n; k++)
                    if (is_drum() ? pg.title[k][0] == PART_N[ui.part][0] && pg.title[k][4] == 'M' : !k)
                        *page_of(V_MIX) = (uint8_t)k;
            }
        }
    }
    if ((e = enc(EN_PRESET)) != 0)                /* PocketBrut: PRESETS: the instrument's next sound, on every screen. (On HOME */
        preset_turn(e > 0 ? 1 : -1);               /* and the mixer it went to the next pattern: looking for a sound, the song seemed gone) */
    for (i = 0; i < 4; i++) {
        if ((e = enc(EN_K1 + (int)i)) == 0)
            continue;
        if ((i == 1 || i == 2) && (ui.btn & (1u << B_HOME))) {   /* HOME held + KNOB 2, on every screen: BUILD; KNOB 3: STUTTER */
            ui.btn_used |= 1u << B_HOME;
            home_gest = 1;
            if (i == 2)
                stut_turn(e);
            else
                build_turn(e);
            continue;
        }
        if (lock_step() >= 0) {                         /* EDIT, a step held: its p-lock */
            lock_turn(pg.r[cur_page()][i], e, EN_K1 + (int)i);
            continue;
        }
        if (line_view() && is_303() && ui.held_step >= 0) {     /* SEQ, a held step's knobs edit it */
            bpart_t *bp = &cur_pat()->bass[bidx()];
            bstep_t *st = &bp->step[ui.held_step];
            ui.step_edited = 1;
            mark_dirty();
            if (i == 0) {
                held_note_by(e);
            } else if (i == 1) {
                bass_gate_turn(bp, ui.held_step, e);
            } else if (i == 2) {
                if (bstep_gate(st) == G_NOTE) {        /* the note's velocity */
                    int nv = note_vel(bidx(), bp, ui.held_step) + (e > 0 ? 10 : -10);
                    nv = nv > 100 ? 100 : nv < 10 ? 10 : nv;
                    st->flags = (uint8_t)((st->flags & ~BS_ACCENT) | (nv == 100 ? BS_ACCENT : 0));
                    note_vel_set(bidx(), bp, ui.held_step, nv);
                    if (key_sounds()) {
                        engine_bass_on(bidx(), st->note + bp->transpose - 24, nv, 0);
                        step_heard = (uint8_t)(bidx() + 1);
                        ui.step_preview = 1;
                    }
                }
            } else {
                st->flags ^= BS_SLIDE;
            }
            continue;
        }
        if (notes_page()) {
            cur_turn((int)i, e);
            continue;
        }
        if (hits_page()) {
            hit_turn((int)i, e);
            continue;
        }
        if (ui.btn & (1u << B_SAVE)) {                  /* SAVE + knob: forget that knob's motion */
            ui.btn_used |= 1u << B_SAVE;
            motion_forget(pg.r[cur_page()][i]);
            continue;
        }
        if (ui.btn & (1u << B_ENV)) {                   /* ENV + knob: back to its power-on value (#19) */
            pref_t r = pg.r[cur_page()][i];
            const x0x_param_t *d = pref_desc(r);
            ui.btn_used |= 1u << B_ENV;
            if (d && r.kind != R_ACT && pref_get(r) != d->def) {
                cc_hand = 1;
                pref_set(r, d->def);
                cc_hand = 0;
                motion_touch(r);
            }
        } else
            turn_ref(pg.r[cur_page()][i], e, EN_K1 + (int)i);
        ui.touched = (int8_t)i;
        ui.touch_until = plat_ms() + 900u;
    }
}

/* ================================================================== drawing === */
#define HDR_H 20
#define MAIN_Y 20
#define BAND_H 69                     /* the main area: two bands of 69 (the knob row takes the 6 below) */
#define KNOB_Y 158
#define KNOB_H 82

static uint32_t blit_hash[4];
static void blit_hash_reset(void) { blit_hash[1] = blit_hash[3] = 0; }
static uint32_t cv_hash(void)
{
    uint32_t i, h = 2166136261u, n = cv_w * cv_h;
    for (i = 0; i < n; i++)
        h = (h ^ cv_px[i]) * 16777619u;
    return h ^ (cv_w << 16) ^ cv_h;
}
static void cv_commit(int region, uint32_t x, uint32_t y)
{
    uint32_t h = cv_hash();
    if (h != blit_hash[region]) {
        blit_hash[region] = h;
        cv_blit(x, y);
    }
}

/* the main area sends only the rectangle that changed: the panel has no tearing-effect line the
 * FM-1 can see, so a transfer the panel's refresh overtakes shows half old, half new. The whole
 * area is 69 KB, 18 ms at 30 MHz, longer than a refresh, so every playhead step sheared; the two
 * columns a step changes are ~3 ms. Rows and 8-pixel column blocks are hashed against the last
 * frame sent; the changed rectangle is packed to the front of the canvas (it is rebuilt every
 * frame) and sent as one transfer. blit_hash[region] == 0 (a reset) sends it all. */
#define MAIN_ROWS (2 * BAND_H)
#define MAIN_COLB (240 / 8)
static uint32_t main_rowh[MAIN_ROWS], main_colh[MAIN_COLB];
static void cv_commit_rect(int region, uint32_t x, uint32_t y)
{
    uint32_t rowh[MAIN_ROWS], colh[MAIN_COLB], r, c, r0 = MAIN_ROWS, r1 = 0, c0 = MAIN_COLB, c1 = 0, w, h, k;
    for (c = 0; c < MAIN_COLB; c++)
        colh[c] = 2166136261u;
    for (r = 0; r < MAIN_ROWS; r++) {
        const uint16_t *q = cv_px + r * 240u;
        uint32_t hr = 2166136261u;
        for (c = 0; c < MAIN_COLB; c++) {
            uint32_t hc = colh[c];
            for (k = 0; k < 8u; k++) {
                hr = (hr ^ q[k]) * 16777619u;
                hc = (hc ^ q[k]) * 16777619u;
            }
            colh[c] = hc;
            q += 8;
        }
        rowh[r] = hr;
    }
    if (!blit_hash[region]) {                         /* after a reset: all of it */
        r0 = c0 = 0;
        r1 = MAIN_ROWS - 1;
        c1 = MAIN_COLB - 1;
    } else {
        for (r = 0; r < MAIN_ROWS; r++)
            if (rowh[r] != main_rowh[r]) {
                if (r0 == MAIN_ROWS)
                    r0 = r;
                r1 = r;
            }
        for (c = 0; c < MAIN_COLB; c++)
            if (colh[c] != main_colh[c]) {
                if (c0 == MAIN_COLB)
                    c0 = c;
                c1 = c;
            }
        if (r0 == MAIN_ROWS || c0 == MAIN_COLB)
            return;                                     /* nothing changed */
    }
    blit_hash[region] = 1;
    for (r = 0; r < MAIN_ROWS; r++)
        main_rowh[r] = rowh[r];
    for (c = 0; c < MAIN_COLB; c++)
        main_colh[c] = colh[c];
    w = (c1 - c0 + 1u) * 8u;
    h = r1 - r0 + 1u;
    for (r = 0; r < h; r++) {                         /* pack: the destination never passes the source */
        const uint16_t *src = cv_px + (r0 + r) * 240u + c0 * 8u;
        uint16_t *dst = cv_px + r * w;
        for (k = 0; k < w; k++)
            dst[k] = src[k];
    }
    lcd_blit(x + c0 * 8u, y + r0, w, h, cv_px);
}

static uint16_t blend(uint16_t a, uint16_t b, int t)  /* a..b, t of 16 */
{
    int r = ((a >> 11) * (16 - t) + (b >> 11) * t) >> 4, g = (((a >> 5) & 63) * (16 - t) + ((b >> 5) & 63) * t) >> 4,
        bl = ((a & 31) * (16 - t) + (b & 31) * t) >> 4;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}
static uint16_t part_col(void) { return PART_COL[ui.part]; }
static uint16_t dim(uint16_t c, int t) { return blend(C_ON, c, t); }

static int32_t tw(const felucca_font_t *f, const char *s) { return text_w(f, s); }

/* a font's capital line: the first and last rows of 'H' (rounded half coverage), measured
 * once from the glyph bitmap, so text is centred on what the eye sees rather than on the
 * font's cell (which differs per face and size) */
typedef struct { const felucca_font_t *f; int8_t top, bot; } capm_t;
static capm_t capm[6];
static const capm_t *caps(const felucca_font_t *f)
{
    int i;
    for (i = 0; i < 6 && capm[i].f; i++)
        if (capm[i].f == f)
            return &capm[i];
    if (i == 6)
        i = 5;
    {
        uint32_t gi = ((uint32_t)'H' <= f->last ? 'H' : '0') - f->first, w = f->bw[gi], bpr = (w + 1u) / 2u, x, y;
        const uint8_t *gd = f->data + f->off[gi];
        int top = -1, bot = 0;
        for (y = 0; y < f->h; y++)
            for (x = 0; x < w; x++) {
                uint32_t a = gd[y * bpr + x / 2u];
                a = (x & 1u) ? (a & 15u) : (a >> 4);
                if (a >= 8u) {
                    if (top < 0)
                        top = (int)y;
                    bot = (int)y;
                }
            }
        capm[i].f = f;
        capm[i].top = (int8_t)(top < 0 ? 0 : top);
        capm[i].bot = (int8_t)bot;
    }
    return &capm[i];
}
/* parts of a line ("A 909 GR", "B 909 FL") with a real gap between them: a proportional face's
 * space is too narrow to separate them. A NULL ends the list. */
static int32_t segs(int32_t x, int32_t y, const felucca_font_t *f, uint16_t c, int32_t gap, const char *a,
                    const char *b, const char *d, const char *e)
{
    const char *p[4] = {a, b, d, e};
    int i;
    for (i = 0; i < 4 && p[i]; i++)
        x = cv_text(x, y, f, p[i], c) + gap;
    return x;
}

/* the y to draw f at so its capitals sit centred in [y0, y0 + h) */
static int32_t vc(const felucca_font_t *f, int32_t y0, int32_t h)
{
    const capm_t *m = caps(f);
    int32_t ch = m->bot - m->top + 1;
    return y0 + (h - ch + 1) / 2 - m->top;
}
/* the y to draw g at so its baseline matches f drawn at y */
static int32_t base_y(const felucca_font_t *f, int32_t y, const felucca_font_t *g)
{
    return y + caps(f)->bot - caps(g)->bot;
}
static void text_c(int32_t cx, int32_t y, const felucca_font_t *f, const char *s, uint16_t c)
{
    cv_text(cx - tw(f, s) / 2, y, f, s, c);
}
static void text_r(int32_t rx, int32_t y, const felucca_font_t *f, const char *s, uint16_t c)
{
    cv_text(rx - tw(f, s), y, f, s, c);
}

/* ---- anti-aliased shapes. Coverage is 0..16; a pixel is blended over what is there. ---- */
static void px_blend(int32_t x, int32_t y, uint16_t c, uint32_t a)
{
    uint16_t *q;
    uint32_t bg;
    y += cv_oy;
    if ((uint32_t)x >= cv_w || y < cv_y0 || y >= cv_y1 || !a)
        return;
    q = &cv_px[(uint32_t)y * cv_w + (uint32_t)x];
    if (a >= 16u) {
        *q = swap16(c);
        return;
    }
    bg = swap16(*q);
    *q = swap16((uint32_t)(((((c >> 11) * a + (bg >> 11) * (16u - a)) >> 4) << 11) |
                           (((((c >> 5) & 63u) * a + ((bg >> 5) & 63u) * (16u - a)) >> 4) << 5) |
                           (((c & 31u) * a + (bg & 31u) * (16u - a)) >> 4)));
}

/* corner coverage of a radius-r quarter circle, pixel (x, y) of the r x r corner square,
 * 4 x 4 supersampled; and of its 1-px ring (for outlines). Built once. */
#define RMAX 8
static uint8_t corner_fill[RMAX + 1][RMAX][RMAX], corner_ring[RMAX + 1][RMAX][RMAX];
static void corners_init(void)
{
    int r, x, y, sx, sy;
    for (r = 1; r <= RMAX; r++)
        for (y = 0; y < r; y++)
            for (x = 0; x < r; x++) {
                int in = 0, ring = 0;
                for (sy = 0; sy < 4; sy++)
                    for (sx = 0; sx < 4; sx++) {
                        float dx = (float)r - ((float)x + (sx + 0.5f) / 4.0f);
                        float dy = (float)r - ((float)y + (sy + 0.5f) / 4.0f);
                        float d2 = dx * dx + dy * dy;
                        if (d2 <= (float)(r * r)) {
                            in++;
                            if (d2 >= (float)((r - 1) * (r - 1)))
                                ring++;
                        }
                    }
                corner_fill[r][y][x] = (uint8_t)in;
                corner_ring[r][y][x] = (uint8_t)ring;
            }
}

/* a filled rounded rectangle; r is clamped to fit */
static void rbox(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint16_t c)
{
    int32_t i, j;
    if (w <= 0 || h <= 0)
        return;
    if (r > w / 2)
        r = w / 2;
    if (r > h / 2)
        r = h / 2;
    if (r > RMAX)
        r = RMAX;
    if (r < 1) {
        cv_rect(x, y, w, h, c);
        return;
    }
    cv_rect(x + r, y, w - 2 * r, h, c);
    cv_rect(x, y + r, r, h - 2 * r, c);
    cv_rect(x + w - r, y + r, r, h - 2 * r, c);
    for (j = 0; j < r; j++)
        for (i = 0; i < r; i++) {
            uint32_t a = corner_fill[r][j][i];
            px_blend(x + i, y + j, c, a);
            px_blend(x + w - 1 - i, y + j, c, a);
            px_blend(x + i, y + h - 1 - j, c, a);
            px_blend(x + w - 1 - i, y + h - 1 - j, c, a);
        }
}

/* a 1-px rounded outline */
static void rframe(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint16_t c)
{
    int32_t i, j;
    if (r > w / 2)
        r = w / 2;
    if (r > h / 2)
        r = h / 2;
    if (r > RMAX)
        r = RMAX;
    if (r < 1)
        r = 1;
    cv_rect(x + r, y, w - 2 * r, 1, c);
    cv_rect(x + r, y + h - 1, w - 2 * r, 1, c);
    cv_rect(x, y + r, 1, h - 2 * r, c);
    cv_rect(x + w - 1, y + r, 1, h - 2 * r, c);
    for (j = 0; j < r; j++)
        for (i = 0; i < r; i++) {
            uint32_t a = corner_ring[r][j][i];
            px_blend(x + i, y + j, c, a);
            px_blend(x + w - 1 - i, y + j, c, a);
            px_blend(x + i, y + h - 1 - j, c, a);
            px_blend(x + w - 1 - i, y + h - 1 - j, c, a);
        }
}

/* the radius that suits a box of height h: soft, never round */
static int32_t rad_of(int32_t h) { return h >= 30 ? 6 : h >= 18 ? 4 : h >= 9 ? 3 : 2; }
static void box(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c) { rbox(x, y, w, h, rad_of(h < w ? h : w), c); }
static void frame(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c) { rframe(x, y, w, h, rad_of(h < w ? h : w), c); }

/* an anti-aliased disc of radius r (float) at (cx, cy) */
static void disc(float cx, float cy, float r, uint16_t c)
{
    int32_t x0 = (int32_t)fm_floorf(cx - r - 1.0f), x1 = (int32_t)(cx + r + 1.0f);
    int32_t y0 = (int32_t)fm_floorf(cy - r - 1.0f), y1 = (int32_t)(cy + r + 1.0f), x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, d = fm_sqrtf(dx * dx + dy * dy);
            float a = fm_clampf(r - d + 0.5f, 0.0f, 1.0f);
            px_blend(x, y, c, (uint32_t)(a * 16.0f + 0.5f));
        }
}
static void dot(int32_t x, int32_t y, int32_t r, uint16_t c) { disc((float)x + 0.5f, (float)y + 0.5f, (float)r + 0.3f, c); }

/* atan2 in turns, 0..1 from +x going clockwise on screen (y down) */
static float turns(float y, float x)
{
    float ax = fm_fabsf(x), ay = fm_fabsf(y), a = ax < ay ? ax / (ay + 1e-9f) : ay / (ax + 1e-9f), s = a * a, r;
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;   /* atan on [0, 1] */
    if (ay > ax)
        r = 1.57079637f - r;
    if (x < 0.0f)
        r = FM_PI - r;
    if (y < 0.0f)
        r = FM_TWO_PI - r;
    return r * (1.0f / FM_TWO_PI);
}

/* a knob: a 270-degree track from 7:30 to 4:30, thickness th, anti-aliased, round ends; the
 * value filled from the start (or from the top, for a bipolar value) and a round handle */
static void arc(int32_t cx, int32_t cy, int32_t r, float v, uint16_t track, uint16_t fill, int bipolar)
{
    const float th = 3.4f, a0 = 0.375f, sweep = 0.75f;  /* start at 135 degrees, in turns */
    float ro = (float)r, ri = ro - th, rm = ro - th * 0.5f, fx = (float)cx + 0.5f, fy = (float)cy + 0.5f;
    float lo = bipolar ? (v < 0.5f ? v : 0.5f) : 0.0f, hi = bipolar ? (v < 0.5f ? 0.5f : v) : v;
    int32_t x, y;
    v = fm_clampf(v, 0.0f, 1.0f);
    for (y = -r - 1; y <= r + 1; y++)
        for (x = -r - 1; x <= r + 1; x++) {
            float dx = (float)x + 0.5f - 0.5f, dy = (float)y + 0.5f - 0.5f, d = fm_sqrtf(dx * dx + dy * dy), t, a;
            a = fm_clampf(ro + 0.5f - d, 0.0f, 1.0f) * fm_clampf(d - ri + 0.5f, 0.0f, 1.0f);
            if (a <= 0.0f)
                continue;
            t = turns(dy, dx) - a0;
            if (t < 0.0f)
                t += 1.0f;
            t /= sweep;
            if (t > 1.0f)
                continue;                              /* the gap at the bottom; the caps close it */
            px_blend(cx + x, cy + y, (t >= lo && t <= hi) ? fill : track, (uint32_t)(a * 16.0f + 0.5f));
        }
    {   /* round ends: the track's, then the fill's, then the handle */
        float e0 = (a0) * FM_TWO_PI, e1 = (a0 + sweep) * FM_TWO_PI, ev = (a0 + sweep * v) * FM_TWO_PI;
        float el = (a0 + sweep * lo) * FM_TWO_PI;
        disc(fx + fm_cosf(e0) * rm - 0.5f, fy + fm_sinf(e0) * rm - 0.5f, th * 0.5f, lo <= 0.0f && hi > 0.0f ? fill : track);
        disc(fx + fm_cosf(e1) * rm - 0.5f, fy + fm_sinf(e1) * rm - 0.5f, th * 0.5f, hi >= 1.0f ? fill : track);
        if (hi > lo)
            disc(fx + fm_cosf(el) * rm - 0.5f, fy + fm_sinf(el) * rm - 0.5f, th * 0.5f, fill);
        disc(fx + fm_cosf(ev) * rm - 0.5f, fy + fm_sinf(ev) * rm - 0.5f, th * 0.5f + 1.3f, C_ON);
        disc(fx + fm_cosf(ev) * rm - 0.5f, fy + fm_sinf(ev) * rm - 0.5f, th * 0.5f + 0.6f, C_WHITE);
    }
}

static void play_icon(int32_t x, int32_t y, uint16_t c)
{
    int32_t i, j;
    for (j = 0; j < 11; j++)                           /* a triangle, edges anti-aliased */
        for (i = 0; i < 9; i++) {
            float fy = (float)j + 0.5f - 5.5f, fx = (float)i + 0.5f;
            float edge = 8.0f - fx - fm_fabsf(fy) * 1.3f;
            float a = fm_clampf(edge * 0.7f + 0.5f, 0.0f, 1.0f) * fm_clampf(fx + 0.5f, 0.0f, 1.0f);
            px_blend(x + i, y + j, c, (uint32_t)(a * 16.0f + 0.5f));
        }
}

/* the length of the part on screen, when its keys are steps (0: they are not) */
static int steps_len(void)
{
    if (is_drum())
        return cur_pat()->drum[ui.part].len;
    if (is_303() && !ui.rec)
        return cur_pat()->bass[bidx()].len;
    return 0;
}

/* -------------------------------------------------------------- header --- */
/* where a button's pages are: "FX 2/5" (a single page: just "ENV"); MIX's: "2/5" */
static void page_label(char *q)
{
    static const char *const SECN[] = {"EDIT", "ENV", "LFO", "FX"};
    int d0 = 0, dn = pg.n, p = cur_page();
    if (ui.view == V_PART) {
        for (d0 = p; d0 > 0 && pg.sec[d0 - 1] == pg.sec[p]; d0--)
            ;
        for (dn = p + 1; dn < pg.n && pg.sec[dn] == pg.sec[p]; dn++)
            ;
    }
    if (ui.view != V_MIX)
        q = put_s(q, ui.view == V_PART ? SECN[pg.sec[p] & 3] : ui.view == V_SEQ ? "SEQ" : "ARP");
    *q = 0;
    if (dn - d0 > 1)
        put_i(put_s(put_i(put_s(q, ui.view == V_MIX ? "" : " "), p - d0 + 1), "/"), dn - d0);
}

static void draw_header(void)
{
    char b[24];
    int32_t x;
    cv_begin(240, HDR_H, C_ON);
    cv_rect(0, HDR_H - 1, 240, 1, C_LINE);
    if (ui.msg_until && (int32_t)(ui.msg_until - plat_ms()) > 0) {   /* what a button just did */
        box(0, 0, 240, HDR_H - 1, part_col());
        text_c(120, vc(&FONT_B, 0, HDR_H - 1), &FONT_B, ui.msg, C_ON);
        cv_commit(0, 0, 0);
        return;
    }
    ui.msg_until = 0;
    if (part_view()) {                                /* the part chip, then where we are */
        int32_t w = tw(&FONT_B, PART_N[ui.part]) + 12;
        box(0, 1, w, 17, part_col());
        cv_text(6, vc(&FONT_B, 1, 17), &FONT_B, PART_N[ui.part], C_ON);
        x = w + 6;
        page_label(b);                                /* the button these pages are, and which of them: "FX 2/5" */
        x = cv_text(x, vc(&FONT_B, 1, 17), &FONT_B, b, C_HI) + 6;
    } else {
        x = cv_text(4, vc(&FONT_B, 1, 17), &FONT_B, VIEW_N[ui.view], C_HI) + 6;
        if (ui.view == V_MIX && drum_mix_page() < 0) {
            page_label(b);
            x = cv_text(x, vc(&FONT_B, 1, 17), &FONT_B, b, C_HI) + 6;
        }
        if (drum_mix_page() >= 0)                     /* MIX: 909 / MIX: 808 (whose tracks these are) */
            x = cv_text(x - 6, vc(&FONT_B, 1, 17), &FONT_B, drum_mix_page() ? ": 808" : ": 909",
                        PART_COL[drum_mix_page()]) + 6;
    }
    if (engine_build_val() || engine_stut_now()) {     /* BUILD, STUTTER: how far; the beats to the drop, blinking */
        const int w = 72, st = engine_stut_now(), a = !st && engine_build_armed(), n = st ? engine_stut_beats() : 4 - ((eng_step[TRK_DRUM] & 15) >> 2);
        const uint16_t red = st ? RGB(196, 128, 236) : RGB(220, 40, 40);
        char t2[14];
        box(112, 2, w, 15, a && !(ui.frame & 4u) ? red : C_LINE);
        if (!a)
            box(112, 2, st == 1 ? w : 6 + (w - 6) * (st ? engine_stut_pct() : engine_build_val() * 100 / 127) / 100, 15, red);
        put_s(t2, st == 1 ? "STUTTER " : st || a ? "DROP " : "BUILD");
        if (st || a)                                   /* 4 3 2 1 */
            put_i(t2 + (st == 1 ? 8 : 5), n);
        text_c(112 + w / 2, vc(&FONT_S, 2, 15), &FONT_S, t2, a && !(ui.frame & 4u) ? C_ON : st ? RGB(24, 16, 30) : C_WHITE);
    } else {   /* the pattern of the part on screen (else the 909's), its cue; in SONG mode the bar */
        int part = part_view() ? ui.part : PART_909, cue = seq_cue_of(&seq, part);
        if (seq.song_on) {
            b[0] = 'S';
            put_i(b + 1, (seq.playing ? seq.song_pos : ui.song_sel) + 1);
            x = cv_text(132, vc(&FONT_B, 1, 17), &FONT_B, b, seq.song_rec ? RGB(255, 90, 80) : C_AMB);
        } else {
            b[0] = 'P';
            put_i(b + 1, seq.ppat[part] + 1);
            x = cv_text(132, vc(&FONT_B, 1, 17), &FONT_B, b, C_WHITE);
        }
        if (cue >= 0 && cue != seq.ppat[part] && !seq.song_on) {
            b[0] = '>';
            put_i(b + 1, cue + 1);
            cv_text(x + 2, vc(&FONT_S, 1, 17), &FONT_S, b, (ui.frame & 16u) ? C_WHITE : C_GRAY);
        } else if (chain_on()) {                       /* a take of several patterns: which of its four-bar parts */
            put_i(put_s(put_i(b, seq.ppat[part] - chain_lo() + 1), "/"), chain_hi() - chain_lo() + 1);
            cv_text(x + 3, vc(&FONT_XS, 1, 17), &FONT_XS, b, C_AMB);
        } else if (steps_view() && steps_len() > 16) {   /* the 16 steps the keys show */
            put_i(put_s(put_i(b, ui.spage * 16 + 1), "-"), ui.spage * 16 + 16);
            cv_text(x + 4, vc(&FONT_XS, 1, 17), &FONT_XS, b, C_GRAY);
        }
    }
    {   /* following an external clock, the measured tempo wanders a little from clock to clock: the
         * display averages it over about a second, and moves only when that is half a BPM away */
        static float avg;
        static int shown;
        float t = seq_tempo(&seq);
        if (!seq.ext || avg < 1.0f)
            avg = t;
        avg += (t - avg) * 0.03f;
        if (!seq.ext || fm_fabsf(avg - (float)shown) > 0.6f)
            shown = (int)(avg + 0.5f);
        put_i(b, shown);
    }
    text_r(212, vc(&FONT_S, 1, 17), &FONT_S, b, seq.ext ? C_AMB : C_HI);
    if (seq.playing)
        play_icon(217, 4, (eng_step[TRK_DRUM] & 3) == 0 ? C_WHITE : C_HI);
    if (ui.rec)
        dot(231, 9, 4, RGB(255, 50, 50));
    else if (ui.dirty)
        dot(233, 9, 1, C_GRAY);
    cv_commit(0, 0, 0);
}

/* -------------------------------------------------------------- the views --- */
static int step_of(int col) { return ui.spage * 16 + col; }
#define GX 27
static int32_t col_x(int c) { return GX + c * 13 + (c >> 2); }   /* a pixel between beats */

#define DROW 11                                    /* drum rows: 12 of them over both bands, a gap under */
static void draw_drum(int band)
{
    int k = ui.part, v, c, len = cur_pat()->drum[k].len, cs = hits_page() ? cur_step < len ? cur_step : len - 1 : -1;
    const dpart_t *d = &cur_pat()->drum[k];
    int ph = seq.playing ? eng_step[TRK_DRUM + k] : -1;
    uint16_t col = part_col(), on_dim = dim(col, 8);
    uint32_t lmarks = lock_marks(k == PART_909 ? T_909 : T_808, ui.sel[k], ui.spage * 16) |
                      lock_marks(T_PROB, k << 4 | ui.sel[k], ui.spage * 16);
    for (v = 0; v <= NDRUM; v++) {
        int y = v * DROW + 1 - band * BAND_H, sel = v < NDRUM && v == ui.sel[k];
        const char *nm = v < NDRUM ? engine_voice_name(k == PART_909 ? T_909 : T_808, v) : "AC";
        const uint32_t *bits = v < NDRUM ? d->hit[v] : d->accent;
        int muted = v < NDRUM && ((seq.mute | seq.vmute) & (1u << (k * NDRUM + v)));
        int vl = v < NDRUM ? motion_find(proj.arr.lane, seq.ppat[k], k, T_PROB, k << 4 | v, 1) : -1;
        if (y < -DROW || y >= BAND_H)
            continue;
        if (sel)
            box(0, y - 1, 24, DROW, col);
        cv_text(5, vc(&FONT_XS, y - 1, DROW - 1), &FONT_XS, nm, sel ? C_ON : muted ? C_LINE : v < NDRUM ? C_GRAY : C_WHITE);
        for (c = 0; c < 16; c++) {
            int s = step_of(c), x = col_x(c), hit = s < NSTEPS && sm_get(bits, s);
            if (s >= len) {
                cv_rect(x + 5, y + 3, 2, 2, C_LINE);
                continue;
            }
            if (s == cs) {                             /* the cursor: its column, and the cell it edits */
                cv_rect(x - 1, y - 1, 14, DROW, dim(col, 4));
                if (sel) {
                    cv_rect(x - 1, y - 1, 14, 1, col);
                    cv_rect(x - 1, y + DROW - 2, 14, 1, col);
                    cv_rect(x - 1, y - 1, 1, DROW, col);
                    cv_rect(x + 12, y - 1, 1, DROW, col);
                }
            }
            if (v == NDRUM) {                          /* the accent row: white marks */
                if (hit)
                    box(x + 2, y + 1, 8, 6, C_WHITE);
                else
                    rbox(x + 2, y + 3, 8, 2, 1, C_LINE);
                continue;
            }
            if (!hit) {                                /* an empty step is a dot, a bigger one on the beats */
                int z = c & 3 ? 2 : 3;
                cv_rect(x + 5, y + 3, z, z, s == ph ? C_WHITE : c & 3 ? C_LINE : C_DIM);
                continue;
            }
            {   /* a softer hit is lower, a harder one has a white top */
                int pc = vl >= 0 ? proj.arr.lane[vl].val[s] : MOT_NONE, h = pc < 70 ? 2 + (DROW - 4) * pc / 70 : DROW - 2;
                box(x + 1, y + DROW - 2 - h, 10, h, muted ? C_DIM : sel ? col : on_dim);
                if (pc != MOT_NONE && pc > 70)
                    cv_rect(x + 3, y + 1, 6, 1, C_WHITE);
            }
            if (s == ph)
                box(x + 2, y + 1, 8, DROW - 6, C_WHITE);
            if (hit && sel && ((lmarks >> c) & 1u))      /* the step's own values (p-locks): a notch */
                cv_rect(x + 8, y + 1, 3, 3, C_ON);
        }
    }
}

#define ROLL_TOP 4                                 /* the 303's line: from here (both bands) ... */
#define ROLL_BOT 92                                /* ... to here; then AC, SL and the step's line */
/* PocketBrut: heights as on a staff: the naturals evenly apart (2 each), a sharp half way: their names fit one under the other */
static int note_h(int n)
{
    static const uint8_t H[12] = {0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12};
    return n / 12 * 14 + H[n % 12];
}
static int note_y(int n, int lo, int hi) { return ROLL_BOT - (note_h(n) - lo) * (ROLL_BOT - ROLL_TOP) / (hi - lo); }   /* lo, hi: heights */

/* the note step s sounds: a TIE holds the note of the NOTE it follows (its own is not played) */
static int held_note_of(const bpart_t *bp, int s)
{
    int k;
    for (k = 0; k < bp->len && bstep_gate(&bp->step[s]) == G_TIE; k++)
        s = s ? s - 1 : bp->len - 1;
    return bp->step[s].note;
}

/* the ACID page: a liquid light show of the 70s runs behind the line. The rings of a wobbling flower, in six flat colours,
 * worked out for every other pixel of every other row; it moves twelve times a second, and stands still while the sound
 * needs the machine */
#define TRIP_INK RGB(34, 16, 40)
#define TRIP_CREAM RGB(255, 246, 222)
#define TRIP_H (ROLL_BOT + 6)
static const uint16_t TRIP_C[6] = {RGB(238, 96, 28), RGB(226, 38, 112), RGB(98, 44, 150), RGB(18, 158, 150), RGB(252, 192, 34), RGB(252, 236, 204)};
static int trip_page(void)
{
    const pref_t r = pg.r[cur_page()][0];
    return !proj.set.trip_off && ui.view == V_PART && r.kind == R_ENG && r.a == T_303 && r.b >= 6;
}
static float trip_ph;                                 /* 0 .. 1: once round in six seconds */
static void draw_trip(void)
{
    static uint32_t t0;
    static uint8_t rest;
    const uint32_t now = plat_ms(), dt = now - t0;
    float wy[(240 - GX + 1) / 2 + 1], ca, sa, cx, cy;
    int x, y, i;
    if (dt >= 80u) {
        t0 = now;
        rest = plat_cpu_pct() > (rest ? 84u : 90u) || engine_guard_active();
        if (!rest) {
            trip_ph += (dt > 200u ? 0.2f : (float)dt * 0.001f) * (1.0f / 6.0f);
            if (trip_ph >= 1.0f)
                trip_ph -= 1.0f;
        }
    }
    sa = fm_sin_turns(trip_ph);
    ca = fm_sin_turns(trip_ph < 0.75f ? trip_ph + 0.25f : trip_ph - 0.75f);
    cx = 130.0f + 26.0f * sa;
    cy = 48.0f + 18.0f * ca;
#define TURN(v) ((v) - fm_floorf(v))
    for (i = 0, x = GX - 1; x < 240; x += 2, i++)
        wy[i] = 9.0f * fm_sin_turns(TURN((float)x * (1.0f / 106.8f) - trip_ph)) + 4.0f * fm_sin_turns(TURN((float)x * (1.0f / 50.3f) + 2.0f * trip_ph)) - cy;
    for (y = 0; y < TRIP_H; y += 2) {
        const float wx = (float)(GX - 1) - cx + 9.0f * fm_sin_turns(TURN((float)y * (1.0f / 81.7f) + trip_ph)) +
                         5.0f * fm_sin_turns(TURN((float)y * (1.0f / 44.0f) - 2.0f * trip_ph + 1.0f));
        uint16_t *q = cv_px + y * 240 + GX - 1, *q2 = q + 240;
        for (i = 0, x = GX - 1; x < 240; x += 2, i++) {
            const float dx = wx + (float)(2 * i), dy = ((float)y + wy[i]) * 1.25f, d2 = dx * dx + dy * dy + 0.5f;
            fm_bits_t b;
            float r, s, c, v, d;
            uint16_t p;
            int k;
            b.f = d2;                                 /* 1 / sqrt */
            b.u = 0x5F3759DFu - (b.u >> 1);
            r = b.f * (1.5f - 0.5f * d2 * b.f * b.f);
            s = dy * r;
            c = dx * r;
            d = d2 * r;
            v = d * (1.0f / 15.0f) + (d < 14.0f ? d * (1.1f / 14.0f) : 1.1f) * (s * (3.0f - 4.0f * s * s) * ca + c * (4.0f * c * c - 3.0f) * sa) + 14.0f - 6.0f * trip_ph;
            k = (int)v;                               /* (always over 0: 6.9 at the least) */
            while (k >= 6)
                k -= 6;
            p = swap16(TRIP_C[k]);
            q[0] = q2[0] = p;
            if (x + 1 < 240)
                q[1] = q2[1] = p;
            q += 2;
            q2 += 2;
        }
    }
#undef TURN
}
/* how busy the machine is, at the right of the sound's name: CPU, five bars, a number, twice a second. CUT, in red: the
 * sound has just been cut */
static void draw_cpu(int o)
{
    static uint32_t t0, x0, xt;
    static uint8_t pct, dropped, init;
    const uint32_t now = plat_ms(), x = plat_xruns();
    char t[8];
    uint16_t c;
    int i;
    if (!init || now - t0 >= 500u) {
        uint32_t p = plat_cpu_pct();
        pct = (uint8_t)(p > 199u ? 199u : init ? (pct + p + 1u) / 2u : p);
        t0 = now;
        if (init && x != x0) {
            dropped = 1;
            xt = now;
        } else if (now - xt > 3000u)
            dropped = 0;
        x0 = x;
        init = 1;
    }
    c = dropped || pct > 92 ? RGB(255, 60, 60) : pct > 82 ? C_AMB : C_GRAY;
    put_s(put_i(t, pct), "%");
    text_r(236, vc(&FONT_XS, 122, 16) - o, &FONT_XS, t, c);
    for (i = 0; i < 5; i++)
        cv_rect(186 + i * 5, 126 - o, 3, 8, pct > i * 20 ? c : C_LINE);
    text_r(182, vc(&FONT_XS, 122, 16) - o, &FONT_XS, dropped ? "CUT" : "CPU", c);
}

static void draw_303(int band, int gen)
{
    int b = bidx(), c, o = band * BAND_H, n, k, nlo, nhi, cs = -1, lit;   /* o: drawn in the screen's rows, minus the band's */
    const bpart_t *bp = &cur_pat()->bass[b];
    int ph = seq.playing ? eng_step[TRK_BASS0 + b] : -1, lo = 127, hi = 0;
    uint16_t col = part_col();
    uint32_t lmarks = gen ? 0 : lock_marks(-1, -1, ui.spage * 16);
    char t[40], *q = t;
    const int trip = !gen && trip_page(), tr = bp->transpose - 24;
    int thin;
    (void)gen;
    if (trip && !band)
        draw_trip();
    for (c = 0; c < bp->len && c < NSTEPS; c++)
        if (bstep_gate(&bp->step[c]) == G_NOTE) {      /* (a tie's own note is not played) */
            if (bp->step[c].note < lo)
                lo = bp->step[c].note;
            if (bp->step[c].note > hi)
                hi = bp->step[c].note;
            if (b == 1)
                for (n = 0; n < KDUB_N; n++) {
                    int x = kdub_get(&cur_pat()->drum[1], c, n);
                    lo = x && x < lo ? x : lo;
                    hi = x > hi ? x : hi;
                }
        }
    if (lo > hi)
        lo = hi = 12 * (bp->gen.base_oct + 1) + bp->gen.root;
    lo += tr;                                      /* as they sound: moved by TRANSP */
    hi += tr;
    nlo = lo = lo < 0 ? 0 : lo;
    nhi = hi;
    lo = note_h(lo) - 2;
    hi = note_h(hi) + 2;
    if (hi - lo < 16) {                            /* eight naturals at least */
        lo -= (16 - (hi - lo)) / 2;
        hi = lo + 16;
    }
    thin = hi - lo > 24;                           /* a wide line: thinner edges, a brick stays in its own row */
    if (notes_page() || ui.held_step >= 0) {       /* the note being moved */
        cs = ui.held_step >= 0 ? ui.held_step : cur_head(bp);
        if (cs >= bp->len || bstep_gate(&bp->step[cs]) == G_REST)
            cs = -1;
    }
    lit = kbd_held_note[b] ? kbd_held_note[b] : cs < 0 ? -1 : held_note_of(bp, cs) + tr;   /* (or the one a finger plays) */
    for (n = nlo > 24 ? nlo - 24 : 0; n <= nhi + 24; n++) {
        int h = note_h(n);
        if (h >= lo && h <= hi && (n - bp->gen.root) % 12 == 0 && !trip)
            cv_rect(GX, note_y(n, lo, hi) - o + 2, 213, 1, C_LINE);
    }
    /* a keyboard stands at the left, as in a sequencer's piano roll: the white keys with their names (when they are tall
     * enough; C always, with its octave), the black ones over them, the key of the note being moved lit */
    for (k = 0; k < 3; k++)                        /* white, black, names */
        for (n = nlo > 24 ? nlo - 24 : 0; n <= nhi + 24; n++) {
            int h = note_h(n), d = h % 14, sharp = NOTE_N[n % 12][1] != 0, top, bot;
            if (h < lo - 1 || h > hi + 1 || sharp != (k == 1))
                continue;
            top = ROLL_BOT + 2 - (h + 1 - lo) * (ROLL_BOT - ROLL_TOP) / (hi - lo);
            bot = ROLL_BOT + 2 - (h - 1 - lo) * (ROLL_BOT - ROLL_TOP) / (hi - lo);
            if (sharp) {                           /* two thirds as tall */
                int q3 = (bot - top) / 6;
                top += q3;
                bot -= q3 ? q3 : bot - top > 3;    /* (small: a line of white between two) */
            }
            top = top < 0 ? 0 : top;
            bot = bot > ROLL_BOT + 5 ? ROLL_BOT + 5 : bot;
            if (bot - top < 2)
                continue;
            if (k < 2)
                cv_rect(0, top - o, sharp ? 12 : GX - 2, bot - top - !sharp, n == lit ? col : sharp ? RGB(44, 39, 35) : RGB(255, 253, 247));
            else if (bot - top >= 8 || (d == 0 && hi - lo <= 60)) {
                put_note(t, n);
                if (d)
                    t[1] = 0;
                cv_text(d ? 16 : 13, vc(&FONT_XS, (top + bot) / 2 - 5, 10) - o, &FONT_XS, t, n == lit ? C_ON : RGB(90, 82, 74));
            }
        }
    for (c = 0; c < 16; c++) {
        int s = step_of(c), x = col_x(c), g;
        const bstep_t *st = &bp->step[s < NSTEPS ? s : 0];
        if (s >= bp->len) {
            cv_rect(x + 5, ROLL_BOT + 4 - o, 2, 2, C_LINE);
            continue;
        }
        g = bstep_gate(st);
        if (s == cur_step && notes_page()) {   /* the cursor: its column, framed */
            cv_rect(x - 1, ROLL_TOP - 4 - o, 14, ROLL_BOT - ROLL_TOP + 10, dim(col, 4));
            cv_rect(x - 1, ROLL_TOP - 4 - o, 1, ROLL_BOT - ROLL_TOP + 10, col);
            cv_rect(x + 12, ROLL_TOP - 4 - o, 1, ROLL_BOT - ROLL_TOP + 10, col);
        } else if (s == ph && trip) {                  /* the playhead: a bright bar on the picture */
            cv_rect(x - 1, 0 - o, 2, TRIP_H, TRIP_INK);
            cv_rect(x + 1, 0 - o, 2, TRIP_H, TRIP_CREAM);
        } else if (s == ph)
            cv_rect(x, ROLL_TOP - 4 - o, 12, ROLL_BOT - ROLL_TOP + 10, dim(col, 2));
        if (g != G_REST) {
            int hn = held_note_of(bp, s) + tr, y = note_y(hn, lo, hi) - o;
            uint16_t fc = s == ui.held_step || (notes_page() && s == cur_head(bp) && g == G_NOTE) ? C_WHITE : (st->flags & BS_ACCENT) ? col : dim(col, 9);
            if (trip) {                              /* cream, edged with ink, in one piece */
                const int nx = s + 1 < bp->len && c < 15 && bstep_gate(&bp->step[s + 1]) == G_TIE, from = g == G_TIE && c > 0;
                fc = TRIP_CREAM;
                cv_rect(from ? col_x(c - 1) + 11 : x - 2, y - 2 + thin, (from ? x - col_x(c - 1) - 11 : 2) + (nx ? 13 : 14), 9 - 2 * thin, TRIP_INK);
                cv_rect(from ? col_x(c - 1) + 10 : x, y, (from ? x - col_x(c - 1) - 10 : 0) + 12, 5, fc);
            } else
                box(x, y, 12, 5, fc);
            if (b == 1) {                            /* KEYS: the overdubbed notes */
                int h = s, i, k;
                for (k = 0; k < bp->len && h > 0 && bstep_gate(&bp->step[h]) == G_TIE; k++)
                    h--;
                for (i = 0; i < KDUB_N; i++)
                    if ((k = kdub_get(&cur_pat()->drum[1], h, i)) != 0)
                        box(x, note_y(k + tr, lo, hi) - o, g == G_TIE && c > 0 ? 12 : 12, 5, dim(col, 7));
            }
            if ((lmarks >> c) & 1u)                  /* the step's own values (p-locks): a notch */
                cv_rect(x + 5, y - 3, 2, 2, C_WHITE);
            if (g == G_TIE && c > 0 && !trip)        /* a tie: one brick with the note it holds */
                cv_rect(col_x(c - 1) + 6, y, x - col_x(c - 1), 5, fc);
            if ((st->flags & BS_SLIDE) && c < 15) {
                int nx = s + 1 < bp->len ? s + 1 : 0, ny = note_y(bp->step[nx].note + tr, lo, hi) - o;
                cv_line(x + 11, y + 2, x + 14, ny + 2, trip ? TRIP_INK : C_WHITE);
            }
        }
        rbox(x + 1, 101 - o, 10, 4, 2, g && (st->flags & BS_ACCENT) ? C_WHITE : C_LINE);   /* its accent, its slide */
        rbox(x + 1, 113 - o, 10, 4, 2, g && (st->flags & BS_SLIDE) ? col : C_LINE);
    }
    cv_text(3, vc(&FONT_XS, 99, 8) - o, &FONT_XS, "AC", C_GRAY);
    cv_text(3, vc(&FONT_XS, 111, 8) - o, &FONT_XS, "SL", C_GRAY);
    if (ui.held_step >= 0 || ui.rec) {   /* the step held (or being written) */
        int s = ui.held_step >= 0 ? ui.held_step : seq.playing ? kbd_rec[b].shown : ui.wpos[b];   /* (playing: the note just played) */
        const bstep_t *st = &bp->step[s];
        q = put_s(q, ui.held_step >= 0 ? "STEP " : "WRITE ");
        q = put_i(q, s + 1);
        q = put_s(q, "  ");
        q = put_note(q, held_note_of(bp, s) + bp->transpose - 24);
        if (bstep_gate(st) == G_TIE)
            q = put_s(q, " TIE");
        else if (bstep_gate(st) == G_NOTE && bass_note_len(bp, s) > 1)
            q = put_i(put_s(q, " LEN "), bass_note_len(bp, s));
        if (st->flags & BS_ACCENT)
            q = put_s(q, " ACC");
        if (st->flags & BS_SLIDE)
            put_s(q, " SLIDE");
        cv_text(4, vc(&FONT_B, 122, 16) - o, &FONT_B, t, C_WHITE);
    } else if (!gen) {                                 /* else the name of its sound */
        segs(4, vc(&FONT_S, 122, 16) - o, &FONT_S, C_GRAY, 10, "SOUND", sound_name(), 0, 0);
        if (band)
            draw_cpu(o);
    } else {                                           /* ARP: the line's scale and seed */
        char t2[16];
        q = put_s(q, ROOT_N[bp->gen.root % 12]);
        q = put_s(q, " ");
        put_s(q, TB3PO_SCALE_NAMES[bp->gen.scale % TB3PO_NSCALES]);
        put_hex(put_s(t2, "SEED "), bp->gen.seed & 0xFFFFu, 4);
        segs(4, vc(&FONT_S, 122, 16) - o, &FONT_S, C_GRAY, 18, t, t2, 0, 0);
    }
}

static void draw_break(int band)
{
    const brkpart_t *bp = &cur_pat()->brk;
    int c, ph = seq.playing ? eng_step[TRK_BRK] : -1, slice, bank, div, running;
    uint16_t col = part_col();
    uint32_t lmarks = lock_marks(-1, -1, 0);           /* (the break: its 16 steps) */
    engine_brk_state(&slice, &bank, &div, &running);
    if (!ui.outline_ok || ui.outline_slot != bp->slot_a) {
        ui.outline_ok = (uint8_t)engine_brk_outline(0, ui.outline, 232);
        ui.outline_slot = bp->slot_a;
    }
    if (band == 0) {                                   /* loop A, its 8 slices, the one sounding */
        int x;
        for (c = 0; c < 8; c++) {
            int x0 = 4 + c * 29;
            char t[2] = {(char)('1' + c), 0};
            if (running && c == slice && bank == 0)
                box(x0, 1, 28, 56, dim(col, 5));
            text_c(x0 + 14, 59, &FONT_XS, t, running && c == slice && bank == 0 ? C_WHITE : C_DIM);
        }
        for (x = 0; x < 232 && ui.outline_ok; x++) {
            int h = ui.outline[x] * 26 / 255, sl = x / 29;
            if (h)
                cv_rect(4 + x, 29 - h, 1, 2 * h, running && sl == slice && bank == 0 ? C_WHITE : col);
        }
        for (c = 1; c < 8; c++)
            cv_rect(4 + c * 29, 1, 1, 56, C_LINE);
    } else {
        const char *const *sn = engine_brk_slot_names();
        int ns = engine_brk_nslots();
        char t[40], *q = t;
        for (c = 0; c < 16; c++) {
            int x = col_x(c), on = (bp->steps >> c) & 1u;
            box(x, 2, 12, 10, on ? (c == ph ? C_WHITE : col) : (c == ph ? C_DIM : C_LINE));
            if (on && ((lmarks >> c) & 1u))            /* the step's own values (p-locks): a notch */
                cv_rect(x + 8, 3, 3, 3, C_ON);
            if (bp->slice[c]) {                        /* the step's own slice */
                char d[2] = {(char)('0' + bp->slice[c]), 0};
                text_c(x + 6, vc(&FONT_XS, 2, 10), &FONT_XS, d, on ? C_ON : C_GRAY);
            }
        }
        cv_text(3, 1, &FONT_XS, "ON", C_GRAY);
        {
            char ta[16], tb[16];
            put_s(put_s(ta, "A  "), sn[bp->slot_a % ns]);
            put_s(put_s(tb, "B  "), sn[bp->slot_b % ns]);
            segs(4, 18, &FONT_S, C_HI, 18, ta, tb, 0, 0);
            (void)q;
        }
        if (running) {
            q = put_s(t, bank ? "PLAYING B" : "PLAYING A");
            if (div > 1)
                put_i(put_s(q, "   RETRIG X"), div);
            cv_text(4, 36, &FONT_S, t, bank ? C_AMB : C_GRAY);
        }
    }
}

/* a part's lane on HOME: the 16 steps of the page its playhead is on (bits: those 16, from base) */
static void lane(int y, int p, uint32_t bits, int ph, int len, int base)
{
    int c, muted = part_muted(p);
    cv_text(3, y, &FONT_XS, PART_S[p], muted ? C_DIM : PART_COL[p]);
    for (c = 0; c < 16 && base + c < len; c++) {
        uint16_t fc = (bits >> c & 1u) ? (muted ? C_DIM : PART_COL[p]) : C_LINE;
        box(col_x(c), y + 2, 12, 9, fc);
        if (seq.playing && (ph & 15) == c)
            rbox(col_x(c) + 2, y + 12, 8, 2, 1, C_WHITE);
    }
}

static void draw_home(int band)
{
    int p, c;
    if (band == 0) {                                   /* the 16 patterns; in each, a bar per part playing it */
        int cue = seq_cue_of(&seq, PART_909), c0 = ui.pbank * 16;
        for (c = c0; c < c0 + 16; c++) {
            int x = 4 + (c - c0) * 14 + (c - c0 >= 8 ? 4 : 0);
            int in_chain = seq.chain_a != seq.chain_b &&
                           c >= (seq.chain_a < seq.chain_b ? seq.chain_a : seq.chain_b) &&
                           c <= (seq.chain_a < seq.chain_b ? seq.chain_b : seq.chain_a);
            box(x, 3, 12, 18, pattern_used(&proj.pat[c]) ? C_DIM : C_LINE);
            for (p = 0; p < NPARTS; p++) {               /* a line per part with notes here: bright where it */
                int used = part_used(&proj.pat[c], p);   /* plays now; a part playing it empty, a faint one */
                if (p != PART_808 && p != PART_BRK && (used || seq.ppat[p] == c))
                    rbox(x + 2, 5 + p * 3, 8, 2, 1, seq.ppat[p] == c ? (used ? PART_COL[p] : dim(PART_COL[p], 4))
                                                                     : dim(PART_COL[p], 7));
            }
            if (c == cue && c != seq.ppat[PART_909] && (ui.frame & 16u))
                frame(x - 1, 2, 14, 20, C_WHITE);
            if (in_chain)
                cv_rect(x, 30, 12, 2, C_AMB);
            if ((c & 3) == 0) {                         /* every fourth: its number (and so the bank) */
                char t[4];
                put_i(t, c + 1);
                cv_text(x + 1, 21, &FONT_XS, t, ui.pbank ? C_AMB : C_GRAY);
            }
        }
        for (p = 0; p < 1; p++) {
            const dpart_t *d = &pat_of(p)->drum[p];
            uint32_t bits = 0;
            int v, base = seq.playing ? (eng_step[TRK_DRUM + p] & ~15) : 0;
            for (v = 0; v < NDRUM; v++)
                bits |= d->hit[v][base >> 5] >> (base & 31);
            lane(48, p, bits & 0xFFFFu, eng_step[TRK_DRUM + p], d->len, base);
        }
    } else {
        for (p = 2; p < PART_BRK; p++) {
            uint32_t bits = 0;
            int s;
            if (p < PART_BRK) {
                const bpart_t *bp = &pat_of(p)->bass[p - NKIT];
                int base = seq.playing ? (eng_step[TRK_BASS0 + p - NKIT] & ~15) : 0;
                for (s = 0; s < 16; s++)
                    if (bstep_gate(&bp->step[base + s]) != G_REST)
                        bits |= 1u << s;
                lane((p - 2) * 16 + 1, p, bits, eng_step[TRK_BASS0 + p - NKIT], bp->len, base);
            } else {
                lane((p - 2) * 16 + 1, p, pat_of(p)->brk.steps, eng_step[TRK_BRK], 16, 0);
            }
        }
    }
}

/* SONG: a table of bars, twelve rows across the two bands (the first is the heading) */
static void draw_song(int band)
{
    const song_t *sg = song();
    int r, p, top = ui.song_sel > 5 ? ui.song_sel - 5 : 0;
    for (r = 0; r < 6; r++) {
        int row = band * 6 + r, y = r * 11, k = top + row - 1;
        char t[8];
        if (row == 0) {                                /* the heading */
            cv_text(4, vc(&FONT_XS, y, 11), &FONT_XS, "BAR", C_GRAY);
            for (p = 0; p < NPARTS; p++)
                text_c(58 + p * 36, vc(&FONT_XS, y, 11), &FONT_XS, PART_S[p], PART_COL[p]);
            continue;
        }
        if (k > sg->len || k >= NSONG)
            break;
        if (k == ui.song_sel)
            box(0, y, 236, 11, C_LINE);
        put_i(t, k + 1);
        cv_text(4, vc(&FONT_XS, y, 11), &FONT_XS, t, k == ui.song_sel ? C_WHITE : C_GRAY);
        if (seq.song_on && seq.playing && k == seq.song_pos)
            play_icon(26, y + 1, seq.song_rec ? RGB(255, 80, 70) : C_WHITE);
        if (k == sg->len) {                            /* one past the end: where the song grows */
            cv_text(50, vc(&FONT_XS, y, 11), &FONT_XS, k ? "END" : "EMPTY: WHITE KEYS ADD BARS", C_DIM);
            continue;
        }
        for (p = 0; p < NPARTS; p++) {
            int muted = sg->bar[k].mute >> p & 1u;
            t[0] = 'P';
            put_i(t + 1, sg->bar[k].pat[p] + 1);
            text_c(58 + p * 36, vc(&FONT_XS, y, 11), &FONT_XS, muted ? "-" : t, muted ? C_DIM : PART_COL[p]);
        }
        if (SONG_REP(&sg->bar[k]) > 1) {               /* a bar played more than once: x2 .. x8 */
            t[0] = 'x';
            put_i(t + 1, SONG_REP(&sg->bar[k]));
            text_r(238, vc(&FONT_XS, y, 11), &FONT_XS, t, C_WHITE);
        }
    }
}

static void draw_fx(int band)
{
    int p;
    if (band == 0) {                                   /* five parts x reverb / delay */
        cv_text(52, 0, &FONT_XS, "REVERB", C_GRAY);
        cv_text(148, 0, &FONT_XS, "DELAY", C_GRAY);
        for (p = 0; p < NPARTS; p++) {
            int y = 14 + p * 11, rv = proj.sound.v[T_MIX][p][1], dl = proj.sound.v[T_MIX][p][2];
            cv_text(3, y - 2, &FONT_XS, PART_S[p], PART_COL[p]);
            rbox(52, y + 2, 88, 6, 3, C_LINE);
            if (rv)
                rbox(52, y + 2, 6 + rv * 82 / 127, 6, 3, PART_COL[p]);
            rbox(148, y + 2, 88, 6, 3, C_LINE);
            if (dl)
                rbox(148, y + 2, 6 + dl * 82 / 127, 6, 3, PART_COL[p]);
        }
    } else {
        char a[16], u[8], t[40], *q;
        pref_value(PR(R_ENG, T_FX, 0, FX_DL_TIME), a, u);
        q = put_s(put_s(t, "DELAY "), a);
        pref_value(PR(R_ENG, T_FX, 0, FX_DL_TYPE), a, u);
        put_s(put_s(q, "  "), a);
        cv_text(4, 4, &FONT_B, t, C_HI);
        {
            char t2[20];
            put_s(put_i(put_s(t, "FEEDBACK "), proj.sound.v[T_FX][0][FX_DL_FDBK] * 100 / 127), "%");
            put_i(put_s(t2, "REVERB "), proj.sound.v[T_FX][0][FX_RV_DECAY] * 100 / 127);
            segs(4, 24, &FONT_S, C_GRAY, 18, t, t2, 0, 0);
            (void)q;
        }
    }
}

/* MIX, a drum machine's page: its eleven tracks' levels (and pans), the selected one lit */
static void draw_drum_mix(int band, int k)
{
    int t = k ? T_808 : T_909, v, o = band * BAND_H;
    uint16_t col = PART_COL[k];
    for (v = 0; v < NDRUM; v++) {
        int x = 4 + v * 21, sel = v == ui.sel[k];
        pref_t lv = find_ref(t, v, "Level"), pn = find_ref(t, v, "Pan");
        int l = lv.kind ? proj.sound.v[t][v][lv.c] : 0, pa = pn.kind ? proj.sound.v[t][v][pn.c] : 64;
        int muted = (seq.mute | seq.vmute) & (1u << (k * NDRUM + v)), fh = 96, f = l * fh / 127;
        if (sel)
            box(x, 0 - o, 19, 134, dim(col, 3));
        rbox(x + 7, 4 - o, 5, fh, 2, C_LINE);
        if (f)                                        /* the level, dim; a hit lights it up to the level */
            rbox(x + 7, 4 + fh - f - o, 5, f, 2, muted ? C_DIM : dim(col, sel ? 6 : 4));
        {
            int hf = f * eng_hit[k][v] / 255;
            if (hf > 1 && !muted)
                rbox(x + 7, 4 + fh - hf - o, 5, hf, 2, sel ? C_WHITE : col);
        }
        text_c(x + 10, vc(&FONT_XS, 104, 12) - o, &FONT_XS, engine_voice_name(t, v), sel ? C_WHITE : muted ? C_LINE : C_GRAY);
        rbox(x + 3, 123 - o, 13, 3, 1, C_LINE);          /* the pan, a mark from the middle */
        rbox(x + 3 + (pa * 10) / 127, 121 - o, 3, 7, 1, sel ? C_WHITE : C_GRAY);
    }
}

static void draw_mix(int band)
{
    int p;
    if (drum_mix_page() >= 0) {
        draw_drum_mix(band, drum_mix_page());
        return;
    }
    if (band == 0 && cur_page() == pg.n - 1) {         /* MASTER: the level over the last moments, not */
        static uint8_t hist[98];                       /* the parts (it shows the pump and the comp) */
        static uint8_t hw;
        int x, pk = 0;
        for (p = 0; p < NPARTS; p++)
            pk = eng_peak[p] > pk ? eng_peak[p] : pk;
        hist[hw++ % 98u] = (uint8_t)(pk * 62 / 32768);
        for (x = 0; x < 98; x++) {
            int h = hist[(hw + (unsigned)x) % 98u];
            cv_rect(4 + x * 2, 66 - h, 2, h + 1, part_col());
        }
    }
    if (band == 0 && cur_page() != pg.n - 1) {         /* channel strips */
        int i;
        for (i = 0; i < NVIS; i++) {
            int x, lvl, pk;
            p = VIS[i];
            x = 10 + i * 48;
            lvl = proj.sound.v[T_MIX][p][0];
            pk = eng_peak[p] * 64 / 32768;
            if (p == PART_909 && eng_peak[PART_808] * 64 / 32768 > pk)
                pk = eng_peak[PART_808] * 64 / 32768;      /* (the kick) */
            if (cur_page() == 1 && p == ui.mixsel)       /* PARTS: the part the knobs set */
                box(x - 2, 0, 30, BAND_H, dim(PART_COL[p], 3));
            rbox(x + 10, 4, 6, 64, 3, C_LINE);
            if (pk > 1)
                rbox(x + 10, 68 - pk, 6, pk, 3, part_muted(p) ? C_DIM : PART_COL[p]);
            rbox(x + 4, 67 - lvl * 64 / 127, 18, 3, 1, C_WHITE);
        }
    }
    if (band == 0) {                                   /* the master's gain reduction */
        {
            int gr = (int)(engine_gr_db() * 64.0f / 24.0f);
            gr = gr > 64 ? 64 : gr;
            rbox(206, 4, 8, 64, 4, C_LINE);
            if (gr > 1)
                rbox(206, 4, 8, gr, 4, RGB(255, 80, 60));
            cv_text(218, 2, &FONT_XS, "GR", C_GRAY);
        }
    } else {
        char t[24], a[12], u[8], *q;
        for (int i = 0; i < NVIS && cur_page() != pg.n - 1; i++)   /* the strips' names (not on MASTER) */
            p = VIS[i], text_c(10 + i * 48 + 13, 0, &FONT_XS, PART_N[p], part_muted(p) ? C_LINE : PART_COL[p]);
        if ((int)(engine_gr_db() + 0.5f))
            put_s(put_i(put_s(t, "COMP -"), (int)(engine_gr_db() + 0.5f)), "dB");
        else
            put_s(t, "COMP 0dB");
        cv_text(4, 20, &FONT_B, t, engine_gr_db() > 0.5f ? RGB(255, 110, 90) : C_GRAY);
        pref_value(PR(R_ENG, T_MST, 0, MST_PUMP), a, u);
        q = put_s(put_s(t, "PUMP "), a);
        put_s(q, u);
        cv_text(124, 20, &FONT_B, t, proj.sound.v[T_MST][0][MST_PUMP] ? C_HI : C_GRAY);
        put_s(put_i(a, (int)plat_cpu_pct()), "%");
        cv_text(4, 50, &FONT_XS, "AUDIO LOAD", C_DIM);
        cv_text(70, 50, &FONT_XS, a, plat_cpu_pct() > 85u ? RGB(255, 60, 60) : C_GRAY);
        {   /* the worst block of the last seconds, and the sound's drop-outs since power-on */
            static uint32_t t0;
            static uint8_t hold, next;
            uint32_t pk = plat_cpu_peak_pct(), x = plat_xruns();
            pk = pk > 199u ? 199u : pk;
            next = pk > next ? (uint8_t)pk : next;
            hold = next > hold ? next : hold;
            if (plat_ms() - t0 > 3000u) {
                t0 = plat_ms();
                hold = next;
                next = 0;
            }
            put_s(put_i(put_s(a, "PEAK "), hold), "%");
            cv_text(104, 50, &FONT_XS, a, engine_guard_active() || hold > 95u ? RGB(255, 60, 60) : C_GRAY);
            put_i(put_s(a, "CUTS "), x > 999u ? 999 : (int)x);
            cv_text(170, 50, &FONT_XS, a, x ? RGB(255, 60, 60) : C_GRAY);
        }
    }
}

/* PERF: the live window, or the test's progress and table */
static char *put_pct10(char *q, int v)                /* 123 -> "12.3%" */
{
    q = put_i(q, v / 10);
    *q++ = '.';
    q = put_i(q, v % 10);
    return put_s(q, "%");
}
static void draw_perf(int band)
{
    static const char *const SN[ENG_PROF_N] = {"909", "808", "BASS", "KEYS", "LEAD", "FX", "MASTER", "SEQ"};
    char t[40], *q;
    int k;
    if (band == 0) {
        q = put_s(t, "CLOCK ");
        if (perf.mhz10) {
            q = put_i(q, perf.mhz10 / 10);
            put_s(q, " MHz");
        } else
            put_s(q, plat_cycles_cpu() ? "..." : "? (NO CYCLE COUNTER)");
        cv_text(4, 2, &FONT_B, t, C_WHITE);
        q = put_i(t, plat_sysvdd_mv() / 1000);        /* SYSVDD / VDC14 as X0X set them (fm1_sys.h), under the cores */
        *q++ = '.';
        q = put_i(q, plat_sysvdd_mv() / 10 % 100);
        q = put_i(put_s(q, " / "), plat_vdc14_mv() / 1000);
        *q++ = '.';
        q = put_i(q, plat_vdc14_mv() / 10 % 100);
        put_s(q, "V");
        text_r(236, 14, &FONT_XS, t, C_DIM);
        if (plat_cpu2_on())                           /* the cores: one after the second gave up (fm1-x0x#10) */
            text_r(236, 4, &FONT_XS, "2 CORES", C_GRAY);
        else {
            q = put_s(t, "1 CORE");
            if (plat_cpu2_gave_up() == 1)
                put_i(put_s(q, ": BAD READS "), (int)plat_cpu2_bad());
            else if (plat_cpu2_gave_up() == 2)
                put_s(q, ": 2ND TIMED OUT");
            else if (plat_cpu2_gave_up() == 3)
                put_s(q, " TILL POWER-OFF");
            else if (proj.set.one_core)
                put_s(q, " (GLO)");
            text_r(236, 4, &FONT_XS, t, plat_cpu2_gave_up() ? RGB(255, 80, 60) : C_GRAY);
        }
        if (perf.test >= 0) {
            int done = perf.phase == 4;
            q = put_s(t, done ? "PERF TEST DONE" : "PERF TEST ");
            if (!done) {
                q = put_i(q, perf.test + 1);
                q = put_s(q, "/3  ");
                put_s(q, PT_N[perf.test < 3 ? perf.test : 2]);
            }
            cv_text(4, 24, &FONT_S, t, done ? C_HI : C_AMB);
            if (!done)
                cv_text(4, 46, &FONT_XS, "HOME OR PLAY: STOP", C_DIM);
            else
                cv_text(4, 46, &FONT_XS, "SHARE OF THE CPU (PEAK)  CYCLES / SAMPLE", C_DIM);
            return;
        }
        q = put_s(t, "LOAD ");
        q = put_i(q, perf.load);
        q = put_s(q, "%  PEAK ");
        q = put_i(q, perf.peak);
        q = put_s(q, "%  CUTS ");
        put_i(q, (int)plat_xruns());
        cv_text(4, 24, &FONT_S, t, C_HI);
        if (perf.stalls_on) {
            q = put_s(t, "STALLS  FETCH ");
            q = put_i(q, perf.stall[0]);
            q = put_s(q, "%  READ ");
            q = put_i(q, perf.stall[1]);
            q = put_s(q, "%  WRITE ");
            put_s(put_i(q, perf.stall[2]), "%");
        } else
            put_s(t, "STALLS OFF (KNOB 1)");
        cv_text(4, 46, &FONT_XS, t, perf.stalls_on ? C_GRAY : C_DIM);
        if (!perf.stalls_on && plat_irq_stack_size()) {   /* the interrupts' 8 KiB: the deepest so far */
            q = put_s(t, "IRQ STACK ");
            q = put_i(q, (int)plat_irq_stack_used());
            q = put_s(q, " / ");
            put_s(put_i(q, (int)plat_irq_stack_size()), " B");
            text_r(236, 46, &FONT_XS, t, plat_irq_stack_used() * 4u > plat_irq_stack_size() * 3u ? RGB(255, 80, 60) : C_GRAY);
        }
        return;
    }
    if (perf.test >= 0) {                             /* the table, so far */
        for (k = 0; k < 3; k++) {
            int y = k * 14 + 2;
            cv_text(4, y, &FONT_S, PT_N[k], perf.test == k && perf.phase != 4 ? C_AMB : C_GRAY);
            if (!perf.res_load[k])
                continue;
            q = put_pct10(t, perf.res_load[k]);
            q = put_s(q, " (");
            q = put_i(q, perf.res_peak[k]);
            put_s(q, "%)");
            cv_text(112, y, &FONT_S, t, C_WHITE);
            if (perf.res_cps[k]) {
                put_i(t, perf.res_cps[k]);
                text_r(236, y, &FONT_S, t, C_HI);
            }
        }
        if (perf.phase == 4)
            cv_text(4, 50, &FONT_XS, "SEL: RUN IT AGAIN", C_DIM);
        if (plat_irq_stack_size()) {                 /* the interrupts' stack, the deepest so far (after the test too) */
            q = put_s(t, "IRQ STACK ");
            q = put_i(q, (int)plat_irq_stack_used());
            q = put_s(q, " / ");
            put_s(put_i(q, (int)plat_irq_stack_size()), " B");
            text_r(236, 50, &FONT_XS, t, plat_irq_stack_used() * 4u > plat_irq_stack_size() * 3u ? RGB(255, 80, 60) : C_GRAY);
        }
        return;
    }
    for (k = 0; k < ENG_PROF_N; k++) {                /* each stage's share of the CPU */
        int x = (k & 1) * 118 + 4, y = (k >> 1) * 12;
        cv_text(x, y, &FONT_XS, SN[k], C_GRAY);
        put_pct10(t, perf.stage[k]);
        text_r(x + 108, y, &FONT_XS, t, C_WHITE);
    }
    {
        uint32_t c[5];
        if (plat_last_crash(c)) {                     /* a crash since power-on: its red screen's numbers, to photograph */
            q = put_hex(put_s(t, "CRASH  PC "), c[1], 8);
            put_hex(put_s(q, "  RA "), c[4], 8);
            cv_text(4, 46, &FONT_XS, t, RGB(255, 80, 60));
            q = put_hex(put_s(t, "EMU "), c[2], 8);
            put_hex(put_s(q, "  DBG "), c[3], 8);
            cv_text(4, 56, &FONT_XS, t, RGB(255, 80, 60));
        } else {
            if (perf.cps) {
                q = put_s(t, "RENDER ");
                q = put_i(q, perf.cps);
                put_s(q, " CYCLES / SAMPLE");
                cv_text(4, 44, &FONT_XS, t, C_GRAY);
            }
            cv_text(4, 55, &FONT_XS, "SEL: RUN PERF TEST", C_DIM);
        }
    }
    q = put_s(t, engine_guard_active() ? "GUARD ON  " : "GUARD ");   /* the overload guard: engaged, times */
    put_s(put_i(q, (int)eng_guard_count), "x");
    text_r(236, 55, &FONT_XS, t, engine_guard_active() ? C_AMB : C_DIM);
}

/* the readout: the knob being turned, large, across the bottom band */
/* the readout's knob (ui.touched) and its name: TEMPO, a track's own "BD  TUNE", the pattern's "P3  LENGTH" */
static const char *readout_name(pref_t *rp)
{
    static char t[24];
    const char *nm;
    pref_t r;
    if (ui.touched == 4) {
        *rp = PR(R_TEMPO, 0, 0, 0);
        return "TEMPO";
    }
    r = *rp = pg.r[cur_page()][ui.touched];
    nm = caps_of(pref_name(r));
    if (track_page()) {
        put_s(put_s(put_s(t, engine_voice_name(ui.part == PART_909 ? T_909 : T_808, ui.sel[ui.part])), "  "), nm);
        nm = t;
    } else if (in_pattern(r)) {                          /* (it changes with the pattern) */
        int pp = r.kind == R_DLEN || r.kind == R_DRATE ? r.a : r.kind >= R_BLEN && r.kind <= R_BTRANS ? NKIT + r.a
                 : r.kind == R_SWING ? PART_909 : part_view() ? ui.part : PART_909;
        put_s(put_s(put_i(put_s(t, "P"), seq.ppat[pp] + 1), "  "), nm);
        nm = t;
    }
    return nm;
}

static void draw_readout(void)
{
    char num[16], unit[8];
    pref_t r;
    int32_t w, x;
    const char *nm = readout_name(&r);
    pref_value(r, num, unit);
    {   /* one row: the name on the left, the value (+ unit) on the right, both on the box's middle */
        const int32_t bx = 8, by = 14, bw = 224, bh = 50;
        const felucca_font_t *vf = &FONT_L;           /* the big face has numbers only: a name in the next size */
        int32_t ly, uw = unit[0] ? tw(&FONT_S, unit) + 3 : 0;
        const char *q;
        for (q = num; *q; q++)
            if ((uint8_t)*q > '9')
                vf = &FONT_M;
        ly = vc(vf, by, bh);
        box(bx, by, bw, bh, C_ON);
        frame(bx, by, bw, bh, part_col());
        cv_text(bx + 12, vc(&FONT_B, by, bh), &FONT_B, nm, C_GRAY);
        w = tw(vf, num);
        x = bx + bw - 12 - uw - w;
        cv_text(x, ly, vf, num, C_WHITE);
        if (unit[0])
            cv_text(bx + bw - 12 - uw + 3, base_y(vf, ly, &FONT_S), &FONT_S, unit, C_GRAY);
    }
}

/* a list over the main area: six rows of 24 px */
static void draw_list(int band)
{
    int i;
    for (i = 0; i < 3; i++) {
        int row = ui.list_top + band * 3 + i, y = i * 23, sel = row == ui.list_sel;
        pref_t r;
        char num[16], unit[8];
        const x0x_param_t *d;
        if (row >= ui.list_n)
            break;
        r = list_rows[row];
        if (r.kind == R_HDR) {                         /* a section: whose values follow */
            char t[28];
            hdr_name(r.a, t);
            cv_text(8, vc(&FONT_XS, y + 4, 16), &FONT_XS, t, C_AMB);
            cv_rect(8, y + 19, 220, 1, C_LINE);
            continue;
        }
        d = pref_desc(r);
        if (sel)
            box(0, y + 1, 232, 21, dim(part_col(), 6));
        cv_text(8, vc(sel ? &FONT_B : &FONT_S, y + 1, 18), sel ? &FONT_B : &FONT_S, caps_of(pref_name(r)), sel ? C_WHITE : C_GRAY);
        if (r.kind == R_ACT) {                         /* an action: the return arrow */
            uint16_t ac = sel ? C_WHITE : C_DIM;
            cv_rect(212, y + 12, 12, 2, ac);
            cv_rect(222, y + 6, 2, 7, ac);
            cv_line(212, y + 13, 216, y + 9, ac);
            cv_line(212, y + 13, 216, y + 17, ac);
            continue;
        }
        pref_value(r, num, unit);
        {
            const felucca_font_t *nf = sel ? &FONT_B : &FONT_S;
            int32_t ny = vc(nf, y + 1, 18), ux = 226 - tw(&FONT_XS, unit);
            cv_text(ux, base_y(nf, ny, &FONT_XS), &FONT_XS, unit, C_GRAY);
            text_r(unit[0] ? ux - 2 : 226, ny, nf, num, sel ? C_WHITE : C_HI);
        }
        if (d && !d->names && d->max >= 24) {          /* a continuous value: its bar */
            int v = pref_get(r);
            rbox(108, y + 18, 70, 3, 1, C_LINE);
            if (v)
                rbox(108, y + 18, 3 + v * 67 / d->max, 3, 1, sel ? part_col() : C_DIM);
        }
    }
    if (ui.list_n > 6) {                               /* the scrollbar */
        int h = 2 * BAND_H * 6 / ui.list_n, y = 2 * BAND_H * ui.list_top / ui.list_n - band * BAND_H;
        rbox(235, 0, 3, BAND_H, 1, C_LINE);
        rbox(235, y, 3, h, 1, C_HI);
    }
}

static void draw_ask(int band)
{
    uint16_t red = pal_top ? RGB(255, 80, 60) : RGB(176, 10, 20);
    if (band == 0) {
        frame(6, 10, 228, 62, red);
        cv_rect(7, 71, 226, 1, C_ON);
        text_c(120, 24, &FONT_B, ui.ask_q[0], C_WHITE);
        text_c(120, 46, &FONT_S, ui.ask_q[1], C_GRAY);
    } else {
        cv_rect(6, 0, 1, 44, red);
        cv_rect(233, 0, 1, 44, red);
        cv_rect(7, 44, 226, 1, red);
        box(22, 10, 92, 24, red);
        text_c(68, vc(&FONT_B, 10, 24), &FONT_B, "SEL  YES", C_ON);
        frame(126, 10, 92, 24, C_GRAY);
        text_c(172, vc(&FONT_B, 10, 24), &FONT_B, "HOME  NO", C_GRAY);
    }
}

static void draw_help(int band)
{
    const char *l[HELP_LINES];
    int n = help_lines(ui.help - 1, l), k;
    uint16_t c = part_col();
    if (band == 0) {
        box(6, 4, 228, 24, c);
        text_c(120, vc(&FONT_B, 4, 24), &FONT_B, BTN_LABEL[ui.help - 1], C_ON);
    }
    for (k = 0; k < n; k++) {                            /* evenly spaced; a line across the bands in both */
        int32_t y = 34 + k * 18 - band * BAND_H;
        if (y > -18 && y < BAND_H)
            text_c(120, y, &FONT_XS, l[k], C_WHITE);
    }
}

#ifdef X0X_HOST
/* every card, on every kind of screen, fits the screen: 1 = yes (prints the first that does not) */
static int help_fits(void)
{
    static const uint8_t views[] = {V_PART, V_SEQ, V_HOME, V_SONG, V_FX, V_MIX};
    const char *l[HELP_LINES];
    ui_t keep = ui;
    uint8_t keep_any = any_button;
    int b, p, v, kb, n, k, ok = 1;
    for (v = 0; v < (int)sizeof views; v++)
        for (p = 0; p < NPARTS; p++)
            for (kb = 0; kb < 2; kb++)
                for (b = 0; b < NB; b++) {
                    ui.view = views[v];
                    ui.part = (uint8_t)p;
                    ui.rec = (uint8_t)kb;
                    {
                        const char *fa, *fb, *fc;
                        int32_t w;
                        ui.overlay = (uint8_t)(b % 3);           /* none, a list, a question */
                        ui.rec = (uint8_t)(b & 2);
                        any_button = (uint8_t)(b != 0);
                        footer_text(&fa, &fb, &fc);
                        w = 4 + tw(&FONT_T, fa) + (fb ? FOOT_GAP + tw(&FONT_T, fb) : 0) + (fc ? FOOT_GAP + tw(&FONT_T, fc) : 0);
                        if (w > 236) {
                            if (ok)
                                printf("footer too wide: \"%s / %s / %s\" (%d px)\n", fa, fb ? fb : "", fc ? fc : "", (int)w);
                            ok = 0;
                        }
                    }
                    n = help_lines(b, l);
                    if (n < 1 || n > HELP_LINES)
                        ok = 0;
                    for (k = 0; k < n; k++)
                        if (tw(&FONT_XS, l[k]) > 224) {
                            if (ok)
                                printf("help card too wide: %s: \"%s\" (%d px)\n", BTN_LABEL[b], l[k], (int)tw(&FONT_XS, l[k]));
                            ok = 0;
                        }
                }
    ui = keep;
    any_button = keep_any;
    return ok;
}
#endif

/* the footer: one line at the bottom of the main area, what the keys do on this screen (until the
 * first button, how to find out what any of them does) */
static uint16_t footer_text(const char **a, const char **b, const char **c)
{
    *a = *b = *c = 0;
    if (!any_button) {
        *a = "HOLD ANY BUTTON: WHAT IT DOES";
        return C_GRAY;
    }
    if ((ui.btn & (1u << B_HOME)) && ui.overlay == O_NONE) {   /* HOME held: what it does with the others */
        if (engine_stut_now()) {
            *a = "IT GOES BY ITSELF";
            *b = "KNOB 3 LEFT: STOP IT";
            return C_HI;
        }
        if (engine_build_now() >= BUILD_MIN) {
            *a = "LET GO: THE DROP";
            *b = "KNOB 2 DOWN: NO DROP";
            return C_HI;
        }
        *a = "KNOB 2: BUILD";
        *b = "KNOB 3: STUTTER";
        *c = "BLACK 1-4: MUTE";
        return C_HI;
    }
    if (ui.overlay == O_ASK) {
        *a = "SEL: YES";
        *b = "HOME: NO";
    } else if (ui.overlay == O_LIST) {
        *a = "SELECT: MOVE";
        *b = "ALGO: CHANGE";
        *c = "HOME: BACK";
    } else if (ui.view == V_HOME) {
        *a = "HOME+WHITE: PATTERN";
        *b = "HOME+KNOB 2,3: BUILD";
    } else if (ui.view == V_SONG) {
        *a = "WHITE: THE BAR'S PATTERN";
        *b = "BLACK: MUTE";
    } else if (mix_parts()) {
        *a = "BLACK 1-4: PART";
        *b = "HOME+BLK: MUTE";
    } else if (drum_mix_page() >= 0) {
        *a = "BLACK: TRACK";
        *b = "HOME+BLK: MUTE";
    } else if (ui.view == V_FX || ui.view == V_MIX) {
        *a = "AGAIN: NEXT PAGE";
        *b = "SEL: ALL AS A LIST";
    } else if (notes_page() && !ui.rec) {
        *a = "KNOB 1: GO TO A STEP";
        *b = "KNOB 2: PUT A NOTE, TUNE IT";
    } else if (hits_page()) {
        *a = "KNOB 1: GO TO A STEP";
        *b = "KNOB 4: HIT, VELOCITY";
    } else if (is_drum()) {
        *a = "BLACK: TRACK";
        *b = "WHITE: STEP";
        *c = "HOME: THE PARTS";
    } else if (is_303() && ui.rec) {
        *a = "KEYS WRITE NOTES";
        *b = seq.playing || engine_count() ? "HOME+REC: UNDO" : "THE FIRST ONE STARTS";
    } else if (kbd_on()) {
        *a = "FREE PLAY: KEYS PLAY";
        *b = "OCT: OCTAVE";
        *c = "REC: WRITE";
    } else if (is_303()) {
        *a = "PRESS: ON";
        *b = "TAP: OFF";
        *c = "HOLD + KNOBS: EDIT";
    } else {
        *a = "STEP + 1-8: PIN A SLICE";                /* (1-8 play the slices numbered above) */
        *b = "9 REV 10 HALF 11 STUT";
    }
    return C_DIM;
}
#define FOOT_Y 71                     /* in the knob row: its last line, in the tiny face */
static void draw_footer(void)
{
    const char *a, *b, *c;
    uint16_t col = footer_text(&a, &b, &c);
    segs(4, vc(&FONT_T, FOOT_Y, 9), &FONT_T, col, FOOT_GAP, a, b, c, 0);
}

static void draw_main(void)
{
    int band, readout = ui.touched >= 0 && (int32_t)(ui.touch_until - plat_ms()) > 0 && ui.overlay == O_NONE;
    if (!readout)
        ui.touched = -1;
    cv_begin(240, 2 * BAND_H, C_ON);           /* both bands, then one transfer: no tear between them */
    for (band = 0; band < 2; band++) {
        cv_band(band * BAND_H, BAND_H);
        if (ui.help)
            draw_help(band);
        else if (ui.overlay == O_ASK)
            draw_ask(band);
        else if (ui.overlay == O_LIST)
            draw_list(band);
        else if (ui.view == V_HOME)
            draw_home(band);
        else if (ui.view == V_FX)
            draw_fx(band);
        else if (ui.view == V_MIX)
            draw_mix(band);
        else if (ui.view == V_SONG)
            draw_song(band);
        else if (ui.view == V_PERF)
            draw_perf(band);
        else if (is_drum())
            draw_drum(band);
        else if (is_303())
            draw_303(band, 0);
        else
            draw_break(band);
        if (band == 1 && readout)
            draw_readout();
    }
    cv_band(0, 2 * BAND_H);
    cv_commit_rect(1, 0, MAIN_Y);
}

/* -------------------------------------------------------------- knob strip --- */
static void cell_value(int cx, int y, const char *num, const char *unit, uint16_t c)
{
    int32_t w = tw(&FONT_B, num) + (unit[0] ? tw(&FONT_XS, unit) + 1 : 0), x = cx - w / 2;
    x = cv_text(x, y, &FONT_B, num, c);
    if (unit[0])
        cv_text(x + 1, base_y(&FONT_B, y, &FONT_XS), &FONT_XS, unit, C_GRAY);
}

/* what the knob strip shows, hashed: it is only redrawn when this changes (the arcs cost a
 * square root and an arctangent per pixel; most frames nothing in the strip moves) */
static uint32_t knobs_sig(void)
{
    uint32_t h = 2166136261u, i;
    int pgi = cur_page();
#define MIXIN(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
    MIXIN(ui.view);
    MIXIN(ui.part);
    MIXIN(pgi);
    MIXIN(ui.touched);
    MIXIN(ui.held_step);
    if (notes_page())
        for (MIXIN(cur_step), i = 0; i < NSTEPS; i++)
            MIXIN(cur_pat()->bass[bidx()].step[i].note | cur_pat()->bass[bidx()].step[i].flags << 8);
    if (hits_page()) {
        int cs = cur_step < cur_pat()->drum[ui.part].len ? cur_step : cur_pat()->drum[ui.part].len - 1, v = ui.sel[ui.part];
        MIXIN(cur_step);
        MIXIN(sm_get(cur_pat()->drum[ui.part].hit[v], cs) ? vel_get(seq.ppat[ui.part], ui.part, v, cs) : 0);
    }
    MIXIN(lock_step() + 1);
    MIXIN(proj.set.palette);
    MIXIN(proj.set.trip_off);
    MIXIN(ui.sel[0] | ui.sel[1] << 8);
    MIXIN(seq.ppat[ui.part]);
    MIXIN(ui.song_sel);
    {
        const char *fa, *fb, *fc;
        MIXIN(footer_text(&fa, &fb, &fc));
        MIXIN((uintptr_t)fa ^ ((uintptr_t)fb << 3) ^ ((uintptr_t)fc << 7));
        MIXIN(pg.n);
    }
    for (i = 0; i < 4; i++) {
        pref_t r = pg.r[pgi][i];
        MIXIN(r.kind | r.a << 8 | r.b << 16 | (uint32_t)r.c << 24);
        MIXIN(pref_get(r));
        MIXIN(has_motion(r) | (motion_now(r) + 1) << 1);
        MIXIN(lock_of(r, lock_step()) + 1);
    }
    if (ui.held_step >= 0) {
        const bstep_t *st = &cur_pat()->bass[bidx()].step[ui.held_step];
        MIXIN(st->note | st->flags << 8);
    }
#undef MIXIN
    return h;
}

static int strcmp_s(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a != *b;
}

/* the knob row's tag: whose knobs these are (BD, 909 KIT, P3 PATTERN, 909 MIX: BD, 303A STEP 5) */
static void knob_tag(char *t)
{
    int g = pg.group[cur_page()], dm = drum_mix_page();
    const char *ti = pg.title[cur_page()];
    if (lock_step() >= 0)
        put_i(put_s(put_s(t, is_drum() ? engine_voice_name(ui.part == PART_909 ? T_909 : T_808, ui.sel[ui.part])
                                        : PART_N[ui.part]), " P-LOCK STEP "), lock_step() + 1);
    else if (line_view() && is_303() && ui.held_step >= 0)
        put_i(put_s(put_s(t, PART_N[ui.part]), " STEP "), ui.held_step + 1);
    else if (dm >= 0)
        put_s(put_s(put_s(t, ti), ": "), engine_voice_name(dm ? T_808 : T_909, ui.sel[dm]));
    else if (ui.view == V_MIX && cur_page() == 1)
        put_s(put_s(t, "PARTS: "), PART_N[ui.mixsel]);
    else if (g == GR_PAT)
        put_s(put_s(put_i(put_s(t, "P"), seq.ppat[ui.part] + 1), " "), ti);
    else if (g == GR_KIT || g == GR_SOUND)
        put_s(put_s(put_s(t, PART_N[ui.part]), " "), ti);
    else
        put_s(t, ti);
    {   /* a section over several pages (same name): which of them, "BD (1/2)" */
        int p = cur_page(), a = p, b = p;
        while (a > 0 && !strcmp_s(pg.title[a - 1], ti))
            a--;
        while (b + 1 < pg.n && !strcmp_s(pg.title[b + 1], ti))
            b++;
        if (b > a) {
            char *q = t;
            while (*q)
                q++;
            put_s(put_i(put_s(put_i(put_s(q, " ("), p - a + 1), "/"), b - a + 1), ")");
        }
    }
}

static void draw_knobs(void)
{
    static uint32_t last_sig;
    int i, pgi = cur_page();
    uint32_t sig = knobs_sig();
    if (sig == last_sig && blit_hash[3])
        return;
    last_sig = sig;
    cv_begin(240, KNOB_H, C_ON);
    {   /* the rule; at its right end, where you are: the tag, then the page dots */
        char t[28];
        int d0 = 0, dn = pg.n, dots;                  /* a part: the dots are the button's own pages */
        int32_t xd, xt;
        if (ui.view == V_PART) {
            d0 = sec_first(cur_sec());
            for (dn = d0; dn < pg.n && pg.sec[dn] == cur_sec(); dn++)
                ;
        }
        dots = dn - d0 > 1 && ui.view != V_GLO && !part_view() && ui.view != V_MIX;   /* (those say it in the header) */
        xd = 237 - (dots ? (dn - d0) * 5 : 0);
        knob_tag(t);
        xt = xd - (dots ? 5 : 0) - tw(&FONT_XS, t);
        if (is_303() && trip_page())                  /* a ribbon in the picture's colours */
            for (i = 0; i * 18 < xt - 5; i++)
                cv_rect(i * 18, 4, i * 18 + 18 > xt - 5 ? xt - 5 - i * 18 : 18, 3, TRIP_C[i % 5]);
        else
            cv_rect(0, 5, xt - 5, 1, C_LINE);
        cv_text(xt, vc(&FONT_XS, 0, 11), &FONT_XS, t, C_HI);
        if (dots) {
            int k;
            for (k = d0; k < dn; k++)
                cv_rect(xd + (k - d0) * 5, 4, 3, 3, k == cur_page() ? C_HI : C_LINE);
        }
    }
    draw_footer();
    if (line_view() && is_303() && ui.held_step >= 0) {     /* SEQ: the held step's own knobs */
        static const char *const SN[4] = {"NOTE", "GATE", "ACCENT", "SLIDE"};
        static const char *const G[3] = {"REST", "NOTE", "TIE"};
        const bpart_t *bp = &cur_pat()->bass[bidx()];
        const bstep_t *st = &bp->step[ui.held_step];
        for (i = 0; i < 4; i++) {
            char v[12];
            int cx = i * 60 + 30;
            if (i)
                cv_rect(i * 60, 14, 1, 50, C_LINE);
            if (i == 0)
                put_note(v, held_note_of(bp, ui.held_step) + bp->transpose - 24);
            else if (i == 1 && bstep_gate(st) == G_NOTE && bass_slides_on(bp, ui.held_step))
                put_s(v, "SLIDE");
            else if (i == 1 && bstep_gate(st) == G_NOTE && bass_note_len(bp, ui.held_step) > 1)
                put_i(put_s(v, "LEN"), bass_note_len(bp, ui.held_step));
            else if (i == 1)
                put_s(v, G[bstep_gate(st)]);
            else if (i == 2)
                bstep_gate(st) == G_NOTE ? (void)put_i(v, note_vel(bidx(), bp, ui.held_step)) : (void)put_s(v, "-");
            else
                put_s(v, (st->flags & (i == 2 ? BS_ACCENT : BS_SLIDE)) ? "ON" : "OFF");
            text_c(cx, vc(&FONT_XS, 13, 10), &FONT_XS, i == 2 ? "VELOCITY" : SN[i], C_GRAY);
            text_c(cx, vc(&FONT_M, 30, 34), &FONT_M, v, C_WHITE);
        }
        cv_commit(3, 0, KNOB_Y);
        return;
    }
    if (hits_page()) {
        static const char *const HN[4] = {"STEP", "SOUND", "MOVE", "VELOCITY"};
        int p = ui.part, len = cur_pat()->drum[p].len, s = cur_step < len ? cur_step : len - 1, v = ui.sel[p];
        int on = sm_get(cur_pat()->drum[p].hit[v], s) != 0;
        for (i = 0; i < 4; i++) {
            char t[12];
            int cx = i * 60 + 30, j;
            if (i)
                cv_rect(i * 60, 14, 1, 50, C_LINE);
            put_s(t, "-");
            if (i == 0)
                put_i(t, s + 1 + (in_chain(seq.ppat[p]) ? (seq.ppat[p] - chain_lo()) * NSTEPS : 0));
            else if (i == 1)
                put_s(t, engine_voice_name(T_909, v));
            else if (i == 2 && on)
                for (j = 0, t[0] = 0; j < 8; j++) {
                    cv_rect(cx - 14 + j, 47 - j, 1, 2 * j + 1, C_WHITE);
                    cv_rect(cx + 14 - j, 47 - j, 1, 2 * j + 1, C_WHITE);
                }
            else if (i == 3)
                on ? (void)put_i(t, vel_get(seq.ppat[p], p, v, s)) : (void)put_s(t, "OFF");
            text_c(cx, vc(&FONT_XS, 13, 10), &FONT_XS, HN[i], C_GRAY);
            text_c(cx, vc(&FONT_M, 30, 34), &FONT_M, t, i ? C_WHITE : part_col());
        }
        cv_commit(3, 0, KNOB_Y);
        return;
    }
    if (notes_page()) {
        static const char *const CN[4] = {"STEP", "NOTE", "MOVE", "LENGTH"};
        const bpart_t *bp = &cur_pat()->bass[bidx()];
        int s = cur_head(bp), on = bstep_gate(&bp->step[s]) == G_NOTE;
        for (i = 0; i < 4; i++) {
            char v[12];
            int cx = i * 60 + 30;
            if (i)
                cv_rect(i * 60, 14, 1, 50, C_LINE);
            put_s(v, "-");
            if (i == 0)
                put_i(v, cur_step + 1 + (in_chain(seq.ppat[ui.part]) ? (seq.ppat[ui.part] - chain_lo()) * NSTEPS : 0));
            else if (i == 1 && on)
                put_note(v, bp->step[s].note + bp->transpose - 24);
            else if (i == 2 && on) {                  /* two arrows */
                int k;
                for (k = 0, v[0] = 0; k < 8; k++) {
                    cv_rect(cx - 14 + k, 47 - k, 1, 2 * k + 1, C_WHITE);
                    cv_rect(cx + 14 - k, 47 - k, 1, 2 * k + 1, C_WHITE);
                }
            }
            else if (i == 3)
                on ? (void)put_i(v, bass_note_len(bp, s)) : (void)put_s(v, "OFF");
            text_c(cx, vc(&FONT_XS, 13, 10), &FONT_XS, CN[i], C_GRAY);
            text_c(cx, vc(&FONT_M, 30, 34), &FONT_M, v, i ? C_WHITE : part_col());
        }
        cv_commit(3, 0, KNOB_Y);
        return;
    }
    for (i = 0; i < 4; i++) {
        pref_t r = pg.r[pgi][i];
        const x0x_param_t *d = pref_desc(r);
        char num[16], unit[8];
        int cx = i * 60 + 30, val, touched = ui.touched == i;
        uint16_t col = drum_mix_page() >= 0 ? PART_COL[drum_mix_page()] : part_col();   /* MIX: 909 in the 909's */
        static const uint8_t TK[4] = {1, 0, 3, 2};
        if (is_303() && trip_page())
            col = TRIP_C[TK[i & 3]];                   /* the ACID page: a colour a knob */
        if (i)
            cv_rect(i * 60, 14, 1, 50, C_LINE);
        if (!d)
            continue;
        if (touched)
            box(i * 60 + 2, 11, 56, 56, dim(col, 4));
        text_c(cx, vc(&FONT_XS, 13, 10), &FONT_XS, caps_of(pref_name(r)), touched ? C_WHITE : C_GRAY);
        val = pref_get(r);
        if (lock_step() >= 0) {                        /* a held step: its own value (amber mark: locked) */
            int lv = lock_of(r, lock_step());
            if (lv >= 0)
                val = lv;
            if (lockable(r))
                dot(i * 60 + 52, 17, 2, lv >= 0 ? C_AMB : C_LINE);
        } else if (has_motion(r)) {                    /* recorded motion: a mark, and what it plays now */
            int mv = motion_now(r);
            dot(i * 60 + 52, 17, 2, mv >= 0 ? C_WHITE : C_DIM);
            if (mv >= 0)
                val = mv;
        }
        if (d->names && d->max < 12) {                 /* a switch: its positions as pips (more: a ring) */
            int n = d->max + 1, k, pw = n > 6 ? 3 : 6, gap = 2, w0 = n * (pw + gap) - gap;
            for (k = 0; k < n; k++)
                box(cx - w0 / 2 + k * (pw + gap), 33, pw, 9, k == val ? col : C_LINE);
        } else {
            arc(cx, 38, 12, d->max ? (float)val / (float)d->max : 0.0f, C_LINE, col,
                r.kind == R_BTRANS || is_pan(r) || (r.kind == R_ENG && r.a == T_303 && r.b >= 6 && r.c < 3) || (r.kind == R_ENG && r.a == T_MST && r.c == MST_DJF));   /* from the middle */
        }
        pref_value_of(r, val, num, unit);
        cell_value(cx, vc(&FONT_B, 53, 13), num, unit, touched ? C_WHITE : C_HI);
    }
    cv_commit(3, 0, KNOB_Y);
}

/* ===================================================================== LEDs === */
/* PocketBrut: the keys' lights on BASS, KEYS and LEAD. An instrument that has notes: the keys that were played, dim, each
 * bright as it passes. One that is empty, or while recording: what the others play, to play along with: the notes of
 * their chords in every octave, dim; playing, the ones that sound now. (The bass only when nothing else
 * plays.) Nothing anywhere: the Cs */
static int line_chord(int b, int note, int *c)        /* what line b sounds for a note of its pattern */
{
    const uint8_t *v = proj.sound.v[T_303][b == 1 ? 1 : 4];
    c[0] = note;
    return (b == 1 && v[KEYS_VOLUME]) || (b == 2 && v[LEAD_ARP]) ? keys_chord(v[KEYS_CHORD], note, c) : 1;
}
static uint32_t light_of(int n)                         /* the key that plays n, or the nearest octave of it */
{
    n -= kbd_note(0);
    while (n < 0) n += 12;
    while (n >= NKEYS) n -= 12;
    return n >= 0 ? 1u << n : 0;
}
static uint32_t lights_of(int n)                        /* n in every octave */
{
    uint32_t m = 0;
    int i;
    for (i = 0; i < NKEYS; i++)
        if ((kbd_note(i) - n) % 12 == 0)
            m |= 1u << i;
    return m;
}
/* line b's notes, as lights: all of the take, or only step `at`'s; as they were played, or as they sound */
static uint32_t line_keys(int b, int at, int sound)
{
    int own = seq.ppat[PART_303A + b], lo = in_chain(own) && at < 0 ? chain_lo() : own, hi = in_chain(own) && at < 0 ? chain_hi() : own;
    int p, s, i, n, t, c[KEYS_NOTES];
    uint32_t m = 0;
    for (p = lo; p <= hi; p++) {
        const bpart_t *bp = &proj.pat[p].bass[b];
        for (s = at < 0 ? 0 : at; s < bp->len && s < NSTEPS && (at < 0 || s == at); s++) {
            int h = s;
            if (at >= 0)
                for (i = 0; i < bp->len && h > 0 && bstep_gate(&bp->step[h]) == G_TIE; i++)
                    h--;                              /* held: the note it began with */
            if (bstep_gate(&bp->step[h]) != G_NOTE)
                continue;
            t = bp->step[h].note + bp->transpose - 24;
            n = 1;
            c[0] = t;
            if (sound)
                n = line_chord(b, t, c);
            for (i = 0; i < n; i++)
                m |= sound ? lights_of(c[i]) : light_of(c[i]);
            for (i = 0; i < KDUB_N && b == 1; i++)
                if ((t = kdub_get(&proj.pat[p].drum[1], h, i)) != 0)
                    m |= sound ? lights_of(t + bp->transpose - 24) : light_of(t + bp->transpose - 24);
        }
    }
    return m;
}
/* the n-th note of line b's take, in order, as it was played; -1: there are fewer */
static int nth_note(int b, int n)
{
    int own = seq.ppat[PART_303A + b], lo = in_chain(own) ? chain_lo() : own, hi = in_chain(own) ? chain_hi() : own, p, s;
    for (p = lo; p <= hi; p++)
        for (s = 0; s < proj.pat[p].bass[b].len && s < NSTEPS; s++)
            if (bstep_gate(&proj.pat[p].bass[b].step[s]) == G_NOTE && n-- == 0)
                return proj.pat[p].bass[b].step[s].note + proj.pat[p].bass[b].transpose - 24;
    return -1;
}
/* stopped, on an instrument that has notes: a reminder, silent. Coming to it, its notes light one after the other, in
 * order (the first 16); then the first one blinks. Played, the next one does, and so on; left alone, the first again */
#define RE_NOTE 420u
static struct { uint32_t t0, press; uint8_t part, playing, showing, at, pat; } re;
static void remind_key(int n)                          /* a key played n */
{
    int want = nth_note(bidx(), re.at);
    re.showing = 0;
    re.press = plat_ms();
    if (want >= 0 && light_of(want) == light_of(n))
        re.at++;
    else if (re.at && (want = nth_note(bidx(), 0)) >= 0 && light_of(want) == light_of(n))
        re.at = 1;
    if (nth_note(bidx(), re.at) < 0)
        re.at = 0;
}
static uint32_t remind(void)
{
    uint32_t now = plat_ms(), t = now - re.t0;
    int n, own = seq.ppat[ui.part];
    if (in_chain(own))                                /* (one take, whatever pattern of it is on screen) */
        own = chain_lo();
    if (re.part != ui.part || re.playing != seq.playing || (re.pat != own && !seq.playing)) {   /* another pattern: its notes */
        re.showing = re.part != ui.part || re.pat != own;
        re.part = ui.part;
        re.pat = (uint8_t)own;
        re.playing = seq.playing;
        re.t0 = now;
        re.at = 0;
        t = 0;
    }
    if (re.showing) {
        n = t / RE_NOTE < 16u ? nth_note(bidx(), (int)(t / RE_NOTE)) : -1;
        if (n >= 0)
            return t % RE_NOTE < RE_NOTE - 90u ? light_of(n) : 0;
        re.showing = 0;
    }
    if (re.at && now - re.press > 4000u)
        re.at = 0;
    n = nth_note(bidx(), re.at);
    return n >= 0 && now % 500u < 250u ? light_of(n) : 0;
}
static void note_lights(uint32_t *k, uint32_t *d)
{
    static uint32_t all, tag;                         /* the dim ones: made again now and then (they cost a walk) */
    static uint8_t guide, src;
    uint32_t now = ui.frame >> 3 << 4 | (uint32_t)ui.part << 1 | (ui.rec != 0);
    int b = bidx(), i;
    if (now != tag || !all) {
        tag = now;
        all = line_keys(b, -1, 0);
        guide = !all || ui.rec;
        src = 0;
        if (guide) {
            uint32_t o = 0;
            for (i = NBASS - 1; i >= 0; i--)          /* LEAD, KEYS, then the bass if they are silent */
                if (i != b && (i || !o)) {
                    uint32_t x = line_keys(i, -1, 1);
                    o |= x;
                    src |= (uint8_t)(x ? 1u << i : 0);
                }
            if (o)
                all = o;
            else
                guide = 0;
        }
        for (i = 0; i < NKEYS && !all; i++)
            if (i % 12 == 7)                          /* F3 = 0: C4 = 7, C5 = 19 */
                *d |= 1u << i;
    }
    i = (int)remind();                                /* (kept up to date while it plays too) */
    if (!seq.playing) {                               /* all of it soft: one note at a time, then the next one blinking */
        if (guide || !all)
            *d |= all;
        else if (re.showing)
            *d |= (uint32_t)i;
        else
            *d |= i || nth_note(b, re.at) < 0 ? all : all & ~light_of(nth_note(b, re.at));
        return;
    }
    if (!guide) {                                     /* its own notes: soft, the one that sounds bright */
        *d |= all;
        *k |= line_keys(b, eng_step[TRK_BASS0 + b], 0);
    } else {                                          /* the others': soft too, the chord that sounds alone while it does */
        uint32_t x;
        i = src & 2 ? 1 : src & 4 ? 2 : 0;            /* KEYS, else LEAD, else the bass */
        x = line_keys(i, eng_step[TRK_BASS0 + i], 1);
        *d |= x ? x : all;
    }
}

static void leds(void)
{
    uint32_t b = 0, k = 0, d = 0, i;
    int blink = (ui.frame & 8u) != 0;
    if (seq.playing && eng_step[TRK_DRUM] % 4 == 0)
        b |= 1u << B_PLAY;
    if (ui.rec)
        b |= 1u << B_REC;
    if (ui.view == V_HOME || ui.view == V_SONG || (seq.song_on && blink))
        b |= 1u << B_HOME;
    if (ui.view == V_SEQ)
        b |= 1u << B_SEQ;
    if (ui.view == V_PART)                           /* the button whose pages these are */
        b |= 1u << (cur_sec() == SEC_ENV ? B_ENV : cur_sec() == SEC_LFO ? B_LFO : cur_sec() == SEC_FX ? B_FX : B_EDIT);
    if ((ui.part == PART_LEAD && proj.sound.v[T_303][4][LEAD_ARP]) || (ui.part == PART_303B && proj.sound.v[T_303][1][LEAD_ARP]) || (ui.part == PART_303A && proj.sound.v[T_303][0][BASS_ARP]))
        b |= 1u << B_ARP;                             /* (on the LEAD: lit = the arpeggiator is on) */
    if (ui.view == V_FX)
        b |= 1u << B_FX;
    if (ui.view == V_MIX)
        b |= 1u << B_HOME;
    if (ui.view == V_GLO)
        b |= 1u << B_GLO;
    if (ui.overlay != O_NONE)
        b |= 1u << B_SEL;
    if (ui.view == V_HOME || ui.view == V_SONG ? ui.pbank : ui.spage)
        b |= 1u << B_OCTUP;
    if (ui.dirty && blink && ui.view == V_GLO)
        b |= 1u << B_SAVE;
    if (proj.set.keyled) {                           /* bright: on / chosen; dim: there, not chosen */
        if (ui.view == V_SONG || (ui.view == V_HOME && is_drum()) || ((ui.btn & (1u << B_HOME)) && !(home_gest && is_303()))) {   /* HOME held: the patterns */
            const song_t *sg = song();
            int bar = ui.view == V_SONG && ui.song_sel < sg->len;
            int pp = (bar ? sg->bar[ui.song_sel].pat[PART_909] : seq.ppat[PART_909]) - ui.pbank * 16;
            int cu = seq_cue_of(&seq, PART_909) - ui.pbank * 16;
            for (i = 0; i < 16; i++)                  /* patterns with notes */
                if (pattern_used(&proj.pat[ui.pbank * 16 + i]))
                    d |= 1u << WHITE_KEY[i];
            if (pp >= 0 && pp < 16 && (ui.view != V_SONG || bar))
                k |= 1u << WHITE_KEY[pp];
            if (ui.view != V_SONG && seq_cue_of(&seq, PART_909) >= 0 && blink && cu >= 0 && cu < 16)
                k |= 1u << WHITE_KEY[cu];
            for (i = 0; i < NVIS; i++) {              /* the parts: playing bright, muted dim */
                int muted = ui.view != V_SONG ? part_muted(VIS[i]) : bar ? (int)(sg->bar[ui.song_sel].mute >> VIS[i] & 1u) : 1;
                if (muted)
                    d |= 1u << BLACK_KEY[i];
                else
                    k |= 1u << BLACK_KEY[i];
            }
        } else if (ui.view == V_HOME) {               /* the white keys play here too; the black ones pick the instrument */
            note_lights(&k, &d);
            for (i = 0; i < 11u; i++) {
                k &= ~(1u << BLACK_KEY[i]);
                d &= ~(1u << BLACK_KEY[i]);
                if (i < NVIS && !part_muted(VIS[i]))
                    *(VIS[i] == ui.part ? &k : &d) |= 1u << BLACK_KEY[i];
            }
        } else if (mix_parts() || drum_mix_page() >= 0) {
            int dm = drum_mix_page(), n = dm >= 0 ? NDRUM : NVIS, on = dm >= 0 ? ui.sel[dm] : vis_of(ui.mixsel);
            if (is_303()) {                           /* (the white keys play the instrument here too) */
                note_lights(&k, &d);
                for (i = 0; i < 11u; i++) {
                    k &= ~(1u << BLACK_KEY[i]);
                    d &= ~(1u << BLACK_KEY[i]);
                }
            }
            for (i = 0; i < (uint32_t)n && i < 11u; i++) {  /* the knobs' channel bright (blinking: muted), */
                int mu = dm >= 0 ? track_muted(dm, (int)i) : part_muted(VIS[i % NVIS]);   /* the others dim, muted dark */
                if ((int)i == on ? !mu || blink : 0)
                    k |= 1u << BLACK_KEY[i];
                else if ((int)i != on && !mu)
                    d |= 1u << BLACK_KEY[i];
            }
        } else if (ui.view == V_MIX || ui.view == V_FX) {
            /* the master and the effects: the keys have nothing to choose */
        } else if (is_drum()) {
            const dpart_t *d0 = &cur_pat()->drum[ui.part];
            const uint32_t *bits = (ui.btn & (1u << B_ENV)) ? d0->accent : d0->hit[ui.sel[ui.part]];
            int ph = eng_step[TRK_DRUM + ui.part];
            for (i = 0; i < 16; i++) {
                int s = step_of((int)i), on = s < d0->len && sm_get(bits, s);
                if (seq.playing && s == ph)
                    on = !on;
                if (on)
                    k |= 1u << WHITE_KEY[i];
            }
            for (i = 0; i < NDRUM && i < 11u; i++) {    /* the track bright (blinking: muted), the others */
                int mu = track_muted(ui.part, (int)i);  /* with hits dim, muted dark */
                if ((int)i == ui.sel[ui.part] ? !mu || blink : 0)
                    k |= 1u << BLACK_KEY[i];
                else if ((int)i != ui.sel[ui.part] && sm_any(d0->hit[i]) && !mu)
                    d |= 1u << BLACK_KEY[i];
            }
        } else if (is_303() && !kbd_on()) {           /* notes bright, ties dim */
            const bpart_t *bp = &cur_pat()->bass[bidx()];
            int ph = eng_step[TRK_BASS0 + bidx()];
            for (i = 0; i < 16; i++) {
                int s = step_of((int)i), g = s < bp->len ? bstep_gate(&bp->step[s]) : G_REST, on = g == G_NOTE;
                if (seq.playing && s == ph)
                    on = !on;
                if (on)
                    k |= 1u << WHITE_KEY[i];
                else if (g == G_TIE)
                    d |= 1u << WHITE_KEY[i];
            }
        } else if (is_303()) {
            note_lights(&k, &d);
        } else if (ui.part == PART_BRK) {
            int ph = eng_step[TRK_BRK];
            for (i = 0; i < 16; i++) {
                int on = (cur_pat()->brk.steps >> i) & 1u;
                if (seq.playing && (int)i == ph)
                    on = !on;
                if (on)
                    k |= 1u << WHITE_KEY[i];
            }
            for (i = 0; i < 8; i++)                   /* the slice pads */
                d |= 1u << BLACK_KEY[i];
        }
    }
    if (!is_303())
        re.part = 0xFF;                               /* from the drums too, the way back shows them */
    k |= ui.keys;
    plat_keys_dim(d & ~k);
    plat_glow(proj.set.keyled == 1);
    plat_play_red(ui.rec);                           /* PLAY green; red while recording */
    plat_leds(b, k);
}

/* ===================================================================== frame === */
/* ============================================================ screen reader === */
/* The screen as text for a screen reader on the computer (announce.c; web/reader): a screen or a page
 * once it settles, with its knobs; a knob's value as it turns; what a button did (say); the help cards;
 * questions; a list's rows; steps put on and off; play and stop. WHERE (the reader asks, or it has just
 * started listening) is everything on the screen. Nothing is built while no reader listens. */
static struct {
    uint32_t ctx;                      /* the screen, hashed: a change is said */
    char knob[ANN_MAX + 1];            /* the readout said last */
    int16_t list_sel, list_v;
    int8_t playing, pat;
    uint8_t started;
} sp X0X_POOL;
static char sp_buf[ANN_MAX + 1] X0X_POOL;
static uint32_t sp_n;

static void sp_cat(const char *s)
{
    while (*s && sp_n < ANN_MAX)
        sp_buf[sp_n++] = *s++;
    sp_buf[sp_n] = 0;
}
static void sp_int(int v)
{
    char b[12];
    put_i(b, v);
    sp_cat(b);
}
static void sp_value(pref_t r)                        /* "64", "-6 DB", "OFF" */
{
    char num[16], unit[8];
    pref_value(r, num, unit);
    sp_cat(num);
    if (unit[0]) {
        sp_cat(" ");
        sp_cat(unit);
    }
}
static void sp_row(pref_t r)                          /* a list row or a knob: "DECAY 64" */
{
    char t[28];
    if (r.kind == R_NONE)
        return;
    if (r.kind == R_HDR) {
        hdr_name(r.a, t);
        sp_cat(t);
        return;
    }
    sp_cat(caps_of(pref_name(r)));
    if (r.kind == R_ACT)
        return;
    sp_cat(" ");
    sp_value(r);
}

/* where we are: the screen, the knobs' owner, the four knobs */
static void sp_screen(void)
{
    char t[28];
    int i, pgi = cur_page();
    if (part_view()) {
        sp_cat(PART_N[ui.part]);
        if (ui.view == V_SEQ)
            sp_cat(!kbd_on() ? " SEQ" : ui.rec ? " SEQ KEYS" : " FREE PLAY");
        else if (kbd_on())
            sp_cat(ui.rec ? " KEYS" : " FREE PLAY");
    } else {
        sp_cat(VIEW_N[ui.view]);
    }
    if (pg.n) {
        uint32_t k = 0;
        knob_tag(t);
        while (k < sp_n && t[k] == sp_buf[k])
            k++;
        if (k < sp_n || (t[k] && t[k] != ' ')) {     /* "909 KIT" after "909": not "909. 909 KIT" */
            sp_cat(". ");
            sp_cat(t);
        } else {
            sp_cat(t + k);
        }
        for (i = 0; i < 4; i++)
            if (pg.r[pgi][i].kind != R_NONE) {
                sp_cat(i ? ", " : ": ");
                sp_row(pg.r[pgi][i]);
            }
    }
}

/* the steps the white keys show, on: "STEPS 1-16 ON: 1 5 9 13" */
static void sp_steps(void)
{
    int c, any = 0, len = steps_len();
    if (!steps_view() || (!is_drum() && !is_303()))
        return;
    sp_cat(". STEPS ");
    sp_int(ui.spage * 16 + 1);
    sp_cat("-");
    sp_int(ui.spage * 16 + 16);
    sp_cat(" ON:");
    for (c = 0; c < 16; c++) {
        int s = step_of(c), on;
        if (s >= len)
            break;
        on = is_drum() ? sm_get(cur_pat()->drum[ui.part].hit[ui.sel[ui.part]], s)
                       : bstep_gate(&cur_pat()->bass[bidx()].step[s]) != G_REST;
        if (on) {
            sp_cat(" ");
            sp_int(s + 1);
            any = 1;
        }
    }
    if (!any)
        sp_cat(" NONE");
}

/* a card's line, as a sentence after the last: a line going on from the one before (indented, or after a
 * comma or a colon) joins it; two things on one line (three spaces apart) are two sentences */
static void sp_line(const char *s)
{
    char p = sp_n ? sp_buf[sp_n - 1] : 0;
    if (*s == ' ' || p == ',' || p == ':')
        sp_cat(" ");
    else
        sp_cat(". ");
    while (*s == ' ')
        s++;
    while (*s && sp_n < ANN_MAX) {
        if (s[0] == ' ' && s[1] == ' ') {
            while (*s == ' ')
                s++;
            sp_cat(". ");
            continue;
        }
        sp_buf[sp_n++] = *s++;
    }
    sp_buf[sp_n] = 0;
}

/* a list row with where it is: "TUNE 66, 2 OF 14" (the section names not counted) */
static void sp_list_row(void)
{
    int i, k = 0, n = 0;
    pref_t r = list_rows[ui.list_sel];
    for (i = 0; i < ui.list_n; i++)
        if (list_rows[i].kind != R_HDR) {
            n++;
            if (i <= ui.list_sel)
                k = n;
        }
    sp_row(r);
    if (r.kind == R_ACT)
        sp_cat(", ACTION");
    sp_cat(", ");
    sp_int(k);
    sp_cat(" OF ");
    sp_int(n);
}

/* what is in front: a help card, a question, a list, or the screen */
static void sp_front(int all)
{
    sp_n = 0;
    sp_buf[0] = 0;
    if (ui.help) {
        const char *l[HELP_LINES];
        int n = help_lines(ui.help - 1, l), k;
        sp_cat(BTN_LABEL[ui.help - 1]);
        sp_cat(" BUTTON");
        for (k = 0; k < n; k++)
            sp_line(l[k]);
    } else if (ui.overlay == O_ASK) {
        sp_cat(ui.ask_q[0]);
        if (ui.ask_q[1][0]) {
            sp_cat(" ");
            sp_cat(ui.ask_q[1]);
        }
        sp_cat(". SEL: YES. HOME: NO");
    } else if (ui.overlay == O_LIST) {
        int i, h = -1;
        sp_cat(list_title);
        sp_cat(" LIST. ");
        for (i = ui.list_sel; i >= 0 && h < 0; i--)   /* the section it is in */
            if (list_rows[i].kind == R_HDR)
                h = i;
        if (h >= 0) {
            sp_row(list_rows[h]);
            sp_cat(". ");
        }
        sp_list_row();
    } else {
        sp_screen();
        if (all)
            sp_steps();
    }
}

/* the readout as said ("STEP 5 BD  TUNE 37"); empty when there is none */
static void sp_readout(void)
{
    pref_t r;
    const char *nm;
    sp_n = 0;
    sp_buf[0] = 0;
    if (ui.touched < 0 || (int32_t)(ui.touch_until - plat_ms()) <= 0 || ui.overlay != O_NONE)
        return;
    nm = readout_name(&r);
    if (lock_step() >= 0 && ui.touched < 4) {
        sp_cat("STEP ");
        sp_int(lock_step() + 1);
        sp_cat(" ");
    }
    sp_cat(nm);
    sp_cat(" ");
    sp_value(r);
}

static uint32_t sp_ctx_sig(void)
{
    uint32_t h = 2166136261u;
#define MIXIN(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
    MIXIN(ui.view);
    MIXIN(ui.part);
    MIXIN(cur_page());
    MIXIN(ui.overlay);
    MIXIN(ui.help);
    MIXIN(ui.sel[ui.part]);
    MIXIN(ui.mixsel);
    MIXIN(kbd_on());
    MIXIN(ui.overlay == O_ASK ? ui.ask_act : 0);
    MIXIN(ui.overlay == O_LIST ? (uint32_t)list_title[0] << 8 | (uint32_t)list_title[1] : 0);
#undef MIXIN
    return h;
}

/* a step a key just put on or took off: "STEP 5 ON", "STEP 5 ON C3", "STEP 5 ACCENT" */
static void sp_step(int s, int accent)
{
    char t[32], *q;
    if (!ann_on())
        return;
    q = put_i(put_s(t, "STEP "), s + 1);
    if (is_drum()) {
        const dpart_t *d = &cur_pat()->drum[ui.part];
        if (accent)
            put_s(q, sm_get(d->accent, s) ? " ACCENT" : " NO ACCENT");
        else
            put_s(q, sm_get(d->hit[ui.sel[ui.part]], s) ? " ON" : " OFF");
    } else if (is_303()) {
        const bpart_t *bp = &cur_pat()->bass[bidx()];
        if (bstep_gate(&bp->step[s]) == G_REST)
            put_s(q, " OFF");
        else
            put_note(put_s(q, " ON "), held_note_of(bp, s) + bp->transpose - 24);
    }
    ann_say(t, 0, ANN_NOW);
}

static void speak(void)
{
    uint32_t now = plat_ms(), c;
    int where = ann_where();
    if (!ann_on()) {
        sp.started = 0;
        return;
    }
    if (!sp.started || where) {                       /* everything on the screen */
        sp.started = 1;
        sp.ctx = sp_ctx_sig();
        sp_readout();
        put_s(sp.knob, sp_buf);
        sp.list_sel = ui.list_sel;
        sp.playing = (int8_t)seq.playing;
        sp.pat = (int8_t)seq.ppat[part_view() ? ui.part : PART_909];
        sp_front(1);
        ann_say(sp_buf, 0, ANN_NOW);
        return;
    }
    if (seq.playing != sp.playing) {
        sp.playing = (int8_t)seq.playing;
        ann_say(seq.playing ? "PLAY" : "STOP", 0, ANN_NOW);
    }
    {
        int pat = seq.ppat[part_view() ? ui.part : PART_909];
        if (pat != sp.pat) {
            char t[8];
            sp.pat = (int8_t)pat;
            put_i(put_s(t, "P"), pat + 1);
            ann_later(t, 0, 150u, now);
        }
    }
    c = sp_ctx_sig();
    if (c != sp.ctx) {                                /* a new screen, page, card or list: said when it settles */
        sp.ctx = c;
        sp_readout();                                 /* (a readout left from the page before is not news) */
        put_s(sp.knob, sp_buf);
        sp.list_sel = ui.list_sel;
        sp.list_v = ui.overlay == O_LIST ? (int16_t)pref_get(list_rows[ui.list_sel]) : 0;
        sp_front(0);
        ann_later(sp_buf, ANN_NOW, 200u, now);
        return;
    }
    if (ui.overlay == O_LIST && ui.list_sel < ui.list_n) { /* a row moved to, or its value changed */
        pref_t r = list_rows[ui.list_sel];
        int v = r.kind == R_ACT || r.kind == R_HDR ? 0 : pref_get(r);
        if (ui.list_sel != sp.list_sel || v != sp.list_v) {
            sp.list_sel = ui.list_sel;
            sp.list_v = (int16_t)v;
            sp_n = 0;
            if (ui.list_sel > 0 && list_skip(ui.list_sel - 1)) {   /* the first row of a section: its name first */
                sp_row(list_rows[ui.list_sel - 1]);
                sp_cat(". ");
            }
            sp_list_row();
            ann_later(sp_buf, ANN_NOW, 120u, now);
        }
        return;
    }
    sp_readout();                                     /* a knob turning */
    if (sp_n && strcmp_s(sp_buf, sp.knob))
        ann_later(sp_buf, ANN_NOW, 120u, now);
    put_s(sp.knob, sp_buf);
}


#ifdef X0X_HOST
/* every screen, page, list row, value name and help card as a screen reader gets them (the "speakdump" command):
 * KIND <tab> the text sent (fm1-reader/tools/audit.mjs puts it in words with web/words/ and checks it) */
static void sp_print(const char *kind, const char *t) { printf("%s\t%s\n", kind, t); }
static void speak_dump(void)
{
    static const uint8_t views[] = {V_PART, V_SEQ, V_FX, V_MIX, V_HOME, V_SONG, V_PERF};
    ui_t keep = ui;
    int v, p, q, i, b, x;
    for (v = 0; v < (int)sizeof views; v++)
        for (p = 0; p < NPARTS; p++) {
            ui.view = views[v];
            ui.part = (uint8_t)p;
            ui.overlay = O_NONE;
            ui.help = 0;
            if (!part_view() && p)
                continue;
            build_pages();
            for (q = 0; q < pg.n; q++) {
                *page_of(ui.view) = (uint8_t)q;
                sp_front(1);
                sp_print("SCREEN", sp_buf);
                for (i = 0; i < 4; i++) {
                    pref_t r = pg.r[q][i];
                    if (r.kind == R_NONE)
                        continue;
                    ui.touched = (int8_t)i;
                    ui.touch_until = plat_ms() + 1000u;
                    sp_readout();
                    sp_print("KNOB", sp_buf);
                    ui.touched = -1;
                }
            }
            *page_of(ui.view) = 0;
            open_list_of_pages();
            for (i = 0; i < ui.list_n; i++) {
                const x0x_param_t *d = pref_desc(list_rows[i]);
                if (list_skip(i))
                    continue;                                /* (a section's name: never selected) */
                ui.list_sel = (uint8_t)i;
                sp_front(0);
                sp_print("ROW", sp_buf);
                if (d && d->names && list_rows[i].kind != R_ACT)
                    for (x = 0; x <= d->max; x++) {
                        char num[16], unit[8];
                        pref_value_of(list_rows[i], x, num, unit);
                        put_s(put_s(put_s(put_s(put_s(sp_buf, caps_of(pref_name(list_rows[i]))), " "), num), " "), unit);
                        sp_print("VALUE", sp_buf);
                    }
            }
            ui.overlay = O_NONE;
            for (b = 0; b < NB; b++)
                for (x = 0; x < 2; x++) {
                    ui.rec = (uint8_t)x;
                    ui.help = (uint8_t)(b + 1);
                    sp_front(0);
                    sp_print("HELP", sp_buf);
                }
            ui.help = 0;
            ui.rec = 0;
        }
    ui.view = V_GLO;
    open_global();
    for (i = 0; i < ui.list_n; i++) {
        const x0x_param_t *d = pref_desc(list_rows[i]);
        if (list_skip(i))
            continue;
        ui.list_sel = (uint8_t)i;
        sp_front(0);
        sp_print("ROW", sp_buf);
        if (d && d->names && list_rows[i].kind != R_ACT)
            for (x = 0; x <= d->max; x++) {
                char num[16], unit[8];
                pref_value_of(list_rows[i], x, num, unit);
                put_s(put_s(put_s(put_s(put_s(sp_buf, caps_of(pref_name(list_rows[i]))), " "), num), " "), unit);
                sp_print("VALUE", sp_buf);
            }
    }
    ui = keep;
    build_pages();
}
#endif

#include "midicc.c"

void ui_init(void)
{
    int i;
    for (i = 0; i < NKEYS; i++) {
        if (KEY_WHITE[i] >= 0)
            WHITE_KEY[KEY_WHITE[i]] = (uint8_t)i;
        if (KEY_BLACK[i] >= 0)
            BLACK_KEY[KEY_BLACK[i]] = (uint8_t)i;
    }
    corners_init();
    splash_t0 = plat_ms();
    splash_on = 1;
    any_button = 0;
    ui.view = V_PART;
    ui.prev_view = V_PART;
    ui.part = PART_909;
    ui.freeplay[0] = ui.freeplay[1] = ui.freeplay[2] = 1;             /* PocketBrut: BASS, KEYS and LEAD play at once under the fingers */
    ui.held_step = -1;
    ui.brk_held = -1;
    ui.hold_step = -1;
    ui.chain_first = -1;
    ui.touched = -1;
    ui.overlay = O_NONE;
    ui.outline_ok = 0;
    palette_set(proj.set.palette);
    for (i = 0; i < 4; i++)
        blit_hash[i] = 0;
    bars_restore();
    build_pages();
    undo_start();                                   /* the project as loaded is where undo stops */
    cc_snapshot();                                  /* (loaded: a controller's rings catch up) */
}

/* AUTOSAVE: changes are saved by themselves while the pattern is stopped and nothing has been touched
 * for AUTOSAVE_QUIET ms, at most every AUTOSAVE_GAP ms. Stopped only: a flash erase silences the
 * audio. Only the objects that changed are written (project.c), usually one or two sectors. */
#define AUTOSAVE_QUIET 4000u
#define AUTOSAVE_GAP 20000u
static void autosave(void)
{
    uint32_t now = plat_ms();
    if (save_hold)
        return;
    if (save_wait && !seq.playing && !seq.req_stop) { /* SAVE pressed while playing: now */
        save_project();
        return;
    }
    if (!ui.dirty || (proj.set.autosave_off && !ui.last_autosave) || seq.playing || seq.req_stop || ui.rec || perf_testing() ||
        ui.overlay == O_ASK || now - ui.act_t < AUTOSAVE_QUIET || (ui.saved_t && now - ui.saved_t < AUTOSAVE_GAP))
        return;
    ui.saved_t = now;
    ui.last_autosave = 0;
    switch (project_save()) {
    case 0:
        ui.dirty = 0;
        say("AUTOSAVED", 0);
        break;
    case -7:
        warn("MEMORY FULL: NOT SAVED", 0);
        break;
    default:
        break;
    }
}

/* power-on: PocketBrut sprayed on a wall (splash_art.h): the letters one by one, the stroke under them drawn from left to
 * right, then the drips run and the stars light. SPLASH_MS, or until something is touched. Two halves (a canvas is 144 rows) */
#include "splash_art.h"
#define SPLASH_MS 2600u
typedef struct { const uint8_t *p; uint8_t c; int left; } rows_t;     /* a picture being read: the code it is in */
static int rows_next(rows_t *r, uint8_t *up)          /* the next pixel; up: what the row above had there */
{
    if (!r->left) {
        const uint8_t c = *r->p++;
        r->c = c;
        r->left = c & 0x80 ? (c & 127) + 1 : (c >> 4) == 7 ? 8 + *r->p++ : (c >> 4) + 1;
    }
    r->left--;
    if (!(r->c & 0x80))
        *up = r->c & 15;
    return *up;
}
static uint16_t mix2(const uint8_t *a, const uint8_t *b, int t)       /* t: 0 .. 256 of b */
{
    return RGB(a[0] + (b[0] - a[0]) * t / 256, a[1] + (b[1] - a[1]) * t / 256, a[2] + (b[2] - a[2]) * t / 256);
}
static uint16_t half565(uint16_t a, uint16_t b) { return (uint16_t)(((a & 0xF7DEu) >> 1) + ((b & 0xF7DEu) >> 1)); }
static void splash_half(int o, uint32_t t)            /* o: the first row (0, 120): in this order */
{
    static const uint8_t T0[3] = {120, 240, 220}, T1[3] = {24, 160, 170}, T2[3] = {20, 90, 150};
    static const uint8_t B0[3] = {255, 232, 70}, B1[3] = {255, 140, 30}, B2[3] = {236, 30, 120};
    static rows_t art, when;
    static uint8_t ua[240], uw[240];
    const uint16_t ink = RGB(24, 14, 30), halo = RGB(250, 240, 214), pur = RGB(92, 38, 150), shine = RGB(255, 252, 236);
    int x, y;
    if (!o) {
        art.p = SPLASH_ART;
        when.p = SPLASH_WHEN;
        art.left = when.left = 0;
        for (x = 0; x < 240; x++)
            ua[x] = uw[x] = 0;
    }
    cv_begin(240, 120, C_BLACK);
    for (y = o; y < o + 120; y++) {
        const int by = (y + 5) / 20, ry = (y + 5) % 20, bx0 = by & 1 ? 24 : 0;
        const int k = y < 40 ? 0 : y > 104 ? 256 : (y - 40) * 4, h = y < 98 ? 0 : y > 192 ? 256 : (y - 98) * 256 / 94;
        const uint16_t tu = k < 141 ? mix2(T0, T1, k * 256 / 141) : mix2(T1, T2, (k - 141) * 256 / 115);
        const uint16_t br = h < 115 ? mix2(B0, B1, h * 256 / 115) : mix2(B1, B2, (h - 115) * 256 / 141);
        const uint16_t pal[16] = {0, ink, halo, pur, shine, RGB(236, 30, 120), RGB(255, 150, 180), tu, br, half565(tu, ink), half565(br, ink),
                                  half565(pur, ink), half565(halo, RGB(62, 54, 73)), half565(halo, pur), half565(tu, shine), half565(br, shine)};
        uint16_t *q = cv_px + (y - o) * 240;
        for (x = 0; x < 240; x++) {
            const int a = rows_next(&art, &ua[x]), w = rows_next(&when, &uw[x]);
            const uint32_t g = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u, n = (g ^ g >> 13) * 1274126177u >> 26;   /* the spray's grain, 0 .. 63 */
            const uint32_t at = w < 10 ? 150u + (uint32_t)w * 95u + 2u * n : w == 10 ? 1150u + (uint32_t)x * 3u / 2u + n / 2u :
                                w == 11 ? 1450u + (uint32_t)(y > 150 ? (y - 150) * 11 : 0) : 1900u;
            uint16_t c;
            if (a && t >= at)
                c = pal[a];
            else {                                    /* a brick, its own shade, or the mortar */
                const int bx = (x + 48 - bx0) / 48, rx = (x + 48 - bx0) % 48;
                const int s = 218 + (int)((uint32_t)(bx * 31 + by * 57 + 11) * 2654435761u >> 26);
                c = ry < 1 || ry > 18 || rx < 1 || rx > 46 ? RGB(38, 32, 48) : RGB(66 * s / 256, 58 * s / 256, 78 * s / 256);
            }
            q[x] = swap16(c);
        }
    }
    if (o)
        text_r(234, 222 - o, &FONT_S, X0X_VERSION, halo);     /* the version, on the wall, from the start */
    cv_blit(0, (uint32_t)o);
}
static int splash(void)                                /* 1: it is on screen */
{
    uint32_t t = plat_ms() - splash_t0;
    if (!splash_on)
        return 0;
    if (t > SPLASH_MS || any_button || ui.keys || seq.playing) {
        splash_on = 0;
        for (t = 0; t < 4; t++)
            blit_hash[t] = 0;
        return 0;
    }
    splash_half(0, t);
    lcd_sync();
    splash_half(120, t);
    return 1;
}
void ui_look(int th)                                  /* a look picked from outside (the browser): its picture too */
{
    proj.set.palette = (uint8_t)(th % (int)NPALETTES);
    palette_set(proj.set.palette);
    any_button = 0;
    splash_t0 = plat_ms();
    splash_on = 1;
}

void ui_frame(void)
{
    uint32_t i;
    input();
    keys_let_go();
    undo_tick();
    autosave();
    perf_test_tick();
    if (ui.view == V_PERF && !perf_testing())
        perf_window(0);
    for (i = 0; i < NPARTS; i++)
        eng_peak[i] = (uint16_t)(eng_peak[i] - (eng_peak[i] >> 3));
    for (i = 0; i < NKIT * NDRUM; i++) {              /* the drum tracks' hits fall as the part meters do */
        volatile uint8_t *h = &eng_hit[i / NDRUM][i % NDRUM];
        *h = (uint8_t)(*h - (*h >> 3) - (*h ? 1 : 0));
    }
    if (!splash()) {
        draw_header();
        draw_main();
        draw_knobs();
    }
    leds();
    speak();
    ann_tick(plat_ms());
    cc_snap_tick();
    ui.frame++;
}

void ui_input_only(void) { input(); }
int ui_dirty(void) { return ui.dirty != 0; }
void ui_say(const char *a, const char *b) { say(a, b); }
void ui_warn(const char *a, const char *b) { warn(a, b); }

/* ---- backup and restore over USB (backup.c) ---- */
/* a backup, stopped: what is not saved yet saved first (the flash is what it sends); ui_dirty() after it says
 * whether it worked */
void ui_flush(void)
{
    if (!seq.playing && !seq.req_stop && ui.dirty && project_save() == 0) {
        ui.dirty = 0;
        save_wait = 0;
    }
}
void ui_hold_saves(int on) { save_hold = (uint8_t)(on != 0); }
void ui_redraw(void)
{
    int i;
    lcd_fill(0, 0, 240, 240, C_BLACK);
    for (i = 0; i < 4; i++)
        blit_hash[i] = 0;
}
/* a restore wrote the project: all of it from the flash again, as at power-on (stopped: a restore is refused while
 * playing); undo starts over from it */
void app_restored(void)
{
    project_flash_changed();
    if (project_load() != 0)
        project_defaults();                      /* (as at power-on: a project that does not load whole) */
    engine_apply_sound(&proj.sound);
    seq.bpm = (float)proj.set.bpm_x10 / 10.0f;
    seq.accent_q7 = proj.set.accent_q7;
    project_apply_io();
    engine_motion_reset();
    engine_brk_loops();
    save_wait = 0;
    ui.dirty = 0;
    ui.song_sel = 0;
    ui_redraw();
    ui_init();
}
