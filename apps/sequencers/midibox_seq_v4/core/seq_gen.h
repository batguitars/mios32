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
// 'G', 'C' and the cycles (gen_cycles_t, only bytes: used in place).
#define SEQ_GEN_STORAGE_MAGIC0   'G'
#define SEQ_GEN_STORAGE_MAGIC1   'N'
#define SEQ_GEN_CYCLES_OFFSET    128
#define SEQ_GEN_CYCLES_MAGIC1    'C'
#define SEQ_GEN_STORAGE_SIZE     (SEQ_GEN_CYCLES_OFFSET + 2 + sizeof(gen_cycles_t))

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

// played step of a Gen track (0..steps-1), -1 if it hasn't played yet
extern s32 SEQ_GEN_PlayedStepGet(u8 track);
extern u32 SEQ_GEN_PulseCountGet(u8 track);
extern u32 SEQ_GEN_TickGet(u8 track);
extern s32 SEQ_GEN_RepeatsStop(u8 track);
extern s32 SEQ_GEN_RepeatsActive(u8 track);

// called from SEQ_CORE_Tick() for tracks in SEQ_CORE_TRKMODE_Gen
extern s32 SEQ_GEN_Tick(u8 track, seq_core_trk_t *t, seq_cc_trk_t *tcc, u32 bpm_tick, u8 muted);


/////////////////////////////////////////////////////////////////////////////
// Export global variables
/////////////////////////////////////////////////////////////////////////////

#endif /* _SEQ_GEN_H */
