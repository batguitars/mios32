// $Id$
/*
 * Gen track page
 *
 * Eight views, SELECT switches to the next one. Hold SELECT: the GP LEDs
 * and the LCD show the views, GP buttons 1-8 jump to one.
 *
 * Hold ALL (or ALL toggled on) + GP button N: edit cycle slot N from any
 * view (again: back to the track's own values).
 *
 * BLM (16x4, BLM16x16+X track mode): rows of Gen tracks show their pulses
 * (green) and the playhead (red), and a pad toggles a pulse, on any page.
 * On this page in the Rhythm and Cycle view (and with ALL or SELECT held)
 * the pads act as the GP buttons; in the Cycle view or with ALL the rows
 * show the cycle slots (muted slots off) and the playing slot.
 *
 * Temp: hold LIVE on this page, edit, release LIVE: the Gen data of all Gen
 * tracks is restored ("Tmp." instead of "Trk."). SELECT while LIVE is held
 * keeps the changes. Not restored on tracks whose pattern changed.
 *
 * Rhythm: GP encoders 1-8 edit the rhythm parameters of all selected Gen
 *   tracks, GP encoder 9 selects what the GP buttons do with the 16 steps
 *   of the current step view: Pulse (toggle pulses; LEDs: pulses and
 *   playhead), Lock (select the step to edit; LEDs: steps with locks),
 *   Retrig (toggle retrigger steps) or Clear (remove the locks of a step).
 *   While a step is edited all views show and change its locked
 *   parameters ("StN" instead of "Trk."); the step view shows 'L' on steps
 *   with locks and 'R' on retrigger steps.
 *
 * Pitch: GP encoders 1-7 edit scale, root, transpose, harmony, the keyboard
 *   octave and the keyboard mode. GP buttons 1-12 are a one-octave keyboard:
 *   they add or remove notes of the pitch menu (mode "Menu"), or degrees of
 *   the user scale relative to the root (mode "Scale"). GP15/16 move the
 *   keyboard one octave down/up.
 *
 * Voice: GP encoders 1-5 edit style, poly/mono, voicing and the mono play
 *   direction. The right LCD shows the notes of the next pulses.
 *
 * Phrase: GP encoders 1-4 edit the phrase shape (4 cadences, 4 LFOs), its
 *   range in scale steps and its length in bars. The right LCD shows the
 *   offset over the phrase and the current position.
 *
 * Repeat: GP encoders 1-7 edit the note repeater: repeats (0-48, infinite),
 *   time, free time, velocity ramp, pace and choke/tail mode. GP button 16
 *   stops running repeats. The right LCD shows when the repeats play and
 *   their velocities.
 *
 * Groove: GP encoders 1-9 edit groove template, accent, groove length,
 *   micro timing and its subdivision, delay, probability and its phase. GP
 *   button 16 picks a new phase (other notes are silenced). The right LCD
 *   shows the velocity of the steps (0-9).
 *
 * Cycle: GP encoders 1-5: number of cycles, cycle edit slot (Off, 1 up to
 *   Cycles), what the GP buttons do with the slots: Edit (select the slot
 *   to edit), Mute, Clear or Copy (source, then destination), and the
 *   length (the track restarts after it: Off, 1/16 bar .. 64 bars; each
 *   restart is a loop). While a slot is edited all views show and change
 *   its parameters ("CyN" instead of "Trk."); outside of cycle edit,
 *   changes apply to all cycles relatively. Manual pulses, the user scale
 *   and the length are the same in all cycles.
 *
 * CLEAR: random start of the selected Gen tracks (the next step is a random
 *   one, the length counts from there, the repeats stop).
 *
 * CC tracks (type "Gen CC", GP6 again in the Track Mode page): the page
 *   shows the CC view only. GP encoders 2-15 are the 14 knobs, GP16 selects
 *   what they edit: Value (sent at once), CC number, random amount, phase,
 *   slew, Rate (rate and evolution of the lanes, steps and division of the
 *   step locks: GP2-GP5) or Step (the knob values locked to a step). GP
 *   buttons 2-15 toggle the preset flag of a knob (sent when the track
 *   starts), GP16 sends the presets now. LEDs: preset knobs. In the Step
 *   mode the GP buttons select the step instead (again: off; LEDs: steps
 *   with locks, playhead), the knobs set its values (below 0: no lock),
 *   CLEAR removes the locks of the step (no step selected: of all steps).
 *
 * FX tracks: the notes held on the track's bus (Track Mode page: Bus,
 *   Hold, Sort) replace the pitch menu; the pitch view shows them.
 *
 * Random: GP encoders 2-8 edit the lane (target), its amount (-100..100,
 *   the sign selects the behaviour, e.g. mono/poly), phase and slew, the
 *   evolution and rate of all lanes of the track, and the lock of the lane
 *   (its values stay: no evolution, no new values). GP buttons 1-14 select
 *   the lane, GP16 makes new lane values. LEDs: lanes in use, the selected
 *   one flashes. The right LCD shows the lane values (0-9).
 *
 * ==========================================================================
 *
 *  Copyright (C) 2026 batguitars
 *  Licensed for personal non-commercial use only.
 *  All other rights reserved.
 *
 * ==========================================================================
 */

/////////////////////////////////////////////////////////////////////////////
// Include files
/////////////////////////////////////////////////////////////////////////////

#include <mios32.h>
#include <string.h>
#include <seq_bpm.h>
#include "tasks.h"

#include "seq_lcd.h"
#include "seq_ui.h"

#include "seq_core.h"
#include "seq_cc.h"
#include "seq_gen.h"
#include "seq_par.h"
#include "seq_pattern.h"

#ifndef MBSEQV4P
/////////////////////////////////////////////////////////////////////////////
// Gen tracks are a V4+ (STM32F4) feature (see seq_gen.c). Without it: a page
// that says so, and hooks that do nothing.
/////////////////////////////////////////////////////////////////////////////
static s32 LCD_Handler(u8 high_prio)
{
  if( high_prio )
    return 0;
  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Gen tracks need a MIDIbox SEQ V4+       ");
  SEQ_LCD_PrintSpaces(40);
  SEQ_LCD_CursorSet(0, 1);
  SEQ_LCD_PrintString("(STM32F4 core: RAM and stack).          ");
  SEQ_LCD_PrintSpaces(40);
  return 0;
}

s32 SEQ_UI_GEN_Init(u32 mode)
{
  SEQ_UI_InstallLCDCallback(LCD_Handler);
  return 0;
}

s32 SEQ_UI_GEN_TempActive(void) { return 0; }
s32 SEQ_UI_GEN_TempButton(s32 depressed) { return -1; }
s32 SEQ_UI_GEN_BlmUpdate(void) { return 0; }
s32 SEQ_UI_GEN_BlmLeds(u8 track, u16 *green, u16 *red) { return 0; }
s32 SEQ_UI_GEN_BlmButton(u8 track, u8 pin, u8 depressed, u8 no_ui) { return -1; }
s32 SEQ_UI_GEN_ClearButton(s32 depressed) { return -1; }

#else /* MBSEQV4P */


/////////////////////////////////////////////////////////////////////////////
// Local definitions
/////////////////////////////////////////////////////////////////////////////

#define VIEW_RHYTHM        0
#define VIEW_PITCH         1
#define VIEW_VOICE         2
#define VIEW_PHRASE        3
#define VIEW_REPEAT        4
#define VIEW_GROOVE        5
#define VIEW_CYCLE         6
#define VIEW_RANDOM        7
#define NUM_VIEWS          8

// rhythm view
#define NUM_RHYTHM_ITEMS   9
#define ITEM_GXTY          0
#define ITEM_STEPS         1
#define ITEM_PULSES        2
#define ITEM_ROTATE        3
#define ITEM_DIVISION      4
#define ITEM_FREE_DIV      5
#define ITEM_VELOCITY      6
#define ITEM_SUSTAIN       7
#define ITEM_STEP_MODE     8

#define STEP_PULSE         0
#define STEP_LOCK          1
#define STEP_RETRIG        2
#define STEP_CLEAR         3
#define NUM_STEP_MODES     4

// pitch view (ITEM_GXTY is item 0 as well)
#define NUM_PITCH_ITEMS    7
#define ITEM_P_SCALE       1
#define ITEM_P_ROOT        2
#define ITEM_P_TRANSPOSE   3
#define ITEM_P_HARMONY     4
#define ITEM_P_OCTAVE      5
#define ITEM_P_KEYS        6

// voice view (ITEM_GXTY is item 0 as well)
#define NUM_VOICE_ITEMS    5
#define ITEM_V_STYLE       1
#define ITEM_V_MONO        2
#define ITEM_V_VOICING     3
#define ITEM_V_DIRECTION   4

// repeat view (ITEM_GXTY is item 0 as well)
#define NUM_REPEAT_ITEMS   7
#define ITEM_R_REPEATS     1
#define ITEM_R_TIME        2
#define ITEM_R_FREE_TIME   3
#define ITEM_R_RAMP        4
#define ITEM_R_PACE        5
#define ITEM_R_MODE        6

// phrase view (ITEM_GXTY is item 0 as well)
#define NUM_PHRASE_ITEMS   4
#define ITEM_PH_PHRASE     1
#define ITEM_PH_RANGE      2
#define ITEM_PH_BARS       3

// groove view (ITEM_GXTY is item 0 as well)
#define NUM_GROOVE_ITEMS   9
#define ITEM_G_GROOVE      1
#define ITEM_G_ACCENT      2
#define ITEM_G_BARS        3
#define ITEM_G_TIMING      4
#define ITEM_G_MULT        5
#define ITEM_G_DELAY       6
#define ITEM_G_PROB        7
#define ITEM_G_PHASE       8

// cycle view (ITEM_GXTY is item 0 as well)
#define NUM_CYCLE_ITEMS    5
#define ITEM_C_CYCLES      1
#define ITEM_C_EDIT        2
#define ITEM_C_ACTION      3
#define ITEM_C_LENGTH      4

// random view
#define NUM_RANDOM_ITEMS   8
#define ITEM_R_TARGET      1
#define ITEM_R_AMOUNT      2
#define ITEM_R_PHASE       3
#define ITEM_R_SLEW        4
#define ITEM_R_EVOLUTION   5
#define ITEM_R_RATE        6
#define ITEM_R_LOCK        7

// CC view: item 0 = track, 1..14 = knobs, 15 = mode
#define NUM_CC_ITEMS       16
#define ITEM_CC_MODE       15
#define CC_VALUE           0
#define CC_NUMBER          1
#define CC_AMOUNT          2
#define CC_PHASE           3
#define CC_SLEW            4
#define CC_RATE            5
#define CC_STEP            6
#define NUM_CC_MODES       7

#define ACTION_EDIT        0
#define ACTION_MUTE        1
#define ACTION_CLEAR       2
#define ACTION_COPY        3
#define NUM_ACTIONS        4

