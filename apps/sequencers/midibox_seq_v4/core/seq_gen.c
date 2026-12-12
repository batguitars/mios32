// $Id$
/*
 * Gen tracks: algorithmic track mode based on libgen
 *
 * The generator runs at GEN_PPQN (96) ticks per quarter note, the sequencer
 * core at 384, so it is called on every 4th tick relative to the track start.
 *
 * ==========================================================================
 *
 *  Copyright (C) 2026 batguitars
 *  Licensed for personal non-commercial use only.
 *  All other rights reserved.
 *  (libgen itself, in ../libgen, is MIT licensed.)
 *
 * ==========================================================================
 */

/////////////////////////////////////////////////////////////////////////////
// Include files
/////////////////////////////////////////////////////////////////////////////

#include <mios32.h>
#include <string.h>
#include <seq_midi_out.h>
#include <seq_bpm.h>

#include "seq_gen.h"
#include "seq_par.h"
#include "seq_robotize.h"
#include "seq_midi_in.h"
#include "seq_cc.h"
#include "tasks.h"

// Gen tracks are a V4+ (STM32F4) feature: their runtime state (~3.4 KB) does
// not fit into the LPC17 RAM, and their MIDI task path needs ~1.4 KB stack
// (LPC17: 1.4 KB in total). Without MBSEQV4P nothing of this file is built;
// the callers are guarded.
#ifdef MBSEQV4P


/////////////////////////////////////////////////////////////////////////////
// Local definitions
/////////////////////////////////////////////////////////////////////////////

#define TICKS_PER_GEN_TICK  (384 / GEN_PPQN)


/////////////////////////////////////////////////////////////////////////////
// Local variables
/////////////////////////////////////////////////////////////////////////////

static gen_state_t gen_state[SEQ_CORE_NUM_TRACKS];
static u32 gen_start_tick[SEQ_CORE_NUM_TRACKS];
static u32 gen_last_tick[SEQ_CORE_NUM_TRACKS]; // in GEN_PPQN ticks since the start

// scratch memory of SEQ_GEN_Tick(): static instead of on the stack of the
// MIDI task (2100 bytes on the V4+, SEQ_CORE_Tick() alone takes ~870).
// Only used by the sequencer task, one track after another.
static gen_track_t tick_track;
static gen_event_t tick_events[SEQ_GEN_MAX_EVENTS];
static gen_work_t tick_work;
static gen_track_t tick_fx_track;

static gen_cc_state_t cc_state[SEQ_CORE_NUM_TRACKS];

// FX pass-through: keys received by the MIDI IN task, played by the
// sequencer task (which owns gen_state) on its next tick
#define THRU_QUEUE_SIZE 16 // power of 2
#define THRU_HELD       8
typedef struct {
  volatile u8 head; // written by the MIDI IN task
  volatile u8 tail; // written by the sequencer task
  u8 note[THRU_QUEUE_SIZE];
  u8 velocity[THRU_QUEUE_SIZE]; // 0: key released
} thru_queue_t;
static thru_queue_t thru_queue[SEQ_CORE_NUM_TRACKS];
// keys held (sequencer task): the key and the note played for it (0xff:
// none; its note off is sent when the key is released)
static u8 thru_key[SEQ_CORE_NUM_TRACKS][THRU_HELD];
static u8 thru_out[SEQ_CORE_NUM_TRACKS][THRU_HELD];
static u8 thru_held[SEQ_CORE_NUM_TRACKS];


/////////////////////////////////////////////////////////////////////////////
// Initialisation
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_GEN_Init(u32 mode)
{
  u8 track;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    gen_state_reset(&gen_state[track]);
    gen_cc_state_reset(&cc_state[track]);
    gen_start_tick[track] = 0;
    gen_last_tick[track] = 0;
  }
  SEQ_GEN_ThruReset();

  return 0; // no error
}



/////////////////////////////////////////////////////////////////////////////
// Parameter storage in the parameter layer memory
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_GEN_TrackGet(u8 track, gen_track_t *gt)
{
  if( track >= SEQ_CORE_NUM_TRACKS ) {
    gen_track_init(gt);
    return 0;
  }

  const u8 *mem = (const u8 *)&seq_par_layer_value[track][0];
  if( mem[0] != SEQ_GEN_STORAGE_MAGIC0 || mem[1] != SEQ_GEN_STORAGE_MAGIC1 ) {
    gen_track_init(gt);
    return 0;
  }

  return (gen_track_unpack(gt, &mem[2], GEN_PACKED_SIZE) == 0) ? 1 : 0;
}

