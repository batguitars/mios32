/*
 * libgen - rhythm engine (steps, Euclidean pulses, manual pulses, rotate,
 * division, sustain), pitch (pitch menu, scales, transpose, harmony),
 * voicing/style, range/phrase, groove, note repeater, cycles, random lanes
 * and storage.
 *
 * Copyright (c) 2026 batguitars
 * SPDX-License-Identifier: MIT
 */

#include "gen.h"

#include <string.h>
#include <stdint.h>

static const uint16_t division_ticks[GEN_DIV_FREE] = {
  4 * GEN_PPQN,       /* 1/1  */
  2 * GEN_PPQN,       /* 1/2  */
  GEN_PPQN,           /* 1/4  */
  GEN_PPQN / 2,       /* 1/8  */
  GEN_PPQN / 4,       /* 1/16 */
  GEN_PPQN / 8,       /* 1/32 */
  GEN_PPQN / 16,      /* 1/64 */
  4 * GEN_PPQN / 3,   /* 1/3  */
  2 * GEN_PPQN / 3,   /* 1/6  */
  GEN_PPQN / 3,       /* 1/12 */
  GEN_PPQN / 6,       /* 1/24 */
  GEN_PPQN / 12,      /* 1/48 */
};

/* bit n = semitone n above the root */
static const uint16_t scale_masks[GEN_SCALE_USER] = {
  0x0fff,                                                       /* chromatic  */
  (1<<0)|(1<<2)|(1<<4)|(1<<5)|(1<<7)|(1<<9)|(1<<11),            /* major      */
  (1<<0)|(1<<2)|(1<<3)|(1<<5)|(1<<7)|(1<<8)|(1<<10),            /* minor      */
  (1<<0)|(1<<2)|(1<<4)|(1<<7)|(1<<9),                           /* pentatonic */
  (1<<0)|(1<<2)|(1<<3)|(1<<7)|(1<<8),                           /* hirajoshi  */
  (1<<0)|(1<<1)|(1<<5)|(1<<6)|(1<<10),                          /* iwato      */
  (1<<0)|(1<<2)|(1<<7)|(1<<9),                                  /* tetratonic */
};

static const char scale_names[GEN_SCALE_COUNT][6] = {
  "Chrom", "Major", "Minor", "Penta", "Hiraj", "Iwato", "Tetra", "User",
};

static const char style_names[GEN_STYLE_COUNT][6] = {
  "Fixed", "Ramp", "Climb", "RmpUD", "ClmUD",
};

static const char phrase_names[GEN_PHRASE_COUNT][6] = {
  "Cad1", "Cad2", "Cad3", "Cad4", "Saw", "Tri", "Sine", "Pulse",
};

/* cadences: 16 points over the phrase, 0..16 = 0..100 % of the range.
 * With a range of 4 scale steps: 1 I-iii-V-I, 2 I-IV-V-IV-I, 3 half bar
 * changes, 4 V-IV-iii-I. Our own shapes. */
static const uint8_t cadences[4][16] = {
  { 0, 0, 0, 0,  8, 8, 8, 8, 16,16,16,16,  0, 0, 0, 0 },
  { 0, 0, 0, 0, 12,12,12,12, 16,16,16,16, 12,12, 0, 0 },
  { 0, 0,16,16,  8, 8,12,12,  0, 0,16,16,  8, 8, 4, 4 },
  {16,16,16,16, 12,12,12,12,  8, 8, 8, 8,  0, 0, 0, 0 },
};

/* first quarter of a sine wave, 0..256 in 16 steps (17 points) */
static const uint16_t sine_quarter[17] = {
  0, 25, 50, 74, 98, 121, 142, 162, 181, 198, 213, 226, 237, 245, 251, 255, 256
};

static const char groove_names[GEN_GROOVE_COUNT][6] = {
  "Beat", "Funk", "Clave", "Shufl", "Saw", "Tri", "Sine", "Pulse",
};

/* per-step velocity profiles, 0..16 (8 = no change). Our own shapes. */
static const uint8_t groove_steps[4][16] = {
  {16, 2, 8, 2, 12, 2, 8, 2, 14, 2, 8, 2, 12, 2, 8, 4 },  /* beat: quarters, then 8ths */
  {10, 4,12,14,  4,12, 6,14, 10, 4,12,14,  4,12,16, 6 },  /* funk: off-beat 16ths */
  {16, 4, 4,16,  4, 4,16, 4,  4, 4,16, 4, 16, 4, 4, 4 },  /* clave: 3-3-4-2-4 accents */
  {14, 0,10, 0, 14, 0,10, 0, 14, 0,10, 0, 16, 0,12, 2 },  /* shuffle: long-short */
};

/* parameter table: name, range, stored signed */
typedef struct {
  char    name[6];
  int16_t min, max;
  uint8_t is_signed;
} param_info_t;

static const param_info_t param_info[GEN_P_PITCH0] = {
  { "Steps", GEN_MIN_STEPS, GEN_MAX_STEPS, 0 },
  { "Pulse", 0, GEN_MAX_STEPS, 0 },
  { "Rot.",  0, GEN_MAX_STEPS - 1, 0 },
  { "Div.",  0, GEN_DIV_COUNT - 1, 0 },
  { "Vel.",  1, 127, 0 },
  { "Sus.",  0, GEN_SUSTAIN_MAX, 0 },
  { "Scale", 0, GEN_SCALE_COUNT - 1, 0 },
  { "Root",  0, 11, 0 },
  { "Trns.", -GEN_TRANSPOSE_MAX, GEN_TRANSPOSE_MAX, 1 },
  { "Style", 0, GEN_STYLE_COUNT - 1, 0 },
  { "Flags", 0, GEN_FLAG_MONO | GEN_FLAG_DOWN | GEN_FLAG_TAIL, 0 },
  { "Voic.", -GEN_VOICING_MAX, GEN_VOICING_MAX, 1 },
  { "Rpts.", 0, GEN_REPEATS_INF, 0 },
  { "Time",  0, GEN_DIV_COUNT - 1, 0 },
  { "Ramp",  -GEN_RAMP_MAX, GEN_RAMP_MAX, 1 },
  { "Pace",  -GEN_PACE_MAX, GEN_PACE_MAX, 1 },
  { "Phr.",  0, GEN_PHRASE_COUNT - 1, 0 },
  { "Range", -GEN_RANGE_MAX, GEN_RANGE_MAX, 1 },
  { "PhBar", 1, GEN_PHRASE_BARS_MAX, 0 },
  { "Grv.",  0, GEN_GROOVE_COUNT - 1, 0 },
  { "Acc.",  -GEN_ACCENT_MAX, GEN_ACCENT_MAX, 1 },
  { "GBars", 1, GEN_GROOVE_BARS_MAX, 0 },
  { "Tim.",  -GEN_TIMING_MAX, GEN_TIMING_MAX, 1 },
  { "TMult", 0, GEN_TIMING_MULT_MAX, 0 },
  { "Delay", -GEN_DELAY_MAX, GEN_DELAY_MAX, 1 },
  { "Prob",  -GEN_PROB_MAX, GEN_PROB_MAX, 1 },
  { "Phase", 0, 255, 0 },
  { "Notes", 1, GEN_MAX_PITCHES, 0 },
};

static const char pitch_names[GEN_MAX_PITCHES][6] = {
  "Note1", "Note2", "Note3", "Note4", "Note5", "Note6", "Note7", "Note8",
};

static uint32_t hash32(uint32_t h);

static uint8_t clamp_u8(int v, int lo, int hi)
{
  return (uint8_t)(v < lo ? lo : (v > hi ? hi : v));
}

/* sorts the pitch menu ascending and removes duplicates */
static void pitches_normalize(gen_track_t *t)
{
  uint8_t n = t->num_pitches, i, j, out = 0;

  for(i = 1; i < n; ++i) {
    uint8_t v = t->pitches[i];
    j = i;
    while( j > 0 && t->pitches[j-1] > v ) {
      t->pitches[j] = t->pitches[j-1];
      --j;
    }
    t->pitches[j] = v;
  }
  for(i = 0; i < n; ++i)
    if( out == 0 || t->pitches[i] != t->pitches[out-1] )
      t->pitches[out++] = t->pitches[i];
  for(i = out; i < GEN_MAX_PITCHES; ++i)
    t->pitches[i] = 0;
  t->num_pitches = out;
}

void gen_track_init(gen_track_t *t)
{
  t->steps = GEN_DEFAULT_STEPS;
  t->pulses = 0;
  t->rotate = 0;
  t->division = GEN_DIV_1_16;
  t->free_div = GEN_PPQN / 4;
  t->velocity = 100;
  t->sustain = GEN_SUSTAIN_MAX / 4;  /* half a division */
  t->add_mask = 0;
  t->del_mask = 0;
  t->num_pitches = 1;
  for(int i = 0; i < GEN_MAX_PITCHES; ++i)
    t->pitches[i] = 0;
  t->pitches[0] = GEN_DEFAULT_NOTE;
  t->scale = GEN_SCALE_CHROMATIC;
  t->root = 0;
  t->user_scale = 0x0fff;
  t->transpose = 0;
  t->harmony_next = 0;
  t->style = GEN_STYLE_FIXED;
  t->flags = 0;
  t->voicing = 0;
  t->repeats = 0;
  t->rep_division = GEN_DIV_1_32;
  t->rep_free_div = GEN_PPQN / 8;
  t->ramp = 0;
  t->pace = 0;
  t->phrase = GEN_PHRASE_CAD1;
  t->range = 0;
  t->phrase_bars = 4;
  t->groove = GEN_GROOVE_BEAT;
  t->accent = 0;
  t->groove_bars = 4;
  t->timing = 0;
  t->timing_mult = 0;
  t->delay = 0;
  t->probability = 0;
  t->prob_phase = 0;
  t->kind = GEN_KIND_NOTE;
  t->length = GEN_LENGTH_OFF;
}

void gen_track_sanitize(gen_track_t *t)
{
  if( t->kind >= GEN_KIND_COUNT )
    t->kind = GEN_KIND_NOTE;
  if( t->length > GEN_LENGTH_MAX )
    t->length = GEN_LENGTH_OFF;
  t->steps = clamp_u8(t->steps, GEN_MIN_STEPS, GEN_MAX_STEPS);
  t->pulses = clamp_u8(t->pulses, 0, t->steps);
  t->rotate = (uint8_t)(t->rotate % t->steps);
  if( t->division >= GEN_DIV_COUNT )
    t->division = GEN_DIV_1_16;
  if( t->free_div < GEN_FREE_DIV_MIN )
    t->free_div = GEN_FREE_DIV_MIN;
  else if( t->free_div > GEN_FREE_DIV_MAX )
    t->free_div = GEN_FREE_DIV_MAX;
  t->velocity = clamp_u8(t->velocity, 1, 127);
  t->sustain = clamp_u8(t->sustain, 0, GEN_SUSTAIN_MAX);
  if( t->num_pitches < 1 || t->num_pitches > GEN_MAX_PITCHES ) {
    t->num_pitches = 1;
    t->pitches[0] = GEN_DEFAULT_NOTE;
  }
  for(int i = 0; i < t->num_pitches; ++i)
    t->pitches[i] = clamp_u8(t->pitches[i], 0, 127);
  pitches_normalize(t);
  if( t->scale >= GEN_SCALE_COUNT )
    t->scale = GEN_SCALE_CHROMATIC;
  t->root = (uint8_t)(t->root % 12);
  t->user_scale = (uint16_t)((t->user_scale & 0x0fff) | 1);
  if( t->transpose > GEN_TRANSPOSE_MAX )
    t->transpose = GEN_TRANSPOSE_MAX;
  else if( t->transpose < -GEN_TRANSPOSE_MAX )
    t->transpose = -GEN_TRANSPOSE_MAX;
  t->harmony_next = (uint8_t)(t->harmony_next % t->num_pitches);
  if( t->style >= GEN_STYLE_COUNT )
    t->style = GEN_STYLE_FIXED;
  t->flags &= GEN_FLAG_MONO | GEN_FLAG_DOWN | GEN_FLAG_TAIL;
  if( t->voicing > GEN_VOICING_MAX )
    t->voicing = GEN_VOICING_MAX;
  else if( t->voicing < -GEN_VOICING_MAX )
    t->voicing = -GEN_VOICING_MAX;
  if( t->repeats > GEN_REPEATS_INF )
    t->repeats = GEN_REPEATS_INF;
  if( t->rep_division >= GEN_DIV_COUNT )
    t->rep_division = GEN_DIV_1_32;
  if( t->rep_free_div < GEN_FREE_DIV_MIN )
    t->rep_free_div = GEN_FREE_DIV_MIN;
  else if( t->rep_free_div > GEN_FREE_DIV_MAX )
    t->rep_free_div = GEN_FREE_DIV_MAX;
  if( t->ramp > GEN_RAMP_MAX ) t->ramp = GEN_RAMP_MAX;
  else if( t->ramp < -GEN_RAMP_MAX ) t->ramp = -GEN_RAMP_MAX;
  if( t->pace > GEN_PACE_MAX ) t->pace = GEN_PACE_MAX;
  else if( t->pace < -GEN_PACE_MAX ) t->pace = -GEN_PACE_MAX;
  if( t->phrase >= GEN_PHRASE_COUNT )
    t->phrase = GEN_PHRASE_CAD1;
  if( t->range > GEN_RANGE_MAX ) t->range = GEN_RANGE_MAX;
  else if( t->range < -GEN_RANGE_MAX ) t->range = -GEN_RANGE_MAX;
  t->phrase_bars = clamp_u8(t->phrase_bars, 1, GEN_PHRASE_BARS_MAX);
  if( t->groove >= GEN_GROOVE_COUNT )
    t->groove = GEN_GROOVE_BEAT;
  if( t->accent > GEN_ACCENT_MAX ) t->accent = GEN_ACCENT_MAX;
  else if( t->accent < -GEN_ACCENT_MAX ) t->accent = -GEN_ACCENT_MAX;
  t->groove_bars = clamp_u8(t->groove_bars, 1, GEN_GROOVE_BARS_MAX);
  if( t->timing > GEN_TIMING_MAX ) t->timing = GEN_TIMING_MAX;
  else if( t->timing < -GEN_TIMING_MAX ) t->timing = -GEN_TIMING_MAX;
  if( t->timing_mult > GEN_TIMING_MULT_MAX ) t->timing_mult = GEN_TIMING_MULT_MAX;
  if( t->delay > GEN_DELAY_MAX ) t->delay = GEN_DELAY_MAX;
  else if( t->delay < -GEN_DELAY_MAX ) t->delay = -GEN_DELAY_MAX;
  if( t->probability > GEN_PROB_MAX ) t->probability = GEN_PROB_MAX;
  else if( t->probability < -GEN_PROB_MAX ) t->probability = -GEN_PROB_MAX;
}