#define KEYS_MENU          0
#define KEYS_SCALE         1

// step view on the right LCD: one step every 2 characters
#define STEP_VIEW_X        46


/////////////////////////////////////////////////////////////////////////////
// Local variables
/////////////////////////////////////////////////////////////////////////////

static const char division_names[GEN_DIV_COUNT][5] = {
  " 1/1", " 1/2", " 1/4", " 1/8", "1/16", "1/32", "1/64",
  " 1/3", " 1/6", "1/12", "1/24", "1/48", "Free"
};

static const char key_names[12][3] = {
  "C ", "C#", "D ", "D#", "E ", "F ", "F#", "G ", "G#", "A ", "A#", "B "
};

static u8 view = VIEW_RHYTHM;
static u8 keyboard_octave = 5;   // MIDI octave: 5 = notes 60..71 (C-3 .. B-3)
static u8 keyboard_mode = KEYS_MENU;
static s8 harmony_moves;         // shown while the harmony encoder is turned
static s8 edit_cycle = -1;       // cycle slot edited, -1: changes go to all cycles
static u8 cycle_action = ACTION_EDIT;
static s8 copy_source = -1;      // ACTION_COPY: source slot chosen
static u8 random_target = GEN_R_PITCH; // lane shown in the random view
static u8 step_mode = STEP_PULSE; // what the GP buttons do in the rhythm view
static s8 edit_step = -1;        // step edited (locks), -1: none
static u8 cc_mode = CC_VALUE;    // what the knobs edit in the CC view
static s8 cc_step = -1;          // CC view, Step mode: step edited, -1: none
static u8 select_held;           // SELECT held: GP1-8 select the view
static u8 select_used;           // a view was selected while SELECT was held

// Temp (LIVE held): copy of the Gen data of all tracks, 14.5 KB: in the
// otherwise unused CCM of the STM32F4 (no DMA access needed); the emulator
// has plenty of RAM
#if defined(MIOS32_FAMILY_STM32F4xx)
# define TEMP_SECTION __attribute__ ((section (".bss_ccm")))
#else
# define TEMP_SECTION
#endif
static u8 TEMP_SECTION temp_buf[SEQ_CORE_NUM_TRACKS][SEQ_GEN_STORAGE_SIZE];
static u16 temp_tracks;          // tracks to restore on release
static seq_pattern_t temp_pattern[SEQ_CORE_NUM_GROUPS];
static u8 temp_held;

static const char view_names[NUM_VIEWS][6] = {
  "Rhy. ", "Pitch", "Voice", "Phr. ", "Rep. ", "Grv. ", "Cyc. ", "Rnd. "
};

static const char cc_mode_names[NUM_CC_MODES][6] = { "Value", " CC# ", "Rand.", "Phase", "Slew ", "Rate ", "Step " };

static const char step_mode_names[NUM_STEP_MODES][6] = { "Pulse", " Lock", "Retr.", "Clear" };

static const char action_names[NUM_ACTIONS][6] = { "Edit ", "Mute ", "Clear", "Copy " };


/////////////////////////////////////////////////////////////////////////////
// Helpers
/////////////////////////////////////////////////////////////////////////////
static u8 IsGenTrack(u8 track)
{
  return SEQ_CC_Get(track, SEQ_CC_MODE) == SEQ_CORE_TRKMODE_Gen;
}

static u8 GenKind(u8 track)
{
  gen_track_t gt;
  SEQ_GEN_TrackGet(track, &gt);
  return gt.kind;
}

// the visible track is a Gen CC track: the page shows the CC view
static u8 CcView(void)
{
  u8 visible_track = SEQ_UI_VisibleTrackGet();
  return IsGenTrack(visible_track) && GenKind(visible_track) == GEN_KIND_CC;
}

// number of cycles of the visible track
static u8 VisibleCycles(void)
{
  gen_cycles_t c;
  SEQ_GEN_CyclesGet(SEQ_UI_VisibleTrackGet(), &c);
  return c.num_cycles;
}

static u8 NumItems(void)
{
  if( CcView() ) return NUM_CC_ITEMS;
  if( view == VIEW_PITCH ) return NUM_PITCH_ITEMS;
  if( view == VIEW_VOICE ) return NUM_VOICE_ITEMS;
  if( view == VIEW_REPEAT ) return NUM_REPEAT_ITEMS;
  if( view == VIEW_PHRASE ) return NUM_PHRASE_ITEMS;
  if( view == VIEW_GROOVE ) return NUM_GROOVE_ITEMS;
  if( view == VIEW_CYCLE ) return NUM_CYCLE_ITEMS;
  if( view == VIEW_RANDOM ) return NUM_RANDOM_ITEMS;
  return NUM_RHYTHM_ITEMS;
}

static s32 IncValue(int value, int min, int max, s32 incrementer, u8 wrap)
{
  int range = max - min + 1;
  value += incrementer;
  if( wrap && range > 0 ) {
    value = min + (((value - min) % range) + range) % range;
  } else {
    if( value < min ) value = min;
    if( value > max ) value = max;
  }
  return value;
}

// applies a relative change of the selected item to one track
// returns 1 if the parameters have been changed
static s32 IncItem(gen_track_t *gt, u8 item, s32 incrementer)
{
  gen_track_t prev = *gt;

  if( view == VIEW_RHYTHM ) {
    switch( item ) {
    case ITEM_STEPS:
      gt->steps = IncValue(gt->steps, GEN_MIN_STEPS, GEN_MAX_STEPS, incrementer, 0);
      break;
    case ITEM_PULSES:
      gt->pulses = IncValue(gt->pulses, 0, gt->steps, incrementer, 0);
      break;
    case ITEM_ROTATE:
      gt->rotate = IncValue(gt->rotate, 0, gt->steps - 1, incrementer, 1);
      break;
    case ITEM_DIVISION:
      gt->division = IncValue(gt->division, 0, GEN_DIV_COUNT - 1, incrementer, 0);
      break;
    case ITEM_FREE_DIV:
      gt->free_div = IncValue(gt->free_div, GEN_FREE_DIV_MIN, GEN_FREE_DIV_MAX, incrementer, 0);
      break;
    case ITEM_VELOCITY:
      gt->velocity = IncValue(gt->velocity, 1, 127, incrementer, 0);
      break;
    case ITEM_SUSTAIN:
      gt->sustain = IncValue(gt->sustain, 0, GEN_SUSTAIN_MAX, incrementer, 0);
      break;
    default:
      return 0;
    }
  } else if( view == VIEW_GROOVE ) {
    switch( item ) {
    case ITEM_G_GROOVE:
      gt->groove = IncValue(gt->groove, 0, GEN_GROOVE_COUNT - 1, incrementer, 0);
      break;
    case ITEM_G_ACCENT:
      gt->accent = IncValue(gt->accent, -GEN_ACCENT_MAX, GEN_ACCENT_MAX, incrementer, 0);
      break;
    case ITEM_G_BARS:
      gt->groove_bars = IncValue(gt->groove_bars, 1, GEN_GROOVE_BARS_MAX, incrementer, 0);
      break;
    case ITEM_G_TIMING:
      gt->timing = IncValue(gt->timing, -GEN_TIMING_MAX, GEN_TIMING_MAX, incrementer, 0);
      break;
    case ITEM_G_MULT:
      gt->timing_mult = IncValue(gt->timing_mult, 0, GEN_TIMING_MULT_MAX, incrementer, 0);
      break;
    case ITEM_G_DELAY:
      gt->delay = IncValue(gt->delay, -GEN_DELAY_MAX, GEN_DELAY_MAX, incrementer, 0);
      break;
    case ITEM_G_PROB:
      gt->probability = IncValue(gt->probability, -GEN_PROB_MAX, GEN_PROB_MAX, incrementer, 0);
      break;
    case ITEM_G_PHASE:
      gt->prob_phase = IncValue(gt->prob_phase, 0, 255, incrementer, 1);
      break;
    default:
      return 0;
    }
  } else if( view == VIEW_PHRASE ) {
    switch( item ) {
    case ITEM_PH_PHRASE:
      gt->phrase = IncValue(gt->phrase, 0, GEN_PHRASE_COUNT - 1, incrementer, 0);
      break;
    case ITEM_PH_RANGE:
      gt->range = IncValue(gt->range, -GEN_RANGE_MAX, GEN_RANGE_MAX, incrementer, 0);
      break;
    case ITEM_PH_BARS:
      gt->phrase_bars = IncValue(gt->phrase_bars, 1, GEN_PHRASE_BARS_MAX, incrementer, 0);
      break;
    default:
      return 0;
    }
  } else if( view == VIEW_REPEAT ) {
    switch( item ) {
    case ITEM_R_REPEATS:
      gt->repeats = IncValue(gt->repeats, 0, GEN_REPEATS_INF, incrementer, 0);
      break;
    case ITEM_R_TIME:
      gt->rep_division = IncValue(gt->rep_division, 0, GEN_DIV_COUNT - 1, incrementer, 0);
      break;
    case ITEM_R_FREE_TIME:
      gt->rep_free_div = IncValue(gt->rep_free_div, GEN_FREE_DIV_MIN, GEN_FREE_DIV_MAX, incrementer, 0);
      break;
    case ITEM_R_RAMP:
      gt->ramp = IncValue(gt->ramp, -GEN_RAMP_MAX, GEN_RAMP_MAX, incrementer, 0);
      break;
    case ITEM_R_PACE:
      gt->pace = IncValue(gt->pace, -GEN_PACE_MAX, GEN_PACE_MAX, incrementer, 0);
      break;
    case ITEM_R_MODE:
      if( incrementer > 0 ) gt->flags |= GEN_FLAG_TAIL; else gt->flags &= ~GEN_FLAG_TAIL;
      break;
    default:
      return 0;
    }
  } else if( view == VIEW_VOICE ) {
    switch( item ) {
    case ITEM_V_STYLE:
      gt->style = IncValue(gt->style, 0, GEN_STYLE_COUNT - 1, incrementer, 0);
      break;
    case ITEM_V_MONO:
      if( incrementer > 0 ) gt->flags |= GEN_FLAG_MONO; else gt->flags &= ~GEN_FLAG_MONO;
      break;
    case ITEM_V_VOICING:
      gt->voicing = IncValue(gt->voicing, -GEN_VOICING_MAX, GEN_VOICING_MAX, incrementer, 0);
      break;
    case ITEM_V_DIRECTION:
      if( incrementer > 0 ) gt->flags |= GEN_FLAG_DOWN; else gt->flags &= ~GEN_FLAG_DOWN;
      break;
    default:
      return 0;
    }
  } else {
    switch( item ) {
    case ITEM_P_SCALE:
      gt->scale = IncValue(gt->scale, 0, GEN_SCALE_COUNT - 1, incrementer, 0);
      break;
    case ITEM_P_ROOT:
      gt->root = IncValue(gt->root, 0, 11, incrementer, 1);
      break;
    case ITEM_P_TRANSPOSE:
      gt->transpose = IncValue(gt->transpose, -GEN_TRANSPOSE_MAX, GEN_TRANSPOSE_MAX, incrementer, 0);
      break;
    case ITEM_P_HARMONY: {
      int i, n = (incrementer < 0) ? -incrementer : incrementer;
      for(i=0; i<n; ++i)
	gen_harmony(gt, incrementer);
    } break;
    default:
      return 0;
    }
  }

  gen_track_sanitize(gt);
  return !gen_track_equal(&prev, gt);
}

