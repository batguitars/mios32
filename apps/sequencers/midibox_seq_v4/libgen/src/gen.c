/*
 * libgen - rhythm engine (steps, Euclidean pulses, manual pulses, rotate,
 * division, sustain) and storage.
 *
 * Copyright (c) 2026 batguitars
 * SPDX-License-Identifier: MIT
 */

#include "gen.h"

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

static uint8_t clamp_u8(int v, int lo, int hi)
{
  return (uint8_t)(v < lo ? lo : (v > hi ? hi : v));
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
  t->note = 60;
  t->add_mask = 0;
  t->del_mask = 0;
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
  t->note = clamp_u8(t->note, 0, 127);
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
    a->note == b->note &&
    a->add_mask == b->add_mask &&
    a->del_mask == b->del_mask;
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

void gen_state_reset(gen_state_t *s)
{
  s->pos = -1;
  s->loops = 0;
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

  events[0].note = t->note;
  events[0].velocity = t->velocity;
  events[0].length = gen_gate_length(t);
  events[0].offset = 0;
  return 1;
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
  buf[9] = t->note;
  buf[10] = 0; /* reserved */
  put_u64(&buf[11], t->add_mask);
  put_u64(&buf[19], t->del_mask);
  return GEN_PACKED_SIZE;
}

int gen_track_unpack(gen_track_t *t, const uint8_t *buf, size_t size)
{
  if( size < GEN_PACKED_SIZE || buf[0] != GEN_PACK_VERSION ) {
    gen_track_init(t);
    return -1;
  }

  t->steps = buf[1];
  t->pulses = buf[2];
  t->rotate = buf[3];
  t->division = buf[4];
  t->free_div = (uint16_t)(buf[5] | (buf[6] << 8));
  t->velocity = buf[7];
  t->sustain = buf[8];
  t->note = buf[9];
  t->add_mask = get_u64(&buf[11]);
  t->del_mask = get_u64(&buf[19]);
  gen_track_sanitize(t);
  return 0;
}
