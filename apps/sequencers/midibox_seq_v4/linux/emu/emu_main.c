// $Id$
/*
 * Linux emulation: command line, interactive mode and --selftest
 *
 * Interactive mode:
 *  - SDL2 front panel in the main thread (emu_panel.c), unless --headless
 *  - firmware tasks run in real-time threads (emu_tasks.c)
 *  - MIDI via ALSA (emu_midi.c), debug messages are printed to stdout
 *  - lines typed on stdin are sent to the MBSEQ terminal (try "help")
 *  - --lcd prints the LCDs whenever they change
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <unistd.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <SDL.h>

#include <mios32.h>
#include <app.h>
#include "tasks.h"
#include "seq_file.h"
#include "seq_file_b.h"
#include <file.h>
#include "seq_ui.h"
#include <seq_bpm.h>
#include "seq_hwcfg.h"
#include "seq_core.h"
#include "seq_ui_pages.h"
#include "seq_pattern.h"
#include "seq_blm8x8.h"
#include "seq_trg.h"
#include "seq_record.h"
#include "seq_cv.h"
#include "seq_midply.h"
#include "seq_cc.h"
#include "seq_midi_port.h"
#include "seq_song.h"
#include "seq_gen.h"
#include "seq_midi_in.h"
#include "seq_par.h"
#include "seq_ui_pages.h"
#include <pthread.h>
#include <stdatomic.h>

#include "emu.h"
#include "emu_sd.h"

// the firmware relies on 32bit wrap-around and struct layouts
_Static_assert(sizeof(u32) == 4, "u32 must be 32bit - see mios32_datatypes.h");
_Static_assert(sizeof(s32) == 4, "s32 must be 32bit - see mios32_datatypes.h");

static u32 emu_ms_ctr; // firmware time emulated by --selftest


/////////////////////////////////////////////////////////////////////////////
// Headless smoke test: boot, run some seconds of firmware time, check the
// LCD output and - if an SD Card directory is given - the created files
/////////////////////////////////////////////////////////////////////////////
static void run_ms(int ms)
{
  while( ms-- > 0 ) {
    EMU_Tick1mS();
    ++emu_ms_ctr;
  }
}

static int lcd_blank(void)
{
  char line[41];
  int device, y;

  for(device=0; device<2; ++device)
    for(y=0; y<2; ++y) {
      EMU_LCD_LineGet(device, y, line);
      for(char *p=line; *p; ++p)
        if( *p != ' ' )
          return 0;
    }
  return 1;
}

// LED state as the hardware shows it: DOUT pin, or BLM8X8 matrix for pins 256..
static int led_pin_get(u16 pin)
{
  return (pin >= 256) ? EMU_MATRIX_Blm8x8LedGet(pin) : MIOS32_DOUT_PinGet(pin);
}

// presses a button of the control surface for 50 mS, like the panel does
static void click_button(u16 din_pin)
{
  EMU_INPUT_ButtonSet(din_pin, 1);
  run_ms(50);
  EMU_INPUT_ButtonSet(din_pin, 0);
  run_ms(50);
}

// control surface input: buttons via the DIN chain, encoders via the RT hook
static int selftest_input(void)
{
  int failed = 0;

  click_button(seq_hwcfg_button.mute);
  run_ms(100);
  int page_ok = (ui_page == SEQ_UI_PAGE_MUTE);
  int led_ok = led_pin_get(seq_hwcfg_led.mute) == 1;
  printf("%s: MUTE button -> mute page (%s), MUTE LED (%s)\n", (page_ok && led_ok) ? "ok  " : "FAIL",
         page_ok ? "yes" : "no", led_ok ? "on" : "off");
  failed |= !(page_ok && led_ok);

  float bpm0 = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
  EMU_INPUT_EncoderAdd(17, 5); // BPM encoder: +0.5 BPM (delivered as 3 + 2)
  run_ms(10);
  float bpm1 = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
  int bpm_ok = (int)(bpm1*10 + 0.5f) == (int)(bpm0*10 + 0.5f) + 5;
  printf("%s: BPM encoder +5 -> %.1f -> %.1f BPM\n", bpm_ok ? "ok  " : "FAIL", bpm0, bpm1);
  failed |= !bpm_ok;

  click_button(seq_hwcfg_button.edit); // back to the edit page
  return failed;
}

static void matrix_dump(void)
{
  static const char sym[4] = { '.', 'G', 'R', 'Y' };
  if( EMU_MATRIX_BLMActive() ) {
    printf("BLM 16x4 LEDs (G=green, R=red, Y=both):\n");
    for(int row=0; row<4; ++row) {
      printf("  ");
      for(int col=0; col<16; ++col)
        putchar(sym[EMU_MATRIX_BLMLedGet(row, col)]);
      putchar('\n');
    }
  }
  if( EMU_MATRIX_TPDActive() ) {
    printf("TPD 16x8 LEDs:\n");
    for(int row=0; row<8; ++row) {
      printf("  ");
      for(int col=0; col<16; ++col)
        putchar(sym[EMU_MATRIX_TPDLedGet(row, col)]);
      putchar('\n');
    }
  }
}

static u16 blm_green_row(int row)
{
  u16 v = 0;
  for(int col=0; col<16; ++col)
    if( EMU_MATRIX_BLMLedGet(row, col) & 1 )
      v |= 1 << col;
  return v;
}

// selection buttons (DIRECT_TRACK1..16, e.g. MIDIphy) and their LEDs
// (BLM8X8_DOUT_GP_MAPPING 3): in the default view (tracks) a press selects
// the track, and its LED shows the 2nd colour (red)
static int selftest_selection(void)
{
  if( !EMU_INPUT_ButtonAvailable(seq_hwcfg_button.direct_track[1]) )
    return 0;

  int failed = 0;
  // the MUTE test switched the selection row to the mute view (like pressing
  // MUTE on the hardware does): back to the tracks view
  seq_ui_sel_view_t prev_view = seq_ui_sel_view;
  seq_ui_sel_view = SEQ_UI_SEL_VIEW_TRACKS;
  click_button(seq_hwcfg_button.direct_track[1]);
  run_ms(100);
  int g, r, led_ok = 1;
  if( EMU_MATRIX_SelLedGet(1, &g, &r) == 0 ) // LEDs only with mapping 3
    led_ok = r == 1 && EMU_MATRIX_SelLedGet(0, &g, &r) == 0 && r == 0;
  int ok = ui_selected_tracks == 0x0002 && led_ok;
  printf("%s: selection button 2 -> selected tracks %04x, LED 2 red (%s)\n", ok ? "ok  " : "FAIL",
         ui_selected_tracks, led_ok ? "yes" : "no");
  failed |= !ok;

  click_button(seq_hwcfg_button.direct_track[0]); // back to track 1
  run_ms(100);
  seq_ui_sel_view = prev_view;
  return failed;
}

// CV monitor (emu_cv.c): a note sent to a CV port like a track does
// (port CV1..4 = 0x80..0x83, MIDI channel 1..8 = CV channel of the port)
// must set the channel's voltage (V/Oct: note 60 = 5 V) and its gate.
// With a clock SR the clock outputs must pulse while playing, and with
// J5 enabled the start/stop output must follow.
static int selftest_cv(void)
{
  int n = EMU_CV_NumChannels();
  if( n <= 0 ) {
    printf("skip: CV monitor (no AOUT interface configured)\n");
    return 0;
  }

  int failed = 0;
  int cv = (n > 11) ? 11 : n - 1; // CV12: port CV2, channel 4
  mios32_midi_port_t port = 0x80 + cv / 8;
  mios32_midi_chn_t chn = (mios32_midi_chn_t)(cv % 8);
  int curve = EMU_CV_CurveGet(cv);

  MUTEX_MIDIOUT_TAKE;
  MIOS32_MIDI_SendNoteOn(port, chn, 60, 100);
  MUTEX_MIDIOUT_GIVE;
  run_ms(20);
  float volt = EMU_CV_VoltageGet(cv);
  int gate_on = EMU_CV_GateGet(cv);
  MUTEX_MIDIOUT_TAKE;
  MIOS32_MIDI_SendNoteOff(port, chn, 60, 0);
  MUTEX_MIDIOUT_GIVE;
  run_ms(100); // longer than the display stretch (50 mS)
  int gate_off = !EMU_CV_GateGet(cv);
  // V/Oct: exactly 5 V (slew rate off); other curves: just a voltage
  int volt_ok = (curve & 1) ? (volt > 0.0f) : (volt > 4.999f && volt < 5.001f);
  int ok = volt_ok && gate_on && gate_off;
  printf("%s: note 60 on port CV%d channel %d -> CV%d %.3f V (%s), gate on %d, off after note off %d\n",
         ok ? "ok  " : "FAIL", cv / 8 + 1, cv % 8 + 1, cv + 1, volt, SEQ_CV_CurveNameGet(cv), gate_on, gate_off);
  failed |= !ok;

  // clock outputs and start/stop while playing: the measured rate of clock
  // output 1 must match its divider (384 ppqn / divider)
  if( EMU_CV_ClockGet(0) >= 0 || EMU_CV_ClockGet(8) >= 0 ) {
    int run = 0;
    EMU_MIDI_TerminalInput("play");
    for(int t=0; t<1000; t += 10) {
      run_ms(10);
      run |= (EMU_CV_ClockGet(8) == 1);
    }
    int rate = EMU_CV_ClockRateGet(0);
    u16 div = seq_cv_clkout_divider[0];
    int expected = (div > 0 && div < 0xfff0) ? 384 / div : -1; // else start/stop functions
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    int run_after = EMU_CV_ClockGet(8);
    int clk_ok = EMU_CV_ClockGet(0) < 0 || expected < 0 || rate == expected;
    int run_ok = EMU_CV_ClockGet(8) < 0 || (run && run_after == 0);
    ok = clk_ok && run_ok;
    char clk_desc[64];
    if( EMU_CV_ClockGet(0) < 0 )
      snprintf(clk_desc, sizeof(clk_desc), "not connected");
    else
      snprintf(clk_desc, sizeof(clk_desc), "%d ppq (divider %u: %d)", rate, div, expected);
    printf("%s: playing 1 s: clock output 1 %s, start/stop output %s\n", ok ? "ok  " : "FAIL", clk_desc,
           EMU_CV_ClockGet(8) < 0 ? "not connected" : run_ok ? "on while playing, off after stop" : "wrong");
    failed |= !ok;
  }

  return failed;
}

// BLM8X8 front panel matrices (MBSEQ_HW.V4 with BLM8X8_ENABLED): each of
// the 64 positions of a wired matrix is pressed alone; the firmware's driver
// must see exactly this button. Like the 16x4 BLM, a wrong scan timing would
// shift presses by one row. Runs last: the presses also reach the UI.
static int selftest_blm8x8(void)
{
  int failed = 0;

  if( !seq_hwcfg_blm8x8.enabled )
    return 0;

  for(int blm=0; blm<SEQ_BLM8X8_NUM; ++blm) {
    if( !EMU_MATRIX_Blm8x8ButtonAvailable(256 + 64*blm) )
      continue;

    int wrong = 0, first_wrong = -1, wrong_seen = -1, num_tested = 0;
    for(int pos=0; pos<64; ++pos) {
      if( !EMU_MATRIX_Blm8x8ButtonAvailable(256 + 64*blm + pos) )
        continue; // e.g. D4..D7 of the third matrix with BLM8X8_DOUT_GP_MAPPING 3
      ++num_tested;
      EMU_INPUT_ButtonSet(256 + 64*blm + pos, 1);
      run_ms(40); // 8 rows + debouncing
      int seen = -1, num_seen = 0;
      for(int i=0; i<64; ++i)
        if( EMU_MATRIX_Blm8x8ButtonAvailable(256 + 64*blm + i) && SEQ_BLM8X8_ButtonGet(blm, i) == 0 ) {
          seen = i;
          ++num_seen;
        }
      EMU_INPUT_ButtonSet(256 + 64*blm + pos, 0);
      run_ms(40);
      if( num_seen != 1 || seen != pos ) {
        if( !wrong++ ) {
          first_wrong = pos;
          wrong_seen = (num_seen == 1) ? seen : -num_seen;
        }
      }
    }

    printf("%s: BLM8X8 %c: %d of %d buttons seen at their own position", wrong ? "FAIL" : "ok  ", 'A' + blm, num_tested - wrong, num_tested);
    if( wrong )
      printf(" (first wrong: M%d%c %d -> %d)", first_wrong/8 + 1, 'A' + blm, first_wrong % 8, wrong_seen);
    printf("\n");
    failed |= wrong != 0;
  }

  return failed;
}

// virtual BLM + TPD at the shift register level (--blm/--tpd)
static int selftest_matrix(int blm, int tpd)
{
  int failed = 0;

  matrix_dump();

  if( blm ) {
    // the green LEDs of row 1 show the gates of track 1 (GP LEDs show the same)
    u16 gp_leds = 0;
    for(int i=0; i<16; ++i) {
      int g, r;
      if( EMU_MATRIX_GPLedGet(i, &g, &r) < 0 ) // GP LEDs on DOUT SRs, not on a BLM8X8
        g = (MIOS32_DOUT_SRGet(seq_hwcfg_led.gp_dout_l_sr - 1 + (i >= 8)) >> (i & 7)) & 1;
      if( g )
        gp_leds |= 1 << i;
    }
    u16 row0 = blm_green_row(0);
    int ok = EMU_MATRIX_BLMActive() && row0 != 0 && row0 == gp_leds;
    printf("%s: BLM row 1 LEDs %04x, GP LEDs %04x\n", ok ? "ok  " : "FAIL", row0, gp_leds);
    failed |= !ok;

    // all 64 pads (risk: the DIN values of a scan belong to the row of the
    // previous scan, a wrong emulation would shift presses by one row):
    // pad (row, column) toggles step 'column' of track 'row' of the group,
    // and the LEDs of that BLM row must change exactly there
    u16 before[4], wrong = 0;
    for(int row=0; row<4; ++row)
      before[row] = blm_green_row(row);
    for(int row=0; row<4 && wrong < 3; ++row)
      for(int col=0; col<16 && wrong < 3; ++col) {
        for(int pass=0; pass<2; ++pass) { // toggle and toggle back
          EMU_MATRIX_BLMButtonSet(row, col, 1);
          run_ms(30);
          EMU_MATRIX_BLMButtonSet(row, col, 0);
          run_ms(30);
          for(int r=0; r<4; ++r) {
            u16 expected = before[r] ^ ((pass == 0 && r == row) ? (1 << col) : 0);
            if( blm_green_row(r) != expected ) {
              printf("FAIL: BLM pad row %d column %d: LEDs of row %d %04x, expected %04x\n",
                     row+1, col+1, r+1, blm_green_row(r), expected);
              ++wrong;
            }
          }
        }
      }
    ok = !wrong;
    if( ok )
      printf("ok  : all 64 BLM pads toggle their own step (and back)\n");
    failed |= !ok;
  }

  if( tpd ) {
    // one red position LED per track column; after loading, the session
    // name scrolls through the TPD first: wait for that (max. 15 s)
    int columns_ok = 0, lit = 0;
    for(int i=0; i<150 && columns_ok != 16; ++i) {
      if( i ) run_ms(100);
      columns_ok = 0;
      lit = 0;
      for(int col=0; col<16; ++col) {
        int red = 0;
        for(int row=0; row<8; ++row) {
          red += (EMU_MATRIX_TPDLedGet(row, col) & 2) != 0;
          lit += EMU_MATRIX_TPDLedGet(row, col) != 0;
        }
        columns_ok += (red == 1);
      }
    }
    matrix_dump();
    int ok = EMU_MATRIX_TPDActive() && columns_ok == 16;
    printf("%s: TPD shows a position LED for %d of 16 tracks (%d LEDs lit)\n", ok ? "ok  " : "FAIL", columns_ok, lit);
    failed |= !ok;

    // remember the position rows
    u8 pos_row[16];
    memset(pos_row, 0xff, sizeof(pos_row)); // 0xff: no position LED
    for(int col=0; col<16; ++col)
      for(int row=0; row<8; ++row)
        if( EMU_MATRIX_TPDLedGet(row, col) & 2 )
          pos_row[col] = row;

    // play: the position LEDs must move up
    EMU_MATRIX_BLMButtonSet(0, 0, 0);
    EMU_MIDI_TerminalInput("play");
    run_ms(1000);
    matrix_dump();
    EMU_MIDI_TerminalInput("stop");
    run_ms(100);
    int moved = 0;
    if( pos_row[0] != 0xff ) // otherwise the check above has failed already
      for(int row=0; row<8; ++row)
        if( row != pos_row[0] )
          moved |= (EMU_MATRIX_TPDLedGet(row, 0) & 2) != 0;
    printf("%s: TPD position LEDs moved while playing\n", moved ? "ok  " : "FAIL");
    failed |= !moved;
  }

  return failed;
}

// decodes the emulated 7-segment BPM display, e.g. "140.5"
static void bpm_display_read(char *str)
{
  static const u8 pattern[10] = { 0x7e, 0x30, 0x6d, 0x79, 0x33, 0x5b, 0x5f, 0x70, 0x7f, 0x7b };
  char *p = str;
  for(int d=0; d<4; ++d) {
    u8 seg = EMU_MATRIX_BPMDigitGet(d);
    char c = (seg & 0x7f) ? '?' : ' ';
    for(int n=0; n<10; ++n)
      if( (seg & 0x7f) == pattern[n] )
        c = '0' + n;
    *p++ = c;
    if( seg & 0x80 )
      *p++ = '.';
  }
  *p = 0;
}

// --bpm: the display must show the tempo, also after a change with the encoder
static int selftest_bpm_display(void)
{
  char shown[16], expected[16];
  int failed = 0;

  for(int pass=0; pass<2; ++pass) {
    if( pass == 1 ) {
      EMU_INPUT_EncoderAdd(17, -3); // -0.3 BPM
      run_ms(20);
    }
    float bpm = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
    int tenths = (int)(bpm*10 + 0.5f);
    snprintf(expected, sizeof(expected), "%3d.%d", tenths / 10, tenths % 10);
    bpm_display_read(shown);
    int ok = EMU_MATRIX_BPMDisplayActive() && EMU_MATRIX_BPMEncoderVisible() && strcmp(shown, expected) == 0;
    printf("%s: BPM display shows \"%s\" (tempo %s)\n", ok ? "ok  " : "FAIL", shown, expected);
    failed |= !ok;
  }
  return failed;
}

static int file_exists(const char *fat_path)
{
  char path[PATH_MAX];
  return EMU_SD_PathResolve(fat_path, path, sizeof(path)) == 0 && access(path, R_OK) == 0;
}

// Without SD Card: boot and check that the LCDs show something.
// With SD Card (run twice on the same directory by "make check"):
//  1st run, empty card: confirm the "create session" request like the user
//          would do in the UI and check that the session files are written
//  2nd run: the session must be found and loaded
// Gen track (seq_gen.c, libgen): switch track 1 to Gen on the Track Mode
// page, set 5 pulses on the Gen page, add a manual pulse with GP button 3,
// play and check the notes and their timing at the track's port. The other
// tracks are muted meanwhile; mode, port, channel and mutes are restored.
typedef struct { u32 tick; u8 note; } rec_note_t;

static int selftest_gen(void)
{
  int failed = 0;
  const u8 track = 0;
  u8 prev_mode = SEQ_CC_Get(track, SEQ_CC_MODE);
  u8 prev_port = SEQ_CC_Get(track, SEQ_CC_MIDI_PORT);
  u8 prev_chn = SEQ_CC_Get(track, SEQ_CC_MIDI_CHANNEL);
  u16 prev_muted = seq_core_trk_muted;
  u8 prev_metronome = seq_core_state.METRONOME;
  u8 prev_step_view = ui_selected_step_view;
  u8 prev_step = ui_selected_step;
  u8 prev_group = ui_selected_group;
  u16 prev_tracks = ui_selected_tracks;
  u8 prev_gen_mem[SEQ_GEN_STORAGE_SIZE];
  memcpy(prev_gen_mem, &seq_par_layer_value[track][0], sizeof(prev_gen_mem));

  ui_selected_group = 0;
  ui_selected_tracks = 1 << track;
  SEQ_CC_Set(track, SEQ_CC_MIDI_PORT, USB0);
  SEQ_CC_Set(track, SEQ_CC_MIDI_CHANNEL, 15);
  seq_core_trk_muted = 0xffff & ~(1 << track);
  seq_core_state.METRONOME = 0; // its clicks go to USB1 as well
  // steps 1-16: other tests may leave another step selected, the step view
  // follows it
  ui_selected_step_view = 0;
  ui_selected_step = 0;

  // Track Mode page: GP6 selects Gen
  SEQ_UI_PageSet(SEQ_UI_PAGE_TRKMODE);
  run_ms(100);
  EMU_INPUT_EncoderAdd(6, 1);
  run_ms(100);
  int mode_ok = SEQ_CC_Get(track, SEQ_CC_MODE) == SEQ_CORE_TRKMODE_Gen;
  char line[41];
  EMU_LCD_LineGet(0, 0, line);
  int lcd_mode_ok = strstr(line, ">Gen<") != NULL;
  printf("%s: Track Mode page, GP6 -> mode %d (Gen), LCD \"%s\"\n", (mode_ok && lcd_mode_ok) ? "ok  " : "FAIL",
         SEQ_CC_Get(track, SEQ_CC_MODE), line);
  failed |= !(mode_ok && lcd_mode_ok);

  // Gen page: GP3 = pulses +5, GP button 3 = manual pulse on step 3
  SEQ_UI_PageSet(SEQ_UI_PAGE_GEN);
  run_ms(100);
  EMU_INPUT_EncoderAdd(3, 5);
  run_ms(100);
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[2]) ) {
    click_button(seq_hwcfg_button.gp[2]);
  } else {
    printf("      (GP button 3 not wired: manual pulse set directly)\n");
    gen_track_t g;
    SEQ_GEN_TrackGet(track, &g);
    gen_toggle_step(&g, 2);
    SEQ_GEN_TrackSet(track, &g);
  }
  run_ms(200);
  gen_track_t gt;
  int stored = SEQ_GEN_TrackGet(track, &gt);
  char steps[17];
  for(int i=0; i<16; ++i)
    steps[i] = gen_is_euclid_pulse(&gt, i) ? '*' : (gen_is_manual_pulse(&gt, i) ? '+' : '-');
  steps[16] = 0;
  EMU_LCD_LineGet(1, 1, line);
  int par_ok = stored && gt.steps == 16 && gt.pulses == 5 && strcmp(steps, "*-+-*--*--*--*--") == 0;
  int lcd_ok = strstr(line, "* - + - * - - * - - * - - * - -") != NULL;
  printf("%s: Gen page, GP3 +5 pulses, GP button 3 -> %s (stored %d), LCD \"%s\"\n",
         (par_ok && lcd_ok) ? "ok  " : "FAIL", steps, stored, line);
  failed |= !(par_ok && lcd_ok);

  // BLM 16x4: row 1 shows the Gen pulses (not the normal triggers); on the
  // Edit page pad 6 of row 1 toggles a manual pulse on step 6 and back
  if( EMU_MATRIX_BLMActive() ) {
    run_ms(100);
    u16 expected = 0;
    for(int i=0; i<16; ++i)
      if( gen_is_pulse(&gt, i) )
        expected |= 1 << i;
    u16 row = blm_green_row(0);
    SEQ_UI_PageSet(SEQ_UI_PAGE_EDIT);
    run_ms(100);
    EMU_MATRIX_BLMButtonSet(0, 5, 1);
    run_ms(30);
    EMU_MATRIX_BLMButtonSet(0, 5, 0);
    run_ms(100);
    gen_track_t on;
    SEQ_GEN_TrackGet(track, &on);
    u16 row_on = blm_green_row(0);
    EMU_MATRIX_BLMButtonSet(0, 5, 1);
    run_ms(30);
    EMU_MATRIX_BLMButtonSet(0, 5, 0);
    run_ms(100);
    gen_track_t off;
    SEQ_GEN_TrackGet(track, &off);
    SEQ_UI_PageSet(SEQ_UI_PAGE_GEN);
    run_ms(100);
    // red: the Gen playhead (sampled while playing; LED update may lag),
    // with 12 Gen steps on a track of 16 steps
    int red_match = 0;
    {
      gen_track_t g12 = gt;
      g12.steps = 12;
      SEQ_GEN_TrackSet(track, &g12);
    }
    EMU_MIDI_TerminalInput("play");
    for(int k=0; k<8; ++k) {
      run_ms(k == 0 ? 1500 : 130); // after the first 12 steps
      s32 played = SEQ_GEN_PlayedStepGet(track);
      u16 red = 0;
      for(int col=0; col<16; ++col)
        if( EMU_MATRIX_BLMLedGet(0, col) & 2 )
          red |= 1 << col;
      if( played >= 0 && played < 16 && red == (1 << played) )
        ++red_match;
    }
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    SEQ_GEN_TrackSet(track, &gt);
    int ok = row == expected && gen_is_manual_pulse(&on, 5) && row_on == (expected | (1 << 5)) &&
      gen_track_equal(&off, &gt) && red_match >= 6;
    printf("%s: BLM row 1 red LED on the Gen playhead %d/8 samples\n", red_match >= 6 ? "ok  " : "FAIL", red_match);
    printf("%s: BLM row 1 shows the Gen pulses %04x (expected %04x); Edit page pad 6 -> manual pulse %d, LEDs %04x, again -> back %d\n",
           ok ? "ok  " : "FAIL", row, expected, gen_is_manual_pulse(&on, 5), row_on, gen_track_equal(&off, &gt));
    failed |= !ok;
  }

  // play: notes on the expected steps (96 ticks per 16th), length 48 ticks
  // (default sustain 25: half a step)
  static const int pulse_steps[] = { 0, 2, 4, 7, 10, 13 };
  emu_midi_note_t notes[256];
  EMU_MIDI_TxCaptureStart(USB0);
  EMU_MIDI_TerminalInput("play");
  run_ms(2500);
  u32 stop_tick = SEQ_BPM_TickGet(); // "stop" cuts the note played then
  EMU_MIDI_TerminalInput("stop");
  run_ms(200);
  int n = EMU_MIDI_TxCaptureGet(notes, 256);

  int ons = 0, timing_bad = 0, len_bad = 0, other = 0;
  u32 t0 = 0;
  for(int i=0; i<n; ++i) {
    if( notes[i].chn != 15 || notes[i].note != 60 ) {
      if( other++ < 4 ) // diagnosis: whose notes are these?
        printf("      other note: chn %d note %d vel %d tick %u\n", notes[i].chn + 1, notes[i].note,
               notes[i].velocity, (unsigned)notes[i].tick);
      continue;
    }
    if( !notes[i].velocity )
      continue;
    if( ons == 0 )
      t0 = notes[i].tick;
    int k = ons % 6, loop = ons / 6;
    long expected = (long)(loop * 16 + pulse_steps[k]) * 96;
    long dt = (long)(notes[i].tick - t0);
    if( dt < expected - 2 || dt > expected + 2 )
      ++timing_bad;
    // matching note off
    for(int j=i+1; j<n; ++j)
      if( notes[j].chn == 15 && notes[j].note == 60 && !notes[j].velocity ) {
        long len = (long)(notes[j].tick - notes[i].tick);
        if( (len < 48 - 3 || len > 48 + 3) && notes[i].tick + 48 < stop_tick ) {
          ++len_bad;
          printf("      note at tick %u: length %ld (stop at %u)\n", (unsigned)notes[i].tick, len, (unsigned)stop_tick);
        }
        break;
      }
    ++ons;
  }
  int play_ok = ons >= 6 && !timing_bad && !len_bad && !other;
  printf("%s: played %d Gen notes at %d BPM: timing errors %d, length errors %d, other notes %d\n",
         play_ok ? "ok  " : "FAIL", ons, (int)SEQ_BPM_Get(), timing_bad, len_bad, other);
  failed |= !play_ok;

  // pitch view (SELECT): scale Major (GP2 +1), E-3 and G-3 added with GP
  // buttons 5 and 8, then transpose +1 scale step: D minor chords (62 65 69)
  click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(2, 1);
  run_ms(100);
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[4]) ) {
    click_button(seq_hwcfg_button.gp[4]);
    click_button(seq_hwcfg_button.gp[7]);
  } else {
    gen_track_t g;
    SEQ_GEN_TrackGet(track, &g);
    gen_pitch_toggle(&g, 64);
    gen_pitch_toggle(&g, 67);
    SEQ_GEN_TrackSet(track, &g);
  }
  EMU_INPUT_EncoderAdd(4, 1);
  run_ms(200);
  SEQ_GEN_TrackGet(track, &gt);
  char line0[41];
  EMU_LCD_LineGet(0, 1, line0);
  EMU_LCD_LineGet(1, 1, line);
  int pitch_ok = gt.scale == GEN_SCALE_MAJOR && gt.num_pitches == 3 && gt.pitches[0] == 60 &&
    gt.pitches[1] == 64 && gt.pitches[2] == 67 && gt.transpose == 1;
  int pitch_lcd_ok = strstr(line0, "Major") != NULL && strstr(line0, "+1") != NULL &&
    strncmp(line, "*  -  .  -  *  .  -  *  -  .  -  .", 34) == 0 && strstr(line, " 3n") != NULL;
  printf("%s: Gen pitch view: scale %s, menu %d notes, transpose %+d, LCD \"%s\" \"%s\"\n",
         (pitch_ok && pitch_lcd_ok) ? "ok  " : "FAIL", gen_scale_name(gt.scale), gt.num_pitches, gt.transpose,
         line0, line);
  failed |= !(pitch_ok && pitch_lcd_ok);

  EMU_MIDI_TxCaptureStart(USB0);
  EMU_MIDI_TerminalInput("play");
  run_ms(1000);
  EMU_MIDI_TerminalInput("stop");
  run_ms(200);
  n = EMU_MIDI_TxCaptureGet(notes, 256);
  {
    // notes per pulse: 62, 65, 69 at the same tick
    int chords = 0, bad = 0;
    for(int i=0; i<n; ++i) {
      if( !notes[i].velocity )
        continue;
      int k = 0;
      u8 got[8];
      u32 tick = notes[i].tick;
      while( i < n && k < 8 ) {
        if( notes[i].velocity ) {
          if( notes[i].tick != tick )
            break;
          got[k++] = notes[i].note;
        }
        ++i;
      }
      --i;
      if( k == 3 && got[0] == 62 && got[1] == 65 && got[2] == 69 )
        ++chords;
      else
        ++bad;
    }
    int chord_ok = chords >= 3 && !bad;
    printf("%s: played %d chords D-3 F-3 A-3, %d wrong\n", chord_ok ? "ok  " : "FAIL", chords, bad);
    failed |= !chord_ok;
  }
  // voice view (SELECT): Ramp (GP2 +1), Mono (GP3 +1), voicing +1 (GP4):
  // arpeggio D F A, then one inversion higher F A D, then again
  click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(2, 1);
  run_ms(50);
  EMU_INPUT_EncoderAdd(3, 1);
  run_ms(50);
  EMU_INPUT_EncoderAdd(4, 1);
  run_ms(200);
  SEQ_GEN_TrackGet(track, &gt);
  EMU_LCD_LineGet(0, 1, line0);
  EMU_LCD_LineGet(1, 1, line);
  int voice_ok = gt.style == GEN_STYLE_RAMP && (gt.flags & GEN_FLAG_MONO) && gt.voicing == 1;
  int voice_lcd_ok = strncmp(line0, "G1T1 Ramp Mono   +1  Up ", 24) == 0 &&
    strncmp(line, "D-3|F-3|A-3|F-3|A-3|D-4|D-3|", 28) == 0;
  printf("%s: Gen voice view: style %s, %s, voicing %+d, LCD \"%s\" \"%s\"\n",
         (voice_ok && voice_lcd_ok) ? "ok  " : "FAIL", gen_style_name(gt.style),
         (gt.flags & GEN_FLAG_MONO) ? "mono" : "poly", gt.voicing, line0, line);
  failed |= !(voice_ok && voice_lcd_ok);

  EMU_MIDI_TxCaptureStart(USB0);
  EMU_MIDI_TerminalInput("play");
  run_ms(2000);
  EMU_MIDI_TerminalInput("stop");
  run_ms(200);
  n = EMU_MIDI_TxCaptureGet(notes, 256);
  {
    static const u8 arp[6] = { 62, 65, 69, 65, 69, 74 };
    int ons = 0, wrong = 0;
    for(int i=0; i<n; ++i) {
      if( !notes[i].velocity )
        continue;
      if( notes[i].note != arp[ons % 6] )
        ++wrong;
      ++ons;
    }
    int arp_ok = ons >= 8 && !wrong;
    printf("%s: played %d mono notes (D F A F A D' ..), %d wrong\n", arp_ok ? "ok  " : "FAIL", ons, wrong);
    failed |= !arp_ok;
  }
  // phrase view (SELECT): Cad1, range +2 (GP3), 1 bar (GP4 -3): offsets
  // 0 0 1 1 2 2 0 0 over the bar; the played notes must follow the phrase
  // in sync with the track start
  click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(3, 2);
  run_ms(50);
  EMU_INPUT_EncoderAdd(4, -3);
  run_ms(200);
  SEQ_GEN_TrackGet(track, &gt);
  EMU_LCD_LineGet(0, 1, line0);
  EMU_LCD_LineGet(1, 1, line);
  int phr_ok = gt.phrase == GEN_PHRASE_CAD1 && gt.range == 2 && gt.phrase_bars == 1;
  int phr_lcd_ok = strncmp(line0, "G1T1 Cad1   +2    1 ", 20) == 0 &&
    strncmp(line, "Ofs   0   0   1   1   2   2   0   0", 35) == 0;
  printf("%s: Gen phrase view: %s, range %+d, %d bar, LCD \"%s\" \"%s\"\n",
         (phr_ok && phr_lcd_ok) ? "ok  " : "FAIL", gen_phrase_name(gt.phrase), gt.range, gt.phrase_bars,
         line0, line);
  failed |= !(phr_ok && phr_lcd_ok);

  EMU_MIDI_TxCaptureStart(USB0);
  EMU_MIDI_TerminalInput("play");
  run_ms(3000);
  EMU_MIDI_TerminalInput("stop");
  run_ms(200);
  n = EMU_MIDI_TxCaptureGet(notes, 256);
  {
    int ons = 0, wrong = 0, shifted = 0;
    u32 t0 = 0;
    for(int i=0; i<n; ++i) {
      if( !notes[i].velocity )
        continue;
      if( ons == 0 )
        t0 = notes[i].tick;
      u8 expected[GEN_MAX_PITCHES];
      u32 gen_tick = (notes[i].tick - t0) / 4; // 384 -> 96 ppqn
      int k = gen_pulse_notes_at(&gt, (u32)ons, gen_tick, expected);
      if( k != 1 || expected[0] != notes[i].note )
        ++wrong;
      if( gen_phrase_offset(&gt, gen_tick) != 0 )
        ++shifted;
      ++ons;
    }
    int ok = ons >= 10 && !wrong && shifted > 0;
    printf("%s: played %d notes with phrase, %d shifted by it, %d wrong\n", ok ? "ok  " : "FAIL", ons, shifted, wrong);
    failed |= !ok;
  }
  EMU_INPUT_EncoderAdd(3, -2); // range 0 again for the repeat test
  run_ms(100);

  // repeat view (SELECT): 3 repeats (GP2 +3) at 1/32, ramp +10 (GP5):
  // each pulse is followed by 3 repeats 48 ticks apart, velocity 110, 120,
  // 127; choke mode: the mono arpeggio goes on through the repeats
  click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(2, 3);
  run_ms(50);
  EMU_INPUT_EncoderAdd(5, 10);
  run_ms(200);
  SEQ_GEN_TrackGet(track, &gt);
  EMU_LCD_LineGet(0, 1, line0);
  EMU_LCD_LineGet(1, 0, line);
  char line1r[41];
  EMU_LCD_LineGet(1, 1, line1r);
  int rep_ok = gt.repeats == 3 && gt.ramp == 10 && gt.rep_division == GEN_DIV_1_32 && !(gt.flags & GEN_FLAG_TAIL);
  int rep_lcd_ok = strncmp(line0, "G1T1     3 1/32  --- +10    0 Choke", 35) == 0 &&
    strncmp(line, "Tck  12  24  36", 15) == 0 && strncmp(line1r, "Vel 110 120 127", 15) == 0;
  printf("%s: Gen repeat view: %d repeats, ramp %+d, LCD \"%s\" \"%s\" \"%s\"\n",
         (rep_ok && rep_lcd_ok) ? "ok  " : "FAIL", gt.repeats, gt.ramp, line0, line, line1r);
  failed |= !(rep_ok && rep_lcd_ok);

  EMU_MIDI_TxCaptureStart(USB0);
  EMU_MIDI_TerminalInput("play");
  run_ms(2000);
  EMU_MIDI_TerminalInput("stop");
  run_ms(200);
  n = EMU_MIDI_TxCaptureGet(notes, 256);
  {
    static const u8 arp[6] = { 62, 65, 69, 65, 69, 74 };
    static const u8 vel[4] = { 100, 110, 120, 127 };
    int ons = 0, wrong_note = 0, wrong_time = 0, wrong_vel = 0;
    u32 t0 = 0, pulse_tick = 0;
    for(int i=0; i<n; ++i) {
      if( !notes[i].velocity )
        continue;
      if( ons == 0 )
        t0 = notes[i].tick;
      int k = ons % 4; // 0 = pulse, 1..3 = repeats
      u32 rel = notes[i].tick - t0;
      if( k == 0 ) {
        pulse_tick = rel;
        if( rel % 96 )
          ++wrong_time;
      } else if( rel != pulse_tick + 48 * k )
        ++wrong_time;
      if( notes[i].velocity != vel[k] )
        ++wrong_vel;
      if( notes[i].note != arp[ons % 6] )
        ++wrong_note;
      ++ons;
    }
    int ok = ons >= 12 && !wrong_note && !wrong_time && !wrong_vel;
    printf("%s: played %d notes with repeats: wrong notes %d, timing %d, velocity %d\n",
           ok ? "ok  " : "FAIL", ons, wrong_note, wrong_time, wrong_vel);
    failed |= !ok;
  }

  // infinite repeats run until GP16 stops them (sequencer kept running)
  EMU_INPUT_EncoderAdd(2, GEN_REPEATS_INF);
  run_ms(100);
  EMU_MIDI_TerminalInput("play");
  run_ms(300);
  int running = SEQ_GEN_RepeatsActive(track);
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[15]) )
    click_button(seq_hwcfg_button.gp[15]);
  else
    SEQ_GEN_RepeatsStop(track);
  int stopped = !SEQ_GEN_RepeatsActive(track);
  EMU_MIDI_TerminalInput("stop");
  run_ms(200);
  int inf_ok = running && stopped;
  printf("%s: infinite repeats running %d, stopped by GP16 %d\n",
         inf_ok ? "ok  " : "FAIL", running, stopped);
  failed |= !inf_ok;

  // groove view (SELECT, repeats off first): accent +100 (GP3), timing +50
  // (GP5): steps 0 2 4 7 10 13 get the Beat profile velocities, the odd
  // 16ths (7, 13) are 6 generator ticks = 24 sequencer ticks late; with
  // timing -50 they are early (generator lookahead)
  EMU_INPUT_EncoderAdd(2, -60);
  run_ms(50);
  click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(3, 100);
  run_ms(50);
  EMU_INPUT_EncoderAdd(5, 50);
  run_ms(200);
  SEQ_GEN_TrackGet(track, &gt);
  EMU_LCD_LineGet(0, 1, line0);
  EMU_LCD_LineGet(1, 1, line);
  int grv_ok = gt.repeats == 0 && gt.accent == 100 && gt.timing == 50 && gt.groove == GEN_GROOVE_BEAT;
  int grv_lcd_ok = strcmp(line0, "G1T1 Beat +100  ---  +50   x1    0    0 ") == 0 &&
    strncmp(line, "   0 9 0 7 0 9 0 7 0 9 0 7 0 9 0 7 3", 36) == 0;
  printf("%s: Gen groove view: %s, accent %+d, timing %+d, LCD \"%s\" \"%s\"\n",
         (grv_ok && grv_lcd_ok) ? "ok  " : "FAIL", gen_groove_name(gt.groove), gt.accent, gt.timing, line0, line);
  failed |= !(grv_ok && grv_lcd_ok);

  for(int pass=0; pass<2; ++pass) {
    static const int step_of[6] = { 0, 2, 4, 7, 10, 13 };
    static const u8 vel[6] = { 127, 100, 127, 5, 100, 5 };
    if( pass == 1 ) {
      EMU_INPUT_EncoderAdd(5, -100); // timing -50
      run_ms(100);
    }
    int shift = pass ? -24 : 24;
    EMU_MIDI_TxCaptureStart(USB0);
    EMU_MIDI_TerminalInput("play");
    run_ms(2500);
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    n = EMU_MIDI_TxCaptureGet(notes, 256);
    int ons = 0, wrong_time = 0, wrong_vel = 0;
    u32 t0 = 0;
    for(int i=0; i<n; ++i) {
      if( !notes[i].velocity )
        continue;
      if( ons == 0 )
        t0 = notes[i].tick;
      int k = ons % 6, loop = ons / 6;
      long expected = (long)(loop * 16 + step_of[k]) * 96 + ((step_of[k] & 1) ? shift : 0);
      // events scheduled ahead leave the SEQ's MIDI out queue as soon as
      // the BPM tick reaches their timestamp, immediate ones one tick
      // later: +/-1 tick
      long dt = (long)(notes[i].tick - t0) - expected;
      if( dt < -1 || dt > 1 ) {
        ++wrong_time;
        printf("      note %d (step %d): at %ld, expected %ld\n", ons, step_of[k], (long)(notes[i].tick - t0), expected);
      }
      if( notes[i].velocity != vel[k] )
        ++wrong_vel;
      ++ons;
    }
    int ok = ons >= 8 && !wrong_time && !wrong_vel;
    printf("%s: played %d notes with groove, timing %+d: wrong timing %d, velocity %d\n",
           ok ? "ok  " : "FAIL", ons, pass ? -50 : 50, wrong_time, wrong_vel);
    failed |= !ok;
  }

  // groove view: GP16 picks a new probability phase
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[15]) ) {
    char hdr[41];
    SEQ_GEN_TrackGet(track, &gt);
    u8 phase0 = gt.prob_phase;
    EMU_LCD_LineGet(1, 0, hdr);
    click_button(seq_hwcfg_button.gp[15]);
    run_ms(50);
    SEQ_GEN_TrackGet(track, &gt);
    int ok = gt.prob_phase != phase0 && strcmp(&hdr[33], "  New  ") == 0;
    printf("%s: groove view GP16: probability phase %d -> %d, LCD \"%s\"\n",
           ok ? "ok  " : "FAIL", phase0, gt.prob_phase, hdr);
    failed |= !ok;
  }

  // cycle view (SELECT): 2 cycles (GP2), edit slot 2 (GP3), back to the
  // rhythm view (SELECT) and transpose +3 (GP9) only in slot 2
  click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(2, -2);
  run_ms(50);
  EMU_INPUT_EncoderAdd(3, 2);
  run_ms(100);
  EMU_LCD_LineGet(0, 1, line0);
  EMU_LCD_LineGet(1, 1, line);
  gen_cycles_t cy;
  SEQ_GEN_CyclesGet(track, &cy);
  char label[41];
  EMU_LCD_LineGet(0, 0, label);
  int cyc_lcd_ok = strncmp(label, "Cy2  Cyc. Edit", 14) == 0 && strcmp(line0, "G1T1    2    2 Edit   Off   -  0/48     ") == 0 &&
    strncmp(line, " o o . . . . . . . . . . . . . .", 32) == 0;
  printf("%s: Gen cycle view: %d cycles, LCD \"%s\" \"%s\"\n",
         (cyc_lcd_ok && cy.num_cycles == 2) ? "ok  " : "FAIL", cy.num_cycles, line0, line);
  failed |= !(cyc_lcd_ok && cy.num_cycles == 2);

  click_button(seq_hwcfg_button.select); // random view
  click_button(seq_hwcfg_button.select); // rhythm view
  click_button(seq_hwcfg_button.select); // pitch view
  run_ms(100);
  gen_track_t base;
  SEQ_GEN_TrackGet(track, &base);
  EMU_INPUT_EncoderAdd(4, 3); // transpose
  run_ms(100);
  SEQ_GEN_TrackGet(track, &gt);
  SEQ_GEN_CyclesGet(track, &cy);
  int ov = 0, has_ov = gen_cycle_get(&cy, 1, GEN_P_TRANSPOSE, &ov);
  int cedit_ok = gen_track_equal(&gt, &base) && has_ov && ov == base.transpose + 3 &&
    gen_cycle_edits(&cy, 0) == 0;
  printf("%s: cycle edit: transpose of slot 2 %d (track %d, unchanged %d)\n",
         cedit_ok ? "ok  " : "FAIL", ov, base.transpose, gen_track_equal(&gt, &base));
  failed |= !cedit_ok;

  // play 3 loops: the notes of loop 2 differ from loops 1 and 3, which are equal
  {
    EMU_MIDI_TxCaptureStart(USB0);
    EMU_MIDI_TerminalInput("play");
    run_ms(6500);
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    n = EMU_MIDI_TxCaptureGet(notes, 256);
    int cnt[3] = { 0, 0, 0 }, sum[3] = { 0, 0, 0 };
    u32 t0 = 0;
    int first = 1;
    for(int i=0; i<n; ++i) {
      if( !notes[i].velocity )
        continue;
      if( first ) { t0 = notes[i].tick; first = 0; }
      int loop = (int)((notes[i].tick - t0 + 48) / 1536);
      if( loop < 3 ) {
        ++cnt[loop];
        sum[loop] += notes[i].note;
      }
    }
    int ok = cnt[0] > 0 && cnt[0] == cnt[1] && cnt[1] == cnt[2] &&
      sum[0] == sum[2] && sum[1] > sum[0];
    printf("%s: cycles played: notes per loop %d %d %d, note sums %d %d %d\n",
           ok ? "ok  " : "FAIL", cnt[0], cnt[1], cnt[2], sum[0], sum[1], sum[2]);
    failed |= !ok;
  }

  // outside of cycle edit (SELECT x5 to the cycle view, edit Off): transpose
  // -1 on the track moves the override of slot 2 as well
  for(int i=0; i<5; ++i)
    click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(3, -2);
  run_ms(50);
  for(int i=0; i<3; ++i)
    click_button(seq_hwcfg_button.select); // random, rhythm, pitch view
  run_ms(50);
  EMU_INPUT_EncoderAdd(4, -1);
  run_ms(100);
  SEQ_GEN_TrackGet(track, &gt);
  SEQ_GEN_CyclesGet(track, &cy);
  gen_cycle_get(&cy, 1, GEN_P_TRANSPOSE, &ov);
  int follow_ok = gt.transpose == base.transpose - 1 && ov == base.transpose + 2;
  printf("%s: relative edit of all cycles: track %d, slot 2 %d\n",
         follow_ok ? "ok  " : "FAIL", gt.transpose, ov);
  failed |= !follow_ok;

  // GP buttons in the cycle view: Mute (GP4 +1) slot 1, Clear (GP4 +1) slot 2
  for(int i=0; i<5; ++i)
    click_button(seq_hwcfg_button.select);
  run_ms(100);
  EMU_INPUT_EncoderAdd(4, 1);
  run_ms(50);
  int mute_ok = 0, clear_ok = 0;
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[0]) ) {
    click_button(seq_hwcfg_button.gp[0]);
    run_ms(50);
    EMU_INPUT_EncoderAdd(4, 1);
    run_ms(50);
    click_button(seq_hwcfg_button.gp[1]);
    run_ms(100);
    SEQ_GEN_CyclesGet(track, &cy);
    mute_ok = gen_cycle_muted(&cy, 0) && !gen_cycle_muted(&cy, 1);
    clear_ok = gen_cycle_edits(&cy, 1) == 0;
    EMU_LCD_LineGet(1, 1, line);
    printf("%s: cycle buttons: slot 1 muted %d, slot 2 cleared %d, LCD \"%s\"\n",
           (mute_ok && clear_ok) ? "ok  " : "FAIL", mute_ok, clear_ok, line);
    failed |= !(mute_ok && clear_ok);
  }
  EMU_INPUT_EncoderAdd(4, -2); // action Edit again
  run_ms(50);

  // cycle edit only on the slots that play (2 cycles): GP3 +10 stops at
  // slot 2, GP5 (slot 5) is ignored, Cycles -1 (GP2) ends the edit of slot 2
  {
    char e2[41], e5[41], e_off[41];
    EMU_INPUT_EncoderAdd(3, 10);
    run_ms(50);
    EMU_LCD_LineGet(0, 0, e2);
    if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[4]) )
      click_button(seq_hwcfg_button.gp[4]);
    run_ms(50);
    EMU_LCD_LineGet(0, 0, e5);
    EMU_INPUT_EncoderAdd(2, -1);
    run_ms(50);
    EMU_LCD_LineGet(0, 0, e_off);
    EMU_INPUT_EncoderAdd(2, 1); // 2 cycles again
    run_ms(50);
    SEQ_GEN_CyclesGet(track, &cy);
    int lim_ok = strncmp(e2, "Cy2  ", 5) == 0 && strncmp(e5, "Cy2  ", 5) == 0 &&
      strncmp(e_off, "Trk. ", 5) == 0 && cy.num_cycles == 2;
    printf("%s: cycle edit limited to the cycles: \"%.5s\" GP5 \"%.5s\" Cycles 1 \"%.5s\"\n",
           lim_ok ? "ok  " : "FAIL", e2, e5, e_off);
    failed |= !lim_ok;
  }

  // random view (SELECT): pitch lane (default) amount -100 (GP3): every
  // loop moves the notes, the timing stays. Cycles off meanwhile.
  {
    gen_cycles_t cy_saved, one;
    SEQ_GEN_CyclesGet(track, &cy_saved);
    gen_cycles_init(&one);
    one.num_cycles = 1;
    SEQ_GEN_CyclesSet(track, &one);

    rec_note_t plain[128], rnd[128];
    int np = 0, nr = 0;
    for(int pass=0; pass<2; ++pass) {
      if( pass == 1 ) {
        click_button(seq_hwcfg_button.select);
        run_ms(100);
        EMU_INPUT_EncoderAdd(3, -100);
        run_ms(100);
      }
      EMU_MIDI_TxCaptureStart(USB0);
      EMU_MIDI_TerminalInput("play");
      run_ms(4500);
      EMU_MIDI_TerminalInput("stop");
      run_ms(200);
      n = EMU_MIDI_TxCaptureGet(notes, 256);
      int k = 0;
      for(int i=0; i<n && k<128; ++i)
        if( notes[i].velocity ) {
          (pass ? rnd : plain)[k].tick = notes[i].tick;
          (pass ? rnd : plain)[k].note = notes[i].note;
          ++k;
        }
      if( pass ) nr = k; else np = k;
    }
    gen_random_t r;
    SEQ_GEN_RandomGet(track, &r);
    EMU_LCD_LineGet(0, 1, line0);
    EMU_LCD_LineGet(1, 1, line);
    int lcd_ok = strcmp(line0, "G1T1 Pitch -100   0    0%   0% 1/16  Off") == 0 &&
      strlen(line) == 40 && strcmp(&line[33], "  New  ") == 0;
    int same_time = np == nr && np > 12, moved = 0;
    for(int i=0; i<np && i<nr; ++i) {
      if( (rnd[i].tick - rnd[0].tick) != (plain[i].tick - plain[0].tick) )
        same_time = 0;
      moved += rnd[i].note != plain[i].note;
    }
    int ok = gen_random_amount(&r, GEN_R_PITCH) == -100 && lcd_ok && same_time && moved > np / 4;
    printf("%s: Gen random view: pitch lane %d, %d/%d notes moved, timing kept %d, LCD \"%s\" \"%s\"\n",
           ok ? "ok  " : "FAIL", gen_random_amount(&r, GEN_R_PITCH), moved, np, same_time, line0, line);
    failed |= !ok;

    // GP1 selects the steps lane, GP16 makes new values
    int btn_ok = 1;
    if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[0]) ) {
      gen_random_t before = r;
      click_button(seq_hwcfg_button.gp[0]);
      run_ms(50);
      EMU_LCD_LineGet(0, 1, line0);
      click_button(seq_hwcfg_button.gp[15]);
      run_ms(50);
      SEQ_GEN_RandomGet(track, &r);
      btn_ok = strncmp(line0, "G1T1 Steps  off   0 ", 20) == 0 &&
        memcmp(r.lane[GEN_R_PITCH].value, before.lane[GEN_R_PITCH].value, GEN_LANE_STEPS) != 0 &&
        gen_random_amount(&r, GEN_R_PITCH) == -100;
      printf("%s: random buttons: GP1 -> steps lane, GP16 -> new values, LCD \"%s\"\n",
             btn_ok ? "ok  " : "FAIL", line0);
      failed |= !btn_ok;
      click_button(seq_hwcfg_button.gp[5]); // pitch lane again

      // GP8: lock the pitch lane; GP16 makes new values for the others
      EMU_INPUT_EncoderAdd(8, 1);
      run_ms(50);
      EMU_LCD_LineGet(0, 1, line0);
      gen_random_t locked;
      SEQ_GEN_RandomGet(track, &locked);
      click_button(seq_hwcfg_button.gp[15]);
      run_ms(50);
      SEQ_GEN_RandomGet(track, &r);
      int lock_ok = gen_random_locked(&r, GEN_R_PITCH) && strcmp(&line0[35], "  On ") == 0 &&
        memcmp(r.lane[GEN_R_PITCH].value, locked.lane[GEN_R_PITCH].value, GEN_LANE_STEPS) == 0 &&
        memcmp(r.lane[GEN_R_STEPS].value, locked.lane[GEN_R_STEPS].value, GEN_LANE_STEPS) != 0;
      EMU_INPUT_EncoderAdd(8, -1);
      run_ms(50);
      SEQ_GEN_RandomGet(track, &r);
      lock_ok = lock_ok && !gen_random_locked(&r, GEN_R_PITCH);
      printf("%s: random lane lock (GP8): pitch lane kept by GP16 new values, unlocked again, LCD \"%s\"\n",
             lock_ok ? "ok  " : "FAIL", line0);
      failed |= !lock_ok;

      // GP15: the channel lane; amount +100 spreads the notes over the
      // channels after the track's (16 at most), off again: one channel
      click_button(seq_hwcfg_button.gp[14]);
      run_ms(50);
      EMU_LCD_LineGet(0, 1, line0);
      EMU_INPUT_EncoderAdd(3, 100);
      run_ms(50);
      SEQ_GEN_RandomGet(track, &r);
      int chan_amount = gen_random_amount(&r, GEN_R_CHANNEL);
      u8 base = SEQ_CC_Get(track, SEQ_CC_MIDI_CHANNEL) & 0x0f;
      EMU_MIDI_TxCaptureStart(USB0);
      EMU_MIDI_TerminalInput("play");
      run_ms(3000);
      EMU_MIDI_TerminalInput("stop");
      run_ms(200);
      n = EMU_MIDI_TxCaptureGet(notes, 256);
      int used[16] = {0}, distinct = 0, ons = 0, offs_ok = 1;
      for(int i=0; i<n; ++i) {
        if( notes[i].is_cc )
          continue;
        if( notes[i].velocity ) {
          ++ons;
          used[notes[i].chn & 0x0f] = 1;
          // its note off on the same channel
          int found = 0;
          for(int j=i+1; j<n && !found; ++j)
            found = !notes[j].is_cc && !notes[j].velocity && notes[j].note == notes[i].note &&
              notes[j].chn == notes[i].chn;
          offs_ok &= found;
        }
      }
      for(int c=0; c<16; ++c)
        distinct += used[c];
      EMU_INPUT_EncoderAdd(3, -100);
      run_ms(50);
      SEQ_GEN_RandomGet(track, &r);
      int chan_ok = strncmp(line0, "G1T1 Chan. ", 11) == 0 && chan_amount == 100 && ons > 8 &&
        distinct >= 4 && offs_ok && gen_random_amount(&r, GEN_R_CHANNEL) == 0;
      printf("%s: random channel lane (GP15): amount %d, %d notes on %d channels (base %d), note offs on the same channel %d, LCD \"%s\"\n",
             chan_ok ? "ok  " : "FAIL", chan_amount, ons, distinct, base + 1, offs_ok, line0);
      failed |= !chan_ok;
      click_button(seq_hwcfg_button.gp[5]); // pitch lane again

      // a pattern from before the channel lane (version 1, 14 lanes; junk
      // behind the old block): the new lane is upgraded in place and off
      {
        gen_random_t saved, v1;
        SEQ_GEN_RandomGet(track, &saved);
        v1 = saved;
        v1.version = 1;
        memset(&v1.lane[GEN_R_CHANNEL], 0x5a, sizeof(gen_lane_t));
        SEQ_GEN_RandomSet(track, &v1);
        gen_random_t up;
        SEQ_GEN_RandomGet(track, &up);
        const u8 *mem = (const u8 *)&seq_par_layer_value[track][SEQ_GEN_RANDOM_OFFSET + 2];
        int up_ok = up.version == GEN_RANDOM_VERSION && gen_random_amount(&up, GEN_R_CHANNEL) == 0 &&
          gen_random_amount(&up, GEN_R_PITCH) == gen_random_amount(&saved, GEN_R_PITCH) &&
          mem[0] == GEN_RANDOM_VERSION;
        printf("%s: random lanes of version 1: upgraded in place, channel lane off %d, pitch lane kept %d\n",
               up_ok ? "ok  " : "FAIL", gen_random_amount(&up, GEN_R_CHANNEL) == 0,
               gen_random_amount(&up, GEN_R_PITCH));
        failed |= !up_ok;
        SEQ_GEN_RandomSet(track, &saved);
      }
    }

    SEQ_GEN_CyclesSet(track, &cy_saved);
  }
  click_button(seq_hwcfg_button.select); // back to the rhythm view

  // hold SELECT + GP3: voice view (no next view on release), hold SELECT +
  // GP1: rhythm view again
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[0]) ) {
    char held[41], voice[41], back[41];
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 1);
    run_ms(100);
    EMU_LCD_LineGet(0, 0, held);
    click_button(seq_hwcfg_button.gp[2]);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 0);
    run_ms(100);
    EMU_LCD_LineGet(0, 0, voice);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 1);
    run_ms(50);
    click_button(seq_hwcfg_button.gp[0]);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 0);
    run_ms(100);
    EMU_LCD_LineGet(0, 0, back);
    int ok = strncmp(held, "Rhy. PitchVoicePhr. ", 20) == 0 && strncmp(voice, "Trk. Style", 10) == 0 &&
      strncmp(back, "Trk. Stps", 9) == 0;
    printf("%s: hold SELECT + GP3 -> voice view, + GP1 -> rhythm view, LCD \"%s\" \"%s\"\n",
           ok ? "ok  " : "FAIL", held, voice);
    failed |= !ok;

    // SELECT released while a Gen CC track is visible (track 2): the hold
    // ends anyway; back on track 1 the rhythm view, not the view list
    static u8 save_par2[SEQ_PAR_MAX_BYTES];
    const u8 cc_track = 1;
    memcpy(save_par2, seq_par_layer_value[cc_track], sizeof(save_par2));
    u8 save_mode2 = SEQ_CC_Get(cc_track, SEQ_CC_MODE);
    SEQ_CC_Set(cc_track, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Gen);
    gen_track_t cc;
    gen_track_init(&cc);
    cc.kind = GEN_KIND_CC;
    SEQ_GEN_TrackSet(cc_track, &cc);
    u16 sel = ui_selected_tracks;
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 1);
    run_ms(100);
    ui_selected_tracks = 1 << cc_track;
    seq_ui_display_update_req = 1;
    run_ms(100);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 0);
    run_ms(100);
    ui_selected_tracks = sel;
    seq_ui_display_update_req = 1;
    run_ms(100);
    char after[41];
    EMU_LCD_LineGet(0, 0, after);
    memcpy(seq_par_layer_value[cc_track], save_par2, sizeof(save_par2));
    SEQ_CC_Set(cc_track, SEQ_CC_MODE, save_mode2);
    int rel_ok = strncmp(after, "Trk. Stps", 9) == 0;
    printf("%s: SELECT released on a Gen CC track: hold ended, LCD \"%s\"\n", rel_ok ? "ok  " : "FAIL", after);
    failed |= !rel_ok;
  }

  // hold ALL + GP2: edit cycle slot 2 from the rhythm view, GP2 again: off
  // (ALL may be a toggle button: then it stays on until pressed again)
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.all) && EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[0]) ) {
    char on[41], off[41];
    gen_cycles_t cy_prev, cy4;
    SEQ_GEN_CyclesGet(track, &cy_prev);
    gen_cycles_init(&cy4);
    cy4.num_cycles = 4;
    gen_cycle_mute(&cy4, 2, 1); // slot 3 muted
    SEQ_GEN_CyclesSet(track, &cy4);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.all, 1);
    run_ms(50);
    click_button(seq_hwcfg_button.gp[1]);
    run_ms(1100); // message gone
    EMU_LCD_LineGet(0, 0, on);
    // BLM: with ALL the row shows the cycle slots (not muted)
    u16 blm_slots = EMU_MATRIX_BLMActive() ? blm_green_row(0) : 0, blm_expected = 0;
    {
      gen_cycles_t cy;
      SEQ_GEN_CyclesGet(track, &cy);
      for(int i=0; i<cy.num_cycles && i<16; ++i)
        if( !gen_cycle_muted(&cy, i) && i != 1 ) // slot 2 is edited: flashes
          blm_expected |= 1 << i;
      if( EMU_MATRIX_BLMActive() )
        blm_slots &= ~(1 << 1);
      else
        blm_slots = blm_expected = 0x0009;
    }
    click_button(seq_hwcfg_button.gp[1]);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.all, 0);
    run_ms(50);
    if( seq_ui_button_state.CHANGE_ALL_STEPS ) // toggle mode: off again
      click_button(seq_hwcfg_button.all);
    run_ms(1100);
    EMU_LCD_LineGet(0, 0, off);
    int ok = strncmp(on, "Cy2  ", 5) == 0 && strncmp(off, "Trk. ", 5) == 0 && !seq_ui_button_state.CHANGE_ALL_STEPS &&
      blm_slots == blm_expected && blm_expected == 0x0009;
    SEQ_GEN_CyclesSet(track, &cy_prev);
    printf("%s: hold ALL + GP2 -> cycle slot 2 edit, again -> off (ALL %s), BLM slots %04x/%04x, LCD \"%s\" \"%s\"\n",
           ok ? "ok  " : "FAIL", seq_hwcfg_button_beh.all ? "toggles" : "held", blm_slots, blm_expected, on, off);
    failed |= !ok;
  }

  // Temp: LIVE held (or the function if the panel has no LIVE button),
  // pulses +2, release: undone; again with SELECT while held: kept
  {
    u8 has_live = EMU_INPUT_ButtonAvailable(seq_hwcfg_button.live);
    gen_track_t before, during, after, kept;
    SEQ_GEN_TrackGet(track, &before);
    if( has_live ) EMU_INPUT_ButtonSet(seq_hwcfg_button.live, 1); else SEQ_UI_GEN_TempButton(0);
    run_ms(100);
    run_ms(1500); // message gone
    char tmp[41];
    EMU_LCD_LineGet(0, 0, tmp);
    EMU_INPUT_EncoderAdd(3, 2);
    run_ms(100);
    SEQ_GEN_TrackGet(track, &during);
    if( has_live ) EMU_INPUT_ButtonSet(seq_hwcfg_button.live, 0); else SEQ_UI_GEN_TempButton(1);
    run_ms(100);
    SEQ_GEN_TrackGet(track, &after);

    if( has_live ) EMU_INPUT_ButtonSet(seq_hwcfg_button.live, 1); else SEQ_UI_GEN_TempButton(0);
    run_ms(100);
    EMU_INPUT_EncoderAdd(3, 2);
    run_ms(100);
    click_button(seq_hwcfg_button.select); // keep
    if( has_live ) EMU_INPUT_ButtonSet(seq_hwcfg_button.live, 0); else SEQ_UI_GEN_TempButton(1);
    run_ms(100);
    SEQ_GEN_TrackGet(track, &kept);
    SEQ_GEN_TrackSet(track, &before);

    run_ms(1100); // message gone
    char tmp_view[41];
    EMU_LCD_LineGet(0, 0, tmp_view);
    int ok = strncmp(tmp, "Tmp. ", 5) == 0 && during.pulses == before.pulses + 2 &&
      gen_track_equal(&after, &before) && kept.pulses == before.pulses + 2 &&
      strncmp(tmp_view, "Trk. Stps", 9) == 0;
    printf("%s: Temp (%s): pulses %d -> %d, released -> %d; SELECT kept %d, LCD \"%s\"\n",
           ok ? "ok  " : "FAIL", has_live ? "LIVE button" : "function", before.pulses, during.pulses,
           after.pulses, kept.pulses, tmp);
    failed |= !ok;
  }

  // SELECT held, then LIVE, SELECT released, LIVE released: the SELECT
  // hold has ended (no view menu on the LCD)
  {
    u8 has_live = EMU_INPUT_ButtonAvailable(seq_hwcfg_button.live);
    char sel[41];
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 1);
    run_ms(50);
    if( has_live ) EMU_INPUT_ButtonSet(seq_hwcfg_button.live, 1); else SEQ_UI_GEN_TempButton(0);
    run_ms(50);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 0);
    run_ms(50);
    if( has_live ) EMU_INPUT_ButtonSet(seq_hwcfg_button.live, 0); else SEQ_UI_GEN_TempButton(1);
    run_ms(1100); // message gone
    EMU_LCD_LineGet(0, 0, sel);
    int sel_ok = strncmp(sel, "Trk. Stps", 9) == 0;
    printf("%s: SELECT released while LIVE held: hold ended, LCD \"%s\"\n", sel_ok ? "ok  " : "FAIL", sel);
    failed |= !sel_ok;
  }

  // step locks (rhythm view): retrigger on step 9 (GP9 mode +2, GP9), then
  // one loop without and one with a lock on step 5 (GP9 mode -1, GP5, pitch
  // view transpose +2): only the note of step 5 changes
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[0]) ) {
    gen_cycles_t cy_saved, one;
    SEQ_GEN_CyclesGet(track, &cy_saved);
    gen_cycles_init(&one);
    one.num_cycles = 1;
    SEQ_GEN_CyclesSet(track, &one);
    gen_track_t base;
    SEQ_GEN_TrackGet(track, &base);

    EMU_INPUT_EncoderAdd(9, 2);
    run_ms(50);
    click_button(seq_hwcfg_button.gp[8]);
    run_ms(50);
    EMU_INPUT_EncoderAdd(9, -1);
    run_ms(50);

    rec_note_t plain[128], lck[128];
    int np = 0, nl = 0;
    for(int pass=0; pass<2; ++pass) {
      if( pass == 1 ) {
        click_button(seq_hwcfg_button.gp[4]);   // edit step 5
        run_ms(50);
        EMU_LCD_LineGet(0, 0, line0);
        click_button(seq_hwcfg_button.select);  // pitch view
        run_ms(50);
        EMU_INPUT_EncoderAdd(4, 2);
        run_ms(50);
        for(int i=0; i<7; ++i)
          click_button(seq_hwcfg_button.select); // rhythm view
        run_ms(50);
        click_button(seq_hwcfg_button.gp[4]);   // edit off
        run_ms(100);
      }
      EMU_MIDI_TxCaptureStart(USB0);
      EMU_MIDI_TerminalInput("play");
      run_ms(2200);
      EMU_MIDI_TerminalInput("stop");
      run_ms(200);
      n = EMU_MIDI_TxCaptureGet(notes, 256);
      int k = 0;
      for(int i=0; i<n && k<128; ++i)
        if( notes[i].velocity ) {
          (pass ? lck : plain)[k].tick = notes[i].tick;
          (pass ? lck : plain)[k].note = notes[i].note;
          ++k;
        }
      if( pass ) nl = k; else np = k;
    }
    gen_locks_t lk;
    SEQ_GEN_LocksGet(track, &lk);
    SEQ_GEN_TrackGet(track, &gt);
    int v = 0;
    int stored = gen_lock_get(&lk, 4, GEN_P_TRANSPOSE, &v) && v == base.transpose + 2 &&
      gen_retrig(&lk, 8) && gen_track_equal(&gt, &base);
    // pulses on steps 0 2 4 7 10 13: the 3rd note of a loop is step 5
    int same = np == nl && np >= 6, changed = 0, other = 0;
    for(int i=0; i<np && i<nl; ++i) {
      if( (i % 6) == 2 )
        changed += lck[i].note != plain[i].note;
      else
        other += lck[i].note != plain[i].note;
    }
    EMU_LCD_LineGet(1, 1, line);
    int ok = stored && same && changed > 0 && other == 0 &&
      strncmp(line0, "St5 ", 4) == 0 && strncmp(&line[6], "* - + - L - - * R - * - - * - -", 31) == 0;
    printf("%s: step lock on step 5 (transpose %d), retrigger on step 9: %d/%d notes changed, others %d, LCD \"%s\" \"%s\"\n",
           ok ? "ok  " : "FAIL", v, changed, np, other, line0, line);
    failed |= !ok;

    EMU_INPUT_EncoderAdd(9, -3); // GP buttons toggle pulses again
    run_ms(50);
    SEQ_GEN_CyclesSet(track, &cy_saved);
  }

  // saved with the pattern: one override in slot 2, slot 1 muted
  SEQ_GEN_CyclesGet(track, &cy);
  gen_cycle_set(&cy, 1, GEN_P_VELOCITY, 33);
  gen_cycle_mute(&cy, 0, 1);
  SEQ_GEN_CyclesSet(track, &cy);

  // save and load: pattern A2 of bank 1 with the Gen track. The original A2
  // is kept in group 2 meanwhile and written back afterwards
  if( SEQ_FILE_B_NumPatterns(0) > 1 ) {
    seq_pattern_t p0 = seq_pattern[0], p1 = seq_pattern[1];
    gen_track_t before, after;
    s32 st[5];
    SEQ_GEN_TrackGet(track, &before);
    MUTEX_SDCARD_TAKE;
    st[0] = SEQ_FILE_B_PatternRead(0, 1, 1, 0);                          // A2 -> group 2 (backup)
    st[1] = SEQ_FILE_B_PatternWrite(seq_file_session_name, 0, 1, 0, 0); // group 1 -> A2
    gen_cycles_t cy_before, cy_after;
    gen_random_t rn_before, rn_after;
    gen_locks_t lk_before, lk_after;
    SEQ_GEN_LocksGet(track, &lk_before);
    SEQ_GEN_CyclesGet(track, &cy_before);
    SEQ_GEN_RandomGet(track, &rn_before);
    memset(&seq_par_layer_value[track][0], 0, SEQ_GEN_STORAGE_SIZE);
    SEQ_CC_Set(track, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Normal);
    st[2] = SEQ_FILE_B_PatternRead(0, 1, 0, 0);                          // A2 -> group 1
    int mode_after = SEQ_CC_Get(track, SEQ_CC_MODE);
    int stored_after = SEQ_GEN_TrackGet(track, &after);
    int cy_stored = SEQ_GEN_CyclesGet(track, &cy_after);
    int rn_stored = SEQ_GEN_RandomGet(track, &rn_after);
    int lk_equal = SEQ_GEN_LocksGet(track, &lk_after) && memcmp(&lk_before, &lk_after, sizeof(gen_locks_t)) == 0 &&
      gen_lock_count(&lk_after, 4) == 1;
    int rn_equal = rn_stored && memcmp(&rn_before, &rn_after, sizeof(gen_random_t)) == 0 &&
      gen_random_amount(&rn_after, GEN_R_PITCH) == -100;
    int cy_equal = cy_stored && memcmp(&cy_before, &cy_after, sizeof(gen_cycles_t)) == 0 &&
      cy_after.count == 1 && gen_cycle_muted(&cy_after, 0);
    st[3] = SEQ_FILE_B_PatternWrite(seq_file_session_name, 0, 1, 1, 0); // original A2 back
    st[4] = SEQ_FILE_B_PatternRead(p0.bank, p0.pattern, 0, 0);
    SEQ_FILE_B_PatternRead(p1.bank, p1.pattern, 1, 0);
    MUTEX_SDCARD_GIVE;
    int ok = st[0] >= 0 && st[1] >= 0 && st[2] >= 0 && st[3] >= 0 && st[4] >= 0 &&
      mode_after == SEQ_CORE_TRKMODE_Gen && stored_after && gen_track_equal(&before, &after) && cy_equal && rn_equal && lk_equal;
    printf("%s: Gen track saved to A2 and loaded again: mode %d, parameters %s, cycles %s, random %s, locks %s (status %d %d %d %d %d)\n",
           ok ? "ok  " : "FAIL", mode_after, gen_track_equal(&before, &after) ? "equal" : "DIFFERENT",
           cy_equal ? "equal" : "DIFFERENT", rn_equal ? "equal" : "DIFFERENT", lk_equal ? "equal" : "DIFFERENT",
           (int)st[0], (int)st[1], (int)st[2], (int)st[3], (int)st[4]);
    if( !ok ) {
      printf("      before: steps %d pulses %d rotate %d div %d vel %d sus %d notes %d/%d scale %d tr %d add %llx del %llx\n",
             before.steps, before.pulses, before.rotate, before.division, before.velocity, before.sustain, before.num_pitches, before.pitches[0], before.scale, before.transpose,
             (unsigned long long)before.add_mask, (unsigned long long)before.del_mask);
      printf("      after:  steps %d pulses %d rotate %d div %d vel %d sus %d notes %d/%d scale %d tr %d add %llx del %llx\n",
             after.steps, after.pulses, after.rotate, after.division, after.velocity, after.sustain, after.num_pitches, after.pitches[0], after.scale, after.transpose,
             (unsigned long long)after.add_mask, (unsigned long long)after.del_mask);
    }
    failed |= !ok;
  }

  // COPY on the Gen page, PASTE on track 2: a Gen track with the same Gen
  // data (not only the steps within the track length); CLEAR on track 2:
  // no Gen data left. Both settings of "Paste and Clear button will modify":
  // with Only Steps the mode is not pasted, so track 2 is a Gen track before
  {
    static u8 save_par[SEQ_PAR_MAX_BYTES], save_trg[SEQ_TRG_MAX_BYTES];
    u8 save_cc[128];
    const u8 dst = 1;
    memcpy(save_par, seq_par_layer_value[dst], sizeof(save_par));
    memcpy(save_trg, seq_trg_layer_value[dst], sizeof(save_trg));
    for(int i=0; i<128; ++i) save_cc[i] = SEQ_CC_Get(dst, i);
    u16 sel = ui_selected_tracks;
    u8 prev_clr_all = seq_core_options.PASTE_CLR_ALL;

    for(int clr_all=1; clr_all>=0; --clr_all) {
      seq_core_options.PASTE_CLR_ALL = clr_all;
      if( !clr_all )
        SEQ_CC_Set(dst, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Gen);
      SEQ_CC_Set(track, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Gen);
      gen_track_t src;
      gen_track_init(&src);
      src.pulses = 7 - clr_all;
      SEQ_GEN_TrackSet(track, &src);
      SEQ_UI_PageSet(SEQ_UI_PAGE_GEN);
      ui_selected_tracks = 1 << track;
      SEQ_UI_UTIL_CopyButton(0);
      SEQ_UI_UTIL_CopyButton(1);
      ui_selected_tracks = 1 << dst;
      SEQ_UI_UTIL_PasteButton(0);
      SEQ_UI_UTIL_PasteButton(1);
      run_ms(100);
      int same_mem = memcmp(seq_par_layer_value[dst], seq_par_layer_value[track], SEQ_GEN_STORAGE_SIZE) == 0;
      gen_track_t a, b;
      int st_a = SEQ_GEN_TrackGet(track, &a), st_b = SEQ_GEN_TrackGet(dst, &b);
      int mode_b = SEQ_CC_Get(dst, SEQ_CC_MODE);
      SEQ_UI_UTIL_ClearButton(0);
      SEQ_UI_UTIL_ClearButton(1);
      run_ms(100);
      gen_track_t c;
      int st_c = SEQ_GEN_TrackGet(dst, &c);
      int mode_c = SEQ_CC_Get(dst, SEQ_CC_MODE);
      int ok = mode_b == SEQ_CORE_TRKMODE_Gen && same_mem && st_a == 1 && st_b == 1 && gen_track_equal(&a, &b) &&
        b.pulses == src.pulses && st_c == 0;
      printf("%s: COPY/PASTE Gen track 1 -> 2 (%s): mode %d, Gen memory same %d, pulses %d; CLEAR: mode %d, Gen data %s\n",
             ok ? "ok  " : "FAIL", clr_all ? "Complete Track" : "Only Steps", mode_b, same_mem, b.pulses, mode_c,
             st_c ? "LEFT" : "gone");
      failed |= !ok;
    }

    // a normal track (3) whose first two notes look like the Gen header
    // ('G' 'N' = B4 F#5), pasted with Only Steps onto the Gen track 2: only
    // its steps are pasted, not a whole Gen block
    {
      const u8 src2 = 2;
      static u8 save_par3[SEQ_PAR_MAX_BYTES];
      memcpy(save_par3, seq_par_layer_value[src2], sizeof(save_par3));
      u8 save_mode3 = SEQ_CC_Get(src2, SEQ_CC_MODE);
      SEQ_CC_Set(src2, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Normal);
      memset(seq_par_layer_value[src2], 0x33, SEQ_PAR_MAX_BYTES);
      seq_par_layer_value[src2][0] = SEQ_GEN_STORAGE_MAGIC0;
      seq_par_layer_value[src2][1] = SEQ_GEN_STORAGE_MAGIC1;
      seq_core_options.PASTE_CLR_ALL = 0;
      SEQ_CC_Set(dst, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Gen);
      gen_track_t g7;
      gen_track_init(&g7);
      g7.pulses = 7;
      SEQ_GEN_TrackSet(dst, &g7);
      ui_selected_tracks = 1 << src2;
      SEQ_UI_UTIL_CopyButton(0);
      SEQ_UI_UTIL_CopyButton(1);
      ui_selected_tracks = 1 << dst;
      SEQ_UI_UTIL_PasteButton(0);
      SEQ_UI_UTIL_PasteButton(1);
      run_ms(100);
      int block = memcmp(seq_par_layer_value[dst], seq_par_layer_value[src2], SEQ_GEN_STORAGE_SIZE) == 0;
      memcpy(seq_par_layer_value[src2], save_par3, sizeof(save_par3));
      SEQ_CC_Set(src2, SEQ_CC_MODE, save_mode3);
      printf("%s: PASTE of a normal track with a Gen-like header onto a Gen track: whole block copied %d\n",
             block ? "FAIL" : "ok  ", block);
      failed |= block;
    }

    seq_core_options.PASTE_CLR_ALL = prev_clr_all;
    memcpy(seq_par_layer_value[dst], save_par, sizeof(save_par));
    memcpy(seq_trg_layer_value[dst], save_trg, sizeof(save_trg));
    for(int i=0; i<128; ++i) SEQ_CC_Set(dst, i, save_cc[i]);
    ui_selected_tracks = sel;
  }

  // Length (cycle view, GP5): 1/4 bar plays steps 1-4 only; CLEAR: random
  // start (the next step is a random one)
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[6]) && EMU_INPUT_ButtonAvailable(seq_hwcfg_button.clear) ) {
    memset(&seq_par_layer_value[track][0], 0, SEQ_GEN_STORAGE_SIZE);
    gen_track_t g;
    gen_track_init(&g);
    g.pulses = 16;
    SEQ_GEN_TrackSet(track, &g);
    SEQ_UI_PageSet(SEQ_UI_PAGE_GEN);
    run_ms(100);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 1); // hold SELECT + GP7: cycle view
    run_ms(50);
    click_button(seq_hwcfg_button.gp[6]);
    EMU_INPUT_ButtonSet(seq_hwcfg_button.select, 0);
    run_ms(100);
    EMU_INPUT_EncoderAdd(5, 3);
    run_ms(100);
    EMU_LCD_LineGet(0, 0, line0);
    EMU_LCD_LineGet(0, 1, line);
    SEQ_GEN_TrackGet(track, &g);
    int max_step = -1, restarts = 0;
    s32 prev = -1;
    EMU_MIDI_TerminalInput("play");
    for(int i=0; i<300; ++i) {
      run_ms(10);
      s32 p = SEQ_GEN_PlayedStepGet(track);
      if( p > max_step ) max_step = p;
      if( p == 0 && prev == 3 ) ++restarts;
      prev = p;
    }
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    int len_ok = g.length == 3 && max_step == 3 && restarts >= 3 &&
      strncmp(line0, "Trk. Cyc. Edit Act. Len.", 24) == 0 && strncmp(&line[20], "  1/4", 5) == 0;
    printf("%s: Gen length (GP5) 1/4 bar: steps up to %d, %d restarts, LCD \"%s\"\n",
           len_ok ? "ok  " : "FAIL", max_step + 1, restarts, line);
    failed |= !len_ok;

    // length off; CLEAR while playing: the next step is a random one (3
    // tries: a jump may land on the next step)
    EMU_INPUT_EncoderAdd(5, -10);
    run_ms(100);
    int jumped = 0, tries = 0;
    char seen[64] = "";
    EMU_MIDI_TerminalInput("play");
    run_ms(300);
    for(; tries<3 && !jumped; ++tries) {
      // pressed for 50 mS (button matrices are scanned slower); the steps
      // played meanwhile and after it: one of them out of order
      s32 last = SEQ_GEN_PlayedStepGet(track);
      EMU_INPUT_ButtonSet(seq_hwcfg_button.clear, 1);
      for(int i=0; i<80; ++i) {
        if( i == 10 )
          EMU_INPUT_ButtonSet(seq_hwcfg_button.clear, 0);
        run_ms(5);
        s32 p = SEQ_GEN_PlayedStepGet(track);
        if( p != last ) {
          if( p != (last + 1) % 16 ) {
            jumped = 1;
            if( strlen(seen) < 48 )
              sprintf(seen + strlen(seen), " %d>%d@%d", (int)last + 1, (int)p + 1, 5 * (i + 1));
          }
          last = p;
        }
      }
      run_ms(100);
    }
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    SEQ_GEN_TrackGet(track, &g);
    int clr_ok = jumped && g.length == GEN_LENGTH_OFF && SEQ_CC_Get(track, SEQ_CC_MODE) == SEQ_CORE_TRKMODE_Gen &&
      g.pulses == 16;
    printf("%s: CLEAR on the Gen page: random start %d (%d tries:%s), track kept %d\n",
           clr_ok ? "ok  " : "FAIL", jumped, tries, seen, g.pulses == 16);
    failed |= !clr_ok;
    click_button(seq_hwcfg_button.select); // random view
    click_button(seq_hwcfg_button.select); // rhythm view
  }

  // CC and FX tracks: a fresh Gen track, GP6 in the Track Mode page again
  // switches the type
  if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.gp[5]) ) {
    SEQ_CC_Set(track, SEQ_CC_MODE, SEQ_CORE_TRKMODE_Gen);
    SEQ_CC_Set(track, SEQ_CC_MIDI_PORT, USB0);
    SEQ_CC_Set(track, SEQ_CC_MIDI_CHANNEL, 15);
    seq_core_trk_muted = 0xffff & ~(1 << track);
    memset(&seq_par_layer_value[track][0], 0, SEQ_GEN_STORAGE_SIZE);
    gen_track_t g;
    gen_track_init(&g);
    g.pulses = 4;
    SEQ_GEN_TrackSet(track, &g);

    SEQ_UI_PageSet(SEQ_UI_PAGE_TRKMODE);
    run_ms(100);
    click_button(seq_hwcfg_button.gp[5]);
    run_ms(100);
    EMU_LCD_LineGet(0, 0, line);
    SEQ_GEN_TrackGet(track, &g);
    int kind_ok = g.kind == GEN_KIND_CC && strstr(line, ">Gen CC<") != NULL;
    printf("%s: Track Mode page, GP6 again -> Gen CC, LCD \"%s\"\n", kind_ok ? "ok  " : "FAIL", line);
    failed |= !kind_ok;

    // CC view: GP2 +10 sends CC70 = 74 at once, GP3 button = preset on
    // knob 2 (CC71 = 64), GP16 +2 = random amount, GP4 +100 on knob 3 (CC72)
    SEQ_UI_PageSet(SEQ_UI_PAGE_GEN);
    run_ms(100);
    EMU_MIDI_TxCaptureStartCC(USB0);
    EMU_INPUT_EncoderAdd(2, 10);
    run_ms(100);
    n = EMU_MIDI_TxCaptureGet(notes, 256);
    int live_ok = n >= 1 && notes[n-1].is_cc && notes[n-1].note == 70 && notes[n-1].velocity == 74 &&
      notes[n-1].chn == 15;
    EMU_LCD_LineGet(0, 0, line0);
    EMU_LCD_LineGet(0, 1, line);
    int cclcd_ok = strncmp(line0, "Trk.  #70  #71  #72", 19) == 0 && strncmp(line, "G1T1    74   64", 15) == 0;
    printf("%s: Gen CC view: knob 1 -> CC70 %d sent at once (%d events), LCD \"%s\" \"%s\"\n",
           (live_ok && cclcd_ok) ? "ok  " : "FAIL", n ? notes[n-1].velocity : -1, n, line0, line);
    failed |= !(live_ok && cclcd_ok);

    click_button(seq_hwcfg_button.gp[2]);
    run_ms(50);
    EMU_INPUT_EncoderAdd(16, 2);
    run_ms(50);
    EMU_INPUT_EncoderAdd(4, 100);
    run_ms(100);
    EMU_LCD_LineGet(0, 1, line);
    EMU_MIDI_TxCaptureStartCC(USB0);
    EMU_MIDI_TerminalInput("play");
    run_ms(1500);
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    n = EMU_MIDI_TxCaptureGet(notes, 256);
    int presets = 0, lane = 0, note_ons = 0, values[128] = { 0 }, distinct = 0;
    for(int i=0; i<n; ++i) {
      if( !notes[i].is_cc ) {
        note_ons += notes[i].velocity > 0;
        continue;
      }
      if( notes[i].note == 71 && notes[i].velocity == 64 && lane == 0 )
        ++presets;
      if( notes[i].note == 72 ) {
        ++lane;
        if( !values[notes[i].velocity]++ )
          ++distinct;
      }
    }
    int ccplay_ok = presets == 1 && lane >= 8 && distinct >= 4 && note_ons == 0 &&
      strncmp(&line[15], " +100", 5) == 0;
    printf("%s: Gen CC track played: preset CC71 sent %d, CC72 lane %d events (%d values), notes %d, LCD \"%s\"\n",
           ccplay_ok ? "ok  " : "FAIL", presets, lane, distinct, note_ons, line);
    failed |= !ccplay_ok;

    // Rate mode (GP16 +3): GP4 -12 = 4 steps; Step mode (GP16 +1): GP3
    // selects step 3, knob 1 (GP2) +6 locks CC70 to 80 there (the knob is
    // 74); played: 80 on step 3, 74 on step 4; CLEAR removes the locks
    if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.clear) ) {
      char rate[41];
      EMU_INPUT_EncoderAdd(16, 3);
      run_ms(50);
      EMU_INPUT_EncoderAdd(4, -12);
      run_ms(100);
      EMU_LCD_LineGet(0, 0, line0);
      EMU_LCD_LineGet(0, 1, rate);
      int rate_ok = strncmp(line0, "Trk. Rate Evo. Stps Div.", 24) == 0 && strncmp(&rate[15], "   4 1/16", 9) == 0;
      EMU_INPUT_EncoderAdd(16, 1);
      run_ms(50);
      click_button(seq_hwcfg_button.gp[2]);
      run_ms(50);
      EMU_INPUT_EncoderAdd(2, 6);
      run_ms(100);
      char mode[41];
      EMU_LCD_LineGet(0, 0, line0);
      EMU_LCD_LineGet(0, 1, line);
      EMU_LCD_LineGet(1, 1, mode);
      gen_locks_t lk;
      int lv = -1;
      SEQ_GEN_LocksGet(track, &lk);
      int set_ok = gen_cc_lock_get(&lk, 2, 0, &lv) && lv == 80 && lk.kind == GEN_LOCKS_CC &&
        strncmp(line0, "St3   #70", 9) == 0 && strncmp(&line[5], "   80", 5) == 0 && strcmp(&mode[35], "Step ") == 0;
      EMU_MIDI_TxCaptureStartCC(USB0);
      EMU_MIDI_TerminalInput("play");
      run_ms(2500);
      EMU_MIDI_TerminalInput("stop");
      run_ms(200);
      n = EMU_MIDI_TxCaptureGet(notes, 256);
      int v80 = 0, v74 = 0, order_ok = 1, last = -1;
      for(int i=0; i<n; ++i) {
        if( !notes[i].is_cc || notes[i].note != 70 )
          continue;
        int v = notes[i].velocity;
        if( v == 80 ) { ++v80; order_ok &= last != 80; }
        else if( v == 74 ) { ++v74; order_ok &= last == 80; }
        else order_ok = 0;
        last = v;
      }
      click_button(seq_hwcfg_button.clear);
      run_ms(50);
      SEQ_GEN_LocksGet(track, &lk);
      int clr_ok = gen_lock_count(&lk, 2) == 0;
      int ok = rate_ok && set_ok && v80 >= 4 && v74 >= 4 && order_ok && clr_ok;
      printf("%s: Gen CC step lock: 4 steps %d, step 3 knob 1 = %d, played CC70 80 x%d / 74 x%d (order %d), CLEAR %d, LCD \"%s\" \"%s\"\n",
             ok ? "ok  " : "FAIL", rate_ok, lv, v80, v74, order_ok, clr_ok, line0, line);
      failed |= !ok;
      click_button(seq_hwcfg_button.gp[2]); // step off
      EMU_INPUT_EncoderAdd(16, -10);       // Value mode
      run_ms(50);
      SEQ_GEN_TrackGet(track, &g);
      g.steps = 16;
      SEQ_GEN_TrackSet(track, &g);
    }

    // FX: GP6 again; notes 65 and 62 held on bus 1 are the chord (Sort on,
    // Hold off: the default 0x03 is Unsorted + Hold)
    u8 prev_flags = SEQ_CC_Get(track, SEQ_CC_MODE_FLAGS);
    SEQ_CC_Set(track, SEQ_CC_MODE_FLAGS, 0x00);
    SEQ_UI_PageSet(SEQ_UI_PAGE_TRKMODE);
    run_ms(100);
    click_button(seq_hwcfg_button.gp[5]);
    run_ms(100);
    EMU_LCD_LineGet(0, 0, line0);
    SEQ_GEN_TrackGet(track, &g);
    mios32_midi_package_t mp;
    mp.ALL = 0;
    mp.type = NoteOn;
    mp.event = NoteOn;
    mp.note = 65;
    mp.velocity = 100;
    SEQ_MIDI_IN_BusReceive(SEQ_CC_Get(track, SEQ_CC_BUSASG), mp, 0);
    mp.note = 62;
    SEQ_MIDI_IN_BusReceive(SEQ_CC_Get(track, SEQ_CC_BUSASG), mp, 0);
    SEQ_UI_PageSet(SEQ_UI_PAGE_GEN);
    run_ms(100);
    click_button(seq_hwcfg_button.select); // pitch view (the CC view kept the view)
    run_ms(100);
    EMU_LCD_LineGet(1, 1, line);
    EMU_MIDI_TxCaptureStart(USB0);
    EMU_MIDI_TerminalInput("play");
    run_ms(1500);
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    n = EMU_MIDI_TxCaptureGet(notes, 256);
    int fx_ons = 0, fx_other = 0;
    for(int i=0; i<n; ++i)
      if( notes[i].velocity ) {
        if( notes[i].note == 62 || notes[i].note == 65 ) ++fx_ons; else ++fx_other;
      }
    // released: nothing plays (Hold off)
    mp.velocity = 0;
    SEQ_MIDI_IN_BusReceive(SEQ_CC_Get(track, SEQ_CC_BUSASG), mp, 0);
    mp.note = 65;
    SEQ_MIDI_IN_BusReceive(SEQ_CC_Get(track, SEQ_CC_BUSASG), mp, 0);
    EMU_MIDI_TxCaptureStart(USB0);
    EMU_MIDI_TerminalInput("play");
    run_ms(1000);
    EMU_MIDI_TerminalInput("stop");
    run_ms(200);
    int after_release = 0;
    n = EMU_MIDI_TxCaptureGet(notes, 256);
    for(int i=0; i<n; ++i)
      after_release += notes[i].velocity > 0;
    int fx_ok = g.kind == GEN_KIND_FX && strstr(line0, ">Gen FX<") != NULL && fx_ons >= 4 &&
      fx_other == 0 && after_release == 0 && strncmp(line, "FX Bus1: D-3 F-3", 16) == 0;
    printf("%s: Gen FX track: %d notes from the held chord, %d others, %d after release, LCD \"%s\"\n",
           fx_ok ? "ok  " : "FAIL", fx_ons, fx_other, after_release, line);
    failed |= !fx_ok;

    // FX pass-through: Pulses 0, 3 repeats at 1/32 (48 core ticks). A key
    // plays at once, its repeats follow, its note off comes with the
    // release; stopped: nothing
    {
      gen_track_t gp;
      SEQ_GEN_TrackGet(track, &gp);
      gp.pulses = 0;
      gp.repeats = 3;
      SEQ_GEN_TrackSet(track, &gp);
      u8 bus = SEQ_CC_Get(track, SEQ_CC_BUSASG);
      EMU_MIDI_TxCaptureStart(USB0);
      EMU_MIDI_TerminalInput("play");
      run_ms(300);
      mp.note = 67;
      mp.velocity = 90;
      u32 key_tick = SEQ_BPM_TickGet();
      SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(600);
      u32 release_tick = SEQ_BPM_TickGet();
      mp.velocity = 0;
      SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(200);
      EMU_MIDI_TerminalInput("stop");
      run_ms(200);
      n = EMU_MIDI_TxCaptureGet(notes, 256);
      int ons = 0, others = 0, timing_bad = 0, vel_bad = 0;
      u32 first = 0;
      long dry_off = -1;
      for(int i=0; i<n; ++i) {
        if( notes[i].is_cc )
          continue;
        if( notes[i].note != 67 ) {
          others += notes[i].velocity > 0;
          continue;
        }
        if( !notes[i].velocity )
          continue;
        if( ons == 0 ) {
          first = notes[i].tick;
          // the first note off of the dry note: at the release
          for(int j=i+1; j<n; ++j)
            if( notes[j].note == 67 && !notes[j].velocity && notes[j].tick + 8 >= release_tick ) {
              dry_off = (long)notes[j].tick;
              break;
            }
          if( (long)first - (long)key_tick > 8 )
            ++timing_bad; // later than 2 core ticks after the key
        } else {
          long dt = (long)(notes[i].tick - first) - 48L * ons;
          if( dt < -4 || dt > 4 )
            ++timing_bad;
        }
        if( notes[i].velocity != 90 )
          ++vel_bad;
        ++ons;
      }
      int off_ok = dry_off >= 0 && dry_off <= (long)release_tick + 8;
      // stopped: a key plays nothing
      EMU_MIDI_TxCaptureStart(USB0);
      mp.velocity = 90;
      SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(100);
      mp.velocity = 0;
      SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(100);
      int stopped_notes = EMU_MIDI_TxCaptureGet(notes, 256);
      int ok = ons == 4 && !others && !timing_bad && !vel_bad && off_ok && stopped_notes == 0;
      printf("%s: Gen FX pass-through: %d notes of the key (1 + 3 repeats), %d others, timing errors %d, velocity errors %d, note off at the release %d, stopped %d notes\n",
             ok ? "ok  " : "FAIL", ons, others, timing_bad, vel_bad, off_ok, stopped_notes);
      failed |= !ok;

      // two keys held, the first released first: only its note ends, the
      // second one ends with its own release (no repeats here)
      gen_track_t g2;
      SEQ_GEN_TrackGet(track, &g2);
      g2.repeats = 0;
      SEQ_GEN_TrackSet(track, &g2);
      EMU_MIDI_TxCaptureStart(USB0);
      EMU_MIDI_TerminalInput("play");
      run_ms(300);
      mp.velocity = 90;
      mp.note = 60; SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(50);
      mp.note = 64; SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(200);
      u32 rel1 = SEQ_BPM_TickGet();
      mp.velocity = 0;
      mp.note = 60; SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(200);
      u32 rel2 = SEQ_BPM_TickGet();
      mp.note = 64; SEQ_MIDI_IN_BusReceive(bus, mp, 0);
      run_ms(100);
      EMU_MIDI_TerminalInput("stop");
      run_ms(200);
      n = EMU_MIDI_TxCaptureGet(notes, 256);
      long on60 = -1, on64 = -1, off60 = -1, off64 = -1;
      int extra = 0;
      for(int i=0; i<n; ++i) {
        if( notes[i].is_cc )
          continue;
        long *on = notes[i].note == 60 ? &on60 : (notes[i].note == 64 ? &on64 : NULL);
        long *off = notes[i].note == 60 ? &off60 : (notes[i].note == 64 ? &off64 : NULL);
        if( !on ) { extra += notes[i].velocity > 0; continue; }
        if( notes[i].velocity ) { if( *on >= 0 ) ++extra; else *on = (long)notes[i].tick; }
        else if( *off < 0 ) *off = (long)notes[i].tick;
      }
      int two_ok = on60 >= 0 && on64 > on60 && !extra &&
        off60 >= (long)rel1 && off60 <= (long)rel1 + 8 &&
        off64 >= (long)rel2 && off64 <= (long)rel2 + 8;
      printf("%s: Gen FX pass-through, two keys: first released first -> its note off at %ld (release %u), the second at %ld (release %u), extra notes %d\n",
             two_ok ? "ok  " : "FAIL", off60, (unsigned)rel1, off64, (unsigned)rel2, extra);
      failed |= !two_ok;
    }
    SEQ_CC_Set(track, SEQ_CC_MODE_FLAGS, prev_flags);
    for(int i=0; i<7; ++i)
      click_button(seq_hwcfg_button.select); // back to the rhythm view
  }

  // restore (group 1 was loaded again above, if the save test ran)
  memcpy(&seq_par_layer_value[track][0], prev_gen_mem, sizeof(prev_gen_mem));
  SEQ_CC_Set(track, SEQ_CC_MODE, prev_mode);
  SEQ_CC_Set(track, SEQ_CC_MIDI_PORT, prev_port);
  SEQ_CC_Set(track, SEQ_CC_MIDI_CHANNEL, prev_chn);
  seq_core_trk_muted = prev_muted;
  seq_core_state.METRONOME = prev_metronome;
  ui_selected_step_view = prev_step_view;
  ui_selected_step = prev_step;
  ui_selected_group = prev_group;
  ui_selected_tracks = prev_tracks;
  click_button(seq_hwcfg_button.edit);
  return failed;
}

static int selftest(const char *sd_dir, int blm, int tpd, int bpm)
{
  int failed = 0;
  static const char *session_files[] = {
    "/SESSIONS/DEFAULT/MBSEQ_B1.V4", "/SESSIONS/DEFAULT/MBSEQ_B2.V4",
    "/SESSIONS/DEFAULT/MBSEQ_B3.V4", "/SESSIONS/DEFAULT/MBSEQ_B4.V4",
  };
  const int num_session_files = sizeof(session_files)/sizeof(session_files[0]);

  EMU_Boot();
  run_ms(3000);
  printf("after 3s:\n");
  EMU_LCD_Dump(stdout);

  if( lcd_blank() ) {
    printf("FAIL: LCDs are blank\n");
    failed = 1;
  }

  if( sd_dir ) {
    if( !FILE_VolumeAvailable() ) {
      printf("FAIL: SD Card volume not available\n");
      failed = 1;
    } else if( SEQ_FILE_FormattingRequired() ) {
      printf("empty card -> creating session DEFAULT\n");
      strcpy(seq_file_new_session_name, "DEFAULT");
      seq_ui_format_req = 1;
      run_ms(15000);
      EMU_LCD_Dump(stdout);

      for(int i=0; i<num_session_files; ++i) {
        printf("%s: %s\n", file_exists(session_files[i]) ? "ok  " : "FAIL", session_files[i]);
        if( !file_exists(session_files[i]) )
          failed = 1;
      }
      if( SEQ_FILE_FormattingRequired() ) {
        printf("FAIL: card still requires formatting\n");
        failed = 1;
      }
    } else {
      printf("existing session '%s' found\n", seq_file_session_name);
      if( !SEQ_FILE_B_NumPatterns(0) ) {
        printf("FAIL: bank 1 has no patterns\n");
        failed = 1;
      } else {
        printf("ok  : bank 1 loaded, %d patterns\n", (int)SEQ_FILE_B_NumPatterns(0));

        // the firmware keeps read files open (FILE_ReadReOpen()): reading
        // many other files must not invalidate the bank file
        char dir[PATH_MAX], host[PATH_MAX + 32], fw_path[64];
        snprintf(dir, sizeof(dir), "%s/EMUTEST", sd_dir);
        mkdir(dir, 0755);
        int n_files = 300, read_ok = 0;
        for(int i=0; i<n_files; ++i) {
          snprintf(host, sizeof(host), "%s/F%03d.TXT", dir, i);
          FILE *f = fopen(host, "w");
          if( f ) { fputc('A' + i % 26, f); fclose(f); }
          file_t ft;
          u8 byte = 0;
          snprintf(fw_path, sizeof(fw_path), "/EMUTEST/F%03d.TXT", i);
          MUTEX_SDCARD_TAKE;
          if( FILE_ReadOpen(&ft, fw_path) >= 0 ) {
            if( FILE_ReadByte(&byte) >= 0 && byte == 'A' + i % 26 )
              ++read_ok;
            FILE_ReadClose(&ft);
          }
          MUTEX_SDCARD_GIVE;
        }
        MUTEX_SDCARD_TAKE;
        s32 pstatus = SEQ_FILE_B_PatternRead(0, 1, 0, 0); // bank 1, pattern A2 -> group 1
        MUTEX_SDCARD_GIVE;
        int ok = read_ok == n_files && pstatus >= 0;
        printf("%s: read %d other files, then loaded pattern A2 from bank 1 (status %d)\n",
               ok ? "ok  " : "FAIL", read_ok, (int)pstatus);
        failed |= !ok;

        // the read buffers of the SD emulation are limited (the firmware
        // never closes the files it reads)
        int nbuf = EMU_SD_ReadBuffersGet();
        printf("%s: %d read buffers kept after reading %d files (max. 64)\n",
               (nbuf > 0 && nbuf <= 64) ? "ok  " : "FAIL", nbuf, n_files);
        failed |= !(nbuf > 0 && nbuf <= 64);

        // symlinks in the SD Card directory must not lead out of it
        {
          char outside[] = "/tmp/mbseq-emu-test-XXXXXX";
          char ofile[PATH_MAX], lfile[PATH_MAX + 32], ldir[PATH_MAX + 32], buf[16] = "";
          int sym_ok = 0, rd = -1, wr = -1, ex = -1;
          if( mkdtemp(outside) ) {
            snprintf(ofile, sizeof(ofile), "%s/OUT.TXT", outside);
            FILE *f = fopen(ofile, "w");
            if( f ) { fputs("OUTSIDE", f); fclose(f); }
            snprintf(lfile, sizeof(lfile), "%s/LINK.TXT", dir);
            snprintf(ldir, sizeof(ldir), "%s/LINKDIR", dir);
            if( symlink(ofile, lfile) == 0 && symlink(outside, ldir) == 0 ) {
              file_t ft;
              MUTEX_SDCARD_TAKE;
              rd = FILE_ReadOpen(&ft, "/EMUTEST/LINK.TXT");
              if( rd >= 0 )
                FILE_ReadClose(&ft);
              wr = FILE_WriteOpen("/EMUTEST/LINKDIR/OUT.TXT", 1);
              if( wr >= 0 )
                FILE_WriteClose();
              ex = FILE_FileExists("/EMUTEST/LINKDIR/OUT.TXT");
              MUTEX_SDCARD_GIVE;
              f = fopen(ofile, "r");
              if( f ) { if( !fgets(buf, sizeof(buf), f) ) buf[0] = 0; fclose(f); }
              sym_ok = rd < 0 && wr < 0 && ex == 0 && strcmp(buf, "OUTSIDE") == 0;
            }
            unlink(lfile);
            unlink(ldir);
            unlink(ofile);
            rmdir(outside);
          }
          printf("%s: symlinks to outside the SD Card refused (read %d, write %d, exists %d, outside file %s)\n",
                 sym_ok ? "ok  " : "FAIL", rd, wr, ex, strcmp(buf, "OUTSIDE") == 0 ? "unchanged" : "CHANGED");
          failed |= !sym_ok;
        }

        // save a change and load the pattern again: the SD emulation's read
        // buffer must not return the old file content. Peeking the name
        // first leaves the start of the pattern (with track 1) in the
        // buffer when the file is written. Then the original step is saved
        // back (the card ends up unchanged)
        if( pstatus >= 0 ) {
          int g0 = SEQ_TRG_GateGet(0, 5, 0) ? 1 : 0;
          s32 st[4];
          int g_saved, g_restored;
          char pname[21];
          MUTEX_SDCARD_TAKE;
          SEQ_FILE_B_PatternPeekName(0, 1, 1, pname);
          SEQ_TRG_GateSet(0, 5, 0, !g0);
          st[0] = SEQ_FILE_B_PatternWrite(seq_file_session_name, 0, 1, 0, 0);
          SEQ_TRG_GateSet(0, 5, 0, g0); // only in memory
          st[1] = SEQ_FILE_B_PatternRead(0, 1, 0, 0);
          g_saved = SEQ_TRG_GateGet(0, 5, 0) ? 1 : 0;
          SEQ_TRG_GateSet(0, 5, 0, g0);
          SEQ_FILE_B_PatternPeekName(0, 1, 1, pname);
          st[2] = SEQ_FILE_B_PatternWrite(seq_file_session_name, 0, 1, 0, 0);
          st[3] = SEQ_FILE_B_PatternRead(0, 1, 0, 0);
          g_restored = SEQ_TRG_GateGet(0, 5, 0) ? 1 : 0;
          MUTEX_SDCARD_GIVE;
          ok = st[0] >= 0 && st[1] >= 0 && st[2] >= 0 && st[3] >= 0 && g_saved == !g0 && g_restored == g0;
          printf("%s: pattern A2 saved with track 1 step 6 changed, loaded again: gate %d -> %d, restored %d (status %d %d %d %d)\n",
                 ok ? "ok  " : "FAIL", g0, g_saved, g_restored, (int)st[0], (int)st[1], (int)st[2], (int)st[3]);
          failed |= !ok;
        }
        for(int i=0; i<n_files; ++i) {
          snprintf(host, sizeof(host), "%s/F%03d.TXT", dir, i);
          unlink(host);
        }
        rmdir(dir);

        // the tests above loaded pattern A2 into group 1: load the session's
        // pattern again (SEQ_FILE_B_PatternRead() doesn't change
        // seq_pattern[]), so the session itself is played below
        seq_pattern_t p = seq_pattern[0];
        MUTEX_SDCARD_TAKE;
        s32 rstatus = SEQ_FILE_B_PatternRead(p.bank, p.pattern, 0, 0);
        MUTEX_SDCARD_GIVE;
        printf("%s: pattern %c%d of bank %d loaded into group 1 again (status %d)\n",
               rstatus >= 0 ? "ok  " : "FAIL", 'A' + p.group + (p.lower ? 32 : 0), p.num + 1,
               p.bank + 1, (int)rstatus);
        failed |= rstatus < 0;
      }

      // play the session for 2 seconds via the terminal (like MIOS Studio).
      // The notes of the first unmuted track with gates (in the first 16
      // steps, which are played in 2 s) must come out at its MIDI port
      int check_track = -1;
      mios32_midi_port_t check_port = DEFAULT;
      for(int track=0; track<SEQ_CORE_NUM_TRACKS && check_track < 0; ++track) {
        if( seq_core_trk_muted & (1 << track) )
          continue;
        mios32_midi_port_t port = (mios32_midi_port_t)SEQ_CC_Get(track, SEQ_CC_MIDI_PORT);
        if( port == DEFAULT )
          port = MIOS32_MIDI_DefaultPortGet();
        if( (port & 0xf0) != USB0 && (port & 0xf0) != UART0 && (port & 0xf0) != IIC0 )
          continue; // e.g. CV, bus or OSC port: not counted
        int n = SEQ_TRG_NumStepsGet(track);
        if( n > 16 )
          n = 16;
        for(int step=0; step<n && check_track < 0; ++step)
          if( SEQ_TRG_GateGet(track, step, 0) > 0 ) {
            check_track = track;
            check_port = port;
          }
      }
      u32 note_on0, clock0, note_on1, clock1;
      u32 port_note_on0 = EMU_MIDI_TxNoteOnsGet(check_port);
      EMU_MIDI_TxStatsGet(&note_on0, &clock0);
      EMU_MIDI_TerminalInput("play");
      run_ms(2000);
      EMU_MIDI_TerminalInput("stop");
      run_ms(100);
      EMU_MIDI_TxStatsGet(&note_on1, &clock1);
      u32 port_note_ons = EMU_MIDI_TxNoteOnsGet(check_port) - port_note_on0;
      // a session of a real card may have no notes in the loaded patterns:
      // then only the clock is checked
      int play_ok = (check_track < 0 || port_note_ons > 0) && clock1 > clock0;
      printf("%s: played 2s at %d BPM: %u note-ons, %u MIDI clocks sent\n",
             play_ok ? "ok  " : "FAIL",
             (int)SEQ_BPM_Get(), (unsigned)(note_on1 - note_on0), (unsigned)(clock1 - clock0));
      if( check_track >= 0 ) {
        char port_name[5];
        SEQ_MIDI_PORT_OutPortToName(check_port, port_name);
        printf("%s: track G%dT%d -> port %s: %u note-ons\n", port_note_ons ? "ok  " : "FAIL",
               1 + check_track / 4, 1 + check_track % 4, port_name, (unsigned)port_note_ons);
      } else
        printf("      (no unmuted track with gates on a MIDI port: note-ons not checked)\n");
      if( !play_ok )
        failed = 1;

      failed |= selftest_input();
      if( blm || tpd )
        failed |= selftest_matrix(blm, tpd);
      if( bpm )
        failed |= selftest_bpm_display();
      failed |= selftest_cv();
      failed |= selftest_selection();
      failed |= selftest_blm8x8();
      failed |= selftest_gen();
    }
  }

  if( failed ) {
    printf("SELFTEST FAILED\n");
    return 1;
  }
  printf("SELFTEST PASSED (%u ms emulated)\n", (unsigned)emu_ms_ctr);
  return 0;
}


static void usage(const char *prog)
{
  fprintf(stderr,
          "usage: %s [options]\n"
          "\n"
          "  --sd DIR          directory which acts as SD Card\n"
          "                    (default: $XDG_DATA_HOME/mbseq-emu/sd, i.e. ~/.local/share/mbseq-emu/sd)\n"
          "  --no-sd           run without SD Card\n"
          "  --no-midi         don't create ALSA sequencer ports\n"
          "  --midi-name NAME  ALSA client name (default: \"MIDIbox SEQ V4 Emu\")\n"
          "  --lcd             print the LCDs to stdout whenever they change\n"
          "  --quiet           don't print the firmware's debug messages\n"
          "  --run-for SEC     quit after SEC seconds (default: run until Ctrl-C)\n"
          "  --timing          print timing statistics of the sequencer thread every 5 seconds\n"
          "  --headless        no front panel window\n"
          "  --blm             virtual 16x4 BLM on SR 17..21 (DIN SR 17/18)\n"
          "  --tpd             virtual TPD (16x8 LEDs) on SR 22..27\n"
          "  --bpm             tempo encoder and 4 digit BPM display (SR 28/29)\n"
          "                    (they override BLM_*/TPD_*/BPM_DIGITS_* of MBSEQ_HW.V4; without these\n"
          "                    options they are shown if MBSEQ_HW.V4 enables them)\n"
          "  --scale N         initial window size factor (default 1; the window is resizable)\n"
          "  --cv              CV/gate monitor: voltage, note and gate of each CV channel,\n"
          "                    clock outputs (the AOUT interface has no output here)\n"
          "  --show-unconnected\n"
          "                    show buttons which the hardware config doesn't connect\n"
          "                    greyed out (default: hidden)\n"
          "  --screenshot FILE save the front panel as BMP when quitting\n"
          "  --panel-test      click/turn panel elements via SDL events and check the result\n"
          "                    (needs a loaded session; see \"make check-gui\")\n"
          "  --no-config       ignore the options file (see below)\n"
          "  --selftest        boot headless, run some seconds of firmware time and check\n"
          "                    the LCD output (and the session files if --sd is given)\n"
          "  --stress-test     headless with real threads: pattern changes and saves while\n"
          "                    playing, fails on a deadlock or stalls (--run-for sets the\n"
          "                    duration, default 10 s). Writes to the SD Card: use a copy\n"
          "\n"
          "Options file: $XDG_CONFIG_HOME/mbseq-emu/options (~/.config/mbseq-emu/options),\n"
          "e.g. \"--blm --tpd --bpm\"; inserted before the command line options.\n"
          "\n"
          "While running, lines typed on stdin are sent to the MBSEQ terminal (try \"help\").\n",
          prog);
}


