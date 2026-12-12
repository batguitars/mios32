/*
 * libgen - algorithmic "Gen" tracks for hardware sequencers
 *
 * Portable C99, no dynamic memory, no floating point. Used by the MIDIbox
 * SEQ V4 and PER|FORMER forks.
 *
 * Copyright (c) 2026 batguitars
 * SPDX-License-Identifier: MIT
 */

#ifndef GEN_H
#define GEN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Timeline resolution of the generator: ticks per quarter note.
 * Hosts with a higher resolution call gen_tick() on every
 * (host_ppqn / GEN_PPQN)-th tick. */
#define GEN_PPQN            96

#define GEN_MAX_STEPS       64
#define GEN_MIN_STEPS       1
#define GEN_DEFAULT_STEPS   16

#define GEN_FREE_DIV_MIN    1
#define GEN_FREE_DIV_MAX    (4 * GEN_PPQN)   /* one bar of 4/4 */

#define GEN_SUSTAIN_MAX     100   /* 50 = one division, 100 = 16 divisions */

#define GEN_MAX_PITCHES     8     /* notes in the pitch menu */
#define GEN_DEFAULT_NOTE    60
#define GEN_TRANSPOSE_MAX   24    /* transpose range in scale steps, +/- */
#define GEN_VOICING_MAX     16    /* voicing range in inversion steps, +/- */

/* Styles: how voicing transforms the chord from pulse to pulse. */
typedef enum {
  GEN_STYLE_FIXED = 0,   /* static inversion by 'voicing' steps */
  GEN_STYLE_RAMP,        /* inversion 0, 1, .. voicing, then again */
  GEN_STYLE_CLIMB,       /* whole chord 0, 1, .. voicing octaves, then again */
  GEN_STYLE_RAMP_UD,     /* ramp back and forth */
  GEN_STYLE_CLIMB_UD,    /* climb back and forth */
  GEN_STYLE_COUNT
} gen_style_t;

#define GEN_FLAG_MONO       0x01  /* one note per pulse (arpeggio) */
#define GEN_FLAG_DOWN       0x02  /* mono: play the chord from the top */
#define GEN_FLAG_TAIL       0x04  /* repeats of earlier pulses go on (else choke) */

/* Phrase: slow pitch offset in scale steps over 1..64 bars */
typedef enum {
  GEN_PHRASE_CAD1 = 0,   /* stepped "cadence" shapes (our own) */
  GEN_PHRASE_CAD2,
  GEN_PHRASE_CAD3,
  GEN_PHRASE_CAD4,
  GEN_PHRASE_SAW,        /* LFO shapes */
  GEN_PHRASE_TRI,
  GEN_PHRASE_SINE,
  GEN_PHRASE_PULSE,
  GEN_PHRASE_COUNT
} gen_phrase_t;

#define GEN_RANGE_MAX       24    /* phrase depth in scale steps, +/- */
#define GEN_PHRASE_BARS_MAX 64
#define GEN_PHRASE_RES      4096  /* phrase position resolution */

/* Groove: velocity accents, micro timing, delay, probability */
typedef enum {
  GEN_GROOVE_BEAT = 0,   /* per-step velocity profiles over 16 steps (our own) */
  GEN_GROOVE_FUNK,
  GEN_GROOVE_CLAVE,
  GEN_GROOVE_SHUFFLE,
  GEN_GROOVE_SAW,        /* wave shapes over 1..64 bars */
  GEN_GROOVE_TRI,
  GEN_GROOVE_SINE,
  GEN_GROOVE_PULSE,
  GEN_GROOVE_COUNT
} gen_groove_t;

#define GEN_ACCENT_MAX      100   /* +/-%: velocity variation by the groove */
#define GEN_TIMING_MAX      100   /* +/-%: every 2nd subdivision up to half of it later/earlier */
#define GEN_TIMING_MULT_MAX 2     /* subdivision = division x1, x2, x4 */
#define GEN_DELAY_MAX       96    /* +/- ticks: whole track up to 1/4 later/earlier */
#define GEN_PROB_MAX        100   /* -: pulses + their repeats silent, +: single notes */
#define GEN_GROOVE_BARS_MAX 64

/* Note repeater */
#define GEN_REPEATS_MAX     48
#define GEN_REPEATS_INF     (GEN_REPEATS_MAX + 1)  /* repeat until the next pulse */
#define GEN_RAMP_MAX        64    /* velocity change per repeat, +/- */
#define GEN_PACE_MAX        100   /* +100: each interval x1.5, -100: x0.5 */
#define GEN_REPEAT_MIN_TICKS 3    /* 1/128: shortest repeat interval */
#define GEN_MAX_TAILS       4     /* repeat chains at the same time (tail mode) */

/* Scales. The masks are our own choice where the T-1 doesn't publish them. */
typedef enum {
  GEN_SCALE_CHROMATIC = 0,
  GEN_SCALE_MAJOR,
  GEN_SCALE_MINOR,
  GEN_SCALE_PENTATONIC,
  GEN_SCALE_HIRAJOSHI,
  GEN_SCALE_IWATO,
  GEN_SCALE_TETRATONIC,
  GEN_SCALE_USER,
  GEN_SCALE_COUNT
} gen_scale_t;

