MIDIbox SEQ V4 - Linux emulation
================================

Runs the firmware core (../core) as a Linux program (see "Firmware changes"
for the few changes, which apply to the hardware build as well). The MIOS32
hardware layer is replaced by ./emu (based on the MacOS emulation in ../macos).
It is built as a V4+ (like the STM32F4 firmware), so an SD card of a V4+ keeps
all its settings when the emulation saves to it: DrumCC, 32 CV channels with
calibration, IIC ports. The Ethernet/OSC settings of MBSEQ_GC.V4 aren't used
by the emulation, but are kept when it saves the file.

Status: Phase 4 (polish)
  done:    real-time task threads, BPM timer, ALSA MIDI, SD Card directory,
           MBSEQ terminal on stdin/stdout, SDL2 front panel, 16x4 BLM, TPD,
           tempo encoder with 4 digit BPM display
           options file, make install with menu entry, one emulator per SD dir
           BLM8X8 button/LED matrices of front panels like Wilba's or
           MIDIphy's (MBSEQ_HW.V4 with BLM8X8_ENABLED)
  not:     OSC / Ethernet; CV/gate outputs only as a monitor (--cv)

Requirements:
  gcc/g++, make, pkg-config, libasound2-dev, libsdl2-dev

Build and test:
  make                                 -> build/mbseq_emu
  make check                           -> headless self-tests (see below)
  make check-gui                       -> front panel test (invisible window)
  make SANITIZE=address,undefined check
  make SANITIZE=thread                 -> build-thread/mbseq_emu
  make V=1                             -> show full compiler command lines
  make install                         -> ~/.local/bin/mbseq-emu + menu entry
                                          (PREFIX=/usr/local etc.; make uninstall)
  (also from other directories: make -C <this dir>, or make -f <this dir>/Makefile;
   the build directory is always <this dir>/build unless BUILD=... is given)