s32 SEQ_GEN_TrackSet(u8 track, const gen_track_t *gt)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;

  u8 *mem = (u8 *)&seq_par_layer_value[track][0];
  u8 buf[GEN_PACKED_SIZE];
  if( gen_track_pack(gt, buf, sizeof(buf)) != GEN_PACKED_SIZE )
    return -2;

  // the sequencer task reads this memory while playing
  MIOS32_IRQ_Disable();
  mem[0] = SEQ_GEN_STORAGE_MAGIC0;
  mem[1] = SEQ_GEN_STORAGE_MAGIC1;
  memcpy(&mem[2], buf, GEN_PACKED_SIZE);
  MIOS32_IRQ_Enable();

  return 0; // no error
}


// a generator tick must fit into the event buffer (libgen defers lookahead
// ticks that may not fit)
typedef char seq_gen_events_check[(SEQ_GEN_MAX_EVENTS >= GEN_TICK_MAX_EVENTS) ? 1 : -1];

// the libgen block must end before the cycles, the cycles before the lanes
typedef char seq_gen_storage_check[(2 + GEN_PACKED_SIZE <= SEQ_GEN_CYCLES_OFFSET &&
				    SEQ_GEN_CYCLES_OFFSET + 2 + sizeof(gen_cycles_t) <= SEQ_GEN_RANDOM_OFFSET &&
				    SEQ_GEN_RANDOM_OFFSET + 2 + sizeof(gen_random_t) <= SEQ_GEN_LOCKS_OFFSET &&
				    SEQ_GEN_CC_OFFSET + 2 + sizeof(gen_cc_t) <= SEQ_GEN_LOCKS_OFFSET &&
				    SEQ_GEN_STORAGE_SIZE <= sizeof(seq_par_layer_value[0])) ? 1 : -1];

// cycles in the parameter layer memory, NULL if there are none
static const gen_cycles_t *CyclesPtr(u8 track)
{
  const u8 *mem = (const u8 *)&seq_par_layer_value[track][SEQ_GEN_CYCLES_OFFSET];
  if( mem[0] != SEQ_GEN_STORAGE_MAGIC0 || mem[1] != SEQ_GEN_CYCLES_MAGIC1 )
    return NULL;
  return (const gen_cycles_t *)&mem[2]; // only bytes: no alignment needed
}

s32 SEQ_GEN_CyclesGet(u8 track, gen_cycles_t *c)
{
  const gen_cycles_t *p = (track < SEQ_CORE_NUM_TRACKS) ? CyclesPtr(track) : NULL;
  if( !p ) {
    gen_cycles_init(c);
    return 0;
  }
  memcpy(c, p, sizeof(gen_cycles_t));
  gen_cycles_sanitize(c);
  return 1;
}

s32 SEQ_GEN_CyclesSet(u8 track, const gen_cycles_t *c)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;

  u8 *mem = (u8 *)&seq_par_layer_value[track][SEQ_GEN_CYCLES_OFFSET];
  MIOS32_IRQ_Disable();
  mem[0] = SEQ_GEN_STORAGE_MAGIC0;
  mem[1] = SEQ_GEN_CYCLES_MAGIC1;
  memcpy(&mem[2], c, sizeof(gen_cycles_t));
  MIOS32_IRQ_Enable();

  return 0; // no error
}

s32 SEQ_GEN_CycleCurrentGet(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return 0;
  const gen_cycles_t *c = CyclesPtr(track);
  return c ? gen_cycle_current(c, &gen_state[track]) : 0;
}


// random lanes in the parameter layer memory, NULL if there are none.
// Not const: playback changes the lane values (evolution).
static gen_random_t *RandomPtr(u8 track)
{
  u8 *mem = (u8 *)&seq_par_layer_value[track][SEQ_GEN_RANDOM_OFFSET];
  if( mem[0] != SEQ_GEN_STORAGE_MAGIC0 || mem[1] != SEQ_GEN_RANDOM_MAGIC1 )
    return NULL;
  gen_random_t *r = (gen_random_t *)&mem[2]; // only bytes: no alignment needed
  // lanes saved by an older version (14 lanes): the new ones start off. The
  // bytes behind the old block belong to the Gen storage (see the check of
  // the offsets), so the upgrade is done in place, once.
  if( r->version != GEN_RANDOM_VERSION ) {
    MIOS32_IRQ_Disable();
    gen_random_upgrade(r);
    MIOS32_IRQ_Enable();
  }
  return r;
}

