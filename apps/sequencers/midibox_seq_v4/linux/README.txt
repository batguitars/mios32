MIDIbox SEQ V4 - Linux emulation
================================

Builds the unmodified firmware core (../core) as a Linux program. The MIOS32
hardware layer is replaced by ./emu (a port of the MacOS emulation in ../macos).

Status: Phase 0 (build skeleton)
  - firmware boots headless and runs; LCD output can be checked
  - SD card, MIDI (ALSA), front panel (SDL2), BLM 16x4 and TPD: not yet

Build and test:
  make            -> build/mbseq_emu
  make check      -> boots the firmware, runs 3s of firmware time, dumps both LCDs
  make V=1        -> show full compiler command lines

Files:
  Makefile         host build; the core source list comes from ../core/sources.mk,
                   which the firmware Makefile uses as well
  mios32_config.h  MIOS32 configuration of the emulation (32 SRs: 1..16 front
                   panel, the rest reserved for the virtual BLM/TPD)
  emu/emu_main.c   boot sequence + 1 mS task tick (mirrors main.c / tasks.c)
  emu/emu_rtos.c   FreeRTOS/IRQ/mutex replacements (pthread recursive mutexes)
  emu/emu_srio.c   emulated SRIO chain
  emu/emu_lcd.cpp  access to the CLcd models of modules/app_lcd/macos
  emu/emu_stubs.c  Phase 0 placeholders, replaced module by module in Phase 1

Requirements: gcc/g++, make. Later phases: libsdl2-dev, libasound2-dev.