int gen_track_equal(const gen_track_t *a, const gen_track_t *b)
{
  return a->steps == b->steps &&
    a->pulses == b->pulses &&
    a->rotate == b->rotate &&
    a->division == b->division &&
    a->free_div == b->free_div &&
    a->velocity == b->velocity &&
    a->sustain == b->sustain &&
    a->add_mask == b->add_mask &&
    a->del_mask == b->del_mask &&
    a->num_pitches == b->num_pitches &&
    memcmp(a->pitches, b->pitches, sizeof(a->pitches)) == 0 &&
    a->scale == b->scale &&
    a->root == b->root &&
    a->user_scale == b->user_scale &&
    a->transpose == b->transpose &&
    a->harmony_next == b->harmony_next &&
    a->style == b->style &&
    a->flags == b->flags &&
    a->voicing == b->voicing &&
    a->repeats == b->repeats &&
    a->rep_division == b->rep_division &&
    a->rep_free_div == b->rep_free_div &&
    a->ramp == b->ramp &&
    a->pace == b->pace &&
    a->phrase == b->phrase &&
    a->range == b->range &&
    a->phrase_bars == b->phrase_bars &&
    a->groove == b->groove &&
    a->accent == b->accent &&
    a->groove_bars == b->groove_bars &&
    a->timing == b->timing &&
    a->timing_mult == b->timing_mult &&
    a->delay == b->delay &&
    a->probability == b->probability &&
    a->prob_phase == b->prob_phase &&
    a->kind == b->kind &&
    a->length == b->length;
}

static uint16_t div_ticks(uint8_t division, uint16_t free_div)
{
  if( division < GEN_DIV_FREE )
    return division_ticks[division];
  if( free_div < GEN_FREE_DIV_MIN )
    return GEN_FREE_DIV_MIN;
  if( free_div > GEN_FREE_DIV_MAX )
    return GEN_FREE_DIV_MAX;
  return free_div;
}

uint16_t gen_division_ticks(const gen_track_t *t)
{
  return div_ticks(t->division, t->free_div);
}

/* 0..50 % scales linearly up to one division, 50..100 % linearly from one to
 * 16 divisions. Never shorter than one tick. */
static uint16_t gate_length(const gen_track_t *t, uint32_t div)
{
  uint32_t s = t->sustain > GEN_SUSTAIN_MAX ? GEN_SUSTAIN_MAX : t->sustain;
  uint32_t half = GEN_SUSTAIN_MAX / 2;
  uint32_t len;

  if( s <= half )
    len = div * s / half;
  else
    len = div + div * 15 * (s - half) / half;

  if( len < 1 )
    len = 1;
  if( len > 0xffff )
    len = 0xffff;
  return (uint16_t)len;
}

uint16_t gen_gate_length(const gen_track_t *t)
{
  return gate_length(t, gen_division_ticks(t));
}

uint32_t gen_length_ticks(uint8_t length)
{
  if( length == GEN_LENGTH_OFF || length > GEN_LENGTH_MAX )
    return 0;
  if( length <= 4 )
    return (uint32_t)(4 * GEN_PPQN) >> (5 - length); /* 1/16 .. 1/2 bar */
  return (uint32_t)(length - 4) * 4 * GEN_PPQN;
}

void gen_length_name(uint8_t length, char name[6])
{
  static const char fractions[4][5] = { "1/16", "1/8", "1/4", "1/2" };
  if( length == GEN_LENGTH_OFF || length > GEN_LENGTH_MAX ) {
    memcpy(name, "Off", 4);
  } else if( length <= 4 ) {
    memcpy(name, fractions[length - 1], 5);
  } else {
    unsigned bars = (unsigned)(length - 4), i = 0;
    if( bars >= 10 )
      name[i++] = (char)('0' + bars / 10);
    name[i++] = (char)('0' + bars % 10);
    name[i] = 0;
  }
}

uint8_t gen_step_to_pos(const gen_track_t *t, uint8_t step)
{
  unsigned steps = t->steps ? t->steps : 1;
  return (uint8_t)((step % steps + steps - t->rotate % steps) % steps);
}

/* Bresenham-style spread: the same rhythm as Bjorklund's algorithm, up to a
 * rotation, with a pulse on position 0. */
static int euclid_at(const gen_track_t *t, unsigned pos)
{
  unsigned steps = t->steps ? t->steps : 1;
  unsigned pulses = t->pulses > steps ? steps : t->pulses;
  if( pulses == 0 || pos >= steps )
    return 0;
  return (pos * pulses) % steps < pulses;
}

static int bit_at(uint64_t mask, unsigned pos)
{
  return (int)((mask >> pos) & 1u);
}

int gen_is_euclid_pulse(const gen_track_t *t, uint8_t step)
{
  unsigned pos = gen_step_to_pos(t, step);
  return euclid_at(t, pos) && !bit_at(t->del_mask, pos);
}

int gen_is_manual_pulse(const gen_track_t *t, uint8_t step)
{
  unsigned pos = gen_step_to_pos(t, step);
  return bit_at(t->add_mask, pos) && !euclid_at(t, pos);
}

int gen_is_pulse(const gen_track_t *t, uint8_t step)
{
  return gen_is_euclid_pulse(t, step) || gen_is_manual_pulse(t, step);
}

void gen_toggle_step(gen_track_t *t, uint8_t step)
{
  unsigned pos = gen_step_to_pos(t, step);
  uint64_t bit = (uint64_t)1 << pos;

  if( euclid_at(t, pos) ) {
    /* Euclidean position: toggle its removal, forget any manual pulse */
    t->del_mask ^= bit;
    t->add_mask &= ~bit;
  } else {
    t->add_mask ^= bit;
    t->del_mask &= ~bit;
  }
}

void gen_clear_manual(gen_track_t *t)
{
  t->add_mask = 0;
  t->del_mask = 0;
}

/* ---- pitch ---- */

const char *gen_scale_name(uint8_t scale)
{
  return scale < GEN_SCALE_COUNT ? scale_names[scale] : "?";
}

uint16_t gen_scale_mask(const gen_track_t *t)
{
  uint32_t m;
  unsigned root = t->root % 12u;

  if( t->scale == GEN_SCALE_USER )
    m = (t->user_scale & 0x0fffu) | 1u;
  else if( t->scale < GEN_SCALE_USER )
    m = scale_masks[t->scale];
  else
    m = 0x0fff;

  m = (m << root) | (m >> (12u - root));
  return (uint16_t)(m & 0x0fffu);
}

static int in_scale(uint16_t mask, int note)
{
  return (mask >> (note % 12)) & 1;
}

uint8_t gen_quantize(const gen_track_t *t, uint8_t note)
{
  uint16_t mask = gen_scale_mask(t);
  int n = note;

  while( n > 0 && !in_scale(mask, n) )
    --n;
  if( !in_scale(mask, n) ) { /* below the lowest scale note: go up */
    n = note;
    while( n < 127 && !in_scale(mask, n) )
      ++n;
  }
  return (uint8_t)n;
}

int gen_scale_shift(const gen_track_t *t, uint8_t note, int steps)
{
  uint16_t mask = gen_scale_mask(t);
  int n = gen_quantize(t, note);
  int dir = steps < 0 ? -1 : 1;

  while( steps != 0 ) {
    do {
      n += dir;
      if( n < 0 || n > 127 )
        return -1;
    } while( !in_scale(mask, n) );
    steps -= dir;
  }
  return n;
}

static int pitch_notes(const gen_track_t *t, int extra_steps, uint8_t notes[GEN_MAX_PITCHES])
{
  int i, j, count = 0;
  int n = t->num_pitches > GEN_MAX_PITCHES ? GEN_MAX_PITCHES : t->num_pitches;

  for(i = 0; i < n; ++i) {
    int note = gen_scale_shift(t, t->pitches[i], t->transpose + extra_steps);
    int dup = 0;
    if( note < 0 )
      continue;
    for(j = 0; j < count; ++j)
      dup |= notes[j] == note;
    if( !dup )
      notes[count++] = (uint8_t)note;
  }
  return count;
}

int gen_pitch_notes(const gen_track_t *t, uint8_t notes[GEN_MAX_PITCHES])
{
  return pitch_notes(t, 0, notes);
}

int gen_pitch_in_menu(const gen_track_t *t, uint8_t note)
{
  int i;
  for(i = 0; i < t->num_pitches && i < GEN_MAX_PITCHES; ++i)
    if( t->pitches[i] == note )
      return 1;
  return 0;
}

int gen_pitch_toggle(gen_track_t *t, uint8_t note)
{
  int i;

  if( note > 127 )
    return 0;

  for(i = 0; i < t->num_pitches; ++i)
    if( t->pitches[i] == note ) {
      if( t->num_pitches <= 1 )
        return 0;
      for(; i < t->num_pitches - 1; ++i)
        t->pitches[i] = t->pitches[i+1];
      t->pitches[i] = 0;
      --t->num_pitches;
      t->harmony_next = (uint8_t)(t->harmony_next % t->num_pitches);
      return 1;
    }

  if( t->num_pitches >= GEN_MAX_PITCHES )
    return 0;
  t->pitches[t->num_pitches++] = note;
  pitches_normalize(t);
  return 1;
}

int gen_harmony(gen_track_t *t, int dir)
{
  int n = t->num_pitches, k, best = -1, best_note = 0, best_dist = 0;

  if( dir == 0 || n < 1 || n > GEN_MAX_PITCHES )
    return 0;
  dir = dir > 0 ? 1 : -1;

  /* round robin order starting at harmony_next: the first tone with the
   * smallest move wins */
  for(k = 0; k < n; ++k) {
    int i = (t->harmony_next + k) % n;
    int target = t->pitches[i], dist;
    do {
      target = gen_scale_shift(t, (uint8_t)target, dir);
    } while( target >= 0 && gen_pitch_in_menu(t, (uint8_t)target) );
    if( target < 0 )
      continue;
    dist = target > t->pitches[i] ? target - t->pitches[i] : t->pitches[i] - target;
    if( best < 0 || dist < best_dist ) {
      best = i;
      best_note = target;
      best_dist = dist;
    }
  }
  if( best < 0 )
    return 0;

  t->pitches[best] = (uint8_t)best_note;
  t->harmony_next = (uint8_t)((best + 1) % n);
  pitches_normalize(t);
  return 1;
}

/* ---- voicing / style ---- */

const char *gen_style_name(uint8_t style)
{
  return style < GEN_STYLE_COUNT ? style_names[style] : "?";
}

static void sort_notes(int *n, int count)
{
  int i, j;
  for(i = 1; i < count; ++i) {
    int v = n[i];
    for(j = i; j > 0 && n[j-1] > v; --j)
      n[j] = n[j-1];
    n[j] = v;
  }
}

/* k inversion steps: k > 0 moves the lowest note up an octave k times,
 * k < 0 the highest note down. notes[] is sorted and stays sorted. */
static void invert(int *n, int count, int k)
{
  int i, q, r;
  if( count < 1 || k == 0 )
    return;

  /* count steps = all notes one octave */
  q = k / count;
  r = k % count;
  if( r < 0 ) {
    r += count;
    --q;
  }
  for(i = 0; i < count; ++i)
    n[i] += 12 * q;
  for(i = 0; i < r; ++i) {
    n[0] += 12;
    sort_notes(n, count);
  }
}

/* style position for counter c: 0..|v| (ramp/climb), or back and forth */
static int style_amount(int v, int up_down, uint32_t c)
{
  int m = v < 0 ? -v : v, k;
  if( m == 0 )
    return 0;
  if( up_down ) {
    uint32_t ph = c % (uint32_t)(2 * m);
    k = (int)ph <= m ? (int)ph : 2 * m - (int)ph;
  } else {
    k = (int)(c % (uint32_t)(m + 1));
  }
  return v < 0 ? -k : k;
}

static int pulse_notes(const gen_track_t *t, uint32_t pulse, int extra_steps,
                       uint8_t notes[GEN_MAX_PITCHES])
{
  uint8_t base[GEN_MAX_PITCHES];
  int n[GEN_MAX_PITCHES];
  int i, j, count, out = 0, mono = (t->flags & GEN_FLAG_MONO) != 0;
  uint32_t c;
  int k;

  count = pitch_notes(t, extra_steps, base);
  if( count < 1 )
    return 0;
  for(i = 0; i < count; ++i)
    n[i] = base[i];
  sort_notes(n, count);

  /* mono: the style advances once per pass through the chord */
  c = mono ? pulse / (uint32_t)count : pulse;

  switch( t->style ) {
  case GEN_STYLE_RAMP:
  case GEN_STYLE_RAMP_UD:
    invert(n, count, style_amount(t->voicing, t->style == GEN_STYLE_RAMP_UD, c));
    break;
  case GEN_STYLE_CLIMB:
  case GEN_STYLE_CLIMB_UD:
    k = style_amount(t->voicing, t->style == GEN_STYLE_CLIMB_UD, c);
    for(i = 0; i < count; ++i)
      n[i] += 12 * k;
    break;
  default: /* fixed */
    invert(n, count, t->voicing);
    break;
  }

  if( mono ) {
    int idx = (int)(pulse % (uint32_t)count);
    if( t->flags & GEN_FLAG_DOWN )
      idx = count - 1 - idx;
    n[0] = n[idx];
    count = 1;
  }

  /* keep in range by octaves, drop duplicates */
  for(i = 0; i < count; ++i) {
    int v = n[i], dup = 0;
    while( v > 127 ) v -= 12;
    while( v < 0 ) v += 12;
    for(j = 0; j < out; ++j)
      dup |= notes[j] == v;
    if( !dup )
      notes[out++] = (uint8_t)v;
  }
  return out;
}

/* ---- note repeater ---- */