/* Step divisions: 7 straight values, 5 triplet values, free. */
typedef enum {
  GEN_DIV_1_1 = 0,
  GEN_DIV_1_2,
  GEN_DIV_1_4,
  GEN_DIV_1_8,
  GEN_DIV_1_16,
  GEN_DIV_1_32,
  GEN_DIV_1_64,
  GEN_DIV_1_3,
  GEN_DIV_1_6,
  GEN_DIV_1_12,
  GEN_DIV_1_24,
  GEN_DIV_1_48,
  GEN_DIV_FREE,
  GEN_DIV_COUNT
} gen_division_t;

/* Persistent parameters of one Gen track (one pattern). */
/* track types */
typedef enum {
  GEN_KIND_NOTE = 0,  /* notes from the pitch menu */
  GEN_KIND_CC,        /* CC knobs (gen_cc_t), no notes */
  GEN_KIND_FX,        /* notes from MIDI in replace the pitch menu */
  GEN_KIND_COUNT
} gen_kind_t;

typedef struct {
  uint8_t  steps;      /* GEN_MIN_STEPS..GEN_MAX_STEPS */
  uint8_t  pulses;     /* Euclidean pulses, 0..steps */
  uint8_t  rotate;     /* 0..steps-1, pattern start moves this many steps later */
  uint8_t  division;   /* gen_division_t */
  uint16_t free_div;   /* step length in ticks for GEN_DIV_FREE */
  uint8_t  velocity;   /* 1..127 */
  uint8_t  sustain;    /* 0..GEN_SUSTAIN_MAX */
  uint64_t add_mask;   /* manual pulses, bit n = pattern position n (not rotated) */
  uint64_t del_mask;   /* Euclidean pulses removed by hand, same positions */

  /* pitch */
  uint8_t  num_pitches;                /* 1..GEN_MAX_PITCHES */
  uint8_t  pitches[GEN_MAX_PITCHES];   /* pitch menu: MIDI notes, ascending, unique */
  uint8_t  scale;                      /* gen_scale_t */
  uint8_t  root;                       /* 0..11, 0 = C */
  uint16_t user_scale;                 /* 12 bit mask, bit 0 = root, always set */
  int8_t   transpose;                  /* scale steps, +/-GEN_TRANSPOSE_MAX */
  uint8_t  harmony_next;               /* round robin start of gen_harmony() */

  /* voicing / style */
  uint8_t  style;                      /* gen_style_t */
  uint8_t  flags;                      /* GEN_FLAG_* */
  int8_t   voicing;                    /* +/-GEN_VOICING_MAX */

  /* note repeater */
  uint8_t  repeats;                    /* 0..GEN_REPEATS_MAX, GEN_REPEATS_INF */
  uint8_t  rep_division;               /* gen_division_t of the repeats ("time") */
  uint16_t rep_free_div;               /* repeat interval for GEN_DIV_FREE */
  int8_t   ramp;                       /* velocity change per repeat */
  int8_t   pace;                       /* interval change per repeat */

  /* range / phrase */
  uint8_t  phrase;                     /* gen_phrase_t */
  int8_t   range;                      /* +/-GEN_RANGE_MAX, 0 = off */
  uint8_t  phrase_bars;                /* 1..GEN_PHRASE_BARS_MAX (4/4 bars) */

  /* groove */
  uint8_t  groove;                     /* gen_groove_t */
  int8_t   accent;                     /* +/-GEN_ACCENT_MAX, 0 = off */
  uint8_t  groove_bars;                /* 1..GEN_GROOVE_BARS_MAX, wave shapes */
  int8_t   timing;                     /* +/-GEN_TIMING_MAX */
  uint8_t  timing_mult;                /* 0..GEN_TIMING_MULT_MAX: x1, x2, x4 */
  int8_t   delay;                      /* +/-GEN_DELAY_MAX ticks */
  int8_t   probability;                /* +/-GEN_PROB_MAX */
  uint8_t  prob_phase;                 /* selects which notes are silenced */
  /* version 7 */
  uint8_t  kind;                       /* gen_kind_t */
  /* version 8 */
  uint8_t  length;                     /* loop length, see gen_length_ticks() (0 = off) */
} gen_track_t;

/* ---- length ----
 * Length restarts the track every N bars (or a fraction of a bar), also in
 * the middle of its steps; each restart counts as a loop (the next cycle
 * plays). 0 = off, 1..4 = 1/16, 1/8, 1/4, 1/2 bar, 5..68 = 1..64 bars
 * (4/4). Not a parameter ID: the same in all cycles and steps. */
#define GEN_LENGTH_OFF       0
#define GEN_LENGTH_MAX       68

/* ---- parameter IDs (cycles, later random and step locks) ---- */
typedef enum {
  GEN_P_STEPS = 0, GEN_P_PULSES, GEN_P_ROTATE, GEN_P_DIVISION, GEN_P_VELOCITY,
  GEN_P_SUSTAIN, GEN_P_SCALE, GEN_P_ROOT, GEN_P_TRANSPOSE, GEN_P_STYLE,
  GEN_P_FLAGS, GEN_P_VOICING, GEN_P_REPEATS, GEN_P_REP_DIVISION, GEN_P_RAMP,
  GEN_P_PACE, GEN_P_PHRASE, GEN_P_RANGE, GEN_P_PHRASE_BARS, GEN_P_GROOVE,
  GEN_P_ACCENT, GEN_P_GROOVE_BARS, GEN_P_TIMING, GEN_P_TIMING_MULT, GEN_P_DELAY,
  GEN_P_PROBABILITY, GEN_P_PROB_PHASE, GEN_P_NUM_PITCHES,
  GEN_P_PITCH0,   /* .. GEN_P_PITCH0 + GEN_MAX_PITCHES - 1 */
  GEN_P_COUNT = GEN_P_PITCH0 + GEN_MAX_PITCHES
} gen_param_t;