s32 SEQ_GEN_RandomGet(u8 track, gen_random_t *r)
{
  const gen_random_t *p = (track < SEQ_CORE_NUM_TRACKS) ? RandomPtr(track) : NULL;
  if( !p ) {
    gen_random_init(r);
    gen_random_reseed(r, (u16)(0x1234 + 0x101 * track)); // other lanes per track
    return 0;
  }
  MIOS32_IRQ_Disable(); // consistent copy (evolution)
  memcpy(r, p, sizeof(gen_random_t));
  MIOS32_IRQ_Enable();
  gen_random_sanitize(r);
  return 1;
}

s32 SEQ_GEN_RandomSet(u8 track, const gen_random_t *r)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;

  u8 *mem = (u8 *)&seq_par_layer_value[track][SEQ_GEN_RANDOM_OFFSET];
  MIOS32_IRQ_Disable();
  mem[0] = SEQ_GEN_STORAGE_MAGIC0;
  mem[1] = SEQ_GEN_RANDOM_MAGIC1;
  memcpy(&mem[2], r, sizeof(gen_random_t));
  MIOS32_IRQ_Enable();

  return 0; // no error
}

s32 SEQ_GEN_RandomPosGet(u8 track, u8 target)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return 0;
  gen_random_t r;
  SEQ_GEN_RandomGet(track, &r);
  return gen_random_pos(&r, target, &gen_state[track], SEQ_GEN_TickGet(track));
}


// step locks in the parameter layer memory, NULL if there are none
static const gen_locks_t *LocksPtr(u8 track)
{
  const u8 *mem = (const u8 *)&seq_par_layer_value[track][SEQ_GEN_LOCKS_OFFSET];
  if( mem[0] != SEQ_GEN_STORAGE_MAGIC0 || mem[1] != SEQ_GEN_LOCKS_MAGIC1 )
    return NULL;
  return (const gen_locks_t *)&mem[2]; // only bytes: no alignment needed
}

s32 SEQ_GEN_LocksGet(u8 track, gen_locks_t *l)
{
  const gen_locks_t *p = (track < SEQ_CORE_NUM_TRACKS) ? LocksPtr(track) : NULL;
  if( !p ) {
    gen_locks_init(l);
    return 0;
  }
  memcpy(l, p, sizeof(gen_locks_t));
  gen_locks_sanitize(l);
  return 1;
}

s32 SEQ_GEN_LocksSet(u8 track, const gen_locks_t *l)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;

  u8 *mem = (u8 *)&seq_par_layer_value[track][SEQ_GEN_LOCKS_OFFSET];
  MIOS32_IRQ_Disable();
  mem[0] = SEQ_GEN_STORAGE_MAGIC0;
  mem[1] = SEQ_GEN_LOCKS_MAGIC1;
  memcpy(&mem[2], l, sizeof(gen_locks_t));
  MIOS32_IRQ_Enable();

  return 0; // no error
}


// CC knobs in the parameter layer memory, NULL if there are none
static gen_cc_t *CcPtr(u8 track)
{
  u8 *mem = (u8 *)&seq_par_layer_value[track][SEQ_GEN_CC_OFFSET];
  if( mem[0] != SEQ_GEN_STORAGE_MAGIC0 || mem[1] != SEQ_GEN_CC_MAGIC1 )
    return NULL;
  return (gen_cc_t *)&mem[2]; // only bytes: no alignment needed
}

s32 SEQ_GEN_CcGet(u8 track, gen_cc_t *c)
{
  const gen_cc_t *p = (track < SEQ_CORE_NUM_TRACKS) ? CcPtr(track) : NULL;
  if( !p ) {
    gen_cc_init(c);
    gen_cc_reseed(c, (u16)(0x4321 + 0x101 * track));
    return 0;
  }
  MIOS32_IRQ_Disable(); // consistent copy (evolution)
  memcpy(c, p, sizeof(gen_cc_t));
  MIOS32_IRQ_Enable();
  gen_cc_sanitize(c);
  return 1;
}