static volatile sig_atomic_t quit_request;

static void signal_handler(int sig)
{
  quit_request = 1;
}

// default SD Card directory, created if it doesn't exist
static const char *default_sd_dir(void)
{
  static char path[PATH_MAX];
  const char *xdg = getenv("XDG_DATA_HOME");
  const char *home = getenv("HOME");
  char *p;

  if( xdg && xdg[0] )
    snprintf(path, sizeof(path), "%s/mbseq-emu/sd", xdg);
  else if( home && home[0] )
    snprintf(path, sizeof(path), "%s/.local/share/mbseq-emu/sd", home);
  else
    return NULL;

  // mkdir -p
  for(p=path+1; *p; ++p)
    if( *p == '/' ) {
      *p = 0;
      mkdir(path, 0755);
      *p = '/';
    }
  mkdir(path, 0755);

  return path;
}

static void lcd_print_if_changed(void)
{
  static char prev[4][41];
  char cur[4][41];
  int changed = 0;

  for(int i=0; i<4; ++i) {
    EMU_LCD_LineGet(i / 2, i % 2, cur[i]);
    if( strcmp(cur[i], prev[i]) != 0 )
      changed = 1;
  }

  if( changed ) {
    memcpy(prev, cur, sizeof(prev));
    EMU_LCD_Dump(stdout);
    fflush(stdout);
  }
}