uint16_t gen_repeat_ticks(const gen_track_t *t)
{
  uint16_t ticks = div_ticks(t->rep_division, t->rep_free_div);
  return ticks < GEN_REPEAT_MIN_TICKS ? GEN_REPEAT_MIN_TICKS : ticks;
}

uint16_t gen_repeat_gate(const gen_track_t *t, uint32_t interval)
{
  return gate_length(t, interval);
}

static uint32_t next_interval(const gen_track_t *t, uint32_t interval);

int gen_repeat_preview(const gen_track_t *t, uint32_t *offsets,
                       uint8_t *velocities, int max)
{
  uint32_t interval = (uint32_t)gen_repeat_ticks(t) << 8, at = 0;
  int i, n = t->repeats == GEN_REPEATS_INF ? max : (t->repeats < max ? t->repeats : max);

  for(i = 0; i < n; ++i) {
    int v = t->velocity + t->ramp * (i + 1);
    at += interval >> 8;
    offsets[i] = at;
    velocities[i] = (uint8_t)(v < 0 ? 0 : (v > 127 ? 127 : v));
    interval = next_interval(t, interval);
  }
  return n;
}

void gen_repeats_stop(gen_state_t *s)
{
  int i;
  for(i = 0; i < GEN_MAX_TAILS; ++i)
    s->rep[i].active = 0;
}

int gen_repeats_active(const gen_state_t *s)
{
  int i, n = 0;
  for(i = 0; i < GEN_MAX_TAILS; ++i)
    n += s->rep[i].active ? 1 : 0;
  return n;
}

void gen_jump(const gen_track_t *t, gen_state_t *s, uint32_t seed)
{
  uint32_t div = gen_division_ticks(t);
  unsigned steps = t->steps ? t->steps : 1;
  s->next_pos = (int16_t)(hash32(seed ^ 0x6a09e667u) % steps);
  s->new_loop = 0;
  /* the length counts from the step tick the jump plays on */
  s->len_start = (s->grid + div - 1u) / div * div;
  gen_repeats_stop(s);
}

int gen_pulse_notes(const gen_track_t *t, uint32_t pulse,
                    uint8_t notes[GEN_MAX_PITCHES])
{
  return pulse_notes(t, pulse, 0, notes);
}

/* ---- range / phrase ---- */

const char *gen_phrase_name(uint8_t phrase)
{
  return phrase < GEN_PHRASE_COUNT ? phrase_names[phrase] : "?";
}

/* sine over one period of GEN_PHRASE_RES: -256..256 */
static int sin256(uint32_t p)
{
  uint32_t q, i, f;
  int v;
  p %= GEN_PHRASE_RES;
  q = p % (GEN_PHRASE_RES / 2);                   /* half period */
  if( q > GEN_PHRASE_RES / 4 )
    q = GEN_PHRASE_RES / 2 - q;                    /* 0..1024 */
  i = q / 64;
  f = q % 64;
  v = i >= 16 ? sine_quarter[16]
              : (int)(sine_quarter[i] + ((uint32_t)(sine_quarter[i+1] - sine_quarter[i]) * f) / 64);
  return p < GEN_PHRASE_RES / 2 ? v : -v;
}

int gen_phrase_shape(uint8_t phrase, uint32_t pos)
{
  pos %= GEN_PHRASE_RES;
  switch( phrase ) {
  case GEN_PHRASE_CAD1:
  case GEN_PHRASE_CAD2:
  case GEN_PHRASE_CAD3:
  case GEN_PHRASE_CAD4:
    return cadences[phrase][pos * 16 / GEN_PHRASE_RES] * 16;
  case GEN_PHRASE_SAW:
    return (int)(pos * 256 / GEN_PHRASE_RES);
  case GEN_PHRASE_TRI:
    return (int)(pos < GEN_PHRASE_RES / 2 ? pos * 512 / GEN_PHRASE_RES
                                          : (GEN_PHRASE_RES - pos) * 512 / GEN_PHRASE_RES);
  case GEN_PHRASE_SINE: /* (1 - cos) / 2: starts at 0 like the others */
    return (256 - sin256(pos + GEN_PHRASE_RES / 4)) / 2;
  case GEN_PHRASE_PULSE:
    return pos < GEN_PHRASE_RES / 2 ? 0 : 256;
  default:
    return 0;
  }
}

uint32_t gen_phrase_pos(const gen_track_t *t, uint32_t tick)
{
  uint32_t bars = t->phrase_bars < 1 ? 1 : (t->phrase_bars > GEN_PHRASE_BARS_MAX ? GEN_PHRASE_BARS_MAX : t->phrase_bars);
  uint32_t len = bars * 4 * GEN_PPQN;
  return (tick % len) * GEN_PHRASE_RES / len;
}

int gen_phrase_offset(const gen_track_t *t, uint32_t tick)
{
  int v, r = t->range;
  if( r == 0 )
    return 0;
  v = r * gen_phrase_shape(t->phrase, gen_phrase_pos(t, tick));
  return v >= 0 ? (v + 128) / 256 : -((-v + 128) / 256);
}

int gen_pulse_notes_at(const gen_track_t *t, uint32_t pulse, uint32_t tick,
                       uint8_t notes[GEN_MAX_PITCHES])
{
  return pulse_notes(t, pulse, gen_phrase_offset(t, tick), notes);
}

void gen_state_reset(gen_state_t *s)
{
  s->pos = -1;
  s->loops = 0;
  s->pulses = 0;
  s->grid = 0;
  s->cycle_shift = 0;
  s->rng = 0;
  s->origin = 0;
  s->len_start = 0;
  s->next_pos = -1;
  s->new_loop = 0;
  memset(s->lane_pos, 0xff, sizeof(s->lane_pos));
  gen_repeats_stop(s);
}

/* ---- groove ---- */

const char *gen_groove_name(uint8_t groove)
{
  return groove < GEN_GROOVE_COUNT ? groove_names[groove] : "?";
}

int gen_groove_shape(const gen_track_t *t, uint8_t step, uint32_t tick)
{
  if( t->groove < GEN_GROOVE_SAW )
    return groove_steps[t->groove][step % 16] * 16;
  if( t->groove < GEN_GROOVE_COUNT ) {
    uint32_t bars = t->groove_bars < 1 ? 1 : (t->groove_bars > GEN_GROOVE_BARS_MAX ? GEN_GROOVE_BARS_MAX : t->groove_bars);
    uint32_t len = bars * 4 * GEN_PPQN;
    uint32_t pos = (tick % len) * GEN_PHRASE_RES / len;
    return gen_phrase_shape((uint8_t)(GEN_PHRASE_SAW + (t->groove - GEN_GROOVE_SAW)), pos);
  }
  return 128;
}

uint8_t gen_accent_velocity(const gen_track_t *t, uint8_t step, uint32_t tick)
{
  int v = t->velocity;
  if( t->accent ) {
    /* full accent: +/-127 between the lowest and highest shape value */
    int d = t->accent * (gen_groove_shape(t, step, tick) - 128) * 127;
    v += d >= 0 ? (d + 6400) / 12800 : -((-d + 6400) / 12800);
  }
  return (uint8_t)(v < 1 ? 1 : (v > 127 ? 127 : v));
}

static uint32_t timing_unit(const gen_track_t *t)
{
  unsigned mult = t->timing_mult > GEN_TIMING_MULT_MAX ? GEN_TIMING_MULT_MAX : t->timing_mult;
  return (uint32_t)gen_division_ticks(t) << mult;
}

int gen_timing_shift(const gen_track_t *t, uint32_t tick)
{
  uint32_t u = timing_unit(t);
  int timing = t->timing;
  if( timing == 0 || tick % (2 * u) != u )
    return 0; /* only every 2nd subdivision moves */
  if( timing > GEN_TIMING_MAX ) timing = GEN_TIMING_MAX;
  if( timing < -GEN_TIMING_MAX ) timing = -GEN_TIMING_MAX;
  return timing * (int)u / (2 * GEN_TIMING_MAX);
}

uint16_t gen_lookahead(const gen_track_t *t)
{
  int early = 0;
  if( t->timing < 0 ) {
    int timing = t->timing < -GEN_TIMING_MAX ? -GEN_TIMING_MAX : t->timing;
    early += -timing * (int)timing_unit(t) / (2 * GEN_TIMING_MAX);
  }
  if( t->delay < 0 )
    early += t->delay < -GEN_DELAY_MAX ? GEN_DELAY_MAX : -t->delay;
  return (uint16_t)early;
}

int gen_prob_silenced(const gen_track_t *t, uint32_t pulse, uint32_t index)
{
  int p = t->probability < 0 ? -t->probability : t->probability;
  uint32_t h;
  if( p == 0 )
    return 0;
  if( p >= GEN_PROB_MAX )
    return 1;
  h = pulse * 0x9E3779B1u ^ (index + 1u) * 0x85EBCA77u ^ (t->prob_phase + 1u) * 0xC2B2AE3Du;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return (int)(h % 100u) < p;
}

/* adds the notes of a pulse number as events */
static int emit(const gen_track_t *t, uint32_t pulse, uint32_t grid, int32_t offset,
                int velocity, uint16_t length, gen_event_t *events, int count, int max_events)
{
  uint8_t notes[GEN_MAX_PITCHES];
  int i, n;

  if( velocity < 1 )
    return count; /* ramped down to silence */
  if( velocity > 127 )
    velocity = 127;
  if( offset < 0 )
    offset = 0;   /* too late to move it earlier */
  if( offset > 0xffff )
    offset = 0xffff;

  n = gen_pulse_notes_at(t, pulse, grid, notes);
  for(i = 0; i < n && count < max_events; ++i) {
    events[count].note = notes[i];
    events[count].velocity = (uint8_t)velocity;
    events[count].length = length;
    events[count].offset = (uint16_t)offset;
    events[count].channel = 0;
    events[count].reserved = 0;
    ++count;
  }
  return count;
}

/* adds one note (FX pass-through repeat) as an event */
static int emit_note(uint8_t note, int32_t offset, int velocity, uint16_t length,
                     gen_event_t *events, int count, int max_events)
{
  if( velocity < 1 || count >= max_events )
    return count;
  if( velocity > 127 )
    velocity = 127;
  if( offset < 0 )
    offset = 0;
  if( offset > 0xffff )
    offset = 0xffff;
  events[count].note = note;
  events[count].velocity = (uint8_t)velocity;
  events[count].length = length;
  events[count].offset = (uint16_t)offset;
  events[count].channel = 0;
  events[count].reserved = 0;
  return count + 1;
}

static uint32_t next_interval(const gen_track_t *t, uint32_t interval)
{
  uint32_t min = (uint32_t)GEN_REPEAT_MIN_TICKS << 8;
  uint32_t max = (uint32_t)GEN_FREE_DIV_MAX << 8;
  int pace = t->pace;
  if( pace > GEN_PACE_MAX ) pace = GEN_PACE_MAX;
  if( pace < -GEN_PACE_MAX ) pace = -GEN_PACE_MAX;
  interval = (uint32_t)(((uint64_t)interval * (uint32_t)(200 + pace)) / 200u);
  return interval < min ? min : (interval > max ? max : interval);
}

/* next step; steps may have shrunk since the last step */
static void advance(const gen_track_t *t, gen_state_t *s)
{
  unsigned steps = t->steps ? t->steps : 1;
  unsigned next = (unsigned)(s->pos + 1);
  if( s->next_pos >= 0 ) {
    /* length restart or jump */
    if( s->new_loop && s->pos >= 0 )
      ++s->loops;
    s->pos = (int16_t)((unsigned)s->next_pos < steps ? (unsigned)s->next_pos : 0u);
    s->next_pos = -1;
    s->new_loop = 0;
    return;
  }
  if( s->pos < 0 )
    next = 0;
  if( next >= steps ) {
    if( s->pos >= 0 )
      ++s->loops;
    next = 0;
  }
  s->pos = (int16_t)next;
}

/* the step s->pos starts on grid tick g; tick = current tick */
static int step_tick(const gen_track_t *t, gen_state_t *s, uint32_t g, uint32_t tick,
                     gen_event_t *events, int count, int max_events, uint8_t chan_v)
{
  unsigned next = (unsigned)s->pos;

  if( !gen_is_pulse(t, (uint8_t)next) )
    return count;

  {
    uint32_t pulse = s->pulses++;
    uint16_t first = gen_repeat_ticks(t);
    uint8_t velocity = gen_accent_velocity(t, (uint8_t)next, g - s->origin);
    int silent_all = t->probability < 0 && gen_prob_silenced(t, pulse, 0);
    int silent = silent_all || (t->probability > 0 && gen_prob_silenced(t, pulse, 0));
    int i, slot = 0;

    if( !(t->flags & GEN_FLAG_TAIL) )
      gen_repeats_stop(s); /* choke */

    if( t->repeats > 0 ) {
      /* free slot, else the oldest chain */
      for(i = 0; i < GEN_MAX_TAILS; ++i) {
        if( !s->rep[i].active ) {
          slot = i;
          break;
        }
        if( s->rep[i].pulse < s->rep[slot].pulse )
          slot = i;
      }
      s->rep[slot].active = 1;
      s->rep[slot].done = 0;
      s->rep[slot].pulse = pulse;
      s->rep[slot].interval = (uint32_t)first << 8;
      s->rep[slot].next = g + first;
      s->rep[slot].velocity = velocity;
      s->rep[slot].silent = (uint8_t)silent_all;
      s->rep[slot].step = (uint8_t)next;
      s->rep[slot].note = GEN_REPEAT_MENU;
      s->rep[slot].chan_v = chan_v;
    }

    if( silent )
      return count;
    return emit(t, pulse, g - s->origin, (int32_t)(g - tick) + gen_timing_shift(t, g) + t->delay,
                velocity, t->repeats > 0 ? gen_repeat_gate(t, first) : gen_gate_length(t),
                events, count, max_events);
  }
}

/* parameters of a repeat chain: those of its origin step (step locks) */
typedef const gen_track_t *(*chain_fn_t)(void *ctx, uint8_t step);

typedef gen_lanes_now_t lanes_now_t;
static void random_notes(const gen_track_t *t, const lanes_now_t *ln, uint32_t pulse,
                         gen_event_t *ev, int n);
static uint8_t chan_offset(int v, int amount, uint32_t pulse, int k);