s32 SEQ_GEN_CcSet(u8 track, const gen_cc_t *c)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;

  u8 *mem = (u8 *)&seq_par_layer_value[track][SEQ_GEN_CC_OFFSET];
  MIOS32_IRQ_Disable();
  mem[0] = SEQ_GEN_STORAGE_MAGIC0;
  mem[1] = SEQ_GEN_CC_MAGIC1;
  memcpy(&mem[2], c, sizeof(gen_cc_t));
  MIOS32_IRQ_Enable();

  return 0; // no error
}

static void CcSend(u8 track, u8 cc, u8 value)
{
  mios32_midi_package_t p;
  p.ALL = 0;
  p.type = CC;
  p.event = CC;
  p.chn = SEQ_CC_Get(track, SEQ_CC_MIDI_CHANNEL);
  p.cc_number = cc & 0x7f;
  p.value = value & 0x7f;
  MUTEX_MIDIOUT_TAKE;
  MIOS32_MIDI_SendPackage(SEQ_CC_Get(track, SEQ_CC_MIDI_PORT), p);
  MUTEX_MIDIOUT_GIVE;
}

s32 SEQ_GEN_CcTouch(u8 track, u8 knob)
{
  if( track >= SEQ_CORE_NUM_TRACKS || knob >= GEN_CC_KNOBS )
    return -1;
  gen_cc_t c;
  gen_track_t gt;
  SEQ_GEN_CcGet(track, &c);
  SEQ_GEN_TrackGet(track, &gt); // steps and division clock the CC step locks
  MIOS32_IRQ_Disable();
  u8 value = gen_cc_touch_at(&c, &cc_state[track], &gt, LocksPtr(track), knob, gen_last_tick[track]);
  MIOS32_IRQ_Enable();
  CcSend(track, c.knob[knob].cc, value);
  return 0;
}

s32 SEQ_GEN_CcSendPresets(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;
  gen_cc_t c;
  SEQ_GEN_CcGet(track, &c);
  int k;
  for(k=0; k<GEN_CC_KNOBS; ++k)
    if( c.knob[k].flags & GEN_CC_PRESET )
      SEQ_GEN_CcTouch(track, k);
  return 0;
}

s32 SEQ_GEN_FxNotesGet(u8 track, u8 *notes, u8 max)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return 0;
  seq_cc_trk_t *tcc = &seq_cc_trk[track];
  return SEQ_MIDI_IN_ChordGet(tcc->busasg.bus, tcc->trkmode_flags.HOLD, !tcc->trkmode_flags.UNSORTED, notes, max);
}


/////////////////////////////////////////////////////////////////////////////
// FX pass-through
/////////////////////////////////////////////////////////////////////////////

// a key on a T&A bus (MIDI IN task): queued for the Gen tracks on this bus
s32 SEQ_GEN_ThruKey(u8 bus, u8 note, u8 velocity)
{
  if( !SEQ_BPM_IsRunning() )
    return 0; // stopped: the notes are played only while running
  u8 track;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    seq_cc_trk_t *tcc = &seq_cc_trk[track];
    if( tcc->playmode != SEQ_CORE_TRKMODE_Gen || tcc->busasg.bus != bus )
      continue;
    thru_queue_t *q = &thru_queue[track];
    u8 head = q->head;
    u8 next = (head + 1) & (THRU_QUEUE_SIZE - 1);
    if( next == q->tail )
      continue; // full
    q->note[head] = note & 0x7f;
    q->velocity[head] = velocity & 0x7f;
    __asm__ volatile("" ::: "memory"); // the entry is written before head moves on
    q->head = next;
  }
  return 0;
}

// forgets the keys (on stop: their note offs are played by the flush of the
// MIDI out queue)
s32 SEQ_GEN_ThruReset(void)
{
  u8 track;
  MIOS32_IRQ_Disable();
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    thru_queue[track].tail = thru_queue[track].head;
    thru_held[track] = 0;
  }
  MIOS32_IRQ_Enable();
  return 0;
}