// --panel-test: clicks and turns via synthetic SDL mouse events while the
// threads run (with SDL_VIDEODRIVER=offscreen no window is shown)
// returns 1 while the test is in progress, 0 = passed, -1 = failed
static void key(const char *fmt, int scancode, int down)
{
  char label[32];
  snprintf(label, sizeof(label), fmt, scancode);
  EMU_PANEL_TestEventPush(label, 0, 0, down);
}

static int panel_test_step(double t)
{
  static int step;
  static float bpm0;
  static double t_mark;
  static int fast0, fast1;
  static int live0;
  static u16 blm_row0;

  switch( step ) {
  case 0: // wait until the session has been loaded
    if( t < 4.0 ) return 1;
    EMU_PANEL_TestEventPush("Mute", 0, 0, 1);
    break;
  case 1:
    EMU_PANEL_TestEventPush("Mute", 0, 0, 0); // released after MIN_PRESS_MS by the panel
    break;
  case 2:
    if( t < 4.5 ) return 1;
    if( ui_page != SEQ_UI_PAGE_MUTE || led_pin_get(seq_hwcfg_led.mute) != 1 ) {
      printf("FAIL: click on MUTE: page %d, LED %d\n", (int)ui_page, led_pin_get(seq_hwcfg_led.mute));
      return -1;
    }
    printf("ok  : click on MUTE -> mute page, MUTE LED on\n");
    bpm0 = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
    EMU_PANEL_TestEventPush(NULL, 1, 17, 2); // 2 wheel steps on the BPM encoder
    break;
  case 3:
    if( t < 5.0 ) return 1;
    {
      float bpm1 = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
      int ok = (int)(bpm1*10 + 0.5f) == (int)(bpm0*10 + 0.5f) + 2;
      printf("%s: wheel on BPM encoder: %.1f -> %.1f BPM\n", ok ? "ok  " : "FAIL", bpm0, bpm1);
      if( !ok ) return -1;
    }
    EMU_PANEL_TestEventPush("Edit", 0, 0, 1);
    break;
  case 4:
    EMU_PANEL_TestEventPush("Edit", 0, 0, 0);
    break;
  case 5:
    if( t < 5.5 ) return 1;
    if( ui_page != SEQ_UI_PAGE_EDIT ) {
      printf("FAIL: click on EDIT: page %d\n", (int)ui_page);
      return -1;
    }
    printf("ok  : click on EDIT -> edit page\n");
    if( !EMU_MATRIX_BLMActive() ) {
      step = 10; // keyboard tests
      t_mark = t;
      return 1;
    }
    blm_row0 = blm_green_row(0);
    EMU_PANEL_TestEventPush("BLM:0:1", 0, 0, 1);
    break;
  case 6:
    EMU_PANEL_TestEventPush("BLM:0:1", 0, 0, 0);
    break;
  case 7:
    if( t < 6.0 ) return 1;
    {
      u16 row0 = blm_green_row(0);
      int ok = row0 == (blm_row0 ^ 0x0002);
      printf("%s: click on BLM row 1 column 2: LEDs %04x -> %04x\n", ok ? "ok  " : "FAIL", blm_row0, row0);
      if( !ok ) return -1;
    }
    EMU_PANEL_TestEventPush("BLM:0:1", 0, 0, 1); // toggle back
    break;
  case 8:
    EMU_PANEL_TestEventPush("BLM:0:1", 0, 0, 0);
    break;
  case 9:
    if( t < 6.5 ) return 1;
    if( blm_green_row(0) != blm_row0 ) {
      printf("FAIL: second click on BLM: LEDs %04x\n", blm_green_row(0));
      return -1;
    }
    t_mark = t;
    break;

  // keyboard: real SDL key events through the panel's key handler
  case 10: key("KEY:%d", SDL_SCANCODE_F2, 1); t_mark = t; break;
  case 11: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_F2, 0); t_mark = t; break;
  case 12:
    if( t < t_mark + 0.3 ) return 1;
    if( !EMU_INPUT_ButtonAvailable(seq_hwcfg_button.track[1]) ) {
      // e.g. MIDIphy: no Track buttons (tracks are selected with the selection row)
      printf("skip: key F2 (no Track2 button in this hardware config)\n");
    } else if( !(ui_selected_tracks & (1 << 1)) ) {
      printf("FAIL: F2 -> selected tracks %04x\n", ui_selected_tracks);
      return -1;
    } else {
      printf("ok  : key F2 -> track 2 selected\n");
    }
    key("KEY:%d", SDL_SCANCODE_SPACE, 1); t_mark = t;
    break;
  case 13: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_SPACE, 0); t_mark = t; break;
  case 14:
    if( t < t_mark + 0.5 ) return 1;
    if( !SEQ_BPM_IsRunning() ) {
      printf("FAIL: Space didn't start the sequencer\n");
      return -1;
    }
    key("KEY:%d", SDL_SCANCODE_SPACE, 1); t_mark = t;
    break;
  case 15: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_SPACE, 0); t_mark = t; break;
  case 16:
    if( t < t_mark + 0.5 ) return 1;
    if( SEQ_BPM_IsRunning() ) {
      printf("FAIL: second Space didn't stop the sequencer\n");
      return -1;
    }
    printf("ok  : Space -> play, Space -> stop\n");
    bpm0 = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
    EMU_PANEL_TestEventPush("TEXT:+", 0, 0, 1); // typed character, any keyboard layout
    t_mark = t;
    break;
  case 17:
    if( t < t_mark + 0.3 ) return 1;
    {
      float bpm1 = seq_core_bpm_preset_tempo[seq_core_bpm_preset_num];
      int ok = (int)(bpm1*10 + 0.5f) == (int)(bpm0*10 + 0.5f) + 1;
      printf("%s: key + -> tempo %.1f -> %.1f BPM\n", ok ? "ok  " : "FAIL", bpm0, bpm1);
      if( !ok )
        return -1;
    }
    // Enter holds SELECT, click on SELECT: mouse up must not release it
    key("KEY:%d", SDL_SCANCODE_RETURN, 1);
    t_mark = t;
    break;
  case 18: if( t < t_mark + 0.2 ) return 1; EMU_PANEL_TestEventPush("Select", 0, 0, 1); t_mark = t; break;
  case 19: if( t < t_mark + 0.2 ) return 1; EMU_PANEL_TestEventPush("Select", 0, 0, 0); t_mark = t; break;
  case 20:
    if( t < t_mark + 0.3 ) return 1;
    if( !seq_ui_button_state.SELECT_PRESSED ) {
      printf("FAIL: SELECT released by mouse up although Enter is still held\n");
      return -1;
    }
    key("KEY:%d", SDL_SCANCODE_RETURN, 0);
    t_mark = t;
    break;
  case 21:
    if( t < t_mark + 0.3 ) return 1;
    if( seq_ui_button_state.SELECT_PRESSED ) {
      printf("FAIL: SELECT still pressed after Enter was released\n");
      return -1;
    }
    printf("ok  : Enter + click on SELECT: held until Enter is released\n");
    // Shift tap toggles FAST (default: toggle mode); a combination like
    // Shift+F12 must not (not F1: selecting a track lets the firmware's
    // "auto fast" mode set FAST by itself)
    fast0 = seq_ui_button_state.FAST_ENCODERS;
    key("KEY:%d", SDL_SCANCODE_LSHIFT, 1);
    t_mark = t;
    break;
  case 22: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_LSHIFT, 0); t_mark = t; break;
  case 23:
    if( t < t_mark + 0.3 ) return 1;
    fast1 = seq_ui_button_state.FAST_ENCODERS;
    key("KEY:%d", SDL_SCANCODE_LSHIFT, 1);
    t_mark = t;
    break;
  case 24: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_F12, 1); key("KEY:%d", SDL_SCANCODE_F12, 0); t_mark = t; break;
  case 25: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_F12, 1); key("KEY:%d", SDL_SCANCODE_F12, 0); t_mark = t; break; // help closed again
  case 26: if( t < t_mark + 0.1 ) return 1; key("KEY:%d", SDL_SCANCODE_LSHIFT, 0); t_mark = t; break;
  case 27:
    if( t < t_mark + 0.3 ) return 1;
    {
      int toggle = seq_hwcfg_button_beh.fast;
      int fast2 = seq_ui_button_state.FAST_ENCODERS;
      // toggle mode: tap switches, Shift+F12 doesn't; momentary: off after release
      int ok = toggle ? (fast1 != fast0 && fast2 == fast1) : (!fast1 && !fast2);
      printf("%s: Shift (%s FAST): tap %d -> %d, Shift+F12 -> %d\n", ok ? "ok  " : "FAIL",
             toggle ? "toggle" : "momentary", fast0, fast1, fast2);
      if( !ok )
        return -1;
      // selection row (DIRECT_TRACK buttons, e.g. MIDIphy): TrkSel switches
      // it to the tracks view, then a click on Sel3 selects track 3
      if( !EMU_INPUT_ButtonAvailable(seq_hwcfg_button.direct_track[2]) ||
          !EMU_INPUT_ButtonAvailable(seq_hwcfg_button.track_sel) ) {
        step = 31; // continue with the extra button row
        t_mark = t;
        break;
      }
      EMU_PANEL_TestEventPush("TrkSel", 0, 0, 1);
      t_mark = t;
    }
    break;
  case 28: if( t < t_mark + 0.1 ) return 1; EMU_PANEL_TestEventPush("TrkSel", 0, 0, 0); t_mark = t; break;
  case 29: if( t < t_mark + 0.3 ) return 1; EMU_PANEL_TestEventPush("Sel3", 0, 0, 1); t_mark = t; break;
  case 30: if( t < t_mark + 0.1 ) return 1; EMU_PANEL_TestEventPush("Sel3", 0, 0, 0); t_mark = t; break;
  case 31:
    if( t < t_mark + 0.3 ) return 1;
    {
      int g = 0, r = 1, led_ok = 1;
      if( EMU_MATRIX_SelLedGet(2, &g, &r) == 0 )
        led_ok = (r == 1);
      int ok = ui_selected_tracks == 0x0004 && led_ok;
      printf("%s: click on TrkSel, Sel3 -> selected tracks %04x, LED 3 red (%s)\n", ok ? "ok  " : "FAIL",
             ui_selected_tracks, led_ok ? "yes" : "no");
      if( !ok )
        return -1;
      t_mark = t;
    }
    break;

  // extra button row (MIDIphy, Wilba configs): Live toggles the live
  // forwarding and its LED
  case 32:
    if( !EMU_INPUT_ButtonAvailable(seq_hwcfg_button.live) )
      return 0;
    live0 = seq_record_options.FWD_MIDI;
    EMU_PANEL_TestEventPush("Live", 0, 0, 1);
    t_mark = t;
    break;
  case 33: if( t < t_mark + 0.1 ) return 1; EMU_PANEL_TestEventPush("Live", 0, 0, 0); t_mark = t; break;
  case 34:
    if( t < t_mark + 0.3 ) return 1;
    {
      int live1 = seq_record_options.FWD_MIDI;
      int led = led_pin_get(seq_hwcfg_led.live);
      int ok = live1 != live0 && (led < 0 || led == live1);
      printf("%s: click on Live -> live forwarding %d -> %d, LED %s\n", ok ? "ok  " : "FAIL",
             live0, live1, led < 0 ? "not connected" : (led ? "on" : "off"));
      if( !ok )
        return -1;
    }
    EMU_PANEL_TestEventPush("Live", 0, 0, 1); // back
    t_mark = t;
    break;
  case 35: if( t < t_mark + 0.1 ) return 1; EMU_PANEL_TestEventPush("Live", 0, 0, 0); t_mark = t; break;
  case 36:
    if( t < t_mark + 0.3 ) return 1;
    return (seq_record_options.FWD_MIDI == live0) ? 0 : -1;
  }
  ++step;
  return 1;
}