Run:
  ./build/mbseq_emu [--sd DIR] [--blm] [--tpd] [--bpm] [--headless] [--scale N]
                    [--show-unconnected] [--cv]
                    [--lcd] [--timing] [--quiet] [--no-midi] [--screenshot FILE]
  ./build/mbseq_emu --help

  Options: ~/.config/mbseq-emu/options is read first (e.g. "--blm --tpd
           --bpm" for the menu entry); command line options are added after
           it. --no-config ignores the file.

  SD Card: a directory, default ~/.local/share/mbseq-emu/sd (created).
           Names are matched case insensitively, only 8.3 names are visible
           (like FatFs without long file names). Symlinks inside the
           directory are ignored (a FAT card has none; they could lead
           outside of it). On an empty directory the
           firmware asks to create a session (UI), or type "new DEFAULT".
           Use a copy, not your real card: the emulation saves to it.
           Only one emulator can use a directory at a time
           (lock: .mbseq-emu.lock, invisible to the firmware).
           Reads go through a 4 kB buffer per file (the firmware reads its
           files byte by byte), so a directory on a network share loads
           about as fast as a local one.

  MIDI:    ALSA client "MIDIbox SEQ V4 Emu" with ports
             USB1..USB4   = MBSEQ ports USB1..4 (USB1 is also the debug port,
                            MIOS Studio connected to it gets the terminal)
             IN1/OUT1..IN4/OUT4 = MBSEQ ports IN1..4/OUT1..4
             IIC1..IIC4   = MBSEQ ports IIC1..4 (OUT only, like MBHP_IIC_MIDI)
           Connect with aconnect, qjackctl, etc.

  Panel:   left click = press while held, right click = latch/unlatch
           (e.g. hold SELECT while clicking GP buttons), mouse wheel or
           drag = turn an encoder. Buttons and LEDs follow the firmware's
           hardware config (incl. MBSEQ_HW.V4); buttons which aren't
           connected (e.g. "0 0") are hidden (--show-unconnected: greyed
           out). Without a display the
           emulator continues headless.
  CV:      --cv adds a CV/gate monitor below the panel: for each channel of
           the AOUT interface (CV menu / CV_AOUT_Type) the nominal voltage
           (0..10.67 V, before calibration, which only corrects the DACs),
           the note (V/Oct) or curve, and the gate. Clock outputs of CLK_SR
           with their measured rate (pulses per quarter note; the DIN sync
           clock is clock output 1), and Run (start/stop, with J5_ENABLED).
           Gate and clock LEDs stay on for at least 50 mS, so a clock faster
           than that (e.g. 24 ppq) keeps its LED lit.
           BLM8X8 matrices ("M1".."M8", "M1B".. in MBSEQ_HW.V4) are emulated
           at the shift register level like the BLM: row select DOUT SR,
           LED DOUT SR and button DIN SR, inversion masks respected. GP LEDs
           on the matrix are shown for BLM8X8_DOUT_GP_MAPPING 1 (Wilba) and
           3 (Antilog, MIDIphy).
           Selection row: if BUTTON_DIRECT_TRACK1..16 are connected (e.g.
           MIDIphy), 16 "Sel" buttons appear below the GP buttons; with
           BLM8X8_DOUT_GP_MAPPING 3 with their dual colour LEDs (what they
           select depends on the view: Track Sel, Mute, Par/Trg Sel, ...).
           Extra button row: Phrase, Ins Sel, Move, Scroll, Loop, Record,
           Live and Save All (MIDIphy and Wilba configs) appear in a 4th
           row if one of them is connected. Encoder push buttons
           (BUTTON_ENC1..16, ENC_DATAWHEEL of MIDIphy) aren't emulated:
           in the firmware they only make the encoders fast while held,
           which Shift + mouse wheel/drag does as well.

  Keys:    (hold the panel button while pressed; F12 or ? shows this list)
             Space          Play / Stop        Esc     Exit
             1..8, Q..I     GP buttons 1..16   Enter   Select
             F1..F4         Track 1..4         Tab     Menu
             Shift+F1..F4   Group 1..4         Del     Clear
             Left / Right   Datawheel          Ctrl+C  Copy
             Up / Down      Up / Down          Ctrl+V  Paste
             + / -          Tempo              Shift   Fast
           GP keys are the two upper rows of a US layout (other layouts:
           same key positions). When the window loses the focus, all keys
           are released.
           Shift: the FAST button toggles by default (MBSEQ_HW.V4,
           BUTTON_BEH FAST), then a Shift tap switches it; combinations
           like Shift+F1 don't. With a momentary FAST button, Shift holds it.

  BLM/TPD: the virtual 16x4 BLM and TPD are emulated at the shift
           register level (multiplexing, latch timing of the DIN/DOUT chain,
           polarity of TPD_ENABLED 1/2/3), shown below the front panel.
             --blm  wires the BLM to DOUT SR 17 (cathodes), 18/19 (green),
                    20/21 (red), DIN SR 17/18
             --tpd  wires the TPD to SR 22/23 (row select), 24/25 (green),
                    26/27 (red), TPD_ENABLED 1
             --bpm  tempo encoder + 4 digit 7-segment BPM display, segments
                    on SR 28, digit commons on SR 29 D0..D3 (common cathode)
           They override BLM_*/TPD_*/BPM_DIGITS_* of MBSEQ_HW.V4. Without
           these options the devices are shown (tempo encoder: if ENC_BPM
           is defined) if MBSEQ_HW.V4 enables them (on any SRs up
           to 32, SRIO_NUM_SR must cover them); the window then opens after
           the firmware has read the file (a few seconds).
           BLM: click = press, right click = latch; rows are tracks 1-4 of
           the selected group, LEDs green = gate, red = position.

  Terminal: lines typed on stdin go to the MBSEQ terminal ("help", "play",
           "stop", "tracks", "sessions", ...); debug messages go to stdout.

  Timing:  the sequencer thread requests SCHED_FIFO. Without permission they
           run at normal priority (expect ~1-5 mS jitter); allow it with
           "@audio - rtprio 95" in /etc/security/limits.d/ and membership in
           the audio group. --timing prints statistics every 5 seconds.
           EMU_LOCK_DEBUG=1 reports locks held or waited for > 20 mS
           (resolve the offsets with addr2line -f -e build/mbseq_emu).

Self-tests ("make check"):
  1. boot without SD Card, LCDs must show something
  2. empty SD directory: create a session like the UI would, check the files
  3. same directory again: session must load (64 patterns in bank 1); after
     reading 300 other files a pattern must still load from the bank file
     (the firmware keeps read files open), with at most 64 read buffers
     left; symlinks in the SD directory to a file and a directory outside
     of it can't be read, written or found; a change of pattern A2 saved
     and loaded again must arrive (read buffer of the SD emulation), the
     original is saved back, and the session's pattern is loaded into
     group 1 again; then play 2 seconds via the terminal: MIDI clocks must
     be sent, and the notes of the first unmuted track with gates in its
     first 16 steps must come out at the track's port (USB, OUT or IIC;
     not checked if there is no such track)
     CV monitor: a note sent to a CV port (like a track) must set its CV
     channel (note 60 = 5.000 V) and gate; with CLK_SR the measured rate
     of clock output 1 must match its divider, with J5_ENABLED Run must
     follow play/stop
  4. same session with --blm --tpd --bpm: BLM LEDs = GP LEDs, each of the
     64 BLM pads toggles its own step (checks the row timing), TPD shows one position LED per track which moves while
     playing, BPM display shows the tempo (also after turning the encoder)
  5. same session with ../hwcfg/wilba_tpd/MBSEQ_HW.V4 (Wilba front panel,
     buttons and LEDs on a BLM8X8 matrix): tests 3 and 4, and each of the
     64 matrix positions pressed alone must reach the firmware's matrix
     driver as exactly this button (checks the row timing). With a card
     that enables BLM8X8 matrices, --selftest always runs this check.
     The same with ../hwcfg/midiphy_lh (3 matrices, inverted polarity,
     GP LEDs of mapping 3, selection buttons: Sel2 selects track 2 and
     its LED turns red).
  6. --stress-test: real threads, sequencer running, 20 pattern changes per
     second with mixer map coupling and load time logging (both send MIDI
     from within a critical section), and a MIDI file played in parallel
     (its player reads from the SD Card in the MIDI task, with MIDI OUT
     taken); a watchdog fails on a deadlock. Then song mode: a song in RAM
     alternates mixer map and pattern steps (the MIDI task loads the map
     from the SD Card with MIDI OUT taken), a song step every 3 steps, and
     Play is pressed every 0.5 s (a restart loads the first patterns in the
     MIDI task). Then with a slow SD Card
     (EMU_SD_DELAY_US, also usable for manual tests): pattern loads must not
     stop the sequencer clock (no lost ticks), and pattern saves from the
     button handler context must not stop the MIDI output (min. 90% of the
     ticks, max. 250 mS between two MIDI clocks: room for host delays).
     It writes to the SD Card directory (a temporary MIDI file, and the
     current pattern of group 1 into its own slot): run it on a copy
  7. (check-gui) clicks MUTE/EDIT, a BLM cell, turns the BPM encoder and
     uses keyboard shortcuts (incl. key + mouse on the same button, Shift
     for FAST) with synthetic SDL events while the real threads run; again
     with the Wilba and the MIDIphy configuration of test 5 (MIDIphy:
     TrkSel + click on Sel3 selects track 3; both: a click on Live toggles
     the live forwarding and its LED)
  Tests 1-5 run deterministically in one thread (timers advanced by the 1 mS tick).