/* ---- cycles ----
 * Up to 16 cycle slots per track, played one per loop of the track. A slot
 * holds parameter overrides from a pool shared by all slots. Only bytes, no
 * padding: hosts may store the struct as it is. */
#define GEN_MAX_CYCLES       16
#define GEN_DEFAULT_CYCLES   4
#define GEN_MAX_CYCLE_EDITS  48   /* overrides of all slots together */
#define GEN_CYCLES_VERSION   1

typedef struct {
  uint8_t  version;                    /* GEN_CYCLES_VERSION */
  uint8_t  num_cycles;                 /* 1..GEN_MAX_CYCLES */
  uint8_t  mute[2];                    /* bit n = slot n muted (little endian) */
  uint8_t  count;                      /* used entries */
  uint8_t  reserved;
  uint8_t  edit[GEN_MAX_CYCLE_EDITS][3]; /* slot, gen_param_t, value */
} gen_cycles_t;

/* ---- per-step locks and retrigger ----
 * Parameter values locked to a step (see gen_lockable()), from a pool
 * shared by all steps, and retrigger steps: they restart the style, the
 * phrase, the groove and the rate lanes. Only bytes, no padding.
 * On CC tracks the pool holds knob values instead (kind GEN_LOCKS_CC, see
 * gen_cc_lock_set()). The functions of one kind see a pool of the other
 * kind as empty, and take new entries only when it is empty (its kind
 * changes then). */
#define GEN_MAX_LOCKS        64
#define GEN_LOCKS_VERSION    1

#define GEN_LOCKS_PARAM      0    /* kind: parameter locks (Note/FX tracks) */
#define GEN_LOCKS_CC         1    /* kind: knob values (CC tracks) */

typedef struct {
  uint8_t  version;                /* GEN_LOCKS_VERSION */
  uint8_t  count;                  /* used entries */
  uint8_t  kind;                   /* GEN_LOCKS_PARAM or GEN_LOCKS_CC (was reserved: 0) */
  uint8_t  reserved;
  uint8_t  retrig[GEN_MAX_STEPS / 8]; /* bit n = step n retriggers */
  uint8_t  lock[GEN_MAX_LOCKS][3]; /* step, gen_param_t or knob, value */
} gen_locks_t;

/* ---- random lanes ----
 * A lane is a 16-step sequence of random values (0..255) for one target.
 * Cycle lanes move one step per loop of the track, rate lanes one step per
 * 'rate' division. The amount (-100..100) sets the depth; its sign selects
 * the behaviour (see gen_random_name()/README): for note targets + = each
 * note differently (poly), - = all notes equally (mono); they change the
 * repeats of a pulse as well. Only bytes, no padding: hosts may store the
 * struct as it is. Playback changes the lane values (evolution), except of
 * locked lanes (gen_random_set_lock()). */
typedef enum {
  /* cycle lanes */
  GEN_R_STEPS = 0,  /* - fewer, + more steps */
  GEN_R_PULSES,     /* - fewer, + more pulses */
  GEN_R_CYCLES,     /* - chance to repeat the cycle, + to skip the next one */
  GEN_R_DIVISION,   /* - chance straight <-> triplet, + chance x2 or /2 */
  GEN_R_VELOCITY,   /* lower velocity of the notes */
  GEN_R_PITCH,      /* transpose the notes +/-7 scale steps */
  GEN_R_SCALE,      /* - chance parallel major/minor (same root), + root a fifth up/down */
  /* rate lanes */
  GEN_R_SUSTAIN,    /* shorter notes */
  GEN_R_REPEATS,    /* - fewer, + more repeats */
  GEN_R_TIME,       /* repeat time, like GEN_R_DIVISION */
  GEN_R_VOICING,    /* - chance of another style, + voicing +/-8 */
  GEN_R_RANGE,      /* move the notes +/-7 scale steps */
  GEN_R_ACCENT,     /* velocity +/-64 */
  GEN_R_TIMING,     /* later notes, up to 1/32 */
  GEN_R_CHANNEL,    /* MIDI channel offset: the notes go to the track's
                     * channel or the next ones (|amount| sets how many,
                     * 100 = 16); + each note, - all notes of a pulse; no
                     * slew. Repeats keep the channel of their pulse. */
  GEN_R_COUNT
} gen_rtarget_t;

#define GEN_R_COUNT_V1       14   /* lanes of version 1 blocks */

#define GEN_LANE_STEPS       16
/* most events one generator tick makes: a pulse and the repeats of the
 * other chains, GEN_MAX_PITCHES notes each. gen_tick*() stop before a
 * lookahead tick (ahead of the current tick) whose events may not fit into
 * max_events; it follows with the next call. Give at least this many, else
 * events of a busy tick are lost. */
#define GEN_TICK_MAX_EVENTS  (GEN_MAX_PITCHES * GEN_MAX_TAILS)

#define GEN_RANDOM_VERSION   2   /* 2: + GEN_R_CHANNEL */
#define GEN_RANDOM_SIZE_V1   (6 + GEN_R_COUNT_V1 * (4 + GEN_LANE_STEPS))
#define GEN_RANDOM_AMOUNT_MAX 100

#define GEN_LANE_LOCK        0x80 /* in gen_lane_t.target: the values don't change */