// parameters shown for a track: those of the edited cycle, if any
static void ShownTrackGet(u8 track, gen_track_t *gt)
{
  SEQ_GEN_TrackGet(track, gt);
  if( edit_step >= 0 ) {
    gen_locks_t l;
    gen_track_t base = *gt;
    SEQ_GEN_LocksGet(track, &l);
    gen_lock_apply(&base, &l, (u8)edit_step, gt);
  } else if( edit_cycle >= 0 ) {
    gen_cycles_t c;
    gen_track_t base = *gt;
    SEQ_GEN_CyclesGet(track, &c);
    gen_cycle_apply(&base, &c, (u8)edit_cycle, gt);
  }
}

// manual pulses are the same in all cycles and steps: toggled on the shown
// parameters, stored in the track
static void TogglePulse(u8 track, const gen_track_t *shown, u8 step)
{
  gen_track_t gt = *shown, base;
  gen_toggle_step(&gt, step);
  SEQ_GEN_TrackGet(track, &base);
  base.add_mask = gt.add_mask;
  base.del_mask = gt.del_mask;
  SEQ_GEN_TrackSet(track, &base);
}

// what a BLM row shows: the visible track as on the page (edited slot or
// step), the others with the cycle playing now
static void BlmTrackGet(u8 track, gen_track_t *gt)
{
  if( ui_page == SEQ_UI_PAGE_GEN && track == SEQ_UI_VisibleTrackGet() ) {
    ShownTrackGet(track, gt);
    return;
  }
  SEQ_GEN_TrackGet(track, gt);
  if( SEQ_BPM_IsRunning() ) {
    gen_cycles_t c;
    SEQ_GEN_CyclesGet(track, &c);
    if( c.num_cycles > 1 ) {
      gen_track_t base = *gt;
      gen_cycle_apply(&base, &c, (u8)SEQ_GEN_CycleCurrentGet(track), gt);
    }
  }
}

// applies an edit function to a Gen track: in step edit to the locks of the
// edited step, in cycle edit to the parameters of the edited slot (stored
// as overrides), else to the track (its cycle overrides and step locks
// follow relatively). Returns 1 if something changed.
typedef s32 (*edit_fn_t)(gen_track_t *gt, s32 arg);

static s32 EditTrack(u8 track, edit_fn_t fn, s32 arg)
{
  gen_track_t base;
  gen_cycles_t c;
  SEQ_GEN_TrackGet(track, &base);

  if( edit_step >= 0 ) {
    gen_locks_t l;
    gen_track_t before, after;
    SEQ_GEN_LocksGet(track, &l);
    gen_lock_apply(&base, &l, (u8)edit_step, &before);
    after = before;
    if( !fn(&after, arg) )
      return 0;
    s32 status = gen_lock_store(&l, (u8)edit_step, &base, &before, &after);
    if( status == -2 )
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Step lock:", "not for this value");
    else if( status < 0 )
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Step locks:", "memory full!");
    SEQ_GEN_LocksSet(track, &l);
    return status == -2 ? 0 : 1;
  }

  SEQ_GEN_CyclesGet(track, &c);
  if( edit_cycle >= 0 ) {
    gen_track_t before, after;
    gen_cycle_apply(&base, &c, (u8)edit_cycle, &before);
    after = before;
    if( !fn(&after, arg) )
      return 0;
    if( gen_cycle_store(&c, (u8)edit_cycle, &base, &before, &after) < 0 )
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Cycle edits:", "memory full!");
    SEQ_GEN_CyclesSet(track, &c);
  } else {
    gen_track_t before = base;
    gen_locks_t l;
    if( !fn(&base, arg) )
      return 0;
    gen_cycles_follow(&c, &before, &base);
    SEQ_GEN_LocksGet(track, &l);
    gen_locks_follow(&l, &before, &base);
    SEQ_GEN_TrackSet(track, &base);
    SEQ_GEN_CyclesSet(track, &c);
    if( l.count )
      SEQ_GEN_LocksSet(track, &l);
  }
  return 1;
}

static s32 IncSelectedItem(gen_track_t *gt, s32 incrementer)
{
  return IncItem(gt, ui_selected_item, incrementer);
}

static s32 ToggleNote(gen_track_t *gt, s32 note)
{
  if( gen_pitch_toggle(gt, (u8)note) )
    return 1;
  SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Pitch menu:", (gt->num_pitches <= 1) ? "1 note min." : "8 notes max.");
  return 0;
}

// first step of the current step view, if it is within the track
static u16 ViewOffset(void)
{
  return 16 * ui_selected_step_view;
}

// pitch view: bit n = key n of the keyboard is set
static u16 KeyboardBits(const gen_track_t *gt)
{
  u16 bits = 0;
  int i;
  if( keyboard_mode == KEYS_SCALE ) {
    for(i=0; i<12; ++i)
      if( gt->user_scale & (1 << i) )
	bits |= 1 << i;
  } else {
    for(i=0; i<12; ++i) {
      int note = 12*keyboard_octave + i;
      if( note <= 127 && gen_pitch_in_menu(gt, (u8)note) )
	bits |= 1 << i;
    }
  }
  return bits;
}


/////////////////////////////////////////////////////////////////////////////
// Local LED handler function
/////////////////////////////////////////////////////////////////////////////
static s32 LED_Handler(u16 *gp_leds)
{
  u8 visible_track = SEQ_UI_VisibleTrackGet();
  if( !IsGenTrack(visible_track) ) {
    *gp_leds = 0;
    return 0;
  }

  if( CcView() ) {
    u16 leds = 0;
    if( cc_mode == CC_STEP ) {
      // steps with locks, the edited one flashes, the playhead inverted
      gen_track_t gt;
      gen_locks_t l;
      SEQ_GEN_TrackGet(visible_track, &gt);
      SEQ_GEN_LocksGet(visible_track, &l);
      u16 offset = ViewOffset();
      int i;
      for(i=0; i<16; ++i)
	if( offset + i < gt.steps && l.kind == GEN_LOCKS_CC && gen_lock_count(&l, (u8)(offset + i)) )
	  leds |= 1 << i;
      if( cc_step >= offset && cc_step < offset + 16 && ui_cursor_flash )
	leds ^= 1 << (cc_step - offset);
      s32 played = SEQ_GEN_CcStepGet(visible_track);
      if( played >= offset && played < offset + 16 )
	leds ^= 1 << (played - offset);
      *gp_leds = leds;
      return 0;
    }
    // preset knobs
    gen_cc_t c;
    SEQ_GEN_CcGet(visible_track, &c);
    int k;
    for(k=0; k<GEN_CC_KNOBS; ++k)
      if( c.knob[k].flags & GEN_CC_PRESET )
	leds |= 1 << (k + 1);
    *gp_leds = leds;
    return 0;
  }

  if( select_held ) {
    // the views, the current one flashes
    *gp_leds = (1 << NUM_VIEWS) - 1;
    if( ui_cursor_flash )
      *gp_leds &= ~(1 << view);
    return 0;
  }

  if( seq_ui_button_state.CHANGE_ALL_STEPS ) {
    // ALL: the cycle slots, the edited one flashes
    gen_cycles_t c;
    SEQ_GEN_CyclesGet(visible_track, &c);
    u16 leds = (c.num_cycles >= 16) ? 0xffff : ((1 << c.num_cycles) - 1);
    if( edit_cycle >= 0 && ui_cursor_flash )
      leds &= ~(1 << edit_cycle);
    *gp_leds = leds;
    return 0;
  }

  gen_track_t gt;
  ShownTrackGet(visible_track, &gt);

  if( view == VIEW_PITCH ) {
    *gp_leds = KeyboardBits(&gt);
    return 0;
  }
  if( view == VIEW_VOICE || view == VIEW_PHRASE || view == VIEW_GROOVE ) {
    *gp_leds = 0;
    return 0;
  }
  if( view == VIEW_RANDOM ) {
    // lanes in use, the selected one flashes
    gen_random_t r;
    SEQ_GEN_RandomGet(visible_track, &r);
    u16 leds = 0;
    int i;
    for(i=0; i<GEN_R_COUNT; ++i)
      if( gen_random_amount(&r, i) )
	leds |= 1 << i;
    if( ui_cursor_flash )
      leds ^= 1 << random_target;
    *gp_leds = leds;
    return 0;
  }
  if( view == VIEW_CYCLE ) {
    // active slots, playing slot inverted, edited slot flashes
    gen_cycles_t c;
    SEQ_GEN_CyclesGet(visible_track, &c);
    u16 leds = (u16)((1 << c.num_cycles) - 1);
    if( SEQ_BPM_IsRunning() )
      leds ^= 1 << SEQ_GEN_CycleCurrentGet(visible_track);
    if( edit_cycle >= 0 && ui_cursor_flash )
      leds ^= 1 << edit_cycle;
    *gp_leds = leds;
    return 0;
  }
  if( view == VIEW_REPEAT ) {
    // GP16: lit while repeats are running
    *gp_leds = SEQ_GEN_RepeatsActive(visible_track) ? 0x8000 : 0;
    return 0;
  }

  u16 offset = ViewOffset();
  u16 leds = 0;
  int i;
  gen_locks_t l;
  SEQ_GEN_LocksGet(visible_track, &l);
  for(i=0; i<16; ++i) {
    u16 step = offset + i;
    if( step >= gt.steps )
      continue;
    u8 on;
    if( step_mode == STEP_RETRIG )
      on = gen_retrig(&l, (u8)step);
    else if( step_mode != STEP_PULSE )
      on = gen_lock_count(&l, (u8)step) > 0;
    else
      on = gen_is_pulse(&gt, (u8)step);
    if( on )
      leds |= (1 << i);
  }
  if( edit_step >= offset && edit_step < offset + 16 && ui_cursor_flash )
    leds ^= 1 << (edit_step - offset);

  // playhead: invert its LED
  s32 played = SEQ_GEN_PlayedStepGet(visible_track);
  if( SEQ_BPM_IsRunning() && played >= offset && played < offset + 16 )
    leds ^= (1 << (played - offset));

  *gp_leds = leds;
  return 0; // no error
}


/////////////////////////////////////////////////////////////////////////////
// CC view
/////////////////////////////////////////////////////////////////////////////
static u8 Flash(u8 item);
static void PrintGxTyItem(void);

