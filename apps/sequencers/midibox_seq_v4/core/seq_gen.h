// $Id$
/*
 * Gen tracks: algorithmic track mode based on libgen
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

#ifndef _SEQ_GEN_H
#define _SEQ_GEN_H

#include "gen.h"
#include "seq_core.h"
#include "seq_cc.h"


/////////////////////////////////////////////////////////////////////////////
// Global definitions
/////////////////////////////////////////////////////////////////////////////

// A Gen track stores its parameters at the start of its parameter layer
// memory (seq_par_layer_value[track]). Bank files save that memory as it is,
// so patterns, copy/paste and undo keep the Gen parameters without a file
// format change. Layout: 'G', 'N', then the libgen block; at offset 128
// 'G', 'C' and the cycles, at offset 384 'G', 'R' and the random lanes, at
// offset 704 'G', 'L' and the step locks (gen_cycles_t, gen_random_t and
// gen_locks_t have only bytes: used in place).
#define SEQ_GEN_STORAGE_MAGIC0   'G'
#define SEQ_GEN_STORAGE_MAGIC1   'N'
#define SEQ_GEN_CYCLES_OFFSET    128
#define SEQ_GEN_CYCLES_MAGIC1    'C'
#define SEQ_GEN_RANDOM_OFFSET    384
#define SEQ_GEN_RANDOM_MAGIC1    'R'
// CC tracks: 'G', 'K' and gen_cc_t at offset 128 (instead of cycles and
// random lanes, which CC tracks don't use; written on the first CC edit)
#define SEQ_GEN_CC_OFFSET        128
#define SEQ_GEN_CC_MAGIC1        'K'
#define SEQ_GEN_LOCKS_OFFSET     704
#define SEQ_GEN_LOCKS_MAGIC1     'L'
#define SEQ_GEN_STORAGE_SIZE     (SEQ_GEN_LOCKS_OFFSET + 2 + sizeof(gen_locks_t))

// maximum number of notes a Gen track plays at once
#define SEQ_GEN_MAX_EVENTS       32 // pulse + repeats of up to 4 chains


/////////////////////////////////////////////////////////////////////////////
// Prototypes
/////////////////////////////////////////////////////////////////////////////

extern s32 SEQ_GEN_Init(u32 mode);

// returns 1 if the track's memory holds Gen parameters; *gt gets them, or
// the defaults if not (return value 0)
extern s32 SEQ_GEN_TrackGet(u8 track, gen_track_t *gt);
extern s32 SEQ_GEN_TrackSet(u8 track, const gen_track_t *gt);

// the same for the cycles (defaults if there are none)
extern s32 SEQ_GEN_CyclesGet(u8 track, gen_cycles_t *c);
extern s32 SEQ_GEN_CyclesSet(u8 track, const gen_cycles_t *c);
// cycle slot that plays now
extern s32 SEQ_GEN_CycleCurrentGet(u8 track);

// random lanes (defaults with a seed per track if there are none)
extern s32 SEQ_GEN_RandomGet(u8 track, gen_random_t *r);
extern s32 SEQ_GEN_RandomSet(u8 track, const gen_random_t *r);
// lane step of a target that plays now (0..15)
extern s32 SEQ_GEN_RandomPosGet(u8 track, u8 target);

// CC tracks: knobs (defaults if there are none)
extern s32 SEQ_GEN_CcGet(u8 track, gen_cc_t *c);
extern s32 SEQ_GEN_CcSet(u8 track, const gen_cc_t *c);
// a knob was turned: sends its CC now (UI task)
extern s32 SEQ_GEN_CcTouch(u8 track, u8 knob);
// sends the preset knobs now
extern s32 SEQ_GEN_CcSendPresets(u8 track);

// FX tracks: notes held on the track's bus (0: none)
extern s32 SEQ_GEN_FxNotesGet(u8 track, u8 *notes, u8 max);
// FX pass-through (Pulses 0): a key on a T&A bus (velocity 0: released);
// reset forgets the held keys (on stop)
extern s32 SEQ_GEN_ThruKey(u8 bus, u8 note, u8 velocity);
extern s32 SEQ_GEN_ThruReset(void);

// per-step locks and retrigger steps (empty if there are none)
extern s32 SEQ_GEN_LocksGet(u8 track, gen_locks_t *l);
extern s32 SEQ_GEN_LocksSet(u8 track, const gen_locks_t *l);

// played step of a Gen track (0..steps-1), -1 if it hasn't played yet
extern s32 SEQ_GEN_PlayedStepGet(u8 track);
extern u32 SEQ_GEN_PulseCountGet(u8 track);
extern u32 SEQ_GEN_TickGet(u8 track);
extern s32 SEQ_GEN_RepeatsStop(u8 track);
extern s32 SEQ_GEN_Jump(u8 track, u32 seed);
extern s32 SEQ_GEN_CcStepGet(u8 track);
extern s32 SEQ_GEN_RepeatsActive(u8 track);

// called from SEQ_CORE_Tick() for tracks in SEQ_CORE_TRKMODE_Gen
extern s32 SEQ_GEN_Tick(u8 track, seq_core_trk_t *t, seq_cc_trk_t *tcc, u32 bpm_tick, u8 muted);


/////////////////////////////////////////////////////////////////////////////
// Export global variables
/////////////////////////////////////////////////////////////////////////////

#endif /* _SEQ_GEN_H */