// plays the queued keys of a track (sequencer task); gt: NULL = not read yet
static void ThruKeys(u8 track, seq_core_trk_t *t, seq_cc_trk_t *tcc, u32 bpm_tick, u8 muted,
		     gen_track_t *gt)
{
  thru_queue_t *q = &thru_queue[track];
  if( q->tail == q->head )
    return;

  if( !gt ) {
    gt = &tick_track;
    SEQ_GEN_TrackGet(track, gt);
  }
  u8 thru = gen_fx_thru(gt);

  seq_robotize_flags_t robotize_flags;
  robotize_flags.ALL = 0;

  while( q->tail != q->head ) {
    u8 tail = q->tail;
    u8 key = q->note[tail];
    u8 velocity = q->velocity[tail];
    __asm__ volatile("" ::: "memory"); // the entry is read before tail frees it
    q->tail = (tail + 1) & (THRU_QUEUE_SIZE - 1);

    u8 *keys = thru_key[track];
    u8 *outs = thru_out[track];
    int i;
    if( velocity ) {
      if( !thru || thru_held[track] >= THRU_HELD )
	continue;
      u8 out_velocity = 0, out_channel = 0;
      int note = gen_fx_thru_key(gt, CyclesPtr(track), RandomPtr(track), LocksPtr(track),
				 &gen_state[track], gen_last_tick[track], key, velocity,
				 thru_held[track] == 0, &out_velocity, &out_channel, &tick_work);
      u8 out = 0xff;
      if( note >= 0 && !muted ) {
	mios32_midi_package_t p;
	p.ALL      = 0;
	p.type     = NoteOn;
	p.cable    = track;
	p.event    = NoteOn;
	p.chn      = (tcc->midi_chn + out_channel) & 0x0f; // random channel lane
	p.note     = (u8)note;
	p.velocity = out_velocity;
	// the note off waits in the queue until the key is released
	SEQ_CORE_ScheduleEvent(track, t, tcc, p, SEQ_MIDI_OUT_OnEvent, bpm_tick, 0, 0, robotize_flags);
	out = (u8)note;
      }
      keys[thru_held[track]] = key;
      outs[thru_held[track]] = out;
      ++thru_held[track];
    } else {
      for(i=0; i<thru_held[track] && keys[i] != key; ++i)
	;
      if( i >= thru_held[track] )
	continue; // pressed before the start, or not passed through
      u8 out = outs[i];
      for(; i<thru_held[track]-1; ++i) {
	keys[i] = keys[i+1];
	outs[i] = outs[i+1];
      }
      --thru_held[track];
      if( out != 0xff ) {
	// play the waiting note off of this note now
	u32 filter[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
	filter[out >> 5] &= ~(1u << (out & 0x1f));
	SEQ_MIDI_OUT_ReSchedule(track, SEQ_MIDI_OUT_OffEvent, bpm_tick, filter);
      }
    }
  }
}

/////////////////////////////////////////////////////////////////////////////
// Playback position
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_GEN_PlayedStepGet(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;
  return gen_state[track].pos;
}


// number of pulses played since the start: the next pulse has this number
u32 SEQ_GEN_PulseCountGet(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return 0;
  return gen_state[track].pulses;
}


// generator tick (GEN_PPQN) played last, relative to the last retrigger
// step, e.g. for the phrase position
u32 SEQ_GEN_TickGet(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return 0;
  return gen_rel_tick(&gen_state[track], gen_last_tick[track]);
}

// CC track: step of the CC step locks played now (-1: stopped)
s32 SEQ_GEN_CcStepGet(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS || !SEQ_BPM_IsRunning() )
    return -1;
  gen_track_t gt;
  SEQ_GEN_TrackGet(track, &gt);
  return gen_cc_step(&gt, gen_last_tick[track]);
}

// random start: the next step is a random one, the repeats stop (UI task)
s32 SEQ_GEN_Jump(u8 track, u32 seed)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;
  gen_track_t gt;
  SEQ_GEN_TrackGet(track, &gt);
  MIOS32_IRQ_Disable();
  gen_jump(&gt, &gen_state[track], seed);
  MIOS32_IRQ_Enable();
  return 0;
}

// stops the running repeats of a track (UI task)
s32 SEQ_GEN_RepeatsStop(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return -1;
  MIOS32_IRQ_Disable();
  gen_repeats_stop(&gen_state[track]);
  MIOS32_IRQ_Enable();
  return 0;
}

s32 SEQ_GEN_RepeatsActive(u8 track)
{
  if( track >= SEQ_CORE_NUM_TRACKS )
    return 0;
  return gen_repeats_active(&gen_state[track]);
}