/* ln: random lanes now (NULL: none); the repeats change like the pulses */
static int repeat_tick(const gen_track_t *t0, gen_state_t *s, uint32_t g, uint32_t tick,
                       gen_event_t *events, int count, int max_events,
                       chain_fn_t chain_params, void *ctx, const lanes_now_t *ln)
{
  int i;

  for(i = 0; i < GEN_MAX_TAILS; ++i) {
    gen_repeat_t *r = &s->rep[i];
    const gen_track_t *t = t0;
    uint32_t pulse, interval;
    int velocity;

    if( !r->active || (int32_t)(g - r->next) < 0 )
      continue;
    if( chain_params )
      t = chain_params(ctx, r->step);

    if( t->repeats == 0 || (t->repeats != GEN_REPEATS_INF && r->done >= t->repeats) ) {
      r->active = 0; /* the number of repeats was reduced meanwhile */
      continue;
    }

    if( r->done < 255 )
      ++r->done;
    velocity = r->velocity + t->ramp * r->done;

    /* choke: the style goes on through the repeats; tail: the notes of
     * the origin pulse */
    pulse = (t->flags & GEN_FLAG_TAIL) ? r->pulse : s->pulses++;

    interval = next_interval(t, r->interval);
    if( !r->silent && !(t->probability > 0 && gen_prob_silenced(t, r->pulse, r->done)) ) {
      int before = count;
      if( r->note != GEN_REPEAT_MENU )
        count = emit_note(r->note, (int32_t)(g - tick) + t->delay, velocity,
                          gen_repeat_gate(t, interval >> 8), events, count, max_events);
      else
        count = emit(t, pulse, g - s->origin, (int32_t)(g - tick) + t->delay, velocity,
                     gen_repeat_gate(t, interval >> 8), events, count, max_events);
      if( ln && count > before ) {
        int k;
        random_notes(t, ln, pulse + 1u, &events[before], count - before);
        /* the channel of the origin pulse */
        for(k = 0; k < count - before; ++k)
          events[before + k].channel = ln->amount[GEN_R_CHANNEL] ?
            chan_offset(r->chan_v, ln->amount[GEN_R_CHANNEL], r->pulse + 1u, k) : 0;
      }
    }

    if( t->repeats != GEN_REPEATS_INF && r->done >= t->repeats ) {
      r->active = 0;
    } else {
      r->interval = interval;
      r->next = g + (interval >> 8);
    }
  }
  return count;
}

/* parameters that play now: with the overrides of the current cycle */
static const gen_track_t *effective(const gen_track_t *t, const gen_cycles_t *c,
                                    const gen_state_t *s, gen_track_t *buf)
{
  if( c && gen_cycle_apply(t, c, gen_cycle_current(c, s), buf) )
    return buf;
  return t;
}

/* ---- random lanes ---- */

static const char random_names[GEN_R_COUNT][6] = {
  "Steps", "Pulse", "Cycl.", "Div.", "Vel.", "Pitch", "Scale",
  "Sus.", "Rpts.", "Time", "Voic.", "Range", "Acc.", "Tim.", "Chan.",
};

const char *gen_random_name(uint8_t target)
{
  return target < GEN_R_COUNT ? random_names[target] : "?";
}

int gen_random_is_cycle(uint8_t target)
{
  return target <= GEN_R_SCALE;
}

static uint32_t hash32(uint32_t h)
{
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  return h;
}

static uint8_t lane_init_value(uint16_t seed, unsigned target, unsigned step)
{
  return (uint8_t)(hash32(seed * 0x10001u ^ (target << 8 | step) * 0x9E3779B1u) >> 24);
}

void gen_random_init(gen_random_t *r)
{
  memset(r, 0, sizeof(*r));
  r->version = GEN_RANDOM_VERSION;
  r->evolution = 0;
  r->rate = GEN_DIV_1_16;
  gen_random_reseed(r, 0x1234);
}

void gen_random_reseed(gen_random_t *r, uint16_t seed)
{
  unsigned n, i;
  r->seed[0] = (uint8_t)seed;
  r->seed[1] = (uint8_t)(seed >> 8);
  for(n = 0; n < GEN_R_COUNT; ++n) {
    r->lane[n].target = (uint8_t)(n | (r->lane[n].target & GEN_LANE_LOCK));
    if( r->lane[n].target & GEN_LANE_LOCK )
      continue;
    for(i = 0; i < GEN_LANE_STEPS; ++i)
      r->lane[n].value[i] = lane_init_value(seed, n, i);
  }
}

int gen_random_upgrade(gen_random_t *r)
{
  unsigned n, k;
  uint16_t seed;
  if( r->version != 1 )
    return 0;
  seed = (uint16_t)(r->seed[0] | r->seed[1] << 8);
  for(n = GEN_R_COUNT_V1; n < GEN_R_COUNT; ++n) {
    gen_lane_t *l = &r->lane[n];
    l->target = (uint8_t)n;
    l->amount = 0;
    l->phase = 0;
    l->slew = 0;
    for(k = 0; k < GEN_LANE_STEPS; ++k)
      l->value[k] = lane_init_value(seed, n, k);
  }
  r->version = GEN_RANDOM_VERSION;
  return 1;
}

void gen_random_sanitize(gen_random_t *r)
{
  unsigned n;
  gen_random_upgrade(r);
  if( r->version != GEN_RANDOM_VERSION ) {
    gen_random_init(r);
    return;
  }
  r->evolution = clamp_u8(r->evolution, 0, 100);
  if( r->rate >= GEN_DIV_FREE )
    r->rate = GEN_DIV_1_16;
  for(n = 0; n < GEN_R_COUNT; ++n) {
    int a = (int8_t)r->lane[n].amount;
    gen_lane_t *l = &r->lane[n];
    l->target = (uint8_t)(n | (l->target & GEN_LANE_LOCK));
    if( a > GEN_RANDOM_AMOUNT_MAX ) a = GEN_RANDOM_AMOUNT_MAX;
    if( a < -GEN_RANDOM_AMOUNT_MAX ) a = -GEN_RANDOM_AMOUNT_MAX;
    l->amount = (uint8_t)(int8_t)a;
    l->phase = (uint8_t)(l->phase % GEN_LANE_STEPS);
    l->slew = clamp_u8(l->slew, 0, 100);
  }
}

int gen_random_amount(const gen_random_t *r, uint8_t target)
{
  int a;
  if( target >= GEN_R_COUNT )
    return 0;
  a = (int8_t)r->lane[target].amount;
  return a > GEN_RANDOM_AMOUNT_MAX ? GEN_RANDOM_AMOUNT_MAX :
    (a < -GEN_RANDOM_AMOUNT_MAX ? -GEN_RANDOM_AMOUNT_MAX : a);
}

void gen_random_set_amount(gen_random_t *r, uint8_t target, int amount)
{
  if( target >= GEN_R_COUNT )
    return;
  if( amount > GEN_RANDOM_AMOUNT_MAX ) amount = GEN_RANDOM_AMOUNT_MAX;
  if( amount < -GEN_RANDOM_AMOUNT_MAX ) amount = -GEN_RANDOM_AMOUNT_MAX;
  r->lane[target].amount = (uint8_t)(int8_t)amount;
}

int gen_random_active(const gen_random_t *r)
{
  int n, k = 0;
  for(n = 0; n < GEN_R_COUNT; ++n)
    k += gen_random_amount(r, (uint8_t)n) != 0;
  return k;
}

int gen_random_locked(const gen_random_t *r, uint8_t target)
{
  return target < GEN_R_COUNT && (r->lane[target].target & GEN_LANE_LOCK) != 0;
}

void gen_random_set_lock(gen_random_t *r, uint8_t target, int lock)
{
  if( target >= GEN_R_COUNT )
    return;
  r->lane[target].target = (uint8_t)(target | (lock ? GEN_LANE_LOCK : 0));
}

uint8_t gen_random_value(const gen_random_t *r, uint8_t target, uint8_t step)
{
  if( target >= GEN_R_COUNT )
    return 0;
  return r->lane[target].value[(step + r->lane[target].phase) % GEN_LANE_STEPS];
}

static uint32_t rate_ticks(const gen_random_t *r)
{
  return div_ticks(r->rate < GEN_DIV_FREE ? r->rate : GEN_DIV_1_16, 0);
}

uint8_t gen_random_pos(const gen_random_t *r, uint8_t target, const gen_state_t *s,
                       uint32_t tick)
{
  if( gen_random_is_cycle(target) )
    return (uint8_t)(s->loops % GEN_LANE_STEPS);
  return (uint8_t)((tick / rate_ticks(r)) % GEN_LANE_STEPS);
}

/* lane value now, 0..255, with slew: glides from the previous lane step
 * over 'slew' % of the lane step. frac = position in the lane step, 0..255.
 * New lane steps may get new values (evolution). */
static uint8_t lane_value(const gen_lane_t *l, unsigned step)
{
  return l->value[(step + l->phase) % GEN_LANE_STEPS];
}

/* lane value with slew; cycle lanes keep their value for the whole loop:
 * slew mixes in up to half of the previous value */
static int lane_slewed(const gen_lane_t *l, int is_cycle, uint32_t frac, uint8_t pos)
{
  uint32_t slew = l->slew > 100 ? 100 : l->slew;
  int v = lane_value(l, pos), prev;
  if( slew == 0 )
    return v;
  prev = lane_value(l, (pos + GEN_LANE_STEPS - 1u) % GEN_LANE_STEPS);
  if( is_cycle )
    return v + (prev - v) * (int)slew / 200;
  {
    uint32_t glide = slew * 256u / 100u; /* 0..256 */
    if( frac >= glide )
      return v;
    return prev + (v - prev) * (int)frac / (int)glide;
  }
}

/* a lane reaches lane step pos: the step it left may get a new value */
static void lane_evolve(gen_lane_t *l, uint8_t *last_pos, uint32_t *rng, uint8_t evolution,
                        const uint8_t seed[2], uint8_t pos)
{
  if( *last_pos == pos )
    return;
  if( *last_pos < GEN_LANE_STEPS && evolution ) {
    if( *rng == 0 )
      *rng = hash32((uint32_t)seed[0] | (uint32_t)seed[1] << 8 | 0x10000u) | 1u;
    *rng ^= *rng << 13;
    *rng ^= *rng >> 17;
    *rng ^= *rng << 5;
    /* a locked lane keeps its values (the generator still runs: the other
     * lanes evolve as without the lock) */
    if( (*rng >> 8) % 100u < evolution && !(l->target & GEN_LANE_LOCK) )
      l->value[(*last_pos + l->phase) % GEN_LANE_STEPS] = (uint8_t)(*rng >> 24);
  }
  *last_pos = pos;
}

/* lane value now, 0..255, with slew: glides from the previous lane step
 * over 'slew' % of the lane step. frac = position in the lane step, 0..255.
 * New lane steps may get new values (evolution). */
static int lane_now(gen_random_t *r, gen_state_t *s, uint8_t target, uint32_t frac,
                    uint8_t pos)
{
  gen_lane_t *l = &r->lane[target];
  lane_evolve(l, &s->lane_pos[target], &s->rng, r->evolution, r->seed, pos);
  if( target == GEN_R_CHANNEL )
    return lane_value(l, pos); /* channels don't glide */
  return lane_slewed(l, gen_random_is_cycle(target), frac, pos);
}

/* per note value for poly lanes */
static int note_value(int v, uint32_t pulse, int k)
{
  return (int)(hash32((uint32_t)v * 0x9E3779B1u ^ pulse * 0x85EBCA77u ^ (uint32_t)(k + 1) * 0xC2B2AE3Du) >> 24);
}

/* chance in % of a value 0..255 at an amount */
static int lane_chance(int v, int amount)
{
  int a = amount < 0 ? -amount : amount;
  return v * a / 255; /* 0..100 */
}

static int chance_hit(int v, int percent, uint32_t salt)
{
  return (int)(hash32((uint32_t)v * 0x27D4EB2Fu ^ salt * 0x165667B1u) % 100u) < percent;
}

static uint8_t random_division(uint8_t division, int amount, int v, uint32_t salt)
{
  static const uint8_t straight_of[GEN_DIV_FREE] = {
    0, 7, 8, 9, 10, 11, 11,  /* 1/1..1/64 -> triplet */
    1, 2, 3, 4, 5,           /* 1/3..1/48 -> straight */
  };
  if( division >= GEN_DIV_FREE || !chance_hit(v, lane_chance(v, amount), salt) )
    return division;
  if( amount < 0 )
    return straight_of[division];
  /* x2 (shorter steps) or /2 (longer), within its family */
  if( hash32(salt ^ 0x5bd1e995u) & 1 ) {
    if( division != GEN_DIV_1_64 && division != GEN_DIV_1_48 )
      return (uint8_t)(division + 1);
  } else if( division != GEN_DIV_1_1 && division != GEN_DIV_1_3 ) {
    return (uint8_t)(division - 1);
  }
  return division;
}

/* active lanes, with their value now (lanes_now_t) */

static void lanes_read(gen_random_t *r, gen_state_t *s, const gen_track_t *t, uint32_t g,
                       lanes_now_t *ln)
{
  uint8_t n;
  uint32_t rt = rate_ticks(r);
  (void)t;
  for(n = 0; n < GEN_R_COUNT; ++n) {
    uint32_t frac;
    ln->amount[n] = (int16_t)gen_random_amount(r, n);
    if( !ln->amount[n] )
      continue;
    frac = gen_random_is_cycle(n) ? 0 : (g % rt) * 256u / rt;
    ln->value[n] = (int16_t)lane_now(r, s, n, frac, gen_random_pos(r, n, s, g));
  }
}