// CC view, Step mode: the knob value locked to the edited step of all
// selected Gen CC tracks; below 0 removes the lock
static s32 CcLockEncoder(u8 knob, s32 incrementer)
{
  if( cc_step < 0 ) {
    SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Step locks:", "select a step (GP)");
    return 0;
  }
  u8 changed = 0;
  u8 track;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) || GenKind(track) != GEN_KIND_CC )
      continue;
    gen_cc_t c;
    gen_locks_t l;
    int value;
    SEQ_GEN_CcGet(track, &c);
    SEQ_GEN_LocksGet(track, &l);
    // not locked yet: from the knob's own value
    if( !gen_cc_lock_get(&l, (u8)cc_step, knob, &value) )
      value = c.knob[knob].value + incrementer;
    else
      value += incrementer;
    if( value < 0 ) {
      gen_cc_lock_unset(&l, (u8)cc_step, knob);
    } else {
      s32 status = gen_cc_lock_set(&l, (u8)cc_step, knob, value > 127 ? 127 : value);
      if( status == -3 ) {
	SEQ_UI_Msg(SEQ_UI_MSG_USER, 1500, "Note step locks: CLEAR", "with no step clears");
	continue;
      }
      if( status < 0 ) {
	SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Step locks:", "memory full!");
	continue;
      }
    }
    SEQ_GEN_LocksSet(track, &l);
    SEQ_GEN_CcSet(track, &c); // the knobs play from now on (also if never edited)
    SEQ_GEN_CcTouch(track, knob); // live
    changed = 1;
  }
  return changed;
}

static s32 CcEncoder(s32 incrementer)
{
  if( ui_selected_item == ITEM_CC_MODE ) {
    cc_mode = IncValue(cc_mode, 0, NUM_CC_MODES - 1, incrementer, 0);
    return 1;
  }
  u8 knob = ui_selected_item - 1;
  if( knob >= GEN_CC_KNOBS )
    return 0;
  if( cc_mode == CC_STEP )
    return CcLockEncoder(knob, incrementer);

  // all selected Gen CC tracks
  u8 changed = 0;
  u8 track;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) || GenKind(track) != GEN_KIND_CC )
      continue;
    gen_cc_t c;
    SEQ_GEN_CcGet(track, &c);
    gen_cc_knob_t *n = &c.knob[knob];
    switch( cc_mode ) {
    case CC_VALUE:  n->value = IncValue(n->value, 0, 127, incrementer, 0); break;
    case CC_NUMBER: n->cc = IncValue(n->cc, 0, 127, incrementer, 0); break;
    case CC_AMOUNT:
      n->lane.amount = (u8)(s8)IncValue((s8)n->lane.amount, -GEN_RANDOM_AMOUNT_MAX, GEN_RANDOM_AMOUNT_MAX, incrementer, 0);
      break;
    case CC_PHASE:  n->lane.phase = IncValue(n->lane.phase, 0, GEN_LANE_STEPS - 1, incrementer, 1); break;
    case CC_SLEW:   n->lane.slew = IncValue(n->lane.slew, 0, 100, incrementer, 0); break;
    default: // CC_RATE: knob 1 = rate, knob 2 = evolution, knobs 3/4 =
	     // steps and division of the step locks
      if( knob == 0 )
	c.rate = IncValue(c.rate, 0, GEN_DIV_FREE - 1, incrementer, 0);
      else if( knob == 1 )
	c.evolution = IncValue(c.evolution, 0, 100, incrementer, 0);
      else if( knob == 2 || knob == 3 ) {
	gen_track_t gt;
	SEQ_GEN_TrackGet(track, &gt);
	if( knob == 2 )
	  gt.steps = IncValue(gt.steps, GEN_MIN_STEPS, GEN_MAX_STEPS, incrementer, 0);
	else
	  gt.division = IncValue(gt.division, 0, GEN_DIV_FREE - 1, incrementer, 0);
	gen_track_sanitize(&gt);
	SEQ_GEN_TrackSet(track, &gt);
	changed = 1;
	continue;
      } else
	continue;
    }
    SEQ_GEN_CcSet(track, &c);
    if( cc_mode == CC_VALUE || cc_mode == CC_NUMBER )
      SEQ_GEN_CcTouch(track, knob); // live
    changed = 1;
  }
  return changed;
}

static s32 CcButton(u8 button)
{
  u8 track;
  if( cc_mode == CC_STEP ) {
    // select the step whose knob values are edited, again: off
    gen_track_t gt;
    SEQ_GEN_TrackGet(SEQ_UI_VisibleTrackGet(), &gt);
    u16 step = ViewOffset() + button;
    if( step >= gt.steps )
      return 0;
    cc_step = (cc_step == step) ? -1 : (s8)step;
    return 1;
  }
  if( button == 15 ) { // GP16: send the presets now
    for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track)
      if( SEQ_UI_IsSelectedTrack(track) && IsGenTrack(track) && GenKind(track) == GEN_KIND_CC )
	SEQ_GEN_CcSendPresets(track);
    SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "CC presets", "sent");
    return 1;
  }
  if( button < 1 || button > GEN_CC_KNOBS )
    return 0;
  u8 knob = button - 1;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) || GenKind(track) != GEN_KIND_CC )
      continue;
    gen_cc_t c;
    SEQ_GEN_CcGet(track, &c);
    c.knob[knob].flags ^= GEN_CC_PRESET;
    SEQ_GEN_CcSet(track, &c);
  }
  return 1;
}

static void LCD_Cc(u8 visible_track)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk.  #70  #71  #72  #73  #74  #75  #76  #77  #78  #79  #80  #81  #82  #83 Mode
  // G1T1   64  *64  100    0   64   64   64   64   64   64   64   64   64   64 Value
  // Step mode: "St5 " instead of "Trk.", the values locked to the step
  // ("--": the knob's own value)
  int k;
  gen_cc_t c;
  gen_track_t gt;
  gen_locks_t l;
  SEQ_GEN_CcGet(visible_track, &c);
  SEQ_GEN_TrackGet(visible_track, &gt);
  SEQ_GEN_LocksGet(visible_track, &l);

  SEQ_LCD_CursorSet(0, 0);
  if( cc_mode == CC_STEP && cc_step >= 0 )
    SEQ_LCD_PrintFormattedString("St%-2d ", cc_step + 1);
  else
    SEQ_LCD_PrintString("Trk. ");
  if( cc_mode == CC_RATE ) {
    SEQ_LCD_PrintString("Rate Evo. Stps Div.");
    SEQ_LCD_PrintSpaces(51);
  } else {
    for(k=0; k<GEN_CC_KNOBS; ++k)
      SEQ_LCD_PrintFormattedString(" #%-3d", c.knob[k].cc);
  }
  SEQ_LCD_PrintString("Mode ");

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();
  for(k=0; k<GEN_CC_KNOBS; ++k) {
    const gen_cc_knob_t *n = &c.knob[k];
    if( Flash(k + 1) ) {
      SEQ_LCD_PrintSpaces(5);
      continue;
    }
    char p = (n->flags & GEN_CC_PRESET) ? '*' : ' ';
    switch( cc_mode ) {
    case CC_VALUE:  SEQ_LCD_PrintFormattedString(" %c%3d", p, n->value); break;
    case CC_NUMBER: SEQ_LCD_PrintFormattedString(" %c%3d", p, n->cc); break;
    case CC_AMOUNT:
      if( (s8)n->lane.amount == 0 )
	SEQ_LCD_PrintString("  off");
      else
	SEQ_LCD_PrintFormattedString(" %+4d", (s8)n->lane.amount);
      break;
    case CC_PHASE:  SEQ_LCD_PrintFormattedString("  %3d", n->lane.phase); break;
    case CC_SLEW:   SEQ_LCD_PrintFormattedString(" %3d%%", n->lane.slew); break;
    case CC_STEP: {
      int value;
      if( cc_step >= 0 && gen_cc_lock_get(&l, (u8)cc_step, k, &value) )
	SEQ_LCD_PrintFormattedString(" %c%3d", p, value);
      else
	SEQ_LCD_PrintFormattedString(" %c --", p);
    } break;
    default:
      if( k == 0 )
	SEQ_LCD_PrintFormattedString(" %s", division_names[c.rate < GEN_DIV_COUNT ? c.rate : 0]);
      else if( k == 1 )
	SEQ_LCD_PrintFormattedString(" %3d%%", c.evolution);
      else if( k == 2 )
	SEQ_LCD_PrintFormattedString("  %2d ", gt.steps);
      else if( k == 3 )
	SEQ_LCD_PrintFormattedString("%s ", division_names[gt.division < GEN_DIV_COUNT ? gt.division : 0]);
      else
	SEQ_LCD_PrintSpaces(5);
    }
  }
  if( Flash(ITEM_CC_MODE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString(cc_mode_names[cc_mode]);
}


/////////////////////////////////////////////////////////////////////////////
// Local encoder callback function
// Should return:
//   1 if value has been changed
//   0 if value hasn't been changed
//  -1 if invalid or unsupported encoder
/////////////////////////////////////////////////////////////////////////////
static s32 Encoder_Handler(seq_ui_encoder_t encoder, s32 incrementer)
{
  if( encoder < NumItems() ) {
    ui_selected_item = encoder; // GP encoders match the item numbers
  } else if( encoder != SEQ_UI_ENCODER_Datawheel ) {
    return -1; // not mapped
  }

  if( ui_selected_item == ITEM_GXTY )
    return SEQ_UI_GxTyInc(incrementer);

  if( CcView() )
    return CcEncoder(incrementer);

  // UI settings of the pitch view
  if( view == VIEW_PITCH && ui_selected_item == ITEM_P_OCTAVE ) {
    keyboard_octave = IncValue(keyboard_octave, 0, 10, incrementer, 0);
    return 1;
  }
  if( view == VIEW_PITCH && ui_selected_item == ITEM_P_KEYS ) {
    keyboard_mode = (incrementer > 0) ? KEYS_SCALE : KEYS_MENU;
    return 1;
  }

  u8 changed = 0;
  u8 track;

  // cycle view
  if( view == VIEW_CYCLE ) {
    switch( ui_selected_item ) {
    case ITEM_C_CYCLES:
      for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
	if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
	  continue;
	gen_cycles_t c;
	SEQ_GEN_CyclesGet(track, &c);
	u8 num = IncValue(c.num_cycles, 1, GEN_MAX_CYCLES, incrementer, 0);
	if( num != c.num_cycles ) {
	  c.num_cycles = num;
	  SEQ_GEN_CyclesSet(track, &c);
	  changed = 1;
	}
      }
      // the edited slot or copy source doesn't play anymore: edit off
      if( edit_cycle >= VisibleCycles() )
	edit_cycle = -1;
      if( copy_source >= VisibleCycles() )
	copy_source = -1;
      return changed;
    case ITEM_C_EDIT:
      // the slots that play on the visible track
      edit_cycle = IncValue(edit_cycle, -1, VisibleCycles() - 1, incrementer, 0);
      edit_step = -1; // one edit mode at a time
      return 1;
    case ITEM_C_ACTION:
      cycle_action = IncValue(cycle_action, 0, NUM_ACTIONS - 1, incrementer, 0);
      copy_source = -1;
      return 1;
    case ITEM_C_LENGTH:
      // the same in all cycles and steps: stored in the track
      for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
	if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
	  continue;
	gen_track_t gt;
	SEQ_GEN_TrackGet(track, &gt);
	u8 length = IncValue(gt.length, GEN_LENGTH_OFF, GEN_LENGTH_MAX, incrementer, 0);
	if( length != gt.length ) {
	  gt.length = length;
	  SEQ_GEN_TrackSet(track, &gt);
	  changed = 1;
	}
      }
      return changed;
    }
    return 0;
  }

  // rhythm view: what the GP buttons do
  if( view == VIEW_RHYTHM && ui_selected_item == ITEM_STEP_MODE ) {
    step_mode = IncValue(step_mode, 0, NUM_STEP_MODES - 1, incrementer, 0);
    return 1;
  }

  // random view: lane selection, lane and track settings of all selected tracks
  if( view == VIEW_RANDOM ) {
    if( ui_selected_item == ITEM_R_TARGET ) {
      random_target = IncValue(random_target, 0, GEN_R_COUNT - 1, incrementer, 0);
      return 1;
    }
    for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
      if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
	continue;
      gen_random_t r;
      SEQ_GEN_RandomGet(track, &r);
      gen_lane_t *l = &r.lane[random_target];
      switch( ui_selected_item ) {
      case ITEM_R_AMOUNT:
	gen_random_set_amount(&r, random_target,
			      IncValue(gen_random_amount(&r, random_target), -GEN_RANDOM_AMOUNT_MAX, GEN_RANDOM_AMOUNT_MAX, incrementer, 0));
	break;
      case ITEM_R_PHASE:
	l->phase = IncValue(l->phase, 0, GEN_LANE_STEPS - 1, incrementer, 1);
	break;
      case ITEM_R_SLEW:
	l->slew = IncValue(l->slew, 0, 100, incrementer, 0);
	break;
      case ITEM_R_EVOLUTION:
	r.evolution = IncValue(r.evolution, 0, 100, incrementer, 0);
	break;
      case ITEM_R_RATE:
	r.rate = IncValue(r.rate, 0, GEN_DIV_FREE - 1, incrementer, 0);
	break;
      case ITEM_R_LOCK:
	gen_random_set_lock(&r, random_target, incrementer > 0);
	break;
      default:
	continue;
      }
      SEQ_GEN_RandomSet(track, &r);
      changed = 1;
    }
    return changed;
  }

  // relative change on all selected Gen tracks (or their edited cycle)
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
      continue;
    if( EditTrack(track, IncSelectedItem, incrementer) )
      changed = 1;
  }

  if( view == VIEW_PITCH && ui_selected_item == ITEM_P_HARMONY )
    harmony_moves = IncValue(harmony_moves, -99, 99, incrementer, 0);

  return changed;
}


