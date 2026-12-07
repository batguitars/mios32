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
typedef struct {
  uint8_t  steps;      /* GEN_MIN_STEPS..GEN_MAX_STEPS */
  uint8_t  pulses;     /* Euclidean pulses, 0..steps */
  uint8_t  rotate;     /* 0..steps-1, pattern start moves this many steps later */
  uint8_t  division;   /* gen_division_t */
  uint16_t free_div;   /* step length in ticks for GEN_DIV_FREE */
  uint8_t  velocity;   /* 1..127 */
  uint8_t  sustain;    /* 0..GEN_SUSTAIN_MAX */
  uint8_t  note;       /* MIDI note, placeholder until the pitch menu exists */
  uint64_t add_mask;   /* manual pulses, bit n = pattern position n (not rotated) */
  uint64_t del_mask;   /* Euclidean pulses removed by hand, same positions */
} gen_track_t;

/* Playback state of one track. Not persistent. */
typedef struct {
  int16_t  pos;        /* step played last, -1 after reset */
  uint32_t loops;      /* completed passes through all steps */
} gen_state_t;

/* One note produced by gen_tick(). */
typedef struct {
  uint8_t  note;
  uint8_t  velocity;
  uint16_t length;     /* gate length in GEN_PPQN ticks, >= 1 */
  uint16_t offset;     /* delay from the current tick in GEN_PPQN ticks */
} gen_event_t;

/* ---- parameters ---- */
void     gen_track_init(gen_track_t *t);
void     gen_track_sanitize(gen_track_t *t);

/* 1 if all parameters are equal. Use this instead of memcmp(): the struct
 * has padding bytes. */
int      gen_track_equal(const gen_track_t *a, const gen_track_t *b);

uint16_t gen_division_ticks(const gen_track_t *t);
uint16_t gen_gate_length(const gen_track_t *t);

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

/* ---- playback ---- */
void     gen_state_reset(gen_state_t *s);

/* Call once per GEN_PPQN tick; tick 0 is the start of playback. Writes up to
 * max_events events and returns their number. */
int      gen_tick(const gen_track_t *t, gen_state_t *s, uint32_t tick,
                  gen_event_t *events, int max_events);

/* ---- storage ---- */
#define GEN_PACK_VERSION    1
#define GEN_PACKED_SIZE     27

/* Writes the track as a versioned, little-endian byte block. Returns the
 * number of bytes written, or 0 if size is too small. */
size_t   gen_track_pack(const gen_track_t *t, uint8_t *buf, size_t size);

/* Reads a block written by gen_track_pack(). Returns 0 on success, -1 for an
 * unknown version or a short buffer (t is then set to defaults). Values out
 * of range are clamped. */
int      gen_track_unpack(gen_track_t *t, const uint8_t *buf, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* GEN_H */