/* parameters changed by the lanes (not per note) */
static void random_track(const gen_track_t *t, const lanes_now_t *ln, uint32_t loops,
                         uint32_t rstep, gen_track_t *out)
{
  int a, v, d;
  *out = *t;

  if( (a = ln->amount[GEN_R_STEPS]) != 0 ) {
    v = ln->value[GEN_R_STEPS];
    if( a < 0 )
      d = -(v * -a * (t->steps - GEN_MIN_STEPS) / (255 * 100));
    else
      d = v * a * (t->steps < GEN_MAX_STEPS - t->steps ? t->steps : GEN_MAX_STEPS - t->steps) / (255 * 100);
    out->steps = clamp_u8(t->steps + d, GEN_MIN_STEPS, GEN_MAX_STEPS);
  }
  if( (a = ln->amount[GEN_R_PULSES]) != 0 ) {
    v = ln->value[GEN_R_PULSES];
    if( a < 0 )
      d = -(v * -a * t->pulses / (255 * 100));
    else
      d = v * a * (out->steps > t->pulses ? out->steps - t->pulses : 0) / (255 * 100);
    out->pulses = clamp_u8(t->pulses + d, 0, out->steps);
  }
  if( (a = ln->amount[GEN_R_DIVISION]) != 0 )
    out->division = random_division(t->division, a, ln->value[GEN_R_DIVISION], loops * 2u + 1u);
  if( (a = ln->amount[GEN_R_SCALE]) != 0 ) {
    v = ln->value[GEN_R_SCALE];
    if( chance_hit(v, lane_chance(v, a), loops * 2u + 2u) ) {
      /* parallel key (same root): the relative key would have the same
       * notes, so nothing would change */
      if( a < 0 && t->scale == GEN_SCALE_MAJOR ) {
        out->scale = GEN_SCALE_MINOR;
      } else if( a < 0 && t->scale == GEN_SCALE_MINOR ) {
        out->scale = GEN_SCALE_MAJOR;
      } else {
        out->root = (uint8_t)((t->root + ((v & 1) ? 7 : 5)) % 12); /* fifth up/down */
      }
    }
  }
  if( (a = ln->amount[GEN_R_REPEATS]) != 0 && t->repeats != GEN_REPEATS_INF ) {
    v = ln->value[GEN_R_REPEATS];
    if( a < 0 )
      d = -(v * -a * t->repeats / (255 * 100));
    else
      d = v * a * 16 / (255 * 100);
    out->repeats = clamp_u8(t->repeats + d, 0, GEN_REPEATS_MAX);
  }
  if( (a = ln->amount[GEN_R_TIME]) != 0 )
    out->rep_division = random_division(t->rep_division, a, ln->value[GEN_R_TIME], rstep * 2u + 1u);
  if( (a = ln->amount[GEN_R_VOICING]) != 0 ) {
    v = ln->value[GEN_R_VOICING];
    if( a > 0 ) {
      d = (v - 128) * a * 8 / (128 * 100);
      out->voicing = (int8_t)(t->voicing + d < -GEN_VOICING_MAX ? -GEN_VOICING_MAX :
                              (t->voicing + d > GEN_VOICING_MAX ? GEN_VOICING_MAX : t->voicing + d));
    } else if( chance_hit(v, lane_chance(v, a), rstep * 2u + 2u) ) {
      out->style = (uint8_t)(v % GEN_STYLE_COUNT);
    }
  }
}

/* channel offset 0..15 of note k of a pulse: |amount| sets the number of
 * channels (100 = 16), + each note its own, - all notes of the pulse */
static uint8_t chan_offset(int v, int amount, uint32_t pulse, int k)
{
  int a = amount < 0 ? -amount : amount;
  int span = (a * 16 + 50) / 100;
  int w = amount > 0 ? note_value(v, pulse, k) : v;
  if( span < 1 )
    span = 1;
  if( span > 16 )
    span = 16;
  return (uint8_t)(w * span / 256);
}

/* per note changes of the events of a pulse */
static void random_notes(const gen_track_t *t, const lanes_now_t *ln, uint32_t pulse,
                         gen_event_t *ev, int n)
{
  int k;
  for(k = 0; k < n; ++k) {
    gen_event_t *e = &ev[k];
    int a, v, steps = 0, vel = e->velocity;

#define LANE_V(id) (ln->amount[id] > 0 ? note_value(ln->value[id], pulse, k) : ln->value[id])
    if( (a = ln->amount[GEN_R_VELOCITY]) != 0 ) {
      v = LANE_V(GEN_R_VELOCITY);
      vel -= vel * v * (a < 0 ? -a : a) / (255 * 100);
    }
    if( (a = ln->amount[GEN_R_ACCENT]) != 0 ) {
      v = LANE_V(GEN_R_ACCENT);
      vel += (v - 128) * (a < 0 ? -a : a) * 64 / (128 * 100);
    }
    if( (a = ln->amount[GEN_R_PITCH]) != 0 ) {
      v = LANE_V(GEN_R_PITCH);
      steps += (v - 128) * (a < 0 ? -a : a) * 7 / (128 * 100);
    }
    if( (a = ln->amount[GEN_R_RANGE]) != 0 ) {
      v = LANE_V(GEN_R_RANGE);
      steps += (v - 128) * (a < 0 ? -a : a) * 7 / (128 * 100);
    }
    if( (a = ln->amount[GEN_R_SUSTAIN]) != 0 ) {
      int len;
      v = LANE_V(GEN_R_SUSTAIN);
      len = e->length - e->length * v * (a < 0 ? -a : a) / (255 * 100);
      e->length = (uint16_t)(len < 1 ? 1 : len);
    }
    if( (a = ln->amount[GEN_R_TIMING]) != 0 ) {
      int off;
      v = LANE_V(GEN_R_TIMING);
      off = e->offset + v * (a < 0 ? -a : a) * (GEN_PPQN / 8) / (255 * 100);
      e->offset = (uint16_t)(off > 0xffff ? 0xffff : off);
    }
#undef LANE_V
    if( (a = ln->amount[GEN_R_CHANNEL]) != 0 )
      e->channel = chan_offset(ln->value[GEN_R_CHANNEL], a, pulse, k);
    if( steps ) {
      int note = gen_scale_shift(t, e->note, steps);
      if( note >= 0 )
        e->note = (uint8_t)note;
    }
    e->velocity = (uint8_t)(vel < 1 ? 1 : (vel > 127 ? 127 : vel));
  }
}

#define MAX_CATCH_UP (16 * GEN_PPQN) /* grid ticks processed in one call at most */

/* repeat chains with step locks */
typedef struct {
  const gen_track_t *e;
  gen_random_t *r;
  const gen_locks_t *l;
  const lanes_now_t *ln;
  uint32_t loops, rstep;
  gen_track_t *lbuf, *rbuf;
} chain_ctx_t;

static const gen_track_t *chain_params(void *ctx, uint8_t step)
{
  chain_ctx_t *x = (chain_ctx_t *)ctx;
  const gen_track_t *t = x->e;
  if( gen_lock_apply(x->e, x->l, step, x->lbuf) )
    t = x->lbuf;
  if( x->r ) {
    random_track(t, x->ln, x->loops, x->rstep, x->rbuf);
    t = x->rbuf;
  }
  return t;
}

/* parameters of the current step: cycle, step locks, random */
static const gen_track_t *step_params(const gen_track_t *e, gen_random_t *r,
                                      const gen_locks_t *l, gen_state_t *s, uint32_t g,
                                      lanes_now_t *ln, gen_track_t *lbuf, gen_track_t *rbuf)
{
  const gen_track_t *cur = e;
  if( l && s->pos >= 0 && gen_lock_apply(e, l, (uint8_t)s->pos, lbuf) )
    cur = lbuf;
  if( r ) {
    uint32_t rel = g - s->origin;
    lanes_read(r, s, cur, rel, ln);
    random_track(cur, ln, s->loops, rel / rate_ticks(r), rbuf);
    cur = rbuf;
  }
  return cur;
}

uint32_t gen_rel_tick(const gen_state_t *s, uint32_t tick)
{
  return tick - s->origin;
}

int gen_tick_work(const gen_track_t *t, const gen_cycles_t *c, gen_random_t *r,
                  const gen_locks_t *l, gen_state_t *s, uint32_t tick,
                  gen_event_t *events, int max_events, gen_work_t *w)
{
  const gen_track_t *e = effective(t, c, s, &w->cyc);
  uint32_t target = tick + gen_lookahead(e);
  uint32_t len = gen_length_ticks(t->length);
  int count = 0;

  if( r && !gen_random_active(r) )
    r = NULL;
  if( l && (l->count == 0 || l->kind != GEN_LOCKS_PARAM) &&
      !memcmp(l->retrig, "\0\0\0\0\0\0\0\0", sizeof(l->retrig)) )
    l = NULL;
  if( max_events < 0 )
    max_events = 0;
  if( (int32_t)(target - s->grid) > MAX_CATCH_UP )
    s->grid = target - MAX_CATCH_UP;

  /* the lookahead may have shrunk: then the grid is ahead and waits */
  while( (int32_t)(target - s->grid) >= 0 ) {
    uint32_t g;
    const gen_track_t *cur;
    /* a grid tick makes up to GEN_TICK_MAX_EVENTS events: a tick ahead of
     * now (lookahead, e.g. all of it at the start) whose events may not fit
     * waits for the next call instead of dropping notes. Ticks due now or
     * missed are played at once. */
    if( count > 0 && max_events - count < GEN_TICK_MAX_EVENTS &&
        (int32_t)(s->grid - tick) > 0 )
      break;
    g = s->grid++;
    /* length: the next step tick starts the track again (a new loop) */
    if( len && (int32_t)(g - s->len_start) >= (int32_t)len ) {
      s->len_start = g;
      s->next_pos = 0;
      s->new_loop = 1;
    }
    cur = step_params(e, r, l, s, g, &w->lanes, &w->lock, &w->rnd);
    if( g % gen_division_ticks(cur) == 0 ) {
      uint32_t loops = s->loops;
      advance(cur, s);
      if( s->loops != loops ) {
        /* the next cycle starts: random may skip or repeat one */
        if( r && c && w->lanes.amount[GEN_R_CYCLES] ) {
          int a = w->lanes.amount[GEN_R_CYCLES], v;
          lanes_read(r, s, e, g - s->origin, &w->lanes);
          v = w->lanes.value[GEN_R_CYCLES];
          if( chance_hit(v, lane_chance(v, a), s->loops) )
            s->cycle_shift += a < 0 ? -1 : 1;
        }
        e = effective(t, c, s, &w->cyc);
      }
      /* retrigger: style, phrase, groove and rate lanes start again */
      if( l && gen_retrig(l, (uint8_t)s->pos) ) {
        s->pulses = 0;
        s->origin = g;
      }
      cur = step_params(e, r, l, s, g, &w->lanes, &w->lock, &w->rnd);
      if( !(c && gen_cycle_muted(c, gen_cycle_current(c, s))) ) {
        int before = count;
        count = step_tick(cur, s, g, tick, events, count, max_events,
                          (uint8_t)(r && w->lanes.amount[GEN_R_CHANNEL] ? w->lanes.value[GEN_R_CHANNEL] : 0));
        if( r && count > before )
          random_notes(cur, &w->lanes, s->pulses, &events[before], count - before);
      }
    }
    if( l ) {
      /* each chain with the locks of its step; the buffers of cur are
       * reused (not needed any more) */
      chain_ctx_t x;
      x.e = e;
      x.r = r;
      x.l = l;
      x.ln = &w->lanes;
      x.loops = s->loops;
      x.rstep = r ? (g - s->origin) / rate_ticks(r) : 0;
      x.lbuf = &w->lock;
      x.rbuf = &w->rnd;
      count = repeat_tick(cur, s, g, tick, events, count, max_events, chain_params, &x,
                          r ? &w->lanes : NULL);
    } else {
      count = repeat_tick(cur, s, g, tick, events, count, max_events, NULL, NULL,
                          r ? &w->lanes : NULL);
    }
  }
  return count;
}

int gen_tick_full(const gen_track_t *t, const gen_cycles_t *c, gen_random_t *r,
                  const gen_locks_t *l, gen_state_t *s, uint32_t tick,
                  gen_event_t *events, int max_events)
{
  gen_work_t w;
  return gen_tick_work(t, c, r, l, s, tick, events, max_events, &w);
}

int gen_tick_cycles(const gen_track_t *t, const gen_cycles_t *c, gen_state_t *s,
                    uint32_t tick, gen_event_t *events, int max_events)
{
  return gen_tick_full(t, c, NULL, NULL, s, tick, events, max_events);
}

int gen_tick(const gen_track_t *t, gen_state_t *s, uint32_t tick,
             gen_event_t *events, int max_events)
{
  return gen_tick_cycles(t, NULL, s, tick, events, max_events);
}

/* ---- FX pass-through ---- */

int gen_fx_thru(const gen_track_t *t)
{
  return t->kind == GEN_KIND_FX && t->pulses == 0 && t->add_mask == 0;
}

/* lane values at a tick without evolution (the generator moves the lanes
 * on; a key must not) */
static void lanes_peek(const gen_random_t *r, const gen_state_t *s, uint32_t g,
                       lanes_now_t *ln)
{
  uint8_t n;
  uint32_t rt = rate_ticks(r);
  for(n = 0; n < GEN_R_COUNT; ++n) {
    int cyc = gen_random_is_cycle(n);
    ln->amount[n] = (int16_t)gen_random_amount(r, n);
    ln->value[n] = 0;
    if( !ln->amount[n] )
      continue;
    if( n == GEN_R_CHANNEL )
      ln->value[n] = lane_value(&r->lane[n], gen_random_pos(r, n, s, g));
    else
      ln->value[n] = (int16_t)lane_slewed(&r->lane[n], cyc, cyc ? 0 : (g % rt) * 256u / rt,
                                          gen_random_pos(r, n, s, g));
  }
}