typedef struct {
  uint8_t  target;                 /* gen_rtarget_t (= its index), | GEN_LANE_LOCK */
  uint8_t  amount;                 /* int8 -100..100 */
  uint8_t  phase;                  /* 0..15: lane read shifted by steps */
  uint8_t  slew;                   /* 0..100 % of a lane step to glide */
  uint8_t  value[GEN_LANE_STEPS];
} gen_lane_t;

typedef struct {
  uint8_t  version;                /* GEN_RANDOM_VERSION */
  uint8_t  evolution;              /* 0..100 % chance a lane step gets a new value */
  uint8_t  rate;                   /* rate lanes: division (not GEN_DIV_FREE) */
  uint8_t  seed[2];                /* for new lanes (little endian) */
  uint8_t  reserved;
  gen_lane_t lane[GEN_R_COUNT];    /* lane[n] belongs to target n */
} gen_random_t;

/* One chain of repeats after a pulse. */
typedef struct {
  uint8_t  active;
  uint8_t  done;       /* repeats played */
  uint32_t next;       /* tick of the next repeat */
  uint32_t interval;   /* current interval in 1/256 ticks */
  uint32_t pulse;      /* pulse number of the origin (tail mode: its notes) */
  uint8_t  velocity;   /* velocity of the origin pulse (with accent) */
  uint8_t  silent;     /* the origin pulse was silenced (probability < 0) */
  uint8_t  step;       /* step of the origin pulse (its locks apply) */
  uint8_t  note;       /* FX pass-through: the note repeated; GEN_REPEAT_MENU:
                        * the notes of the pulse (pitch menu) */
  uint8_t  chan_v;     /* channel lane value at the origin (repeats keep it) */
} gen_repeat_t;

#define GEN_REPEAT_MENU      0xff

/* Playback state of one track. Not persistent. */
typedef struct {
  int16_t  pos;        /* step played last, -1 after reset */
  uint32_t loops;      /* completed passes through all steps */
  uint32_t pulses;     /* pulses played since the reset (drives the style) */
  uint32_t grid;       /* next grid tick to process (runs ahead by the lookahead) */
  gen_repeat_t rep[GEN_MAX_TAILS];
  int32_t  cycle_shift; /* cycles skipped (+) or repeated (-) by random */
  uint32_t rng;         /* random evolution */
  uint8_t  lane_pos[GEN_R_COUNT]; /* lane step read last, 0xff: none yet */
  uint32_t origin;      /* grid tick of the last retrigger (0 after reset) */
  uint32_t len_start;   /* grid tick the length counts from (restart, jump) */
  int16_t  next_pos;    /* step played next (length restart, jump), -1: the next one */
  uint8_t  new_loop;    /* the next step starts a loop (length restart) */
} gen_state_t;

/* One note produced by gen_tick(). */
typedef struct {
  uint8_t  note;
  uint8_t  velocity;
  uint16_t length;     /* gate length in GEN_PPQN ticks, >= 1 */
  uint16_t offset;     /* delay from the current tick in GEN_PPQN ticks */
  uint8_t  channel;    /* channel offset 0..15 (random channel lane): the
                        * host adds it to the track's channel, modulo 16 */
  uint8_t  reserved;
} gen_event_t;

/* ---- parameters ---- */
void     gen_track_init(gen_track_t *t);
void     gen_track_sanitize(gen_track_t *t);

/* 1 if all parameters are equal. Use this instead of memcmp(): the struct
 * has padding bytes. */
int      gen_track_equal(const gen_track_t *a, const gen_track_t *b);

uint16_t gen_division_ticks(const gen_track_t *t);
uint16_t gen_gate_length(const gen_track_t *t);

/* Length in GEN_PPQN ticks, 0 if off. */
uint32_t gen_length_ticks(uint8_t length);
/* Name of a length (max. 5 characters): "Off", "1/16".."1/2", "1".."64"
 * (bars). */
void     gen_length_name(uint8_t length, char name[6]);

/* Pattern position (0..steps-1) that plays on step 'step'. */
uint8_t  gen_step_to_pos(const gen_track_t *t, uint8_t step);

/* Pulse queries take a played step (0..steps-1), as shown to the user. */
int      gen_is_euclid_pulse(const gen_track_t *t, uint8_t step);
int      gen_is_manual_pulse(const gen_track_t *t, uint8_t step);
int      gen_is_pulse(const gen_track_t *t, uint8_t step);

/* Toggles the pulse on a played step: removes a Euclidean or manual pulse,
 * or adds a manual pulse (or restores a removed Euclidean pulse). */
void     gen_toggle_step(gen_track_t *t, uint8_t step);

/* Removes all manual edits (added and removed pulses). */
void     gen_clear_manual(gen_track_t *t);

/* ---- pitch ---- */

/* Short name of a scale (max. 5 characters), "?" if out of range. */
const char *gen_scale_name(uint8_t scale);

/* 12 bit mask of the track's scale, rotated to its root (bit n = pitch
 * class n, C = 0). */
uint16_t gen_scale_mask(const gen_track_t *t);

/* Moves a note down to the nearest note of the scale (or keeps it). */
uint8_t  gen_quantize(const gen_track_t *t, uint8_t note);

/* Moves a note by 'steps' scale steps (after quantizing it). Returns -1 if
 * the result is outside 0..127. */
int      gen_scale_shift(const gen_track_t *t, uint8_t note, int steps);

