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
  int led_ok = MIOS32_DOUT_PinGet(seq_hwcfg_led.mute) == 1;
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
static int selftest(const char *sd_dir)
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
      }

      // play the default session for 2 seconds via the terminal (like MIOS Studio)
      u32 note_on0, clock0, note_on1, clock1;
      EMU_MIDI_TxStatsGet(&note_on0, &clock0);
      EMU_MIDI_TerminalInput("play");
      run_ms(2000);
      EMU_MIDI_TerminalInput("stop");
      run_ms(100);
      EMU_MIDI_TxStatsGet(&note_on1, &clock1);
      printf("%s: played 2s at %d BPM: %u note-ons, %u MIDI clocks sent\n",
             (note_on1 > note_on0 && clock1 > clock0) ? "ok  " : "FAIL",
             (int)SEQ_BPM_Get(), (unsigned)(note_on1 - note_on0), (unsigned)(clock1 - clock0));
      if( !(note_on1 > note_on0 && clock1 > clock0) )
        failed = 1;

      failed |= selftest_input();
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
          "  --scale N         initial window size factor (default 1; the window is resizable)\n"
          "  --screenshot FILE save the front panel as BMP when quitting\n"
          "  --panel-test      click/turn panel elements via SDL events and check the result\n"
          "                    (needs a loaded session; see \"make check-gui\")\n"
          "  --selftest        boot headless, run some seconds of firmware time and check\n"
          "                    the LCD output (and the session files if --sd is given)\n"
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
static int panel_test_step(double t)
{
  static int step;
  static float bpm0;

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
    if( ui_page != SEQ_UI_PAGE_MUTE || MIOS32_DOUT_PinGet(seq_hwcfg_led.mute) != 1 ) {
      printf("FAIL: click on MUTE: page %d, LED %d\n", (int)ui_page, (int)MIOS32_DOUT_PinGet(seq_hwcfg_led.mute));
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
    return 0;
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

  signal(SIGINT, signal_handler);
  signal(SIGTERM, signal_handler);

  EMU_Boot();
  if( EMU_TasksStart() < 0 ) {
    fprintf(stderr, "ERROR: failed to start the task threads\n");
    return 1;
  }
  if( panel_test && !gui ) {
    fprintf(stderr, "ERROR: --panel-test requires the front panel\n");
    return 1;
  }
  if( gui && EMU_PANEL_Init(gui) < 0 ) {
    if( panel_test )
      return 1;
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
    if( poll(&pfd, stdin_open ? 1 : 0, gui ? 16 : 100) > 0 ) {
      if( fgets(line, sizeof(line), stdin) ) {
        line[strcspn(line, "\r\n")] = 0;
        EMU_MIDI_TerminalInput(line);
      } else {
        stdin_open = 0; // EOF (e.g. started in background): keep running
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


int main(int argc, char *argv[])
{
  const char *sd_dir = NULL;
  const char *midi_name = "MIDIbox SEQ V4 Emu";
  int gui = 1, scale = 1, panel_test = 0;
  const char *screenshot = NULL;
  int no_sd = 0, no_midi = 0, do_selftest = 0, print_lcd = 0, print_timing = 0, quiet = 0;
  double run_for_s = 0;
  int status;

  setvbuf(stdout, NULL, _IOLBF, 0);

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
    } else if( strcmp(argv[i], "--headless") == 0 ) {
      gui = 0;
    } else if( strcmp(argv[i], "--scale") == 0 && i+1 < argc ) {
      scale = atoi(argv[++i]);
      if( scale < 1 ) scale = 1;
    } else if( strcmp(argv[i], "--screenshot") == 0 && i+1 < argc ) {
      screenshot = argv[++i];
    } else if( strcmp(argv[i], "--panel-test") == 0 ) {
      panel_test = 1;
    } else if( strcmp(argv[i], "--selftest") == 0 ) {
      do_selftest = 1;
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
    }
  }

  EMU_MIDI_DebugOutputEnable(!quiet);

  if( do_selftest ) {
    EMU_TIMER_ManualModeSet(1);
    return selftest(EMU_SD_RootGet());
  }

  if( !no_midi )
    EMU_MIDI_Init(midi_name); // continues without MIDI on errors

  status = run_interactive(gui ? scale : 0, print_lcd, print_timing, run_for_s, screenshot, panel_test);

  EMU_MIDI_Exit();
  return status;
}