int gen_fx_thru_key(const gen_track_t *t, const gen_cycles_t *c,
                    const gen_random_t *r, const gen_locks_t *l, gen_state_t *s,
                    uint32_t tick, uint8_t note, uint8_t velocity, int new_chord,
                    uint8_t *out_velocity, uint8_t *out_channel, gen_work_t *w)
{
  const gen_track_t *cur = effective(t, c, s, &w->cyc);
  uint8_t step = (uint8_t)(s->pos < 0 ? 0 : s->pos);
  uint32_t rel = tick - s->origin;
  uint32_t pulse;
  int out, vel, silent_all, silent;
  gen_event_t ev;

  if( r && !gen_random_active(r) )
    r = NULL;
  if( l && l->kind == GEN_LOCKS_PARAM && gen_lock_apply(cur, l, step, &w->lock) )
    cur = &w->lock;
  if( r ) {
    lanes_peek(r, s, rel, &w->lanes);
    random_track(cur, &w->lanes, s->loops, rel / rate_ticks(r), &w->rnd);
    cur = &w->rnd;
  }

  if( c && gen_cycle_muted(c, gen_cycle_current(c, s)) )
    return -1;
  out = gen_scale_shift(cur, (uint8_t)(note & 0x7f), cur->transpose);
  if( out < 0 )
    return -1;

  pulse = s->pulses++;
  /* accent: the played velocity moves like the track velocity would */
  vel = (int)(velocity & 0x7f) + (int)gen_accent_velocity(cur, step, rel) - (int)cur->velocity;
  vel = vel < 1 ? 1 : (vel > 127 ? 127 : vel);
  silent_all = cur->probability < 0 && gen_prob_silenced(cur, pulse, 0);
  silent = silent_all || (cur->probability > 0 && gen_prob_silenced(cur, pulse, 0));

  if( new_chord && !(cur->flags & GEN_FLAG_TAIL) )
    gen_repeats_stop(s); /* choke */

  if( cur->repeats > 0 ) {
    uint16_t first = gen_repeat_ticks(cur);
    int i, slot = 0;
    for(i = 0; i < GEN_MAX_TAILS; ++i) {
      if( !s->rep[i].active ) {
        slot = i;
        break;
      }
      if( s->rep[i].pulse < s->rep[slot].pulse )
        slot = i;
    }
    s->rep[slot].active = 1;
    s->rep[slot].done = 0;
    s->rep[slot].pulse = pulse;
    s->rep[slot].interval = (uint32_t)first << 8;
    s->rep[slot].next = tick + first;
    s->rep[slot].velocity = (uint8_t)vel;
    s->rep[slot].silent = (uint8_t)silent_all;
    s->rep[slot].step = step;
    s->rep[slot].note = (uint8_t)out;
    s->rep[slot].chan_v = (uint8_t)(r && w->lanes.amount[GEN_R_CHANNEL] ? w->lanes.value[GEN_R_CHANNEL] : 0);
  }

  if( silent )
    return -1;
  ev.note = (uint8_t)out;
  ev.velocity = (uint8_t)vel;
  ev.length = 1;
  ev.offset = 0;
  ev.channel = 0;
  ev.reserved = 0;
  if( r )
    random_notes(cur, &w->lanes, pulse + 1u, &ev, 1);
  if( out_velocity )
    *out_velocity = ev.velocity;
  if( out_channel )
    *out_channel = ev.channel;
  return ev.note;
}

/* ---- CC tracks ---- */

void gen_cc_reseed(gen_cc_t *c, uint16_t seed)
{
  unsigned k, i;
  c->seed[0] = (uint8_t)seed;
  c->seed[1] = (uint8_t)(seed >> 8);
  for(k = 0; k < GEN_CC_KNOBS; ++k) {
    gen_lane_t *l = &c->knob[k].lane;
    l->target = (uint8_t)(k | (l->target & GEN_LANE_LOCK));
    if( l->target & GEN_LANE_LOCK )
      continue;
    for(i = 0; i < GEN_LANE_STEPS; ++i)
      l->value[i] = lane_init_value(seed, 0x40u + k, i);
  }
}

void gen_cc_init(gen_cc_t *c)
{
  unsigned k;
  memset(c, 0, sizeof(*c));
  c->version = GEN_CC_VERSION;
  c->rate = GEN_DIV_1_16;
  for(k = 0; k < GEN_CC_KNOBS; ++k) {
    c->knob[k].cc = (uint8_t)(GEN_CC_FIRST + k);
    c->knob[k].value = 64;
  }
  gen_cc_reseed(c, 0x4321);
}

void gen_cc_sanitize(gen_cc_t *c)
{
  unsigned k;
  if( c->version != GEN_CC_VERSION ) {
    gen_cc_init(c);
    return;
  }
  if( c->rate >= GEN_DIV_FREE )
    c->rate = GEN_DIV_1_16;
  c->evolution = clamp_u8(c->evolution, 0, 100);
  for(k = 0; k < GEN_CC_KNOBS; ++k) {
    gen_cc_knob_t *n = &c->knob[k];
    int a = (int8_t)n->lane.amount;
    n->cc &= 0x7f;
    n->value &= 0x7f;
    n->flags &= GEN_CC_PRESET;
    n->lane.target = (uint8_t)(k | (n->lane.target & GEN_LANE_LOCK));
    if( a > GEN_RANDOM_AMOUNT_MAX ) a = GEN_RANDOM_AMOUNT_MAX;
    if( a < -GEN_RANDOM_AMOUNT_MAX ) a = -GEN_RANDOM_AMOUNT_MAX;
    n->lane.amount = (uint8_t)(int8_t)a;
    n->lane.phase = (uint8_t)(n->lane.phase % GEN_LANE_STEPS);
    n->lane.slew = clamp_u8(n->lane.slew, 0, 100);
  }
}

void gen_cc_state_reset(gen_cc_state_t *s)
{
  memset(s, 0, sizeof(*s));
  memset(s->last, 0xff, sizeof(s->last));
  memset(s->lane_pos, 0xff, sizeof(s->lane_pos));
}

static uint32_t cc_rate_ticks(const gen_cc_t *c)
{
  return div_ticks(c->rate < GEN_DIV_FREE ? c->rate : GEN_DIV_1_16, 0);
}

static int cc_amount(const gen_cc_knob_t *n)
{
  int a = (int8_t)n->lane.amount;
  return a > GEN_RANDOM_AMOUNT_MAX ? GEN_RANDOM_AMOUNT_MAX :
    (a < -GEN_RANDOM_AMOUNT_MAX ? -GEN_RANDOM_AMOUNT_MAX : a);
}

/* a value with a lane value 0..255 */
static uint8_t cc_mix(const gen_cc_knob_t *n, int value, int lv)
{
  int a = cc_amount(n);
  int v = (value & 0x7f) + (lv - 128) * a * 64 / (128 * 100);
  return (uint8_t)(v < 0 ? 0 : (v > 127 ? 127 : v));
}

uint8_t gen_cc_step(const gen_track_t *t, uint32_t tick)
{
  unsigned steps = t->steps ? t->steps : 1;
  return (uint8_t)((tick / gen_division_ticks(t)) % steps);
}

uint8_t gen_cc_output_at(const gen_cc_t *c, const gen_track_t *t, const gen_locks_t *l,
                         uint8_t knob, uint32_t tick)
{
  const gen_cc_knob_t *n;
  uint32_t rt = cc_rate_ticks(c);
  int value;
  if( knob >= GEN_CC_KNOBS )
    return 0;
  n = &c->knob[knob];
  value = n->value & 0x7f;
  if( t && l && l->count )
    gen_cc_lock_get(l, gen_cc_step(t, tick), knob, &value);
  if( cc_amount(n) == 0 )
    return (uint8_t)value;
  return cc_mix(n, value, lane_slewed(&n->lane, 0, (tick % rt) * 256u / rt,
                                      (uint8_t)((tick / rt) % GEN_LANE_STEPS)));
}

uint8_t gen_cc_output(const gen_cc_t *c, const gen_cc_state_t *s, uint8_t knob,
                      uint32_t tick)
{
  (void)s;
  return gen_cc_output_at(c, NULL, NULL, knob, tick);
}

uint8_t gen_cc_touch_at(const gen_cc_t *c, gen_cc_state_t *s, const gen_track_t *t,
                        const gen_locks_t *l, uint8_t knob, uint32_t tick)
{
  uint8_t v = gen_cc_output_at(c, t, l, knob, tick);
  if( knob < GEN_CC_KNOBS )
    s->last[knob] = v;
  return v;
}

uint8_t gen_cc_touch(const gen_cc_t *c, gen_cc_state_t *s, uint8_t knob, uint32_t tick)
{
  return gen_cc_touch_at(c, s, NULL, NULL, knob, tick);
}

int gen_cc_tick(gen_cc_t *c, gen_cc_state_t *s, uint32_t tick,
                gen_cc_event_t *events, int max_events)
{
  return gen_cc_tick_at(c, s, NULL, NULL, tick, events, max_events);
}

int gen_cc_tick_at(gen_cc_t *c, gen_cc_state_t *s, const gen_track_t *t,
                   const gen_locks_t *l, uint32_t tick,
                   gen_cc_event_t *events, int max_events)
{
  int count = 0;
  unsigned k;
  uint32_t rt = cc_rate_ticks(c);
  uint16_t locked = 0; /* knobs with locks */

  if( t && l && l->kind == GEN_LOCKS_CC ) {
    int i, n = l->count > GEN_MAX_LOCKS ? GEN_MAX_LOCKS : l->count;
    for(i = 0; i < n; ++i)
      if( l->lock[i][1] < GEN_CC_KNOBS )
        locked = (uint16_t)(locked | (1u << l->lock[i][1]));
  }

  if( max_events < 0 )
    max_events = 0;

  if( !s->started ) {
    s->started = 1;
    s->grid = tick;
    for(k = 0; k < GEN_CC_KNOBS && count < max_events; ++k) {
      if( !(c->knob[k].flags & GEN_CC_PRESET) )
        continue;
      events[count].cc = c->knob[k].cc & 0x7f;
      events[count].value = gen_cc_output_at(c, t, l, (uint8_t)k, tick);
      events[count].offset = 0;
      s->last[k] = events[count].value;
      ++count;
    }
  }

  if( (int32_t)(tick - s->grid) > (int32_t)(16 * GEN_PPQN) )
    s->grid = tick - 16 * GEN_PPQN;

  for(; (int32_t)(tick - s->grid) >= 0; ++s->grid) {
    uint32_t g = s->grid;
    if( g % GEN_CC_RES )
      continue;
    for(k = 0; k < GEN_CC_KNOBS; ++k) {
      gen_cc_knob_t *n = &c->knob[k];
      uint8_t v;
      uint8_t prev = s->last[k];
      if( cc_amount(n) == 0 ) {
        if( !(locked & (1u << k)) )
          continue; /* only turned by hand (gen_cc_touch()) */
        /* nothing sent yet: the knob's own value isn't sent (as without
         * locks), a locked value is */
        if( prev == 0xff )
          prev = n->value & 0x7f;
      } else {
        lane_evolve(&n->lane, &s->lane_pos[k], &s->rng, c->evolution, c->seed,
                    (uint8_t)((g / rt) % GEN_LANE_STEPS));
      }
      v = gen_cc_output_at(c, t, l, (uint8_t)k, g);
      if( v == prev || count >= max_events )
        continue;
      events[count].cc = n->cc & 0x7f;
      events[count].value = v;
      events[count].offset = 0;
      s->last[k] = v;
      ++count;
    }
  }
  return count;
}

/* ---- FX tracks ---- */

void gen_fx_reset(gen_fx_t *fx)
{
  memset(fx, 0, sizeof(*fx));
}

void gen_fx_note(gen_fx_t *fx, uint8_t note, int on, int hold)
{
  int i, k = -1, n = fx->count > GEN_MAX_PITCHES ? GEN_MAX_PITCHES : fx->count;
  note &= 0x7f;
  for(i = 0; i < n; ++i)
    if( fx->notes[i] == note )
      k = i;

  if( on ) {
    if( hold && fx->down == 0 )
      n = 0;               /* a new chord */
    if( fx->down < 255 )
      ++fx->down;
    if( k >= 0 && n > 0 ) {
      fx->count = (uint8_t)n;
      return;
    }
    if( n < GEN_MAX_PITCHES )
      fx->notes[n++] = note;
    fx->count = (uint8_t)n;
  } else {
    if( fx->down )
      --fx->down;
    if( !hold && k >= 0 ) {
      for(i = k; i < n - 1; ++i)
        fx->notes[i] = fx->notes[i+1];
      fx->count = (uint8_t)(n - 1);
    }
  }
}

int gen_fx_menu(const gen_track_t *t, const uint8_t *notes, int count, gen_track_t *out)
{
  int i, j, n = 0;
  *out = *t;
  if( count <= 0 )
    return 0;
  for(i = 0; i < count && n < GEN_MAX_PITCHES; ++i) {
    uint8_t v = notes[i] & 0x7f;
    for(j = 0; j < n && out->pitches[j] != v; ++j)
      ;
    if( j < n )
      continue;            /* twice */
    /* sorted insert */
    for(j = n; j > 0 && out->pitches[j-1] > v; --j)
      out->pitches[j] = out->pitches[j-1];
    out->pitches[j] = v;
    ++n;
  }
  for(i = n; i < GEN_MAX_PITCHES; ++i)
    out->pitches[i] = 0;
  out->num_pitches = (uint8_t)n;
  out->harmony_next = 0;
  return n;
}

/* ---- parameters by ID ---- */

const char *gen_param_name(uint8_t id)
{
  if( id < GEN_P_PITCH0 )
    return param_info[id].name;
  if( id < GEN_P_COUNT )
    return pitch_names[id - GEN_P_PITCH0];
  return "?";
}

void gen_param_range(uint8_t id, int *min, int *max)
{
  if( id < GEN_P_PITCH0 ) {
    *min = param_info[id].min;
    *max = param_info[id].max;
  } else {
    *min = 0;
    *max = 127;
  }
}

int gen_param_get(const gen_track_t *t, uint8_t id)
{
  switch( id ) {
  case GEN_P_STEPS:        return t->steps;
  case GEN_P_PULSES:       return t->pulses;
  case GEN_P_ROTATE:       return t->rotate;
  case GEN_P_DIVISION:     return t->division;
  case GEN_P_VELOCITY:     return t->velocity;
  case GEN_P_SUSTAIN:      return t->sustain;
  case GEN_P_SCALE:        return t->scale;
  case GEN_P_ROOT:         return t->root;
  case GEN_P_TRANSPOSE:    return t->transpose;
  case GEN_P_STYLE:        return t->style;
  case GEN_P_FLAGS:        return t->flags;
  case GEN_P_VOICING:      return t->voicing;
  case GEN_P_REPEATS:      return t->repeats;
  case GEN_P_REP_DIVISION: return t->rep_division;
  case GEN_P_RAMP:         return t->ramp;
  case GEN_P_PACE:         return t->pace;
  case GEN_P_PHRASE:       return t->phrase;
  case GEN_P_RANGE:        return t->range;
  case GEN_P_PHRASE_BARS:  return t->phrase_bars;
  case GEN_P_GROOVE:       return t->groove;
  case GEN_P_ACCENT:       return t->accent;
  case GEN_P_GROOVE_BARS:  return t->groove_bars;
  case GEN_P_TIMING:       return t->timing;
  case GEN_P_TIMING_MULT:  return t->timing_mult;
  case GEN_P_DELAY:        return t->delay;
  case GEN_P_PROBABILITY:  return t->probability;
  case GEN_P_PROB_PHASE:   return t->prob_phase;
  case GEN_P_NUM_PITCHES:  return t->num_pitches;
  default:
    if( id >= GEN_P_PITCH0 && id < GEN_P_COUNT )
      return t->pitches[id - GEN_P_PITCH0];
    return 0;
  }
}