/* Notes played on a pulse: the pitch menu, quantized and transposed.
 * Notes that end up outside 0..127, or equal to an earlier one, are
 * dropped. Returns the number of notes (0..GEN_MAX_PITCHES). */
int      gen_pitch_notes(const gen_track_t *t, uint8_t notes[GEN_MAX_PITCHES]);

/* 1 if the note is in the pitch menu. */
int      gen_pitch_in_menu(const gen_track_t *t, uint8_t note);

/* Adds the note to the pitch menu, or removes it. The last note can't be
 * removed and a full menu takes no more notes: returns 0 then, else 1. */
int      gen_pitch_toggle(gen_track_t *t, uint8_t note);

/* Harmony: moves one tone of the pitch menu one scale step up (dir > 0) or
 * down (dir < 0), to a scale note not in the menu yet. It takes the tone
 * with the smallest move, ties in round robin order, so turning back moves
 * another tone (no undo). Returns 0 if no tone can move, else 1. */
int      gen_harmony(gen_track_t *t, int dir);

/* ---- voicing / style ---- */

/* Short name of a style (max. 5 characters), "?" if out of range. */
const char *gen_style_name(uint8_t style);

/* Notes of the n-th pulse since the start (n = 0, 1, ..): the pitch menu
 * notes (gen_pitch_notes()) transformed by voicing and style; one note in
 * mono mode. Notes are kept in 0..127 by octaves, duplicates dropped.
 * Without the phrase offset (see gen_pulse_notes_at()). Returns the number
 * of notes. */
int      gen_pulse_notes(const gen_track_t *t, uint32_t pulse,
                         uint8_t notes[GEN_MAX_PITCHES]);

/* ---- range / phrase ---- */

/* Short name of a phrase shape (max. 5 characters), "?" if out of range. */
const char *gen_phrase_name(uint8_t phrase);

/* Shape value 0..256 at a phrase position 0..GEN_PHRASE_RES-1. */
int      gen_phrase_shape(uint8_t phrase, uint32_t pos);

/* Phrase position 0..GEN_PHRASE_RES-1 at a tick (since the start). */
uint32_t gen_phrase_pos(const gen_track_t *t, uint32_t tick);

/* Pitch offset in scale steps at a tick: range * shape, rounded. */
int      gen_phrase_offset(const gen_track_t *t, uint32_t tick);

/* Like gen_pulse_notes(), with the phrase offset of the given tick. */
int      gen_pulse_notes_at(const gen_track_t *t, uint32_t pulse, uint32_t tick,
                            uint8_t notes[GEN_MAX_PITCHES]);

/* ---- groove ---- */

/* Short name of a groove (max. 5 characters), "?" if out of range. */
const char *gen_groove_name(uint8_t groove);

/* Groove shape 0..256 (128 = no change) for a step at a tick. */
int      gen_groove_shape(const gen_track_t *t, uint8_t step, uint32_t tick);

/* Velocity 1..127 of a pulse on a step at a tick: base velocity changed by
 * accent * groove. */
uint8_t  gen_accent_velocity(const gen_track_t *t, uint8_t step, uint32_t tick);

/* Micro timing shift in ticks of a pulse on grid tick 'tick'. */
int      gen_timing_shift(const gen_track_t *t, uint32_t tick);

/* Ticks the generator decides ahead of time, so notes can move earlier. */
uint16_t gen_lookahead(const gen_track_t *t);

/* 1 if note 'index' (0 = the pulse, 1.. = repeats) of a pulse number is
 * silenced by the probability (deterministic, depends on prob_phase). */
int      gen_prob_silenced(const gen_track_t *t, uint32_t pulse, uint32_t index);

/* ---- note repeater ---- */

/* Interval of the first repeat in GEN_PPQN ticks. */
uint16_t gen_repeat_ticks(const gen_track_t *t);

/* Gate length of a note followed by a repeat 'interval' ticks later. */
uint16_t gen_repeat_gate(const gen_track_t *t, uint32_t interval);

/* Stops all repeats (like CLEAR on the T-1). */
void     gen_repeats_stop(gen_state_t *s);

/* Random start ("glitch"): the next step is a random one (from the seed),
 * the length counts from there; the repeats stop. */
void     gen_jump(const gen_track_t *t, gen_state_t *s, uint32_t seed);

/* The first 'max' repeats of a pulse: offsets[i] = ticks after the pulse,
 * velocities[i] = 0 for silent repeats. Returns the number of repeats
 * (<= max; all of them for infinite repeats). */
int      gen_repeat_preview(const gen_track_t *t, uint32_t *offsets,
                            uint8_t *velocities, int max);

/* Number of running repeat chains. */
int      gen_repeats_active(const gen_state_t *s);

/* ---- parameters by ID ---- */

/* Short name (max. 5 characters), "?" for unknown IDs. */
const char *gen_param_name(uint8_t id);
int      gen_param_get(const gen_track_t *t, uint8_t id);
/* Sets a value, clamped to the parameter's range. A larger
 * GEN_P_NUM_PITCHES fills the new slots: with the note left there by an
 * earlier smaller count, else an octave above the highest note (below the
 * lowest near the top, else a free note). */
void     gen_param_set(gen_track_t *t, uint8_t id, int value);
void     gen_param_range(uint8_t id, int *min, int *max);

/* ---- cycles ---- */
void     gen_cycles_init(gen_cycles_t *c);
/* Removes invalid entries, clamps the number of cycles. */
void     gen_cycles_sanitize(gen_cycles_t *c);

