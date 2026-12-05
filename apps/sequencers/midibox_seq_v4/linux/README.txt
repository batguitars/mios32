MIDIbox SEQ V4 - Linux emulation
================================

Runs the unmodified firmware core (../core) as a Linux program. The MIOS32
hardware layer is replaced by ./emu (based on the MacOS emulation in ../macos).

Status: Phase 2 (SDL2 front panel)
  done:    real-time task threads, BPM timer, ALSA MIDI, SD Card directory,
           MBSEQ terminal on stdin/stdout, SDL2 front panel
  next:    Phase 3 virtual 16x4 BLM and TPD

Requirements:
  gcc/g++, make, pkg-config, libasound2-dev, libsdl2-dev

Build and test:
  make                                 -> build/mbseq_emu
  make check                           -> headless self-tests (see below)
  make check-gui                       -> front panel test (invisible window)
  make SANITIZE=address,undefined check
  make SANITIZE=thread                 -> build-thread/mbseq_emu
  make V=1                             -> show full compiler command lines

Run:
  ./build/mbseq_emu [--sd DIR] [--headless] [--scale N] [--lcd] [--timing]
                    [--quiet] [--no-midi] [--screenshot FILE]
  ./build/mbseq_emu --help

  SD Card: a directory, default ~/.local/share/mbseq-emu/sd (created).
           Names are matched case insensitively, only 8.3 names are visible
           (like FatFs without long file names). On an empty directory the
           firmware asks to create a session (UI), or type "new DEFAULT".
           Use a copy, not your real card: the emulation saves to it.

  MIDI:    ALSA client "MIDIbox SEQ V4 Emu" with ports
             USB1..USB4   = MBSEQ ports USB1..4 (USB1 is also the debug port,
                            MIOS Studio connected to it gets the terminal)
             IN1/OUT1..IN4/OUT4 = MBSEQ ports IN1..4/OUT1..4
           Connect with aconnect, qjackctl, etc.

  Panel:   left click = press while held, right click = latch/unlatch
           (e.g. hold SELECT while clicking GP buttons), mouse wheel or
           drag = turn an encoder. Buttons and LEDs follow the firmware's
           hardware config (incl. MBSEQ_HW.V4); buttons outside the
           scanned SR chain are greyed out. Without a display the
           emulator continues headless.

  Terminal: lines typed on stdin go to the MBSEQ terminal ("help", "play",
           "stop", "tracks", "sessions", ...); debug messages go to stdout.

  Timing:  the sequencer threads request SCHED_FIFO. Without permission they
           run at normal priority (expect ~1-5 mS jitter); allow it with
           "@audio - rtprio 95" in /etc/security/limits.d/ and membership in
           the audio group. --timing prints statistics every 5 seconds.

Self-tests ("make check"):
  1. boot without SD Card, LCDs must show something
  2. empty SD directory: create a session like the UI would, check the files
  3. same directory again: session must load (64 patterns in bank 1), then
     play 2 seconds via the terminal: notes and MIDI clocks must be sent
  4. (check-gui) clicks MUTE/EDIT and turns the BPM encoder with synthetic
     SDL mouse events while the real threads run
  Tests 1-3 run deterministically in one thread (timers advanced by the 1 mS tick).

Files:
  Makefile          host build; the core source list comes from ../core/sources.mk,
                    which the firmware Makefile uses as well
  mios32_config.h   MIOS32 configuration (32 SRs: 1..16 front panel, rest for BLM/TPD)
  emu/emu_main.c    command line, interactive mode, self-tests
  emu/emu_tasks.c   boot sequence, RT + low priority threads (mirror main.c/tasks.c)
  emu/emu_timer.c   MIOS32_TIMER (BPM clock) as threads with absolute deadlines
  emu/emu_rtos.c    FreeRTOS/IRQ/mutex replacements (recursive pthread mutexes)
  emu/emu_srio.c    emulated SRIO chain
  emu/emu_input.c   buttons -> DIN chain, encoder increments -> RT thread
  emu/emu_panel.c   SDL2 front panel (redraws only on changes)
  emu/emu_midi.c    ALSA sequencer ports, debug output, terminal input
  emu/emu_sd_fatfs.c  FatFs API on a host directory (replaces ff.c)
  emu/emu_sd_posix.c  case insensitive paths, 8.3 listings, SD root sandbox
  emu/emu_lcd.cpp   access to the CLcd models of modules/app_lcd/macos
  emu/emu_prelude.h force-included: FreeRTOS prototypes, 32bit strtol()
  emu/emu_stubs.c   SYS/STOPWATCH/DELAY, hardware without emulation (SPI, J5,
                    DAC), OSC (Phase 3)

Known limitations:
  - The firmware was written for one CPU where the low priority task never
    interrupts the sequencer task. Here both run in parallel; ThreadSanitizer
    reports data races in core (LCD/LED handlers reading sequencer state).
  - No OSC/Ethernet, no USB mass storage, no AOUT/CV hardware.
  - "memory <addr>" terminal command is disabled in the emulation.