/////////////////////////////////////////////////////////////////////////////
// Local button callback function
// Should return:
//   1 if value has been changed
//   0 if value hasn't been changed
//  -1 if invalid or unsupported button
/////////////////////////////////////////////////////////////////////////////
static s32 KeyboardButton(u8 visible_track, u8 key)
{
  if( key == 14 ) { // GP15: octave down
    if( keyboard_octave > 0 ) --keyboard_octave;
    return 1;
  }
  if( key == 15 ) { // GP16: octave up
    if( keyboard_octave < 10 ) ++keyboard_octave;
    return 1;
  }
  if( key >= 12 )
    return 0;

  if( keyboard_mode == KEYS_SCALE ) {
    // the user scale is the same in all cycles
    gen_track_t gt;
    SEQ_GEN_TrackGet(visible_track, &gt);
    if( key == 0 )
      return 0; // the root is always in the scale
    gt.user_scale ^= 1 << key;
    if( gt.scale != GEN_SCALE_USER )
      gt.scale = GEN_SCALE_USER; // editing it selects it
    SEQ_GEN_TrackSet(visible_track, &gt);
    return 1;
  }

  int note = 12*keyboard_octave + key;
  if( note > 127 )
    return 0;
  return EditTrack(visible_track, ToggleNote, note);
}

// a new probability phase (arg: a random value), differs from the old one
static s32 NewProbPhase(gen_track_t *gt, s32 arg)
{
  u8 phase = (u8)arg;
  if( phase == gt->prob_phase )
    ++phase;
  gt->prob_phase = phase;
  return 1;
}

static s32 CycleButton(u8 slot)
{
  u8 track;
  char buffer[21];

  // only the slots that play on the visible track (like ALL + GP)
  if( slot >= VisibleCycles() )
    return 0;

  switch( cycle_action ) {
  case ACTION_EDIT:
    edit_cycle = (edit_cycle == slot) ? -1 : (s8)slot;
    edit_step = -1; // one edit mode at a time
    return 1;

  case ACTION_COPY:
    if( copy_source < 0 ) {
      copy_source = slot;
      sprintf(buffer, "Copy cycle %d to...", slot + 1);
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1500, buffer, "press destination");
      return 1;
    }
    // no break
  default:
    for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
      if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
	continue;
      gen_cycles_t c;
      SEQ_GEN_CyclesGet(track, &c);
      if( slot >= c.num_cycles ||
	  (cycle_action == ACTION_COPY && copy_source >= c.num_cycles) )
	continue; // fewer cycles on this track
      if( cycle_action == ACTION_MUTE )
	gen_cycle_mute(&c, slot, !gen_cycle_muted(&c, slot));
      else if( cycle_action == ACTION_CLEAR )
	gen_cycle_clear(&c, slot);
      else if( gen_cycle_copy(&c, (u8)copy_source, slot) < 0 )
	SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Cycle edits:", "memory full!");
      SEQ_GEN_CyclesSet(track, &c);
    }
    if( cycle_action == ACTION_COPY ) {
      sprintf(buffer, "Cycle %d copied", copy_source + 1);
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, buffer, "");
      copy_source = -1;
    }
    return 1;
  }
}

static s32 Button_Handler(seq_ui_button_t button, s32 depressed)
{
  // SELECT: next view when released without a GP button; held: GP1-8
  // select the view. While LIVE is held (Temp): keep the changes.
  if( button == SEQ_UI_BUTTON_Select && temp_held ) {
    // also in the CC view
    if( !depressed ) {
      temp_tracks = 0;
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Temp:", "changes kept");
    } else {
      select_held = 0; // SELECT held before LIVE: the hold ends as well
    }
    return 1;
  }
  // the release always ends the hold, also when the visible track has
  // become a CC track meanwhile (CC view: no next view then)
  if( button == SEQ_UI_BUTTON_Select && depressed && select_held ) {
    select_held = 0;
    if( !select_used && !CcView() ) {
      view = (view + 1) % NUM_VIEWS;
      if( ui_selected_item >= NumItems() )
	ui_selected_item = 0;
      harmony_moves = 0;
    }
    return 1;
  }
  if( button == SEQ_UI_BUTTON_Select && !CcView() ) {
    if( !depressed ) {
      select_held = 1;
      select_used = 0;
    }
    return 1;
  }

  if( depressed ) return 0; // ignore when button depressed

  if( button <= SEQ_UI_BUTTON_GP16 ) {
    u8 visible_track = SEQ_UI_VisibleTrackGet();
    if( !IsGenTrack(visible_track) )
      return 0;

    if( CcView() )
      return CcButton((u8)button);

    if( select_held ) {
      // jump to a view
      if( (int)button < NUM_VIEWS ) {
	view = (u8)button;
	if( ui_selected_item >= NumItems() )
	  ui_selected_item = 0;
	harmony_moves = 0;
	select_used = 1;
      }
      return 1;
    }

    if( seq_ui_button_state.CHANGE_ALL_STEPS ) {
      // ALL + GP button: edit a cycle slot from any view
      gen_cycles_t c;
      SEQ_GEN_CyclesGet(visible_track, &c);
      if( (int)button >= c.num_cycles )
	return 0;
      edit_cycle = (edit_cycle == (s8)button) ? -1 : (s8)button;
      edit_step = -1; // one edit mode at a time
      char buffer[20];
      if( edit_cycle >= 0 )
	sprintf(buffer, "Cycle %d: edit", edit_cycle + 1);
      else
	sprintf(buffer, "Cycle edit off");
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "", buffer);
      return 1;
    }
    if( view == VIEW_PITCH )
      return KeyboardButton(visible_track, (u8)button);
    if( view == VIEW_GROOVE ) {
      if( button != SEQ_UI_BUTTON_GP16 )
	return 0;
      // a new probability phase for all selected Gen tracks (or their
      // edited cycle)
      u8 track;
      for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
	if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
	  continue;
	u32 seed = MIOS32_TIMESTAMP_Get() * 2654435761u ^ (track * 0x9e37u);
	EditTrack(track, NewProbPhase, (s32)(seed >> 24));
      }
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Probability:", "new phase");
      return 1;
    }
    if( view == VIEW_VOICE || view == VIEW_PHRASE )
      return 0;
    if( view == VIEW_CYCLE )
      return CycleButton((u8)button);
    if( view == VIEW_RANDOM ) {
      if( (int)button < (int)GEN_R_COUNT ) {
	random_target = (u8)button;
	return 1;
      }
      if( button != SEQ_UI_BUTTON_GP16 )
	return 0;
      // new lane values for all selected Gen tracks
      u8 track;
      for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
	if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
	  continue;
	gen_random_t r;
	SEQ_GEN_RandomGet(track, &r);
	u16 seed = (u16)(MIOS32_TIMESTAMP_Get() ^ (SEQ_BPM_TickGet() << 4) ^ (track * 0x3d1));
	gen_random_reseed(&r, seed);
	SEQ_GEN_RandomSet(track, &r);
      }
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Random lanes:", "new values");
      return 1;
    }
    if( view == VIEW_REPEAT ) {
      if( button != SEQ_UI_BUTTON_GP16 )
	return 0;
      // stop the repeats of all selected Gen tracks
      u8 track;
      for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track)
	if( SEQ_UI_IsSelectedTrack(track) && IsGenTrack(track) )
	  SEQ_GEN_RepeatsStop(track);
      return 1;
    }

    // toggle the pulse on this step of the visible track
    gen_track_t gt;
    ShownTrackGet(visible_track, &gt);
    u16 step = ViewOffset() + (u16)button;
    if( step >= gt.steps )
      return 0; // beyond the last step

    if( step_mode != STEP_PULSE ) {
      gen_locks_t l;
      switch( step_mode ) {
      case STEP_LOCK:
	edit_step = (edit_step == step) ? -1 : (s8)step;
	edit_cycle = -1; // one edit mode at a time
	return 1;
      case STEP_RETRIG:
	SEQ_GEN_LocksGet(visible_track, &l);
	gen_retrig_set(&l, (u8)step, !gen_retrig(&l, (u8)step));
	SEQ_GEN_LocksSet(visible_track, &l);
	return 1;
      default: // STEP_CLEAR
	SEQ_GEN_LocksGet(visible_track, &l);
	gen_lock_clear(&l, (u8)step);
	SEQ_GEN_LocksSet(visible_track, &l);
	return 1;
      }
    }

    TogglePulse(visible_track, &gt, (u8)step);
    return 1;
  }

  switch( button ) {
    case SEQ_UI_BUTTON_Select:
      // CC view: SELECT switches the knob mode (other views: above)
      cc_mode = (cc_mode + 1) % NUM_CC_MODES;
      return 1;

    case SEQ_UI_BUTTON_Right:
      if( ++ui_selected_item >= NumItems() )
	ui_selected_item = 0;
      return 1; // value always changed

    case SEQ_UI_BUTTON_Left:
      if( ui_selected_item == 0 )
	ui_selected_item = NumItems()-1;
      else
	--ui_selected_item;
      return 1; // value always changed

    case SEQ_UI_BUTTON_Up:
      return Encoder_Handler(SEQ_UI_ENCODER_Datawheel, 1);

    case SEQ_UI_BUTTON_Down:
      return Encoder_Handler(SEQ_UI_ENCODER_Datawheel, -1);

    default:
      break;
  }

  return -1; // invalid or unsupported button
}


