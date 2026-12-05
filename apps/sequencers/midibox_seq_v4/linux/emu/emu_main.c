// $Id$
/*
 * Linux emulation: command line, interactive mode and --selftest
 *
 * Interactive mode (Phase 1: headless, the front panel follows in Phase 2):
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

static int run_interactive(int print_lcd, int print_timing, double run_for_s)
{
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
  printf("Running - Ctrl-C quits. Lines typed here go to the MBSEQ terminal (try \"help\").\n");
  fflush(stdout);

  clock_gettime(CLOCK_MONOTONIC, &start);
  last_timing = start;

  while( !quit_request ) {
    struct pollfd pfd = { 0, POLLIN, 0 };

    if( poll(&pfd, stdin_open ? 1 : 0, 100) > 0 ) {
      if( fgets(line, sizeof(line), stdin) ) {
        line[strcspn(line, "\r\n")] = 0;
        EMU_MIDI_TerminalInput(line);
      } else {
        stdin_open = 0; // EOF (e.g. started in background): keep running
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

  printf("\nStopping...\n");
  EMU_TIMER_Stop();
  EMU_TasksStop();
  EMU_TasksStatsPrint(stdout);
  return 0;
}


int main(int argc, char *argv[])
{
  const char *sd_dir = NULL;
  const char *midi_name = "MIDIbox SEQ V4 Emu";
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

  status = run_interactive(print_lcd, print_timing, run_for_s);

  EMU_MIDI_Exit();
  return status;
}
