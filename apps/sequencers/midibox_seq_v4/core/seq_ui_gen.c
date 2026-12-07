// $Id$
/*
 * Gen track page
 *
 * GP encoders 1-9 edit the Gen parameters of all selected Gen tracks, the
 * GP buttons toggle pulses on the 16 steps of the current step view (like
 * the "value buttons" of a Torso T-1), the GP LEDs show the pulses.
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


/////////////////////////////////////////////////////////////////////////////
// Local definitions
/////////////////////////////////////////////////////////////////////////////

#define NUM_OF_ITEMS       9
#define ITEM_GXTY          0
#define ITEM_STEPS         1
#define ITEM_PULSES        2
#define ITEM_ROTATE        3
#define ITEM_DIVISION      4
#define ITEM_FREE_DIV      5
#define ITEM_VELOCITY      6
#define ITEM_SUSTAIN       7
#define ITEM_NOTE          8

// step view on the right LCD: one step every 2 characters
#define STEP_VIEW_X        46


/////////////////////////////////////////////////////////////////////////////
// Local variables
/////////////////////////////////////////////////////////////////////////////

static const char division_names[GEN_DIV_COUNT][5] = {
  " 1/1", " 1/2", " 1/4", " 1/8", "1/16", "1/32", "1/64",
  " 1/3", " 1/6", "1/12", "1/24", "1/48", "Free"
};


/////////////////////////////////////////////////////////////////////////////
// Helpers
/////////////////////////////////////////////////////////////////////////////
static u8 IsGenTrack(u8 track)
{
  return SEQ_CC_Get(track, SEQ_CC_MODE) == SEQ_CORE_TRKMODE_Gen;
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
  case ITEM_NOTE:
    gt->note = IncValue(gt->note, 0, 127, incrementer, 0);
    break;
  default:
    return 0;
  }

  gen_track_sanitize(gt);
  return !gen_track_equal(&prev, gt);
}

// first step of the current step view, if it is within the track
static u16 ViewOffset(void)
{
  return 16 * ui_selected_step_view;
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

  gen_track_t gt;
  SEQ_GEN_TrackGet(visible_track, &gt);

  u16 offset = ViewOffset();
  u16 leds = 0;
  int i;
  for(i=0; i<16; ++i) {
    u16 step = offset + i;
    if( step < gt.steps && gen_is_pulse(&gt, (u8)step) )
      leds |= (1 << i);
  }

  // playhead: invert its LED
  s32 played = SEQ_GEN_PlayedStepGet(visible_track);
  if( SEQ_BPM_IsRunning() && played >= offset && played < offset + 16 )
    leds ^= (1 << (played - offset));

  *gp_leds = leds;
  return 0; // no error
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
  if( encoder <= SEQ_UI_ENCODER_GP9 ) {
    ui_selected_item = encoder; // GP1..GP9 match the item numbers
  } else if( encoder != SEQ_UI_ENCODER_Datawheel ) {
    return -1; // not mapped
  }

  if( ui_selected_item == ITEM_GXTY )
    return SEQ_UI_GxTyInc(incrementer);

  // relative change on all selected Gen tracks
  u8 changed = 0;
  u8 track;
  for(track=0; track<SEQ_CORE_NUM_TRACKS; ++track) {
    if( !SEQ_UI_IsSelectedTrack(track) || !IsGenTrack(track) )
      continue;

    gen_track_t gt;
    SEQ_GEN_TrackGet(track, &gt);
    if( IncItem(&gt, ui_selected_item, incrementer) ) {
      SEQ_GEN_TrackSet(track, &gt);
      changed = 1;
    }
  }

  return changed;
}


/////////////////////////////////////////////////////////////////////////////
// Local button callback function
// Should return:
//   1 if value has been changed
//   0 if value hasn't been changed
//  -1 if invalid or unsupported button
/////////////////////////////////////////////////////////////////////////////
static s32 Button_Handler(seq_ui_button_t button, s32 depressed)
{
  if( depressed ) return 0; // ignore when button depressed

  if( button <= SEQ_UI_BUTTON_GP16 ) {
    // toggle the pulse on this step of the visible track
    u8 visible_track = SEQ_UI_VisibleTrackGet();
    if( !IsGenTrack(visible_track) )
      return 0;

    gen_track_t gt;
    SEQ_GEN_TrackGet(visible_track, &gt);
    u16 step = ViewOffset() + (u16)button;
    if( step >= gt.steps )
      return 0; // beyond the last step

    gen_toggle_step(&gt, (u8)step);
    SEQ_GEN_TrackSet(visible_track, &gt);
    return 1;
  }

  switch( button ) {
    case SEQ_UI_BUTTON_Select:
    case SEQ_UI_BUTTON_Right:
      if( ++ui_selected_item >= NUM_OF_ITEMS )
	ui_selected_item = 0;
      return 1; // value always changed

    case SEQ_UI_BUTTON_Left:
      if( ui_selected_item == 0 )
	ui_selected_item = NUM_OF_ITEMS-1;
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

static s32 LCD_Handler(u8 high_prio)
{
  // layout:
  // 00000000001111111111222222222233333333330000000000111111111122222222223333333333
  // 01234567890123456789012345678901234567890123456789012345678901234567890123456789
  // <--------------------------------------><-------------------------------------->
  // Trk. Stps Puls Rot. Div. Free Vel. Sus. Note       v                         1
  // G1T1   16    5    0 1/16   24  100  50% C-3   * - - - * - - * - - * - - * - -

  u8 visible_track = SEQ_UI_VisibleTrackGet();
  u8 is_gen = IsGenTrack(visible_track);
  gen_track_t gt;
  SEQ_GEN_TrackGet(visible_track, &gt);

  if( high_prio ) {
    if( is_gen )
      PrintPlayhead(visible_track, &gt);
    return 0;
  }

  ///////////////////////////////////////////////////////////////////////////
  SEQ_LCD_CursorSet(0, 0);
  SEQ_LCD_PrintString("Trk. ");

  if( !is_gen ) {
    SEQ_LCD_PrintString("This track is not a Gen track.     ");
    SEQ_LCD_PrintString("Select \"Gen\" in the Track Mode page.    ");
    SEQ_LCD_CursorSet(0, 1);
    if( ui_selected_item == ITEM_GXTY && ui_cursor_flash )
      SEQ_LCD_PrintSpaces(4);
    else
      SEQ_LCD_PrintGxTy(ui_selected_group, ui_selected_tracks);
    SEQ_LCD_PrintSpaces(76);
    return 0;
  }

  SEQ_LCD_PrintString("Stps Puls Rot. Div. Free Vel. Sus. ");
  SEQ_LCD_PrintString("Note ");
  SEQ_LCD_PrintSpaces(STEP_VIEW_X - 45);
  PrintPlayhead(visible_track, &gt);
  SEQ_LCD_PrintFormattedString("%d ", (ui_selected_step_view + 1) % 10); // step view

  ///////////////////////////////////////////////////////////////////////////
  SEQ_LCD_CursorSet(0, 1);

  if( ui_selected_item == ITEM_GXTY && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(4);
  else
    SEQ_LCD_PrintGxTy(ui_selected_group, ui_selected_tracks);
  SEQ_LCD_PrintSpaces(1);

  if( ui_selected_item == ITEM_STEPS && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %2d ", gt.steps);

  if( ui_selected_item == ITEM_PULSES && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %2d ", gt.pulses);

  if( ui_selected_item == ITEM_ROTATE && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("  %2d ", gt.rotate);

  if( ui_selected_item == ITEM_DIVISION && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%s ", division_names[gt.division < GEN_DIV_COUNT ? gt.division : 0]);

  if( ui_selected_item == ITEM_FREE_DIV && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else if( gt.division == GEN_DIV_FREE )
    SEQ_LCD_PrintFormattedString(" %3d ", gt.free_div);
  else
    SEQ_LCD_PrintString(" --- ");

  if( ui_selected_item == ITEM_VELOCITY && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString(" %3d ", gt.velocity);

  if( ui_selected_item == ITEM_SUSTAIN && ui_cursor_flash )
    SEQ_LCD_PrintSpaces(5);
  else
    SEQ_LCD_PrintFormattedString("%3d%% ", gt.sustain);

  if( ui_selected_item == ITEM_NOTE && ui_cursor_flash ) {
    SEQ_LCD_PrintSpaces(5);
  } else {
    SEQ_LCD_PrintNote(gt.note);
    SEQ_LCD_PrintSpaces(2);
  }

  // step view: '*' Euclidean pulse, '+' manual pulse, '-' step without pulse
  SEQ_LCD_PrintSpaces(STEP_VIEW_X - 45);
  {
    u16 offset = ViewOffset();
    int i;
    for(i=0; i<16; ++i) {
      u16 step = offset + i;
      char c = ' ';
      if( step < gt.steps ) {
	if( gen_is_euclid_pulse(&gt, (u8)step) )
	  c = '*';
	else if( gen_is_manual_pulse(&gt, (u8)step) )
	  c = '+';
	else
	  c = '-';
      }
      SEQ_LCD_PrintChar(c);
      SEQ_LCD_PrintChar(' ');
    }
  }
  SEQ_LCD_PrintSpaces(80 - (STEP_VIEW_X + 32));

  return 0; // no error
}


/////////////////////////////////////////////////////////////////////////////
// Initialisation
/////////////////////////////////////////////////////////////////////////////
s32 SEQ_UI_GEN_Init(u32 mode)
{
  // install callback routines
  SEQ_UI_InstallButtonCallback(Button_Handler);
  SEQ_UI_InstallEncoderCallback(Encoder_Handler);
  SEQ_UI_InstallLEDCallback(LED_Handler);
  SEQ_UI_InstallLCDCallback(LCD_Handler);

  if( ui_selected_item >= NUM_OF_ITEMS )
    ui_selected_item = 0;

  return 0; // no error
}