/////////////////////////////////////////////////////////////////////////////
// Local Display Handler function
// IN: <high_prio>: if set, a high-priority LCD update is requested
/////////////////////////////////////////////////////////////////////////////
static void PrintPlayhead(u8 visible_track, const gen_track_t *gt)
{
  s32 played = SEQ_GEN_PlayedStepGet(visible_track);
  u16 offset = ViewOffset();
  int i;

  SEQ_LCD_CursorSet(STEP_VIEW_X, 0);
  for(i=0; i<16; ++i) {
    u16 step = offset + i;
    u8 here = SEQ_BPM_IsRunning() && played == step && step < gt->steps;
    SEQ_LCD_PrintChar(here ? 'v' : ' ');
    SEQ_LCD_PrintChar(' ');
  }
}

// 5 characters: e.g. "  +3 "
static void PrintSigned(int value)
{
  char sign = (value > 0) ? '+' : ((value < 0) ? '-' : ' ');
  int abs_value = (value < 0) ? -value : value;
  SEQ_LCD_PrintFormattedString(abs_value >= 100 ? "%c%d " : (abs_value >= 10 ? " %c%d " : "  %c%d "), sign, abs_value);
}

static u8 Flash(u8 item)
{
  return ui_selected_item == item && ui_cursor_flash;
}

static void PrintGxTyItem(void)
{
  if( Flash(ITEM_GXTY) )
    SEQ_LCD_PrintSpaces(4);
  else
    SEQ_LCD_PrintGxTy(ui_selected_group, ui_selected_tracks);
  SEQ_LCD_PrintSpaces(1);
}