static int run_interactive(int gui, int print_lcd, int print_timing, double run_for_s, const char *screenshot, int panel_test)
{
  int status = 0;
  struct timespec start, now, last_timing;
  int stdin_open = 1;
  char line[256];
  size_t line_len = 0;

  signal(SIGINT, signal_handler);
  signal(SIGTERM, signal_handler);

  if( panel_test && !gui ) { // checked before the threads are started
    fprintf(stderr, "ERROR: --panel-test requires the front panel\n");
    return 1;
  }
  EMU_Boot();
  if( EMU_TasksStart() < 0 ) {
    fprintf(stderr, "ERROR: failed to start the task threads\n");
    EMU_TIMER_Stop(); // EMU_Boot() may have started timers
    return 1;
  }
  // open the window once the hardware config (MBSEQ_HW.V4) is final, so
  // that it gets the right size for the BLM/TPD section and the selection
  // row without resizing later (which not every SDL video backend handles).
  // Only required if there is a MBSEQ_HW.V4 (also with
  // --blm/--tpd/--bpm: the file decides about the selection row).
  int wait_for_hw = gui && file_exists("/MBSEQ_HW.V4");
  if( wait_for_hw ) {
    printf("Waiting for the firmware to read MBSEQ_HW.V4 before opening the window...\n");
    fflush(stdout);
  }
  // The firmware always gets there (file read, or no card/file): wait as
  // long as it takes (a slow card, e.g. on a network share, needs more
  // than the 3 s boot phase), max. 60 s
  int waited_ms = 0;
  for(; wait_for_hw && waited_ms<60000 && !quit_request && !EMU_MATRIX_ConfigApplied(); waited_ms += 10) {
    const struct timespec ms10 = { 0, 10000000L };
    nanosleep(&ms10, NULL);
    if( waited_ms > 0 && (waited_ms % 5000) == 0 ) {
      printf("  still waiting (%d s)...\n", waited_ms/1000);
      fflush(stdout);
    }
  }
  if( wait_for_hw && !quit_request ) {
    if( EMU_MATRIX_ConfigApplied() )
      printf("MBSEQ_HW.V4 read after %d.%d s\n", waited_ms/1000, (waited_ms%1000)/100);
    else
      printf("WARNING: MBSEQ_HW.V4 not read within %d s - opening the window with the default layout\n", waited_ms/1000);
    fflush(stdout);
  }

  if( gui && EMU_PANEL_Init(gui) < 0 ) {
    if( panel_test ) {
      // stop the firmware before main() closes MIDI
      EMU_TIMER_Stop();
      EMU_TasksStop();
      return 1;
    }
    fprintf(stderr, "WARNING: no front panel (use --headless to suppress this warning)\n");
    gui = 0;
  }

  printf("Running - Ctrl-C%s quits. Lines typed here go to the MBSEQ terminal (try \"help\").\n",
         gui ? " or closing the window" : "");
  fflush(stdout);

  clock_gettime(CLOCK_MONOTONIC, &start);
  last_timing = start;

  while( !quit_request ) {
    struct pollfd pfd = { 0, POLLIN, 0 };

    // with the panel: ~60 frames per second (vsync may block in addition)
    // stdin is read with read(), not via stdio: poll() doesn't see lines
    // which are already in a FILE buffer, and an incomplete line must not
    // block the panel
    if( poll(&pfd, stdin_open ? 1 : 0, gui ? 16 : 100) > 0 ) {
      char buf[256];
      ssize_t n = read(0, buf, sizeof(buf));
      if( n <= 0 ) {
        stdin_open = 0; // EOF (e.g. started in background): keep running
        if( line_len ) { // last line without newline
          line[line_len] = 0;
          EMU_MIDI_TerminalInput(line);
          line_len = 0;
        }
      }
      for(ssize_t i=0; i<n; ++i) {
        if( buf[i] == '\n' || buf[i] == '\r' ) {
          if( line_len ) {
            line[line_len] = 0;
            EMU_MIDI_TerminalInput(line);
            line_len = 0;
          }
        } else if( line_len < sizeof(line)-1 ) {
          line[line_len++] = buf[i];
        }
      }
    }

    if( gui ) {
      if( EMU_PANEL_Poll() < 0 )
        break;
      EMU_PANEL_Render();
    }

    if( panel_test ) {
      clock_gettime(CLOCK_MONOTONIC, &now);
      int r = panel_test_step((now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9);
      if( r <= 0 ) {
        status = r < 0 ? 1 : 0;
        printf("PANEL TEST %s\n", r < 0 ? "FAILED" : "PASSED");
        break;
      }
    }

    if( print_lcd )
      lcd_print_if_changed();

    clock_gettime(CLOCK_MONOTONIC, &now);
    if( print_timing && now.tv_sec - last_timing.tv_sec >= 5 ) {
      last_timing = now;
      EMU_TasksStatsPrintInterval(stdout);
    }

    if( run_for_s > 0 ) {
      if( (now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9 >= run_for_s )
        break;
    }
  }

  if( gui && screenshot ) {
    if( EMU_PANEL_Screenshot(screenshot) == 0 )
      printf("Screenshot saved: %s\n", screenshot);
  }

  printf("\nStopping...\n");
  EMU_TIMER_Stop();
  EMU_TasksStop();
  EMU_TasksStatsPrint(stdout);
  if( gui )
    EMU_PANEL_Exit();
  return status;
}


/////////////////////////////////////////////////////////////////////////////
// Options file: $XDG_CONFIG_HOME/mbseq-emu/options (~/.config/...)
// Options separated by spaces/newlines, "..." for values with spaces,
// # starts a comment, ~/ is expanded. They are inserted before the command
// line options. Skipped with --no-config and for --selftest/--panel-test.
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
// --stress-test: real threads, sequencer running, pattern changes with
// mixer map coupling and load time logging (both send MIDI from within the
// critical section of SEQ_PATTERN_Handler). A watchdog fails the test if
// the sequencer or the UI task stop making progress (deadlock).
/////////////////////////////////////////////////////////////////////////////
static _Atomic u32 stress_changes; // pattern changes requested by the UI task
static _Atomic int stress_done;

static void stress_change_pattern(void)
{
  static u8 n;
  for(u8 group=0; group<SEQ_CORE_NUM_GROUPS; ++group) {
    seq_pattern_t p;
    p.ALL = 0;
    p.group = group;     // A..D
    p.num = (n + group) & 1; // 1 <-> 2
    SEQ_PATTERN_Change(group, p, 0); // synched to the next step: SEQ_PATTERN_Handler loads it
  }
  ++n;
  atomic_fetch_add(&stress_changes, 1);
}

static void *stress_watchdog(void *arg)
{
  (void)arg;
  u32 last_tick = 0, last_changes = 0;
  int stuck_ms = 0;
  while( !atomic_load(&stress_done) ) {
    struct timespec d = { 0, 100*1000*1000 };
    nanosleep(&d, NULL);
    u32 tick = SEQ_BPM_TickGet(), changes = atomic_load(&stress_changes);
    if( tick != last_tick && changes != last_changes ) {
      stuck_ms = 0;
    } else if( (stuck_ms += 100) >= 3000 ) {
      printf("FAIL: deadlock - no progress for 3 s (sequencer %s, UI task %s)\n",
             tick == last_tick ? "stuck" : "running", changes == last_changes ? "stuck" : "running");
      printf("STRESS TEST FAILED\n");
      fflush(stdout);
      _exit(1); // the firmware threads can't be stopped anymore
    }
    last_tick = tick;
    last_changes = changes;
  }
  return NULL;
}

// executed by the Period1mS task (like the UI): firmware state is only
// accessed from the firmware's tasks, not from the main thread
static _Atomic int stress_ui_done; // set when the function has been executed
static _Atomic int stress_session_loaded;
static void stress_check_session(void)
{
  atomic_store(&stress_session_loaded, SEQ_FILE_B_NumPatterns(0) > 0);
  atomic_store(&stress_ui_done, 1);
}

// MIDI file played in parallel (looped), so the MIDI task reads from the SD
// Card (prefetch every 50 mS, with MIDI OUT taken) while pattern changes
// load from it
// slow SD Card phases: pattern loads with a very slow card (the critical
// section of SEQ_PATTERN_Handler() takes longer than the timer resync limit),
// then saves with a card like the virtiofs share (~1500 file accesses)
#define STRESS_LOAD_SD_DELAY_US 5000
#define STRESS_SAVE_SD_DELAY_US 300
// limits with room for host delays (VM: pauses of 20..50 mS); the bugs these
// phases catch: ~14% of the ticks, and a gap as long as the save (~500 mS)
#define STRESS_MIN_TICKS_PERCENT 90
#define STRESS_MAX_CLOCK_GAP_US 250000

#define STRESS_MIDI_FILE "STRESSMF.MID"
#define STRESS_MIDI_PORT UART3 // OUT4: not used by the test session
static int stress_midi_file_ok;

static void put_varlen(FILE *f, u32 v)
{
  u8 b[4];
  int n = 0;
  do { b[n++] = v & 0x7f; v >>= 7; } while( v && n < 4 );
  while( n-- )
    fputc(b[n] | (n ? 0x80 : 0), f);
}

// format 0, 384 ppqn, 4000 notes (48 ticks on, 48 off)
static int stress_write_midi_file(const char *sd_dir)
{
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/%s", sd_dir, STRESS_MIDI_FILE);
  FILE *f = fopen(path, "wb");
  if( !f )
    return 0;
  static const u8 header[] = { 'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0x01,0x80 };
  fwrite(header, 1, sizeof(header), f);
  fwrite("MTrk\0\0\0\0", 1, 8, f);
  long start = ftell(f);
  for(int i=0; i<4000; ++i) {
    u8 note = 36 + (i % 48);
    put_varlen(f, i ? 48 : 0); fputc(0x90, f); fputc(note, f); fputc(100, f);
    put_varlen(f, 48);         fputc(0x80, f); fputc(note, f); fputc(0, f);
  }
  put_varlen(f, 0); fputc(0xff, f); fputc(0x2f, f); fputc(0x00, f); // end of track
  long len = ftell(f) - start;
  fseek(f, start - 4, SEEK_SET);
  u8 l[4] = { len >> 24, len >> 16, len >> 8, len };
  fwrite(l, 1, 4, f);
  return fclose(f) == 0;
}

static void stress_setup(void)
{
  seq_core_options.PATTERN_MIXER_MAP_COUPLING = 1;
  seq_pattern_log_load_time = 1;
  if( stress_midi_file_ok ) {
    stress_midi_file_ok = SEQ_MIDPLY_ReadFile("/" STRESS_MIDI_FILE) >= 0;
    SEQ_MIDPLY_ModeSet(SEQ_MIDPLY_MODE_Parallel);
    SEQ_MIDPLY_PortSet(STRESS_MIDI_PORT);
    SEQ_MIDPLY_LoopModeSet(1);
    SEQ_MIDPLY_RunModeSet(1, 0);
  }
  atomic_store(&stress_ui_done, 1);
}

static void stress_stop_midi_file(void)
{
  SEQ_MIDPLY_RunModeSet(0, 0);
  SEQ_MIDPLY_DisableFile();
  atomic_store(&stress_ui_done, 1);
}

// Save button while playing: executed in the context of TASK_Hooks (the
// button handlers), stores the pattern of group 1 (into its own slot)
static _Atomic int stress_saves, stress_save_errors, stress_saves_requested;
static _Atomic long stress_save_max_us;
static void stress_save_pattern(void)
{
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  if( SEQ_PATTERN_Save(0, seq_pattern[0]) < 0 )
    atomic_fetch_add(&stress_save_errors, 1);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  long us = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000;
  if( us > atomic_load(&stress_save_max_us) )
    atomic_store(&stress_save_max_us, us);
  atomic_fetch_add(&stress_saves, 1);
}

// Song mode: in the MIDI task, a song step with a mixer map action loads the
// map from the SD Card (SEQ_SONG_NextPos() -> SEQ_MIXER_Load()) and a
// (re)start loads the patterns of the first step immediately
// (SEQ_SONG_Reset() -> SEQ_PATTERN_Load()), both with MIDI OUT taken, while
// the Period1mS task runs SEQ_PATTERN_Handler() every mS (SD Card mutex,
// critical section, MIDI OUT for the pattern change requests of the UI).
// The song (5 steps, RAM only) changes every 3 steps:
//   0: mixer map 1, 1: patterns 1, 2: mixer map 2, 3: patterns 2, 4: jump to 0
#define STRESS_SONG_STEPS 5
static seq_song_step_t stress_song_backup[STRESS_SONG_STEPS];
static u8 stress_song_backup_active, stress_song_backup_steps_per_measure;

static void stress_song_start(void)
{
  stress_song_backup_active = SEQ_SONG_ActiveGet();
  stress_song_backup_steps_per_measure = seq_core_steps_per_measure;
  for(int i=0; i<STRESS_SONG_STEPS; ++i)
    stress_song_backup[i] = SEQ_SONG_StepEntryGet(i);

  for(int k=0; k<2; ++k) {
    seq_song_step_t m, p;
    m.ALL = 0;
    m.action = SEQ_SONG_ACTION_SelMixerMap;
    m.action_value = k;
    SEQ_SONG_StepEntrySet(2*k, m);

    p.ALL = 0;
    p.action = SEQ_SONG_ACTION_Loop1;
    p.pattern_g1 = (0 << 3) | k; // A1/A2 .. D1/D2, bank 1 (like stress_change_pattern())
    p.pattern_g2 = (1 << 3) | k;
    p.pattern_g3 = (2 << 3) | k;
    p.pattern_g4 = (3 << 3) | k;
    SEQ_SONG_StepEntrySet(2*k+1, p);
  }
  seq_song_step_t j;
  j.ALL = 0;
  j.action = SEQ_SONG_ACTION_JmpPos;
  j.action_value = 0;
  SEQ_SONG_StepEntrySet(4, j);

  seq_core_steps_per_measure = 3-1;
  SEQ_SONG_ActiveSet(1);
  SEQ_SONG_PosSet(0);
  atomic_store(&stress_ui_done, 1);
}

static void stress_song_stop(void)
{
  SEQ_SONG_ActiveSet(stress_song_backup_active);
  seq_core_steps_per_measure = stress_song_backup_steps_per_measure;
  for(int i=0; i<STRESS_SONG_STEPS; ++i)
    SEQ_SONG_StepEntrySet(i, stress_song_backup[i]);
  atomic_store(&stress_ui_done, 1);
}

// executes fn in the Period1mS task and waits until it has been done
// (max. 10 s); returns 0 on timeout
static int stress_ui_call(void (*fn)(void))
{
  struct timespec d = { 0, 1000*1000 };
  atomic_store(&stress_ui_done, 0);
  EMU_TasksCallInUI(fn);
  for(int i=0; i<10000 && !atomic_load(&stress_ui_done); ++i)
    nanosleep(&d, NULL);
  return atomic_load(&stress_ui_done);
}

static int stress_test(double seconds, const char *sd_dir)
{
  struct timespec t0, now, d = { 0, 10*1000*1000 };

  EMU_Boot();
  if( EMU_TasksStart() < 0 ) {
    fprintf(stderr, "ERROR: failed to start the task threads\n");
    return 1;
  }

  // session loaded? (max. 10 s)
  for(int i=0; i<1000 && !atomic_load(&stress_session_loaded); ++i) {
    if( !stress_ui_call(stress_check_session) )
      break; // the Period1mS task doesn't run
    if( !atomic_load(&stress_session_loaded) )
      nanosleep(&d, NULL);
  }
  int status = 0;
  stress_midi_file_ok = sd_dir && stress_write_midi_file(sd_dir); // (read by stress_setup())
  if( !atomic_load(&stress_session_loaded) ) {
    printf("FAIL: no session loaded (run \"make check\" first)\n");
    status = 1;
  } else if( !stress_ui_call(stress_setup) ) {
    printf("FAIL: the Period1mS task doesn't run\n");
    status = 1;
  } else {
    EMU_MIDI_TerminalInput("play");

    pthread_t wd;
    pthread_create(&wd, NULL, stress_watchdog, NULL);

    // phase 1: normal; song phase: song mode (see above) and Play pressed
    // every 0.5 s; phase 2: very slow SD Card (pattern loads); phase 3: slow
    // SD Card and the pattern is saved every second (Save button)
    double song_start = seconds * 0.3, load_start = seconds * 0.5, save_start = seconds * 0.75;
    int phase = 1, song_ok = 1;
    u32 song_steps = 0, song_restarts = 0;
    s32 last_song_pos = -1;
    struct timespec last_restart = { 0 };
    u32 slow_tick0 = 0, slow_resyncs0 = 0, slow_ticks = 0, slow_resyncs = 0;
    double slow_dt = 0;
    struct timespec slow_t0 = { 0 }, last_save = { 0 };

    clock_gettime(CLOCK_MONOTONIC, &t0);
    do {
      // one request at a time, executed by the Period1mS task like a button press
      if( !EMU_TasksUICallPending() )
        EMU_TasksCallInUI(stress_change_pattern);
      struct timespec w = { 0, 50*1000*1000 };
      nanosleep(&w, NULL);
      clock_gettime(CLOCK_MONOTONIC, &now);
      double t = (now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec) / 1e9;
      if( phase == 1 && t >= song_start ) {
        phase = 10; // song
        song_ok = stress_ui_call(stress_song_start);
        last_restart = now;
      }
      if( phase == 10 ) {
        s32 pos = SEQ_SONG_PosGet();
        if( pos != last_song_pos ) {
          if( last_song_pos >= 0 )
            ++song_steps;
          last_song_pos = pos;
        }
        // (none in the last 0.6 s: a restart resets the tick counter of the next phase)
        if( (now.tv_sec - last_restart.tv_sec) + (now.tv_nsec - last_restart.tv_nsec) / 1e9 >= 0.5 &&
            t < load_start - 0.6 ) {
          EMU_MIDI_TerminalInput("play"); // restart (in the MIDI task: SEQ_SONG_Reset())
          ++song_restarts;
          last_restart = now;
        }
      }
      if( phase == 10 && t >= load_start ) {
        if( !stress_ui_call(stress_song_stop) )
          song_ok = 0;
        phase = 1;
      }
      if( phase == 1 && t >= load_start ) {
        phase = 2;
        EMU_SD_DelaySet(STRESS_LOAD_SD_DELAY_US);
        slow_tick0 = SEQ_BPM_TickGet();
        slow_resyncs0 = EMU_TIMER_ResyncsGet();
        slow_t0 = now;
      }
      if( phase == 2 && t >= save_start ) {
        phase = 3;
        slow_dt = (now.tv_sec - slow_t0.tv_sec) + (now.tv_nsec - slow_t0.tv_nsec) / 1e9;
        slow_ticks = SEQ_BPM_TickGet() - slow_tick0;
        slow_resyncs = EMU_TIMER_ResyncsGet() - slow_resyncs0;
        EMU_SD_DelaySet(STRESS_SAVE_SD_DELAY_US);
        EMU_MIDI_ClockGapMaxGet(1);
      }
      if( phase == 3 && !EMU_TasksHooksCallPending() &&
          (now.tv_sec - last_save.tv_sec) + (now.tv_nsec - last_save.tv_nsec) / 1e9 >= 1.0 ) {
        atomic_fetch_add(&stress_saves_requested, 1);
        EMU_TasksCallInHooks(stress_save_pattern);
        last_save = now;
      }
    } while( (now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec) / 1e9 < seconds );

    // a save may still run (short --run-for): wait for it (max. 10 s)
    for(int i=0; i<1000 && atomic_load(&stress_saves) < atomic_load(&stress_saves_requested); ++i)
      nanosleep(&d, NULL);
    long clock_gap_us = EMU_MIDI_ClockGapMaxGet(0);
    EMU_SD_DelaySet(0);

    atomic_store(&stress_done, 1);
    pthread_join(wd, NULL);
    EMU_MIDI_TerminalInput("stop");
    u32 mf_note_ons = EMU_MIDI_TxNoteOnsGet(STRESS_MIDI_PORT);
    stress_ui_call(stress_stop_midi_file);
    if( !stress_midi_file_ok || !mf_note_ons ) {
      printf("FAIL: MIDI file %s not played in parallel (%u note-ons on OUT4)\n", STRESS_MIDI_FILE, (unsigned)mf_note_ons);
      status = 1;
    } else
      printf("ok  : MIDI file played in parallel: %u note-ons on OUT4\n", (unsigned)mf_note_ons);

    printf("ok  : %u pattern change requests in %.0f s while playing, no deadlock (tick %u)\n",
           (unsigned)atomic_load(&stress_changes), seconds, (unsigned)SEQ_BPM_TickGet());

    // song mode: the song must have advanced (song steps and restarts)
    int song_steps_ok = song_ok && song_steps >= 2;
    printf("%s: song mode with mixer map steps: %u song position changes, %u restarts\n",
           song_steps_ok ? "ok  " : "FAIL", (unsigned)song_steps, (unsigned)song_restarts);
    if( !song_steps_ok )
      status = 1;

    // slow SD Card: pattern loads (in a critical section) must not stop the
    // sequencer clock (on the target the BPM timer interrupt isn't masked by
    // critical sections), saves (button handler) must not stop MIDI output
    // (on the target the MIDI task preempts the button handlers)
    double expected = slow_dt * SEQ_BPM_Get() / 60.0 * SEQ_BPM_PPQN_Get();
    int ticks_ok = expected > 0 && slow_ticks >= expected * STRESS_MIN_TICKS_PERCENT / 100.0;
    printf("%s: pattern loads from a slow SD Card (%d uS per access), %.1f s: %u of %.0f sequencer ticks (min. %d%%), %u timer resyncs\n",
           ticks_ok ? "ok  " : "FAIL", STRESS_LOAD_SD_DELAY_US, slow_dt, (unsigned)slow_ticks, expected, STRESS_MIN_TICKS_PERCENT, (unsigned)slow_resyncs);
    int saves = atomic_load(&stress_saves);
    int saves_ok = saves > 0 && !atomic_load(&stress_save_errors);
    int gap_ok = clock_gap_us > 0 && clock_gap_us <= STRESS_MAX_CLOCK_GAP_US;
    printf("%s: %d pattern saves while playing (%d uS per access, %d failed, longest %ld mS), longest gap between MIDI clocks %ld mS (max. %d)\n",
           (saves_ok && gap_ok) ? "ok  " : "FAIL", saves, STRESS_SAVE_SD_DELAY_US, atomic_load(&stress_save_errors),
           atomic_load(&stress_save_max_us) / 1000, clock_gap_us / 1000, STRESS_MAX_CLOCK_GAP_US / 1000);
    if( !ticks_ok || !saves_ok || !gap_ok )
      status = 1;
    if( !status )
      printf("STRESS TEST PASSED\n");
  }
  if( sd_dir ) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", sd_dir, STRESS_MIDI_FILE);
    unlink(path);
  }

  EMU_TIMER_Stop();
  EMU_TasksStop();
  return status;
}


static const char *config_path(void)
{
  static char path[PATH_MAX];
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  if( xdg && xdg[0] )
    snprintf(path, sizeof(path), "%s/mbseq-emu/options", xdg);
  else if( home && home[0] )
    snprintf(path, sizeof(path), "%s/.config/mbseq-emu/options", home);
  else
    return NULL;
  return path;
}

// only one emulator per SD Card directory (both would write the session
// files); the lock is released by the OS when the process ends
static int sd_lock(const char *dir, int gui)
{
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/.mbseq-emu.lock", dir); // hidden: not visible for the firmware
  int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if( fd < 0 )
    return 0; // read-only directory etc.: don't prevent the start
  if( flock(fd, LOCK_EX | LOCK_NB) == 0 )
    return 0; // keep fd open

  char msg[PATH_MAX + 128];
  snprintf(msg, sizeof(msg), "The SD Card directory\n%s\nis already used by another MIDIbox SEQ emulator.", dir);
  fprintf(stderr, "ERROR: %s\n", msg);
  if( gui )
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MIDIbox SEQ V4 Emulator", msg, NULL);
  close(fd);
  return -1;
}

static int config_args(int argc, char *argv[], int *new_argc, char ***new_argv)
{
  static char *args[256];
  int n = 0;
  const char *path;
  FILE *f;

  *new_argc = argc;
  *new_argv = argv;

  for(int i=1; i<argc; ++i)
    if( strcmp(argv[i], "--no-config") == 0 || strcmp(argv[i], "--selftest") == 0 ||
        strcmp(argv[i], "--panel-test") == 0 || strcmp(argv[i], "--stress-test") == 0 )
      return 0;

  if( !(path = config_path()) || !(f = fopen(path, "r")) )
    return 0;

  args[n++] = argv[0];
  char line[1024];
  while( fgets(line, sizeof(line), f) && n < 200 ) {
    char *p = line;
    while( *p && n < 200 ) {
      while( *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' ) ++p;
      if( !*p || *p == '#' )
        break;
      char tok[PATH_MAX], *t = tok;
      if( *p == '"' ) {
        ++p;
        while( *p && *p != '"' && t < tok+sizeof(tok)-1 ) *t++ = *p++;
        if( *p == '"' ) ++p;
      } else {
        while( *p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && t < tok+sizeof(tok)-1 ) *t++ = *p++;
      }
      *t = 0;
      if( tok[0] == '~' && tok[1] == '/' && getenv("HOME") ) {
        char exp[PATH_MAX];
        snprintf(exp, sizeof(exp), "%s%s", getenv("HOME"), tok+1);
        args[n++] = strdup(exp);
      } else {
        args[n++] = strdup(tok);
      }
    }
  }
  fclose(f);

  if( n == 1 )
    return 0;
  printf("Options from %s:", path);
  for(int i=1; i<n; ++i)
    printf(" %s", args[i]);
  printf("\n");

  for(int i=1; i<argc && n < 255; ++i)
    args[n++] = argv[i];
  args[n] = NULL;
  *new_argc = n;
  *new_argv = args;
  return 0;
}

int main(int argc, char *argv[])
{
  const char *sd_dir = NULL;
  const char *midi_name = "MIDIbox SEQ V4 Emu";
  int gui = 1, scale = 1, panel_test = 0, force_blm = 0, force_tpd = 0, force_bpm = 0;
  const char *screenshot = NULL;
  int no_sd = 0, no_midi = 0, do_selftest = 0, stress = 0, print_lcd = 0, print_timing = 0, quiet = 0;
  double run_for_s = 0;
  int status;

  setvbuf(stdout, NULL, _IOLBF, 0);

  config_args(argc, argv, &argc, &argv);

  for(int i=1; i<argc; ++i) {
    if( strcmp(argv[i], "--sd") == 0 && i+1 < argc ) {
      sd_dir = argv[++i];
    } else if( strcmp(argv[i], "--no-sd") == 0 ) {
      no_sd = 1;
    } else if( strcmp(argv[i], "--no-midi") == 0 ) {
      no_midi = 1;
    } else if( strcmp(argv[i], "--midi-name") == 0 && i+1 < argc ) {
      midi_name = argv[++i];
    } else if( strcmp(argv[i], "--lcd") == 0 ) {
      print_lcd = 1;
    } else if( strcmp(argv[i], "--timing") == 0 ) {
      print_timing = 1;
    } else if( strcmp(argv[i], "--quiet") == 0 ) {
      quiet = 1;
    } else if( strcmp(argv[i], "--run-for") == 0 && i+1 < argc ) {
      run_for_s = atof(argv[++i]);
    } else if( strcmp(argv[i], "--no-config") == 0 ) {
      // handled by config_args()
    } else if( strcmp(argv[i], "--headless") == 0 ) {
      gui = 0;
    } else if( strcmp(argv[i], "--scale") == 0 && i+1 < argc ) {
      scale = atoi(argv[++i]);
      if( scale < 1 ) scale = 1;
    } else if( strcmp(argv[i], "--cv") == 0 ) {
      EMU_PANEL_ShowCV(1);
    } else if( strcmp(argv[i], "--show-unconnected") == 0 ) {
      EMU_PANEL_ShowUnconnected(1);
    } else if( strcmp(argv[i], "--screenshot") == 0 && i+1 < argc ) {
      screenshot = argv[++i];
    } else if( strcmp(argv[i], "--blm") == 0 ) {
      force_blm = 1;
    } else if( strcmp(argv[i], "--tpd") == 0 ) {
      force_tpd = 1;
    } else if( strcmp(argv[i], "--bpm") == 0 ) {
      force_bpm = 1;
    } else if( strcmp(argv[i], "--panel-test") == 0 ) {
      panel_test = 1;
    } else if( strcmp(argv[i], "--selftest") == 0 ) {
      do_selftest = 1;
    } else if( strcmp(argv[i], "--stress-test") == 0 ) {
      stress = 1;
    } else if( strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0 ) {
      usage(argv[0]);
      return 0;
    } else {
      usage(argv[0]);
      return 2;
    }
  }

  if( !no_sd ) {
    if( !sd_dir && !do_selftest )
      sd_dir = default_sd_dir();
    if( sd_dir ) {
      if( EMU_SD_RootSet(sd_dir) < 0 ) {
        fprintf(stderr, "ERROR: SD Card directory '%s' doesn't exist\n", sd_dir);
        return 1;
      }
      printf("SD Card: %s\n", EMU_SD_RootGet());
      if( !do_selftest && sd_lock(EMU_SD_RootGet(), gui && !panel_test) < 0 )
        return 1;
    }
  }

  EMU_MIDI_DebugOutputEnable(!quiet);
  EMU_MATRIX_ForceBLM(force_blm);
  EMU_MATRIX_ForceTPD(force_tpd);
  EMU_MATRIX_ForceBPM(force_bpm);

  if( do_selftest ) {
    EMU_TIMER_ManualModeSet(1);
    return selftest(EMU_SD_RootGet(), force_blm, force_tpd, force_bpm);
  }

  if( !no_midi )
    EMU_MIDI_Init(midi_name); // continues without MIDI on errors

  if( stress ) {
    status = stress_test(run_for_s > 0 ? run_for_s : 10, sd_dir);
    EMU_MIDI_Exit();
    return status;
  }

  status = run_interactive(gui ? scale : 0, print_lcd, print_timing, run_for_s, screenshot, panel_test);

  EMU_MIDI_Exit();
  return status;
}
