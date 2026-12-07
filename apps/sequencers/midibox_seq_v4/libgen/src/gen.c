/*
 * libgen - rhythm engine (steps, Euclidean pulses, manual pulses, rotate,
 * division, sustain), pitch (pitch menu, scales, transpose, harmony),
 * voicing/style and storage.
 *
 * Copyright (c) 2026 batguitars
 * SPDX-License-Identifier: MIT
 */

#include "gen.h"

#include <string.h>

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
  t->sustain = GEN_SUSTAIN_MAX / 2;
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
}

void gen_track_sanitize(gen_track_t *t)
{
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
  t->flags &= GEN_FLAG_MONO | GEN_FLAG_DOWN;
  if( t->voicing > GEN_VOICING_MAX )
    t->voicing = GEN_VOICING_MAX;
  else if( t->voicing < -GEN_VOICING_MAX )
    t->voicing = -GEN_VOICING_MAX;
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
    a->voicing == b->voicing;
}

uint16_t gen_division_ticks(const gen_track_t *t)
{
  if( t->division < GEN_DIV_FREE )
    return division_ticks[t->division];
  if( t->free_div < GEN_FREE_DIV_MIN )
    return GEN_FREE_DIV_MIN;
  if( t->free_div > GEN_FREE_DIV_MAX )
    return GEN_FREE_DIV_MAX;
  return t->free_div;
}

/* 0..50 % scales linearly up to one division, 50..100 % linearly from one to
 * 16 divisions. Never shorter than one tick. */
uint16_t gen_gate_length(const gen_track_t *t)
{
  uint32_t div = gen_division_ticks(t);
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

int gen_pitch_notes(const gen_track_t *t, uint8_t notes[GEN_MAX_PITCHES])
{
  int i, j, count = 0;
  int n = t->num_pitches > GEN_MAX_PITCHES ? GEN_MAX_PITCHES : t->num_pitches;

  for(i = 0; i < n; ++i) {
    int note = gen_scale_shift(t, t->pitches[i], t->transpose);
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

int gen_pulse_notes(const gen_track_t *t, uint32_t pulse,
                    uint8_t notes[GEN_MAX_PITCHES])
{
  uint8_t base[GEN_MAX_PITCHES];
  int n[GEN_MAX_PITCHES];
  int i, j, count, out = 0, mono = (t->flags & GEN_FLAG_MONO) != 0;
  uint32_t c;
  int k;

  count = gen_pitch_notes(t, base);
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

void gen_state_reset(gen_state_t *s)
{
  s->pos = -1;
  s->loops = 0;
  s->pulses = 0;
}

int gen_tick(const gen_track_t *t, gen_state_t *s, uint32_t tick,
             gen_event_t *events, int max_events)
{
  uint16_t div = gen_division_ticks(t);
  unsigned steps = t->steps ? t->steps : 1;
  unsigned next;

  if( tick % div != 0 )
    return 0;

  /* advance; steps may have shrunk since the last step */
  next = (unsigned)(s->pos + 1);
  if( s->pos < 0 )
    next = 0;
  if( next >= steps ) {
    if( s->pos >= 0 )
      ++s->loops;
    next = 0;
  }
  s->pos = (int16_t)next;

  if( max_events < 1 || !gen_is_pulse(t, (uint8_t)next) )
    return 0;

  {
    uint8_t notes[GEN_MAX_PITCHES];
    uint16_t length = gen_gate_length(t);
    int i, count = gen_pulse_notes(t, s->pulses++, notes);
    if( count > max_events )
      count = max_events;
    for(i = 0; i < count; ++i) {
      events[i].note = notes[i];
      events[i].velocity = t->velocity;
      events[i].length = length;
      events[i].offset = 0;
    }
    return count;
  }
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
  return GEN_PACKED_SIZE;
}

int gen_track_unpack(gen_track_t *t, const uint8_t *buf, size_t size)
{
  if( size < 1 || buf[0] < 1 || buf[0] > GEN_PACK_VERSION ||
      (buf[0] == 1 && size < GEN_PACKED_SIZE_V1) ||
      (buf[0] == 2 && size < GEN_PACKED_SIZE_V2) ||
      (buf[0] == 3 && size < GEN_PACKED_SIZE) ) {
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
  gen_track_sanitize(t);
  return 0;
}