static void LCD_Rhythm(u8 visible_track, const gen_track_t *gt)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Stps Puls Rot. Div. Free Vel. Sus. Btn.      v                         1
  // G1T1   16    5    0 1/16  ---  100  50% Pulse * - - - * L - * - - R - - * - -

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. Stps Puls Rot. Div. Free Vel. Sus. ");
  SEQ_LCD_PrintString("Btn. ");
  SEQ_LCD_PrintSpaces(STEP_VIEW_X - 45);
  PrintPlayhead(visible_track, gt);
  SEQ_LCD_PrintFormattedString("%d ", (ui_selected_step_view + 1) % 10); // step view

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_STEPS) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %2d ", gt->steps);

  if( Flash(ITEM_PULSES) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %2d ", gt->pulses);

  if( Flash(ITEM_ROTATE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %2d ", gt->rotate);

  if( Flash(ITEM_DIVISION) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%s ", division_names[gt->division < GEN_DIV_COUNT ? gt->division : 0]);

  if( Flash(ITEM_FREE_DIV) )
    SEQ_LCD_PrintSpaces(5);
  else if( gt->division == GEN_DIV_FREE )
    SEQ_LCD_PrintFormattedString(" %3d ", gt->free_div);
  else
    SEQ_LCD_PrintString(" --- ");

  if( Flash(ITEM_VELOCITY) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d ", gt->velocity);

  if( Flash(ITEM_SUSTAIN) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%3d%% ", gt->sustain);

  if( Flash(ITEM_STEP_MODE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString(step_mode_names[step_mode]);

  // step view: '*' Euclidean pulse, '+' manual pulse, '-' step without
  // pulse, 'L' step with locks, 'R' retrigger step
  SEQ_LCD_PrintSpaces(STEP_VIEW_X - 45);
  {
    u16 offset = ViewOffset();
    int i;
    gen_locks_t l;
    SEQ_GEN_LocksGet(visible_track, &l);
    for(i=0; i<16; ++i) {
      u16 step = offset + i;
      char c = ' ';
      if( step < gt->steps ) {
	if( gen_retrig(&l, (u8)step) )
	  c = 'R';
	else if( gen_lock_count(&l, (u8)step) )
	  c = 'L';
	else if( gen_is_euclid_pulse(gt, (u8)step) )
	  c = '*';
	else if( gen_is_manual_pulse(gt, (u8)step) )
	  c = '+';
	else
	  c = '-';
      }
      SEQ_LCD_PrintChar(c);
      SEQ_LCD_PrintChar(' ');
    }
  }
  SEQ_LCD_PrintSpaces(80 - (STEP_VIEW_X + 32));
}

static void LCD_Pitch(const gen_track_t *gt)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. ScaleRoot Trns.Harm.Oct. Keys      C  C# D  D# E  F  F# G  G# A  A# B  < >
  // G1T1 Major  C    +2   +1  C3  Menu      *  .  .  .  *  .  .  *  .  .  .  .  3n

  int i;

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. ScaleRoot Trns.Harm.Oct. Keys      ");

  // keyboard: key names (scale mode: degrees above the root)
  for(i=0; i<12; ++i) {
    int key = (keyboard_mode == KEYS_SCALE) ? (gt->root + i) % 12 : i;
    SEQ_LCD_PrintString(key_names[key]);
    SEQ_LCD_PrintChar(' ');
  }
  // notes of the pitch menu below/above the shown octave
  {
    u8 below = 0, above = 0;
    for(i=0; i<gt->num_pitches; ++i) {
      if( gt->pitches[i] < 12*keyboard_octave ) below = 1;
      if( gt->pitches[i] >= 12*keyboard_octave + 12 ) above = 1;
    }
    SEQ_LCD_PrintChar((keyboard_mode == KEYS_MENU && below) ? '<' : ' ');
    SEQ_LCD_PrintChar(' ');
    SEQ_LCD_PrintChar((keyboard_mode == KEYS_MENU && above) ? '>' : ' ');
    SEQ_LCD_PrintChar(' ');
  }

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_P_SCALE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%-5s", gen_scale_name(gt->scale));

  if( Flash(ITEM_P_ROOT) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %s ", key_names[gt->root % 12]);

  if( Flash(ITEM_P_TRANSPOSE) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->transpose);

  if( Flash(ITEM_P_HARMONY) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(harmony_moves);

  if( Flash(ITEM_P_OCTAVE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  C%d ", keyboard_octave - 2);

  if( Flash(ITEM_P_KEYS) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString(keyboard_mode == KEYS_SCALE ? "Scale" : "Menu ");

  SEQ_LCD_PrintSpaces(5);

  // keyboard: '*' set, '.' in the scale, '-' outside of the scale
  {
    u16 bits = KeyboardBits(gt);
    u16 mask = gen_scale_mask(gt);
    for(i=0; i<12; ++i) {
      int pc = (keyboard_mode == KEYS_SCALE) ? (gt->root + i) % 12 : i;
      char c;
      if( bits & (1 << i) )
	c = '*';
      else
	c = ((mask >> pc) & 1) ? '.' : '-';
      SEQ_LCD_PrintChar(c);
      SEQ_LCD_PrintSpaces(2);
    }
  }
  SEQ_LCD_PrintFormattedString("%2dn ", gt->num_pitches);
}

static void LCD_Voice(u8 visible_track, const gen_track_t *gt)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. StyleMode Voic.Dir.                Next pulses:
  // G1T1 Ramp Mono   +2  Up                 C-3 E-3 G-3|E-3 G-3 C-4|G-3 C-4 E-4|

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. StyleMode Voic.Dir.                ");
  SEQ_LCD_PrintString("Next pulses:                            ");

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_V_STYLE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%-5s", gen_style_name(gt->style));

  if( Flash(ITEM_V_MONO) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString((gt->flags & GEN_FLAG_MONO) ? "Mono " : "Poly ");

  if( Flash(ITEM_V_VOICING) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->voicing);

  if( Flash(ITEM_V_DIRECTION) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString((gt->flags & GEN_FLAG_DOWN) ? "Down " : " Up  ");

  SEQ_LCD_PrintSpaces(15);

  // notes of the next pulses, as long as they fit (4 characters per note)
  {
    u32 pulse = SEQ_BPM_IsRunning() ? SEQ_GEN_PulseCountGet(visible_track) : 0;
    u32 tick = SEQ_BPM_IsRunning() ? SEQ_GEN_TickGet(visible_track) : 0;
    int col = 0;
    while( col < 40 ) {
      u8 notes[GEN_MAX_PITCHES];
      int i, n = gen_pulse_notes_at(gt, pulse++, tick, notes);
      if( n <= 0 || col + 4*n > 40 )
	break;
      for(i=0; i<n; ++i) {
	SEQ_LCD_PrintNote(notes[i]);
	SEQ_LCD_PrintChar((i == n-1) ? '|' : ' ');
      }
      col += 4*n;
    }
    SEQ_LCD_PrintSpaces(40 - col);
  }
}

static void LCD_Phrase(u8 visible_track, const gen_track_t *gt)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Phr. RangeBars Now                 Pos           v
  // G1T1 Cad2    +4    4   +3               Ofs   0   0   3   3   4   4   3   0

  int i;
  u32 tick = SEQ_BPM_IsRunning() ? SEQ_GEN_TickGet(visible_track) : 0;
  u32 len = (u32)gt->phrase_bars * 4 * GEN_PPQN;
  int cell = (int)(gen_phrase_pos(gt, tick) * 8 / GEN_PHRASE_RES);

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. Phr. RangeBars Now                 ");
  SEQ_LCD_PrintString("Pos");
  for(i=0; i<8; ++i)
    SEQ_LCD_PrintString((SEQ_BPM_IsRunning() && i == cell) ? "   v" : "    ");
  SEQ_LCD_PrintSpaces(5);

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_PH_PHRASE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%-5s", gen_phrase_name(gt->phrase));

  if( Flash(ITEM_PH_RANGE) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->range);

  if( Flash(ITEM_PH_BARS) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d ", gt->phrase_bars);

  PrintSigned(gen_phrase_offset(gt, tick));
  SEQ_LCD_PrintSpaces(15);

  // offset in the middle of each 1/8 of the phrase
  SEQ_LCD_PrintString("Ofs");
  for(i=0; i<8; ++i) {
    int ofs = gen_phrase_offset(gt, (u32)((2*i + 1) * len / 16));
    SEQ_LCD_PrintFormattedString(" %3d", ofs);
  }
  SEQ_LCD_PrintSpaces(5);
}

static void LCD_Groove(const gen_track_t *gt)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Grv. Acc. Bars Tim. Mult Dly. Prob Phs.  Velocity of the steps (0-9)
  // G1T1 Beat   +50  ---  +20   x1    0  -10    0 9 3 6 3 8 3 6 3 9 3 6 3 8 3 6 4

  int i;

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. Grv. Acc. Bars Tim. Mult Dly. Prob ");
  SEQ_LCD_PrintString("Phs.  Velocity of the steps (0-9)  New  ");

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_G_GROOVE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%-5s", gen_groove_name(gt->groove));

  if( Flash(ITEM_G_ACCENT) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->accent);

  if( Flash(ITEM_G_BARS) )
    SEQ_LCD_PrintSpaces(5);
  else if( gt->groove >= GEN_GROOVE_SAW )
    SEQ_LCD_PrintFormattedString(" %3d ", gt->groove_bars);
  else
    SEQ_LCD_PrintString(" --- ");

  if( Flash(ITEM_G_TIMING) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->timing);

  if( Flash(ITEM_G_MULT) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  x%d ", 1 << gt->timing_mult);

  if( Flash(ITEM_G_DELAY) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->delay);

  if( Flash(ITEM_G_PROB) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->probability);

  if( Flash(ITEM_G_PHASE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d ", gt->prob_phase);

  // velocity of the steps of the current step view, 0..9
  {
    u16 offset = ViewOffset();
    u32 div = gen_division_ticks(gt);
    for(i=0; i<16; ++i) {
      u16 step = offset + i;
      u8 v = gen_accent_velocity(gt, (u8)step, step * div);
      SEQ_LCD_PrintChar('0' + (v * 9 + 63) / 127);
      SEQ_LCD_PrintChar(' ');
    }
  }
  SEQ_LCD_PrintSpaces(3);
}

static void LCD_Repeat(const gen_track_t *gt)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Rpts.Time FreeTRamp Pace Mode      Tck  12  24  36  48  60  72  84  96 Stop
  // G1T1    3 1/32  ---  +20    0 Choke     Vel 120 127 127

  int i;

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. Rpts.Time FreeTRamp Pace Mode      ");

  uint32_t offsets[8];
  u8 velocities[8];
  int n = gen_repeat_preview(gt, offsets, velocities, 8);

  SEQ_LCD_PrintString("Tck");
  for(i=0; i<8; ++i) {
    if( i < n && offsets[i] < 1000 )
      SEQ_LCD_PrintFormattedString(" %3d", (int)offsets[i]);
    else if( i < n )
      SEQ_LCD_PrintString(" >1k");
    else
      SEQ_LCD_PrintSpaces(4);
  }
  SEQ_LCD_PrintString(" Stop");

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_R_REPEATS) )
    SEQ_LCD_PrintSpaces(5);
  else if( gt->repeats == GEN_REPEATS_INF )
    SEQ_LCD_PrintString("  Inf");
  else
    SEQ_LCD_PrintFormattedString("  %3d", gt->repeats);

  if( Flash(ITEM_R_TIME) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %s", division_names[gt->rep_division < GEN_DIV_COUNT ? gt->rep_division : 0]);

  if( Flash(ITEM_R_FREE_TIME) )
    SEQ_LCD_PrintSpaces(5);
  else if( gt->rep_division == GEN_DIV_FREE )
    SEQ_LCD_PrintFormattedString("  %3d", gt->rep_free_div);
  else
    SEQ_LCD_PrintString("  ---");

  if( Flash(ITEM_R_RAMP) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->ramp);

  if( Flash(ITEM_R_PACE) )
    SEQ_LCD_PrintSpaces(5);
  else
    PrintSigned(gt->pace);

  if( Flash(ITEM_R_MODE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString((gt->flags & GEN_FLAG_TAIL) ? "Tail " : "Choke");

  SEQ_LCD_PrintSpaces(5);

  SEQ_LCD_PrintString("Vel");
  for(i=0; i<8; ++i) {
    if( i < n )
      SEQ_LCD_PrintFormattedString(" %3d", velocities[i]);
    else
      SEQ_LCD_PrintSpaces(4);
  }
  SEQ_LCD_PrintSpaces(5);
}

static void LCD_Cycle(u8 visible_track)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Cyc. Edit Act. Len. Now  Used      v   e
  // G1T1    4    2 Edit    4    1 12/48     * o * M . . . . . . . . . . . .

  int i;
  gen_cycles_t c;
  SEQ_GEN_CyclesGet(visible_track, &c);
  int now = SEQ_BPM_IsRunning() ? SEQ_GEN_CycleCurrentGet(visible_track) : -1;

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. Cyc. Edit Act. Len. Now  Used     ");
  SEQ_LCD_PrintChar(' ');
  for(i=0; i<16; ++i) {
    char ch = ' ';
    if( i == now && i == edit_cycle ) ch = 'E';
    else if( i == now ) ch = 'v';
    else if( i == edit_cycle ) ch = 'e';
    SEQ_LCD_PrintChar(ch);
    SEQ_LCD_PrintChar(' ');
  }
  SEQ_LCD_PrintSpaces(7);

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_C_CYCLES) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d ", c.num_cycles);

  if( Flash(ITEM_C_EDIT) )
    SEQ_LCD_PrintSpaces(5);
  else if( edit_cycle < 0 )
    SEQ_LCD_PrintString(" Off ");
  else
    SEQ_LCD_PrintFormattedString(" %3d ", edit_cycle + 1);

  if( Flash(ITEM_C_ACTION) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString(action_names[cycle_action]);

  if( Flash(ITEM_C_LENGTH) )
    SEQ_LCD_PrintSpaces(5);
  else {
    gen_track_t gt;
    char name[6];
    SEQ_GEN_TrackGet(visible_track, &gt);
    gen_length_name(gt.length, name);
    SEQ_LCD_PrintFormattedString("%5s", name);
  }

  if( now < 0 )
    SEQ_LCD_PrintString("   - ");
  else
    SEQ_LCD_PrintFormattedString(" %3d ", now + 1);

  SEQ_LCD_PrintFormattedString("%2d/%d", c.count, GEN_MAX_CYCLE_EDITS);
  SEQ_LCD_PrintSpaces(5);

  // slots: '*' edited, 'o' active, 'M' muted, '.' inactive
  SEQ_LCD_PrintChar(' ');
  for(i=0; i<16; ++i) {
    char ch;
    if( gen_cycle_muted(&c, i) ) ch = 'M';
    else if( i >= c.num_cycles ) ch = '.';
    else if( gen_cycle_edits(&c, i) ) ch = '*';
    else ch = 'o';
    SEQ_LCD_PrintChar(ch);
    SEQ_LCD_PrintChar(' ');
  }
  SEQ_LCD_PrintSpaces(7);
}

static void LCD_Random(u8 visible_track)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Lane Amnt Phs. Slew Evo. Rate Lock Pitch lane (cycle),  3 lanes used
  // G1T1 Pitch -100   3   50%   0% 1/16  Off  2 9 0>4 7 1 8 3 5 5 0 9 2 6 1 7  New

  int i;
  gen_random_t r;
  SEQ_GEN_RandomGet(visible_track, &r);
  const gen_lane_t *l = &r.lane[random_target];
  int amount = gen_random_amount(&r, random_target);

  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. Lane Amnt Phs. Slew Evo. Rate Lock ");
  SEQ_LCD_PrintFormattedString("%-5s lane (%s), %2d lanes used       ",
			       gen_random_name(random_target),
			       gen_random_is_cycle(random_target) ? "cycle" : "rate ",
			       gen_random_active(&r));

  SEQ_LCD_CursorSet(0, 1);
  PrintGxTyItem();

  if( Flash(ITEM_R_TARGET) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%-5s", gen_random_name(random_target));

  if( Flash(ITEM_R_AMOUNT) )
    SEQ_LCD_PrintSpaces(5);
  else if( amount == 0 )
    SEQ_LCD_PrintString("  off");
  else
    SEQ_LCD_PrintFormattedString(" %+4d", amount); // names fill 5 characters

  if( Flash(ITEM_R_PHASE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d ", l->phase);

  if( Flash(ITEM_R_SLEW) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d%%", l->slew);

  if( Flash(ITEM_R_EVOLUTION) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d%%", r.evolution);

  if( Flash(ITEM_R_RATE) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %s", division_names[r.rate < GEN_DIV_COUNT ? r.rate : 0]);

  if( Flash(ITEM_R_LOCK) )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintString(gen_random_locked(&r, random_target) ? "  On " : "  Off");

  // lane values 0-9, the playing lane step as '>'
  int now = SEQ_BPM_IsRunning() ? SEQ_GEN_RandomPosGet(visible_track, random_target) : -1;
  SEQ_LCD_PrintChar(' ');
  for(i=0; i<GEN_LANE_STEPS; ++i) {
    SEQ_LCD_PrintChar((i == now) ? '>' : ' ');
    SEQ_LCD_PrintChar('0' + gen_random_value(&r, random_target, i) * 10 / 256);
  }
  SEQ_LCD_PrintString("  New  ");
}

static s32 LCD_Handler(u8 high_prio)
{
  u8 visible_track = SEQ_UI_VisibleTrackGet();
  u8 is_gen = IsGenTrack(visible_track);
  gen_track_t gt;
  ShownTrackGet(visible_track, &gt);

  if( high_prio ) {
    if( is_gen && view == VIEW_RHYTHM && !select_held )
      PrintPlayhead(visible_track, &gt);
    return 0;
  }

  if( is_gen && select_held && !CcView() ) {
    // the views over GP1-8
    int i;
    SEQ_LCD_CursorSet(0, 0);
    for(i=0; i<NUM_VIEWS; ++i)
      SEQ_LCD_PrintString(view_names[i]);
    SEQ_LCD_PrintString("Hold SELECT, press GP1-8 for a view.    ");
    SEQ_LCD_CursorSet(0, 1);
    for(i=0; i<NUM_VIEWS; ++i)
      SEQ_LCD_PrintString(i == view ? "  *  " : "     ");
    SEQ_LCD_PrintString("Release SELECT alone: next view.        ");
    return 0;
  }

  if( !is_gen ) {
    SEQ_LCD_CursorSet(0, 0);
    SEQ_LCD_PrintString("Trk. ");
    SEQ_LCD_PrintString("This track is not a Gen track.     ");
    SEQ_LCD_PrintString("Select \"Gen\" in the Track Mode page.    ");
    SEQ_LCD_CursorSet(0, 1);
    PrintGxTyItem();
    SEQ_LCD_PrintSpaces(75);
    return 0;
  }

  if( CcView() ) {
    LCD_Cc(visible_track);
    return 0;
  }

  if( view == VIEW_PITCH )
    LCD_Pitch(&gt);
  else if( view == VIEW_VOICE )
    LCD_Voice(visible_track, &gt);
  else if( view == VIEW_PHRASE )
    LCD_Phrase(visible_track, &gt);
  else if( view == VIEW_REPEAT )
    LCD_Repeat(&gt);
  else if( view == VIEW_GROOVE )
    LCD_Groove(&gt);
  else if( view == VIEW_CYCLE )
    LCD_Cycle(visible_track);
  else if( view == VIEW_RANDOM )
    LCD_Random(visible_track);
  else
    LCD_Rhythm(visible_track, &gt);

  // FX track: the held notes instead of the keyboard
  if( view == VIEW_PITCH && gt.kind == GEN_KIND_FX ) {
    // as played: sorted, without duplicates
    u8 notes[GEN_MAX_PITCHES];
    gen_track_t fx;
    int n = SEQ_GEN_FxNotesGet(visible_track, notes, GEN_MAX_PITCHES);
    n = gen_fx_menu(&gt, notes, n, &fx);
    for(int j=0; j<n; ++j)
      notes[j] = fx.pitches[j];
    int i;
    SEQ_LCD_CursorSet(40, 1);
    SEQ_LCD_PrintFormattedString("FX Bus%d:", SEQ_CC_Get(visible_track, SEQ_CC_BUSASG) + 1);
    for(i=0; i<GEN_MAX_PITCHES; ++i) {
      SEQ_LCD_PrintChar(' ');
      if( i < n )
	SEQ_LCD_PrintNote(notes[i]);
      else
	SEQ_LCD_PrintString(i == 0 ? "---" : "   ");
    }
  }

  // cycle or step edit: the edited slot or step instead of "Trk."; Temp:
  // "Tmp."
  if( temp_held && edit_step < 0 && edit_cycle < 0 ) {
    SEQ_LCD_CursorSet(0, 0);
    SEQ_LCD_PrintString("Tmp. ");
  } else if( edit_step >= 0 ) {
    SEQ_LCD_CursorSet(0, 0);
    SEQ_LCD_PrintFormattedString("St%-2d ", edit_step + 1);
  } else if( edit_cycle >= 0 ) {
    SEQ_LCD_CursorSet(0, 0);
    SEQ_LCD_PrintFormattedString("Cy%-2d ", edit_cycle + 1);
  }

  return 0; // no error
}


/////////////////////////////////////////////////////////////////////////////
// BLM rows of Gen tracks (called from seq_ui.c and seq_blm.c)
/////////////////////////////////////////////////////////////////////////////

// the rows show cycle slots: Gen page in the Cycle view or with ALL
static u8 BlmCycles(void)
{
  return ui_page == SEQ_UI_PAGE_GEN && (view == VIEW_CYCLE || seq_ui_button_state.CHANGE_ALL_STEPS);
}

// LEDs of a BLM row (16 steps of the current step view, or 16 cycle
// slots). Returns 0 if the track is no Gen track (normal LEDs).
static s32 BlmLeds(u8 track, u16 *green, u16 *red)
{
  if( track >= SEQ_CORE_NUM_TRACKS || !IsGenTrack(track) )
    return 0;

  u8 running = SEQ_BPM_IsRunning();
  *green = 0;
  *red = 0;

  if( BlmCycles() ) {
    // slots in use and not muted; the playing slot red; the edited slot of
    // the visible track flashes
    gen_cycles_t c;
    SEQ_GEN_CyclesGet(track, &c);
    int slot;
    for(slot=0; slot<c.num_cycles && slot<16; ++slot)
      if( !gen_cycle_muted(&c, (u8)slot) )
	*green |= 1 << slot;
    if( track == SEQ_UI_VisibleTrackGet() && edit_cycle >= 0 && ui_cursor_flash )
      *green ^= 1 << edit_cycle;
    if( running )
      *red = 1 << (SEQ_GEN_CycleCurrentGet(track) & 0xf);
    return 1;
  }

  if( GenKind(track) == GEN_KIND_CC )
    return 1; // no pulses

  gen_track_t gt;
  BlmTrackGet(track, &gt);
  u16 offset = ViewOffset();
  int i;
  for(i=0; i<16; ++i) {
    u16 step = offset + i;
    if( step < gt.steps && gen_is_pulse(&gt, (u8)step) )
      *green |= 1 << i;
  }
  s32 played = SEQ_GEN_PlayedStepGet(track);
  if( running && played >= offset && played < offset + 16 && played < gt.steps )
    *red = 1 << (played - offset);
  return 1;
}

// computed by SEQ_UI_GEN_BlmUpdate() (low priority LED handler), read by
// the 1 mS LED handler
static u16 blm_green[SEQ_CORE_NUM_TRACKS], blm_red[SEQ_CORE_NUM_TRACKS];
static u16 blm_gen_tracks;

s32 SEQ_UI_GEN_BlmUpdate(void)
{
  u16 gen_tracks = 0;
  u8 track;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track)
    if( BlmLeds(track, &blm_green[track], &blm_red[track]) )
      gen_tracks |= 1 << track;
  blm_gen_tracks = gen_tracks;
  return 0;
}

// returns 0 if the track is no Gen track (normal LEDs)
s32 SEQ_UI_GEN_BlmLeds(u8 track, u16 *green, u16 *red)
{
  if( track >= SEQ_CORE_NUM_TRACKS || !(blm_gen_tracks & (1 << track)) )
    return 0;
  *green = blm_green[track];
  *red = blm_red[track];
  return 1;
}

// a BLM pad of a Gen track row (the track is already selected). no_ui: the
// pads always edit steps (BLM_BUTTONS_NO_UI). Returns -1 if not handled
// here: no Gen track, or the Gen page takes it as a GP button.
s32 SEQ_UI_GEN_BlmButton(u8 track, u8 pin, u8 depressed, u8 no_ui)
{
  if( track >= SEQ_CORE_NUM_TRACKS || !IsGenTrack(track) || pin >= 16 )
    return -1;

  if( !no_ui && ui_page == SEQ_UI_PAGE_GEN &&
      (CcView() || view == VIEW_RHYTHM || view == VIEW_CYCLE || select_held ||
       seq_ui_button_state.CHANGE_ALL_STEPS) )
    return -1; // the page's GP button: step modes, cycle actions, views

  if( depressed || GenKind(track) == GEN_KIND_CC )
    return 0;

  gen_track_t gt;
  BlmTrackGet(track, &gt);
  u16 step = ViewOffset() + pin;
  if( step < gt.steps )
    TogglePulse(track, &gt, (u8)step);
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// CLEAR on the Gen page (called from seq_ui.c): random start of the
// selected Gen tracks; CC view in the Step mode: removes the step locks of
// the edited step (none: of all steps)
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_UI_GEN_ClearButton(s32 depressed)
{
  if( depressed )
    return 1;
  u8 track;

  if( CcView() ) {
    if( cc_mode != CC_STEP )
      return 1;
    for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
      if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) || GenKind(track) != GEN_KIND_CC )
	continue;
      gen_locks_t l;
      SEQ_GEN_LocksGet(track, &l);
      if( cc_step >= 0 ) {
	gen_lock_clear(&l, (u8)cc_step);
      } else {
	gen_locks_init(&l);
      }
      SEQ_GEN_LocksSet(track, &l);
    }
    if( cc_step >= 0 )
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Step locks", "cleared");
    else
      SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "All step locks", "cleared");
    return 1;
  }

  u32 seed = MIOS32_TIMESTAMP_Get() * 2654435761u;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track)
    if( SEQ_UI_IsSelectedTrack(track) && IsGenTrack(track) && GenKind(track) != GEN_KIND_CC )
      SEQ_GEN_Jump(track, seed ^ (track * 0x9e3779b1u));
  SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Random start", "");
  return 1;
}


/////////////////////////////////////////////////////////////////////////////
// Temp: LIVE held on the Gen page (called from seq_ui.c)
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_UI_GEN_TempActive(void)
{
  return temp_held;
}

// returns -1 if Temp is not available (stub without V4+: LIVE keeps its
// normal function)
s32 SEQ_UI_GEN_TempButton(s32 depressed)
{
  u8 track;

  if( !depressed ) {
    if( temp_held )
      return 1;
    // save the Gen data of all Gen tracks and the patterns they belong to
    temp_tracks = 0;
    for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
      if( !IsGenTrack(track) )
	continue;
      MIOS32_IRQ_Disable();
      memcpy(temp_buf[track], (u8 *)&seq_par_layer_value[track][0], SEQ_GEN_STORAGE_SIZE);
      MIOS32_IRQ_Enable();
      temp_tracks |= 1 << track;
    }
    memcpy(temp_pattern, seq_pattern, sizeof(temp_pattern));
    temp_held = 1;
    SEQ_UI_Msg(SEQ_UI_MSG_USER, 1500, "Temp: undone on release", "SELECT: keep");
    return 1;
  }

  if( !temp_held )
    return 1;
  temp_held = 0;
  if( !temp_tracks )
    return 1; // kept

  // restore, except on tracks that are no Gen tracks anymore or whose
  // pattern changed meanwhile
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    if( !(temp_tracks & (1 << track)) || !IsGenTrack(track) )
      continue;
    u8 group = track / SEQ_CORE_NUM_TRACKS_PER_GROUP;
    if( seq_pattern[group].pattern != temp_pattern[group].pattern ||
	seq_pattern[group].bank != temp_pattern[group].bank )
      continue;
    MIOS32_IRQ_Disable();
    memcpy((u8 *)&seq_par_layer_value[track][0], temp_buf[track], SEQ_GEN_STORAGE_SIZE);
    MIOS32_IRQ_Enable();
  }
  temp_tracks = 0;
  SEQ_UI_Msg(SEQ_UI_MSG_USER, 1000, "Temp:", "changes undone");
  return 1;
}


/////////////////////////////////////////////////////////////////////////////
// Initialisation
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_UI_GEN_Init(u32 mode)
{
  select_held = 0; // SELECT may have been released on another page

  // install callback routines
  SEQ_UI_InstallButtonCallback(Button_Handler);
  SEQ_UI_InstallEncoderCallback(Encoder_Handler);
  SEQ_UI_InstallLEDCallback(LED_Handler);
  SEQ_UI_InstallLCDCallback(LCD_Handler);

  if( ui_selected_item >= NumItems() )
    ui_selected_item = 0;
  harmony_moves = 0;

  return 0; // no error
}

#endif /* MBSEQV4P */