/* Slot that plays now (the loops of the track modulo the cycles). */
uint8_t  gen_cycle_current(const gen_cycles_t *c, const gen_state_t *s);

int      gen_cycle_muted(const gen_cycles_t *c, uint8_t slot);
void     gen_cycle_mute(gen_cycles_t *c, uint8_t slot, int mute);

/* Override of a parameter in a slot: returns 1 and the value if there is
 * one. */
int      gen_cycle_get(const gen_cycles_t *c, uint8_t slot, uint8_t id, int *value);
/* Adds or changes an override. Returns -1 if the pool is full. */
int      gen_cycle_set(gen_cycles_t *c, uint8_t slot, uint8_t id, int value);
void     gen_cycle_unset(gen_cycles_t *c, uint8_t slot, uint8_t id);
/* Number of overrides of a slot. */
int      gen_cycle_edits(const gen_cycles_t *c, uint8_t slot);
void     gen_cycle_clear(gen_cycles_t *c, uint8_t slot);
/* Removes a parameter's overrides from all slots (the pitch menu IDs go
 * together). */
void     gen_cycle_clear_param(gen_cycles_t *c, uint8_t id);
/* Copies the overrides of a slot to another one (replacing its own).
 * Returns -1 if the pool is too small (nothing changed then). */
int      gen_cycle_copy(gen_cycles_t *c, uint8_t from, uint8_t to);

/* Parameters of a slot: the track with the slot's overrides. Returns 1 if
 * the slot has overrides (out differs from t), else 0 (out = t). */
int      gen_cycle_apply(const gen_track_t *t, const gen_cycles_t *c, uint8_t slot,
                         gen_track_t *out);

/* Stores the changes from 'before' to 'after' (both the parameters of the
 * slot) as overrides of the slot. Values equal to the track's own remove
 * the override. A changed pitch menu is stored as a whole. Returns -1 if
 * the pool is full (the stored overrides are then incomplete). */
int      gen_cycle_store(gen_cycles_t *c, uint8_t slot, const gen_track_t *t,
                         const gen_track_t *before, const gen_track_t *after);

/* After a change of the track's own parameters from 'before' to 'after'
 * (outside of cycle edit): moves the overrides of the changed parameters
 * by the same amount (relative edit of all cycles). Pitch menu overrides
 * stay. */
void     gen_cycles_follow(gen_cycles_t *c, const gen_track_t *before,
                           const gen_track_t *after);

/* ---- per-step locks and retrigger ---- */

/* 1 if a parameter can be locked to a step (not the rhythm structure,
 * phrase/groove shapes, timing and delay). */
int      gen_lockable(uint8_t id);
void     gen_locks_init(gen_locks_t *l);
void     gen_locks_sanitize(gen_locks_t *l);
/* Like the cycle functions, with steps instead of slots.
 * gen_lock_set() returns -2 for parameters that can't be locked,
 * gen_lock_store() -2 if one of them changed (not stored); both -3 if the
 * pool holds CC locks. gen_lock_count(), gen_lock_clear() and
 * gen_lock_copy() work on both kinds. */
int      gen_lock_get(const gen_locks_t *l, uint8_t step, uint8_t id, int *value);
int      gen_lock_set(gen_locks_t *l, uint8_t step, uint8_t id, int value);
void     gen_lock_unset(gen_locks_t *l, uint8_t step, uint8_t id);
int      gen_lock_count(const gen_locks_t *l, uint8_t step);
void     gen_lock_clear(gen_locks_t *l, uint8_t step);
void     gen_lock_clear_param(gen_locks_t *l, uint8_t id);
int      gen_lock_copy(gen_locks_t *l, uint8_t from, uint8_t to);
int      gen_lock_apply(const gen_track_t *t, const gen_locks_t *l, uint8_t step,
                        gen_track_t *out);
int      gen_lock_store(gen_locks_t *l, uint8_t step, const gen_track_t *t,
                        const gen_track_t *before, const gen_track_t *after);
void     gen_locks_follow(gen_locks_t *l, const gen_track_t *before,
                          const gen_track_t *after);
int      gen_retrig(const gen_locks_t *l, uint8_t step);
void     gen_retrig_set(gen_locks_t *l, uint8_t step, int on);

/* ---- CC tracks ----
 * 14 knobs, each sends a CC: live when turned (host), on start if it is a
 * preset, and while a random lane with an amount != 0 moves it (lane
 * values -128..127 around the knob value, amount -100..100, - inverts).
 * Only bytes, no padding. */
#define GEN_CC_KNOBS         14
#define GEN_CC_FIRST         70    /* default CC numbers 70..83 */
#define GEN_CC_VERSION       1
#define GEN_CC_PRESET        1     /* knob flag: sent when the track starts */
#define GEN_CC_RES           4     /* lanes are evaluated every 4 ticks (24 PPQN) */

typedef struct {
  uint8_t  cc;                     /* CC number 0..127 */
  uint8_t  value;                  /* 0..127 */
  uint8_t  flags;                  /* GEN_CC_PRESET */
  gen_lane_t lane;
} gen_cc_knob_t;

typedef struct {
  uint8_t  version;                /* GEN_CC_VERSION */
  uint8_t  rate;                   /* lane rate: division (not GEN_DIV_FREE) */
  uint8_t  evolution;              /* 0..100 % */
  uint8_t  seed[2];
  uint8_t  reserved;
  gen_cc_knob_t knob[GEN_CC_KNOBS];
} gen_cc_t;