/////////////////////////////////////////////////////////////////////////////
// Called by SEQ_CORE_Tick() on each tick for a Gen track
// muted: the track is muted (or otherwise silent), but keeps its position
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_GEN_Tick(u8 track, seq_core_trk_t *t, seq_cc_trk_t *tcc, u32 bpm_tick, u8 muted)
{
  gen_state_t *s = &gen_state[track];

  // (re)start: playback start, synch to measure, track position reset
  if( t->state.FIRST_CLK ) {
    t->state.FIRST_CLK = 0;
    gen_state_reset(s);
    gen_cc_state_reset(&cc_state[track]); // presets are sent again
    gen_start_tick[track] = bpm_tick;
  }

  u32 rel_tick = bpm_tick - gen_start_tick[track];
  if( rel_tick % TICKS_PER_GEN_TICK ) {
    ThruKeys(track, t, tcc, bpm_tick, muted, NULL); // FX pass-through: keys at once
    return 0;
  }

  gen_track_t *gt = &tick_track;
  SEQ_GEN_TrackGet(track, gt);

  if( gt->kind == GEN_KIND_CC ) {
    // CC track: presets on the start, then the knob lanes
    gen_cc_t *cc = CcPtr(track);
    if( !cc )
      return 0; // no knobs edited yet
    gen_cc_event_t *ev = (gen_cc_event_t *)tick_events; // same size, reused
    gen_last_tick[track] = rel_tick / TICKS_PER_GEN_TICK;
    // steps and division of the track clock the CC step locks
    int num = gen_cc_tick_at(cc, &cc_state[track], gt, LocksPtr(track), gen_last_tick[track], ev,
			     (SEQ_GEN_MAX_EVENTS * sizeof(gen_event_t)) / sizeof(gen_cc_event_t));
    if( muted )
      return 0;
    seq_robotize_flags_t robotize_flags;
    robotize_flags.ALL = 0;
    int i;
    for(i=0; i<num; ++i) {
      mios32_midi_package_t p;
      p.ALL = 0;
      p.type = CC;
      p.cable = track;
      p.event = CC;
      p.chn = tcc->midi_chn;
      p.cc_number = ev[i].cc & 0x7f;
      p.value = ev[i].value & 0x7f;
      SEQ_CORE_ScheduleEvent(track, t, tcc, p, SEQ_MIDI_OUT_CCEvent, bpm_tick, 0, 0, robotize_flags);
    }
    return num;
  }

  u8 silent = muted;
  if( gt->kind == GEN_KIND_FX ) {
    // FX track: the notes held on the bus are the pitch menu; with Pulses
    // 0 the keys are passed through (their repeats come from gen_tick)
    u8 notes[GEN_MAX_PITCHES];
    int n = SEQ_GEN_FxNotesGet(track, notes, GEN_MAX_PITCHES);
    if( gen_fx_menu(gt, notes, n, &tick_fx_track) > 0 )
      *gt = tick_fx_track;
    else if( !gen_fx_thru(gt) )
      silent = 1; // nothing held: keep the position, play nothing
  }

  gen_event_t *events = tick_events;
  s16 prev_pos = s->pos;
  gen_last_tick[track] = rel_tick / TICKS_PER_GEN_TICK;
  int num_events = gen_tick_work(gt, CyclesPtr(track), RandomPtr(track), LocksPtr(track), s,
				 gen_last_tick[track], events, SEQ_GEN_MAX_EVENTS, &tick_work);

  // FX pass-through: keys received since the last tick (after the
  // generator, so their repeats count from this tick)
  if( gt->kind == GEN_KIND_FX )
    ThruKeys(track, t, tcc, bpm_tick, muted, gt);

  if( s->pos != prev_pos ) {
    t->step = (u8)s->pos; // for the UI (step LEDs, track position)
    seq_core_step_update_req = 1;
  }

  if( silent || num_events <= 0 )
    return 0;

  seq_robotize_flags_t robotize_flags;
  robotize_flags.ALL = 0;

  int i;
  for(i=0; i<num_events; ++i) {
    gen_event_t *e = &events[i];
    mios32_midi_package_t p;

    p.ALL      = 0;
    p.type     = NoteOn;
    p.cable    = track;
    p.event    = NoteOn;
    p.chn      = (tcc->midi_chn + e->channel) & 0x0f; // random channel lane
    p.note     = e->note & 0x7f;
    p.velocity = e->velocity & 0x7f;
    if( !p.velocity )
      continue;

    SEQ_CORE_ScheduleEvent(track, t, tcc, p, SEQ_MIDI_OUT_OnOffEvent,
                           bpm_tick + (u32)e->offset * TICKS_PER_GEN_TICK,
                           (u32)e->length * TICKS_PER_GEN_TICK,
                           0, robotize_flags);
  }

  return num_events;
}

#endif /* MBSEQV4P */