/* note for a new slot of the pitch menu: an octave above the highest note,
 * or below the lowest, else the first free note from middle C up */
static uint8_t new_pitch(const gen_track_t *t, int n)
{
  int i, lo = 127, hi = 0, v;
  for(i = 0; i < n; ++i) {
    if( t->pitches[i] < lo ) lo = t->pitches[i];
    if( t->pitches[i] > hi ) hi = t->pitches[i];
  }
  if( hi + 12 <= 127 )
    v = hi + 12;
  else if( lo - 12 >= 0 )
    v = lo - 12;
  else
    v = GEN_DEFAULT_NOTE;
  for(;;) { /* n < GEN_MAX_PITCHES notes: a free note is found */
    for(i = 0; i < n && t->pitches[i] != v; ++i)
      ;
    if( i == n )
      return (uint8_t)v;
    v = (v + 1) % 128;
  }
}

/* A larger pitch menu gets notes in the new slots: a note left there by an
 * earlier, smaller count (not 0, not in the menu) comes back, else a new one
 * (new_pitch()). Empty slots (0) would play C-1. */
static void set_num_pitches(gen_track_t *t, int value)
{
  int n = t->num_pitches > GEN_MAX_PITCHES ? GEN_MAX_PITCHES : t->num_pitches;
  int i, j;
  for(i = n; i < value; ++i) {
    uint8_t v = t->pitches[i];
    for(j = 0; j < i && t->pitches[j] != v; ++j)
      ;
    if( v == 0 || v > 127 || j < i )
      t->pitches[i] = new_pitch(t, i);
  }
  t->num_pitches = (uint8_t)value;
}

void gen_param_set(gen_track_t *t, uint8_t id, int value)
{
  int min, max;
  if( id >= GEN_P_COUNT )
    return;
  gen_param_range(id, &min, &max);
  if( value < min ) value = min;
  if( value > max ) value = max;

  switch( id ) {
  case GEN_P_STEPS:        t->steps = (uint8_t)value; break;
  case GEN_P_PULSES:       t->pulses = (uint8_t)value; break;
  case GEN_P_ROTATE:       t->rotate = (uint8_t)value; break;
  case GEN_P_DIVISION:     t->division = (uint8_t)value; break;
  case GEN_P_VELOCITY:     t->velocity = (uint8_t)value; break;
  case GEN_P_SUSTAIN:      t->sustain = (uint8_t)value; break;
  case GEN_P_SCALE:        t->scale = (uint8_t)value; break;
  case GEN_P_ROOT:         t->root = (uint8_t)value; break;
  case GEN_P_TRANSPOSE:    t->transpose = (int8_t)value; break;
  case GEN_P_STYLE:        t->style = (uint8_t)value; break;
  case GEN_P_FLAGS:        t->flags = (uint8_t)value; break;
  case GEN_P_VOICING:      t->voicing = (int8_t)value; break;
  case GEN_P_REPEATS:      t->repeats = (uint8_t)value; break;
  case GEN_P_REP_DIVISION: t->rep_division = (uint8_t)value; break;
  case GEN_P_RAMP:         t->ramp = (int8_t)value; break;
  case GEN_P_PACE:         t->pace = (int8_t)value; break;
  case GEN_P_PHRASE:       t->phrase = (uint8_t)value; break;
  case GEN_P_RANGE:        t->range = (int8_t)value; break;
  case GEN_P_PHRASE_BARS:  t->phrase_bars = (uint8_t)value; break;
  case GEN_P_GROOVE:       t->groove = (uint8_t)value; break;
  case GEN_P_ACCENT:       t->accent = (int8_t)value; break;
  case GEN_P_GROOVE_BARS:  t->groove_bars = (uint8_t)value; break;
  case GEN_P_TIMING:       t->timing = (int8_t)value; break;
  case GEN_P_TIMING_MULT:  t->timing_mult = (uint8_t)value; break;
  case GEN_P_DELAY:        t->delay = (int8_t)value; break;
  case GEN_P_PROBABILITY:  t->probability = (int8_t)value; break;
  case GEN_P_PROB_PHASE:   t->prob_phase = (uint8_t)value; break;
  case GEN_P_NUM_PITCHES:  set_num_pitches(t, value); break;
  default:
    t->pitches[id - GEN_P_PITCH0] = (uint8_t)value;
    break;
  }
}

/* ---- override lists (cycles, step locks) ----
 * entries of 3 bytes: key (cycle slot or step), gen_param_t, value */

typedef struct {
  uint8_t (*e)[3];
  uint8_t *count;
  int max;      /* entries */
  int keys;     /* valid keys 0..keys-1 */
} ovl_t;

static int is_pitch_param(uint8_t id)
{
  return id == GEN_P_NUM_PITCHES || (id >= GEN_P_PITCH0 && id < GEN_P_COUNT);
}

static int decode(uint8_t id, uint8_t v)
{
  return (id < GEN_P_PITCH0 && param_info[id].is_signed) ? (int8_t)v : v;
}

static int ovl_n(const ovl_t *o)
{
  return *o->count > o->max ? o->max : *o->count;
}

static void ovl_sanitize(ovl_t *o, int (*valid)(uint8_t id))
{
  int i, out = 0, n = ovl_n(o);
  for(i = 0; i < n; ++i) {
    if( o->e[i][0] >= o->keys || o->e[i][1] >= GEN_P_COUNT || (valid && !valid(o->e[i][1])) )
      continue;
    if( out != i )
      memcpy(o->e[out], o->e[i], 3);
    ++out;
  }
  *o->count = (uint8_t)out;
}

static int ovl_find(const ovl_t *o, uint8_t key, uint8_t id)
{
  int i, n = ovl_n(o);
  for(i = 0; i < n; ++i)
    if( o->e[i][0] == key && o->e[i][1] == id )
      return i;
  return -1;
}

static int ovl_get(const ovl_t *o, uint8_t key, uint8_t id, int *value)
{
  int i = ovl_find(o, key, id);
  if( i < 0 || id >= GEN_P_COUNT )
    return 0;
  *value = decode(id, o->e[i][2]);
  return 1;
}

static int ovl_set(ovl_t *o, uint8_t key, uint8_t id, int value)
{
  int i, min, max;
  if( key >= o->keys || id >= GEN_P_COUNT )
    return -1;
  gen_param_range(id, &min, &max);
  if( value < min ) value = min;
  if( value > max ) value = max;
  i = ovl_find(o, key, id);
  if( i < 0 ) {
    if( ovl_n(o) >= o->max )
      return -1;
    i = (*o->count)++;
    o->e[i][0] = key;
    o->e[i][1] = id;
  }
  o->e[i][2] = (uint8_t)value;
  return 0;
}

static void ovl_remove_at(ovl_t *o, int i)
{
  int n = ovl_n(o);
  if( i < 0 || i >= n )
    return;
  for(; i < n - 1; ++i)
    memcpy(o->e[i], o->e[i+1], 3);
  *o->count = (uint8_t)(n - 1);
}

static int ovl_count(const ovl_t *o, uint8_t key)
{
  int i, k = 0, n = ovl_n(o);
  for(i = 0; i < n; ++i)
    k += o->e[i][0] == key;
  return k;
}

static void ovl_clear(ovl_t *o, uint8_t key)
{
  int i;
  for(i = ovl_n(o) - 1; i >= 0; --i)
    if( o->e[i][0] == key )
      ovl_remove_at(o, i);
}

static void ovl_clear_param(ovl_t *o, uint8_t id)
{
  int i;
  for(i = ovl_n(o) - 1; i >= 0; --i) {
    uint8_t e = o->e[i][1];
    if( e == id || (is_pitch_param(id) && is_pitch_param(e)) )
      ovl_remove_at(o, i);
  }
}

static int ovl_copy(ovl_t *o, uint8_t from, uint8_t to)
{
  int i, n;
  if( from >= o->keys || to >= o->keys )
    return -1;
  if( from == to )
    return 0;
  if( ovl_n(o) - ovl_count(o, to) + ovl_count(o, from) > o->max )
    return -1;
  ovl_clear(o, to);
  n = ovl_n(o);
  for(i = 0; i < n; ++i)
    if( o->e[i][0] == from ) {
      int k = (*o->count)++;
      o->e[k][0] = to;
      o->e[k][1] = o->e[i][1];
      o->e[k][2] = o->e[i][2];
    }
  return 0;
}

static int ovl_apply(const ovl_t *o, const gen_track_t *t, uint8_t key, gen_track_t *out)
{
  int i, any = 0, n = ovl_n(o);

  for(i = 0; i < n; ++i) {
    uint8_t id = o->e[i][1];
    if( o->e[i][0] != key || id >= GEN_P_COUNT )
      continue;
    if( !any ) {
      *out = *t;
      any = 1;
    }
    gen_param_set(out, id, decode(id, o->e[i][2]));
  }
  if( !any ) {
    *out = *t;
    return 0;
  }
  gen_track_sanitize(out);
  return 1;
}

static int pitches_equal(const gen_track_t *a, const gen_track_t *b)
{
  return a->num_pitches == b->num_pitches &&
    memcmp(a->pitches, b->pitches, sizeof(a->pitches)) == 0;
}

/* valid: NULL or the parameters that may be stored; others are skipped
 * (return value -2 if one of them changed) */
static int ovl_store(ovl_t *o, uint8_t key, const gen_track_t *t, const gen_track_t *before,
                     const gen_track_t *after, int (*valid)(uint8_t id))
{
  uint8_t id;
  int err = 0;

  for(id = 0; id < GEN_P_NUM_PITCHES; ++id) {
    int v = gen_param_get(after, id);
    if( v == gen_param_get(before, id) )
      continue;
    if( valid && !valid(id) ) {
      if( !err ) err = -2;
      continue;
    }
    if( v == gen_param_get(t, id) )
      ovl_remove_at(o, ovl_find(o, key, id));
    else if( ovl_set(o, key, id, v) < 0 )
      err = -1;
  }

  if( !pitches_equal(before, after) ) {
    if( valid && !valid(GEN_P_NUM_PITCHES) ) {
      if( !err ) err = -2;
    } else if( pitches_equal(after, t) ) {
      for(id = GEN_P_NUM_PITCHES; id < GEN_P_COUNT; ++id)
        ovl_remove_at(o, ovl_find(o, key, id));
    } else {
      for(id = GEN_P_NUM_PITCHES; id < GEN_P_COUNT; ++id)
        if( ovl_set(o, key, id, gen_param_get(after, id)) < 0 )
          err = -1;
    }
  }
  return err;
}

static void ovl_follow(ovl_t *o, const gen_track_t *before, const gen_track_t *after)
{
  int i, n = ovl_n(o);

  for(i = 0; i < n; ++i) {
    uint8_t id = o->e[i][1];
    int old, now, v, min, max;
    if( id >= GEN_P_NUM_PITCHES )
      continue; /* pitch menu overrides stay */
    old = gen_param_get(before, id);
    now = gen_param_get(after, id);
    if( old == now )
      continue;
    v = decode(id, o->e[i][2]);
    if( id == GEN_P_FLAGS ) {
      int changed = old ^ now;  /* toggled bits follow */
      v = (v & ~changed) | (now & changed);
    } else {
      v += now - old;
    }
    gen_param_range(id, &min, &max);
    if( v < min ) v = min;
    if( v > max ) v = max;
    o->e[i][2] = (uint8_t)v;
  }
}

/* ---- cycles ---- */

#define CYC(c) ovl_t o = { (c)->edit, &(c)->count, GEN_MAX_CYCLE_EDITS, GEN_MAX_CYCLES }
#define CYC_C(c) ovl_t o = { (uint8_t (*)[3])(uintptr_t)(c)->edit, (uint8_t *)(uintptr_t)&(c)->count, \
                             GEN_MAX_CYCLE_EDITS, GEN_MAX_CYCLES }

void gen_cycles_init(gen_cycles_t *c)
{
  memset(c, 0, sizeof(*c));
  c->version = GEN_CYCLES_VERSION;
  c->num_cycles = GEN_DEFAULT_CYCLES;
}

void gen_cycles_sanitize(gen_cycles_t *c)
{
  CYC(c);
  if( c->version != GEN_CYCLES_VERSION ) {
    gen_cycles_init(c);
    return;
  }
  c->num_cycles = clamp_u8(c->num_cycles, 1, GEN_MAX_CYCLES);
  ovl_sanitize(&o, NULL);
}

uint8_t gen_cycle_current(const gen_cycles_t *c, const gen_state_t *s)
{
  int64_t n = c->num_cycles < 1 ? 1 : (c->num_cycles > GEN_MAX_CYCLES ? GEN_MAX_CYCLES : c->num_cycles);
  int64_t k = ((int64_t)s->loops + s->cycle_shift) % n;
  return (uint8_t)(k < 0 ? k + n : k);
}

int gen_cycle_muted(const gen_cycles_t *c, uint8_t slot)
{
  return slot < GEN_MAX_CYCLES && ((c->mute[slot / 8] >> (slot % 8)) & 1);
}

void gen_cycle_mute(gen_cycles_t *c, uint8_t slot, int mute)
{
  if( slot >= GEN_MAX_CYCLES )
    return;
  if( mute )
    c->mute[slot / 8] = (uint8_t)(c->mute[slot / 8] | (1u << (slot % 8)));
  else
    c->mute[slot / 8] = (uint8_t)(c->mute[slot / 8] & ~(1u << (slot % 8)));
}

int gen_cycle_get(const gen_cycles_t *c, uint8_t slot, uint8_t id, int *value)
{
  CYC_C(c);
  return ovl_get(&o, slot, id, value);
}

int gen_cycle_set(gen_cycles_t *c, uint8_t slot, uint8_t id, int value)
{
  CYC(c);
  return ovl_set(&o, slot, id, value);
}