Files:
  desktop/          menu entry and icon for make install
  Makefile          host build; the core source list comes from ../core/sources.mk,
                    which the firmware Makefile uses as well
  mios32_config.h   MIOS32 configuration (32 SRs: 1..16 front panel, rest for BLM/TPD)
  emu/emu_main.c    command line, interactive mode, self-tests
  emu/emu_tasks.c   boot sequence, RT / hooks / Period1mS / low priority threads
                    (mapped by the task priorities of main.c/tasks.c)
  emu/emu_timer.c   MIOS32_TIMER (BPM clock) as threads with absolute deadlines
  emu/emu_rtos.c    FreeRTOS/IRQ/mutex replacements (recursive pthread mutexes)
  emu/emu_srio.c    emulated SRIO chain
  emu/emu_input.c   buttons -> DIN chain, encoder increments -> hooks thread
  emu/emu_panel.c   SDL2 front panel (redraws only on changes)
  emu/emu_matrix.c  virtual 16x4 BLM, TPD and BPM display on the SRIO chain
  emu/emu_midi.c    ALSA sequencer ports, debug output, terminal input
  emu/emu_sd_fatfs.c  FatFs API on a host directory (replaces ff.c)
  emu/emu_sd_posix.c  case insensitive paths, 8.3 listings, SD root sandbox
  emu/emu_lcd.cpp   access to the CLcd models of modules/app_lcd/macos
  emu/emu_prelude.h force-included: FreeRTOS prototypes, 32bit strtol()
  emu/emu_stubs.c   SYS/STOPWATCH/DELAY, hardware without emulation (SPI, J5,
                    DAC), OSC (Phase 3)

Firmware changes (../core, also built into the hardware firmware):
  core/seq_midply.c, core/tasks.h:
           the MIDI file player (MIDI task, MIDI OUT taken) doesn't wait for
           the SD Card mutex anymore (MUTEX_SDCARD_TRYTAKE): if it is busy,
           the prefetch is retried with the next tick and a song restart
           with the next measure. Before, it could deadlock with
           SEQ_PATTERN_Handler(), which holds the SD Card mutex and sends
           program changes/mixer maps (MIDI OUT) - on the hardware with exact
           timing, in the emulation about once per 5 minutes of the stress
           test. The MacOS/iPad emulations got the same function (unbuilt).
  core/seq_pattern.c, core/tasks.h:
           SEQ_PATTERN_Handler() takes MIDI OUT before its critical section,
           but never waits for it while holding the SD Card mutex
           (MUTEX_MIDIOUT_TRYTAKE; if busy: give the SD Card back, yield,
           retry). Before, the MIDI task could deadlock with it in song mode
           (song step with a mixer map: SEQ_MIXER_Load(); song restart:
           SEQ_PATTERN_Load()), both wait for the SD Card with MIDI OUT
           taken. Found with the stress test (song phase).
  core/seq_terminal.c: no memory dumps in the emulation (target addresses)
  core/seq_file_presets.c: array sizes via sizeof(element) (64bit hosts)
  core/sources.mk: source list shared by the firmware and emulation builds

Known limitations:
  - The firmware was written for one CPU. Here the tasks run in parallel
    threads; Period1mS and LowPrio (same priority on the target) take turns,
    like on the single core. ThreadSanitizer still reports races between
    the sequencer thread/timer and the UI tasks (e.g. LCD/LED handlers
    reading sequencer state): these exist on the hardware as well (the
    sequencer task interrupts the UI task at any time), they are not
    caused by the emulation. The panel reads the LED registers without
    locking, like the hardware shifts them out.
  - No OSC/Ethernet, no USB mass storage, no AOUT/CV hardware.
  - "memory <addr>" terminal command is disabled in the emulation.