/* playback state of a CC track (not persistent) */
typedef struct {
  uint32_t grid;                   /* next tick to process */
  uint32_t rng;
  uint8_t  started;
  uint8_t  last[GEN_CC_KNOBS];     /* value sent last, 0xff: none */
  uint8_t  lane_pos[GEN_CC_KNOBS];
} gen_cc_state_t;

typedef struct {
  uint8_t  cc;
  uint8_t  value;
  uint16_t offset;                 /* always 0: sent now */
} gen_cc_event_t;

void     gen_cc_init(gen_cc_t *c);
void     gen_cc_sanitize(gen_cc_t *c);
void     gen_cc_reseed(gen_cc_t *c, uint16_t seed);
void     gen_cc_state_reset(gen_cc_state_t *s);
/* Value a knob sends now (knob value with its lane at the tick). */
uint8_t  gen_cc_output(const gen_cc_t *c, const gen_cc_state_t *s, uint8_t knob,
                       uint32_t tick);
/* A knob was turned: returns the value to send now and remembers it as
 * sent (the host sends it, also when stopped). */
uint8_t  gen_cc_touch(const gen_cc_t *c, gen_cc_state_t *s, uint8_t knob, uint32_t tick);
/* CCs to send up to 'tick': presets on the first call, then knobs whose
 * lane changed their value. Evolution changes the lane values in c. */
int      gen_cc_tick(gen_cc_t *c, gen_cc_state_t *s, uint32_t tick,
                     gen_cc_event_t *events, int max_events);

/* ---- CC step locks ----
 * Per-step knob values in a gen_locks_t of kind GEN_LOCKS_CC. The steps and
 * division of a gen_track_t clock the steps (gen_cc_step(); a free running
 * clock from tick 0, no pulses). On a step with a lock the knob sends the
 * locked value instead of its own; its random lane moves around it. Values
 * 0..127. gen_cc_lock_set() returns -1 if the pool is full, -3 if it holds
 * parameter locks. */
int      gen_cc_lock_get(const gen_locks_t *l, uint8_t step, uint8_t knob, int *value);
int      gen_cc_lock_set(gen_locks_t *l, uint8_t step, uint8_t knob, int value);
void     gen_cc_lock_unset(gen_locks_t *l, uint8_t step, uint8_t knob);
/* Step played at a tick. */
uint8_t  gen_cc_step(const gen_track_t *t, uint32_t tick);
/* gen_cc_output(), gen_cc_touch() and gen_cc_tick() with the locks of the
 * step at the tick (t or l NULL: no locks). */
uint8_t  gen_cc_output_at(const gen_cc_t *c, const gen_track_t *t, const gen_locks_t *l,
                          uint8_t knob, uint32_t tick);
uint8_t  gen_cc_touch_at(const gen_cc_t *c, gen_cc_state_t *s, const gen_track_t *t,
                         const gen_locks_t *l, uint8_t knob, uint32_t tick);
int      gen_cc_tick_at(gen_cc_t *c, gen_cc_state_t *s, const gen_track_t *t,
                        const gen_locks_t *l, uint32_t tick,
                        gen_cc_event_t *events, int max_events);

/* ---- FX tracks ----
 * Held notes from MIDI in replace the pitch menu. gen_fx_t collects them
 * for hosts without a note stack. */
typedef struct {
  uint8_t  count;                  /* notes in the chord */
  uint8_t  down;                   /* keys held */
  uint8_t  notes[GEN_MAX_PITCHES];
} gen_fx_t;

void     gen_fx_reset(gen_fx_t *fx);
/* hold: the chord stays after the keys are released, until a new key is
 * pressed with all keys up */
void     gen_fx_note(gen_fx_t *fx, uint8_t note, int on, int hold);
/* The track with the notes as its pitch menu (sorted, max. 8). Returns
 * the number of notes; 0: no notes (out = t, nothing should play). */
int      gen_fx_menu(const gen_track_t *t, const uint8_t *notes, int count,
                     gen_track_t *out);


/* ---- random lanes ---- */

/* Short name (max. 5 characters). */
const char *gen_random_name(uint8_t target);
/* 1 if the lane moves per loop of the track, 0 if per rate division. */
int      gen_random_is_cycle(uint8_t target);

void     gen_random_init(gen_random_t *r);
/* Clamps the values. A version 1 block (GEN_RANDOM_SIZE_V1 bytes, 14
 * lanes) is upgraded: the lanes added later start off (the memory behind
 * the old block must belong to the struct). Unknown versions: init. */
void     gen_random_sanitize(gen_random_t *r);
/* Only the version upgrade of gen_random_sanitize() (for hosts that play
 * from the stored block). Returns 1 if the block was upgraded. */
int      gen_random_upgrade(gen_random_t *r);
/* New values for all lanes from a seed (locked lanes keep theirs). */
void     gen_random_reseed(gen_random_t *r, uint16_t seed);
/* Amount of a target; 0 switches the lane off. */
int      gen_random_amount(const gen_random_t *r, uint8_t target);
void     gen_random_set_amount(gen_random_t *r, uint8_t target, int amount);
/* Number of targets with an amount != 0. */
int      gen_random_active(const gen_random_t *r);
/* Locked lane: evolution and gen_random_reseed() keep its values. */
int      gen_random_locked(const gen_random_t *r, uint8_t target);
void     gen_random_set_lock(gen_random_t *r, uint8_t target, int lock);
/* Lane value 0..255 at a lane step, with the phase (no slew). */
uint8_t  gen_random_value(const gen_random_t *r, uint8_t target, uint8_t step);
/* Lane step that plays now (0..15) for the state and tick. */
uint8_t  gen_random_pos(const gen_random_t *r, uint8_t target, const gen_state_t *s,
                        uint32_t tick);