void gen_cycle_unset(gen_cycles_t *c, uint8_t slot, uint8_t id)
{
  CYC(c);
  ovl_remove_at(&o, ovl_find(&o, slot, id));
}

int gen_cycle_edits(const gen_cycles_t *c, uint8_t slot)
{
  CYC_C(c);
  return ovl_count(&o, slot);
}

void gen_cycle_clear(gen_cycles_t *c, uint8_t slot)
{
  CYC(c);
  ovl_clear(&o, slot);
}

void gen_cycle_clear_param(gen_cycles_t *c, uint8_t id)
{
  CYC(c);
  ovl_clear_param(&o, id);
}

int gen_cycle_copy(gen_cycles_t *c, uint8_t from, uint8_t to)
{
  CYC(c);
  return ovl_copy(&o, from, to);
}

int gen_cycle_apply(const gen_track_t *t, const gen_cycles_t *c, uint8_t slot,
                    gen_track_t *out)
{
  CYC_C(c);
  return ovl_apply(&o, t, slot, out);
}

int gen_cycle_store(gen_cycles_t *c, uint8_t slot, const gen_track_t *t,
                    const gen_track_t *before, const gen_track_t *after)
{
  CYC(c);
  return ovl_store(&o, slot, t, before, after, NULL);
}

void gen_cycles_follow(gen_cycles_t *c, const gen_track_t *before,
                       const gen_track_t *after)
{
  CYC(c);
  ovl_follow(&o, before, after);
}

/* ---- per-step locks and retrigger ---- */

#define LCK(l) ovl_t o = { (l)->lock, &(l)->count, GEN_MAX_LOCKS, GEN_MAX_STEPS }
#define LCK_C(l) ovl_t o = { (uint8_t (*)[3])(uintptr_t)(l)->lock, (uint8_t *)(uintptr_t)&(l)->count, \
                             GEN_MAX_LOCKS, GEN_MAX_STEPS }

int gen_lockable(uint8_t id)
{
  switch( id ) {
  case GEN_P_VELOCITY: case GEN_P_SUSTAIN: case GEN_P_SCALE: case GEN_P_ROOT:
  case GEN_P_TRANSPOSE: case GEN_P_STYLE: case GEN_P_FLAGS: case GEN_P_VOICING:
  case GEN_P_REPEATS: case GEN_P_REP_DIVISION: case GEN_P_RAMP: case GEN_P_PACE:
  case GEN_P_RANGE: case GEN_P_ACCENT: case GEN_P_PROBABILITY:
    return 1;
  default:
    return is_pitch_param(id) && id < GEN_P_COUNT;
  }
}

void gen_locks_init(gen_locks_t *l)
{
  memset(l, 0, sizeof(*l));
  l->version = GEN_LOCKS_VERSION;
}

/* the pool may take entries of a kind: it has that kind, or is empty (and
 * gets it) */
static int locks_take(gen_locks_t *l, uint8_t kind)
{
  if( l->kind == kind )
    return 1;
  if( l->count )
    return 0;
  l->kind = kind;
  return 1;
}

static void cc_locks_sanitize(gen_locks_t *l)
{
  int i, out = 0, n = l->count > GEN_MAX_LOCKS ? GEN_MAX_LOCKS : l->count;
  for(i = 0; i < n; ++i) {
    if( l->lock[i][0] >= GEN_MAX_STEPS || l->lock[i][1] >= GEN_CC_KNOBS )
      continue;
    l->lock[out][0] = l->lock[i][0];
    l->lock[out][1] = l->lock[i][1];
    l->lock[out][2] = (uint8_t)(l->lock[i][2] & 0x7f);
    ++out;
  }
  l->count = (uint8_t)out;
}

void gen_locks_sanitize(gen_locks_t *l)
{
  LCK(l);
  if( l->version != GEN_LOCKS_VERSION ) {
    gen_locks_init(l);
    return;
  }
  if( l->kind == GEN_LOCKS_CC ) {
    cc_locks_sanitize(l);
    return;
  }
  l->kind = GEN_LOCKS_PARAM;
  ovl_sanitize(&o, gen_lockable);
}

int gen_lock_get(const gen_locks_t *l, uint8_t step, uint8_t id, int *value)
{
  LCK_C(l);
  if( l->kind != GEN_LOCKS_PARAM )
    return 0;
  return ovl_get(&o, step, id, value);
}

int gen_lock_set(gen_locks_t *l, uint8_t step, uint8_t id, int value)
{
  LCK(l);
  if( !gen_lockable(id) )
    return -2;
  if( !locks_take(l, GEN_LOCKS_PARAM) )
    return -3;
  return ovl_set(&o, step, id, value);
}

void gen_lock_unset(gen_locks_t *l, uint8_t step, uint8_t id)
{
  LCK(l);
  if( l->kind != GEN_LOCKS_PARAM )
    return;
  ovl_remove_at(&o, ovl_find(&o, step, id));
}

int gen_lock_count(const gen_locks_t *l, uint8_t step)
{
  LCK_C(l);
  return ovl_count(&o, step);
}

void gen_lock_clear(gen_locks_t *l, uint8_t step)
{
  LCK(l);
  ovl_clear(&o, step);
}

void gen_lock_clear_param(gen_locks_t *l, uint8_t id)
{
  LCK(l);
  if( l->kind != GEN_LOCKS_PARAM )
    return;
  ovl_clear_param(&o, id);
}

int gen_lock_copy(gen_locks_t *l, uint8_t from, uint8_t to)
{
  LCK(l);
  return ovl_copy(&o, from, to);
}

int gen_lock_apply(const gen_track_t *t, const gen_locks_t *l, uint8_t step,
                   gen_track_t *out)
{
  LCK_C(l);
  if( l->kind != GEN_LOCKS_PARAM ) {
    *out = *t;
    return 0;
  }
  return ovl_apply(&o, t, step, out);
}

int gen_lock_store(gen_locks_t *l, uint8_t step, const gen_track_t *t,
                   const gen_track_t *before, const gen_track_t *after)
{
  LCK(l);
  if( !locks_take(l, GEN_LOCKS_PARAM) )
    return gen_track_equal(before, after) ? 0 : -3;
  return ovl_store(&o, step, t, before, after, gen_lockable);
}

void gen_locks_follow(gen_locks_t *l, const gen_track_t *before, const gen_track_t *after)
{
  LCK(l);
  if( l->kind != GEN_LOCKS_PARAM )
    return;
  ovl_follow(&o, before, after);
}

/* ---- CC step locks ---- */

static int cc_lock_find(const gen_locks_t *l, uint8_t step, uint8_t knob)
{
  int i, n = l->count > GEN_MAX_LOCKS ? GEN_MAX_LOCKS : l->count;
  if( l->kind != GEN_LOCKS_CC )
    return -1;
  for(i = 0; i < n; ++i)
    if( l->lock[i][0] == step && l->lock[i][1] == knob )
      return i;
  return -1;
}

int gen_cc_lock_get(const gen_locks_t *l, uint8_t step, uint8_t knob, int *value)
{
  int i = cc_lock_find(l, step, knob);
  if( i < 0 )
    return 0;
  *value = l->lock[i][2] & 0x7f;
  return 1;
}

int gen_cc_lock_set(gen_locks_t *l, uint8_t step, uint8_t knob, int value)
{
  int i;
  if( step >= GEN_MAX_STEPS || knob >= GEN_CC_KNOBS )
    return -1;
  if( !locks_take(l, GEN_LOCKS_CC) )
    return -3;
  i = cc_lock_find(l, step, knob);
  if( i < 0 ) {
    if( l->count >= GEN_MAX_LOCKS )
      return -1;
    i = l->count++;
    l->lock[i][0] = step;
    l->lock[i][1] = knob;
  }
  l->lock[i][2] = (uint8_t)(value < 0 ? 0 : (value > 127 ? 127 : value));
  return 0;
}

void gen_cc_lock_unset(gen_locks_t *l, uint8_t step, uint8_t knob)
{
  LCK(l);
  ovl_remove_at(&o, cc_lock_find(l, step, knob));
}

int gen_retrig(const gen_locks_t *l, uint8_t step)
{
  return step < GEN_MAX_STEPS && ((l->retrig[step / 8] >> (step % 8)) & 1);
}

void gen_retrig_set(gen_locks_t *l, uint8_t step, int on)
{
  if( step >= GEN_MAX_STEPS )
    return;
  if( on )
    l->retrig[step / 8] = (uint8_t)(l->retrig[step / 8] | (1u << (step % 8)));
  else
    l->retrig[step / 8] = (uint8_t)(l->retrig[step / 8] & ~(1u << (step % 8)));
}

/* ---- storage ---- */

static void put_u64(uint8_t *p, uint64_t v)
{
  int i;
  for(i = 0; i < 8; ++i)
    p[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t get_u64(const uint8_t *p)
{
  uint64_t v = 0;
  int i;
  for(i = 7; i >= 0; --i)
    v = (v << 8) | p[i];
  return v;
}

size_t gen_track_pack(const gen_track_t *t, uint8_t *buf, size_t size)
{
  if( size < GEN_PACKED_SIZE )
    return 0;

  buf[0] = GEN_PACK_VERSION;
  buf[1] = t->steps;
  buf[2] = t->pulses;
  buf[3] = t->rotate;
  buf[4] = t->division;
  buf[5] = (uint8_t)(t->free_div & 0xff);
  buf[6] = (uint8_t)(t->free_div >> 8);
  buf[7] = t->velocity;
  buf[8] = t->sustain;
  buf[9] = t->pitches[0]; /* version 1: the note */
  buf[10] = 0; /* reserved */
  put_u64(&buf[11], t->add_mask);
  put_u64(&buf[19], t->del_mask);
  /* version 2 */
  buf[27] = t->num_pitches;
  for(int i = 0; i < GEN_MAX_PITCHES; ++i)
    buf[28 + i] = t->pitches[i];
  buf[36] = t->scale;
  buf[37] = t->root;
  buf[38] = (uint8_t)(t->user_scale & 0xff);
  buf[39] = (uint8_t)(t->user_scale >> 8);
  buf[40] = (uint8_t)t->transpose;
  buf[41] = t->harmony_next;
  /* version 3 */
  buf[42] = t->style;
  buf[43] = t->flags;
  buf[44] = (uint8_t)t->voicing;
  /* version 4 */
  buf[45] = t->repeats;
  buf[46] = t->rep_division;
  buf[47] = (uint8_t)(t->rep_free_div & 0xff);
  buf[48] = (uint8_t)(t->rep_free_div >> 8);
  buf[49] = (uint8_t)t->ramp;
  buf[50] = (uint8_t)t->pace;
  /* version 5 */
  buf[51] = t->phrase;
  buf[52] = (uint8_t)t->range;
  buf[53] = t->phrase_bars;
  /* version 6 */
  buf[54] = t->groove;
  buf[55] = (uint8_t)t->accent;
  buf[56] = t->groove_bars;
  buf[57] = (uint8_t)t->timing;
  buf[58] = t->timing_mult;
  buf[59] = (uint8_t)t->delay;
  buf[60] = (uint8_t)t->probability;
  buf[61] = t->prob_phase;
  /* version 7 */
  buf[62] = t->kind;
  /* version 8 */
  buf[63] = t->length;
  return GEN_PACKED_SIZE;
}

int gen_track_unpack(gen_track_t *t, const uint8_t *buf, size_t size)
{
  if( size < 1 || buf[0] < 1 || buf[0] > GEN_PACK_VERSION ||
      (buf[0] == 1 && size < GEN_PACKED_SIZE_V1) ||
      (buf[0] == 2 && size < GEN_PACKED_SIZE_V2) ||
      (buf[0] == 3 && size < GEN_PACKED_SIZE_V3) ||
      (buf[0] == 4 && size < GEN_PACKED_SIZE_V4) ||
      (buf[0] == 5 && size < GEN_PACKED_SIZE_V5) ||
      (buf[0] == 6 && size < GEN_PACKED_SIZE_V6) ||
      (buf[0] == 7 && size < GEN_PACKED_SIZE_V7) ||
      (buf[0] == 8 && size < GEN_PACKED_SIZE) ) {
    gen_track_init(t);
    return -1;
  }

  gen_track_init(t); /* defaults for fields of later versions */

  t->steps = buf[1];
  t->pulses = buf[2];
  t->rotate = buf[3];
  t->division = buf[4];
  t->free_div = (uint16_t)(buf[5] | (buf[6] << 8));
  t->velocity = buf[7];
  t->sustain = buf[8];
  t->pitches[0] = buf[9];
  t->add_mask = get_u64(&buf[11]);
  t->del_mask = get_u64(&buf[19]);
  if( buf[0] >= 2 ) {
    t->num_pitches = buf[27];
    for(int i = 0; i < GEN_MAX_PITCHES; ++i)
      t->pitches[i] = buf[28 + i];
    t->scale = buf[36];
    t->root = buf[37];
    t->user_scale = (uint16_t)(buf[38] | (buf[39] << 8));
    t->transpose = (int8_t)buf[40];
    t->harmony_next = buf[41];
  }
  if( buf[0] >= 3 ) {
    t->style = buf[42];
    t->flags = buf[43];
    t->voicing = (int8_t)buf[44];
  }
  if( buf[0] >= 4 ) {
    t->repeats = buf[45];
    t->rep_division = buf[46];
    t->rep_free_div = (uint16_t)(buf[47] | (buf[48] << 8));
    t->ramp = (int8_t)buf[49];
    t->pace = (int8_t)buf[50];
  }
  if( buf[0] >= 5 ) {
    t->phrase = buf[51];
    t->range = (int8_t)buf[52];
    t->phrase_bars = buf[53];
  }
  if( buf[0] >= 6 ) {
    t->groove = buf[54];
    t->accent = (int8_t)buf[55];
    t->groove_bars = buf[56];
    t->timing = (int8_t)buf[57];
    t->timing_mult = buf[58];
    t->delay = (int8_t)buf[59];
    t->probability = (int8_t)buf[60];
    t->prob_phase = buf[61];
  }
  if( buf[0] >= 7 )
    t->kind = buf[62];
  if( buf[0] >= 8 )
    t->length = buf[63];
  gen_track_sanitize(t);
  return 0;
}