/* ---- playback ---- */
void     gen_state_reset(gen_state_t *s);

/* Call once per GEN_PPQN tick; tick 0 is the start of playback. Processes
 * all grid ticks up to tick + gen_lookahead(): pulses of steps and repeats,
 * with their offset from 'tick' (timing, delay, lookahead). Skipped ticks
 * are caught up (their notes come out at once). Writes up to max_events
 * events (more are dropped) and returns their number. */
int      gen_tick(const gen_track_t *t, gen_state_t *s, uint32_t tick,
                  gen_event_t *events, int max_events);

/* Like gen_tick(), with cycles (c may be NULL). */
int      gen_tick_cycles(const gen_track_t *t, const gen_cycles_t *c, gen_state_t *s,
                         uint32_t tick, gen_event_t *events, int max_events);

/* Like gen_tick(), with cycles, random lanes and step locks (c, r and l
 * may be NULL). Evolution changes the lane values in r. The locks of a
 * step apply until the next step (also to its repeats). */
int      gen_tick_full(const gen_track_t *t, const gen_cycles_t *c, gen_random_t *r,
                       const gen_locks_t *l, gen_state_t *s, uint32_t tick,
                       gen_event_t *events, int max_events);

/* Scratch memory of gen_tick_work(): hosts with small stacks keep one
 * static instance and use it for all tracks one after another. */
typedef struct {
  int16_t amount[GEN_R_COUNT];
  int16_t value[GEN_R_COUNT];
} gen_lanes_now_t;

typedef struct {
  gen_track_t cyc, lock, rnd;   /* parameters with cycle, locks, random */
  gen_lanes_now_t lanes;
} gen_work_t;

/* gen_tick_full() with scratch memory from the caller (about 250 bytes
 * less stack). */
int      gen_tick_work(const gen_track_t *t, const gen_cycles_t *c, gen_random_t *r,
                       const gen_locks_t *l, gen_state_t *s, uint32_t tick,
                       gen_event_t *events, int max_events, gen_work_t *w);

/* Generator tick relative to the last retrigger (phrase, groove and rate
 * lane positions). */
uint32_t gen_rel_tick(const gen_state_t *s, uint32_t tick);

/* ---- FX pass-through ----
 * An FX track with Pulses 0 (and no pulses added by hand) passes the keys
 * it receives through instead of playing a held chord in a rhythm. Each
 * key plays at once (the host sends its note on now and its note off when
 * the key is released) and starts a repeat chain (Repeats, Time, Ramp,
 * Pace), played by gen_tick*() like the repeats of a pulse; Delay moves
 * the repeats later (never earlier). Overlap Choke: a new chord (a key
 * pressed with no other key held) stops the running repeats; Tail: they go
 * on. Up to GEN_MAX_TAILS keys have repeats at a time (a new one replaces
 * the oldest). Scale, root and transpose, accent, probability, cycle mutes,
 * step locks and the random lanes apply; style, voicing, phrase and
 * harmony don't (they need a chord on a grid). */

/* 1 if the track passes its keys through. */
int      gen_fx_thru(const gen_track_t *t);

/* A key was pressed (velocity 1..127) on a pass-through track. tick: the
 * GEN_PPQN tick given to gen_tick*() last. new_chord: no other key is
 * held. Returns the note to play now (0..127) with its velocity in
 * *out_velocity and its channel offset (random channel lane) in
 * *out_channel (both may be NULL), or -1 if the key plays nothing now (probability, a muted
 * cycle, out of range); its repeats may play anyway. c, r and l may be
 * NULL; w is scratch memory (not used by a gen_tick_work() running at the
 * same time). Changes s: call it from the task that runs gen_tick*(). */
int      gen_fx_thru_key(const gen_track_t *t, const gen_cycles_t *c,
                         const gen_random_t *r, const gen_locks_t *l, gen_state_t *s,
                         uint32_t tick, uint8_t note, uint8_t velocity, int new_chord,
                         uint8_t *out_velocity, uint8_t *out_channel, gen_work_t *w);

/* ---- storage ---- */
#define GEN_PACK_VERSION    8
#define GEN_PACKED_SIZE_V1  27
#define GEN_PACKED_SIZE_V2  42
#define GEN_PACKED_SIZE_V3  45
#define GEN_PACKED_SIZE_V4  51
#define GEN_PACKED_SIZE_V5  54
#define GEN_PACKED_SIZE_V6  62
#define GEN_PACKED_SIZE_V7  63
#define GEN_PACKED_SIZE     64    /* size of the current version */

/* Writes the track as a versioned, little-endian byte block. Returns the
 * number of bytes written, or 0 if size is too small. */
size_t   gen_track_pack(const gen_track_t *t, uint8_t *buf, size_t size);

/* Reads a block written by gen_track_pack() of this or an earlier version.
 * Returns 0 on success, -1 for an unknown version or a short buffer (t is
 * then set to defaults). Values out of range are clamped. */
int      gen_track_unpack(gen_track_t *t, const uint8_t *buf, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* GEN_H */
