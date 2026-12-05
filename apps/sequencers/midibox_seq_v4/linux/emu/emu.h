// $Id$
/*
 * Linux emulation: internal interfaces between the emulation modules
 */

#ifndef _EMU_H
#define _EMU_H

#include <stdio.h>
#include <mios32.h>

#ifdef __cplusplus
extern "C" {
#endif

// emu_tasks.c
extern void EMU_Boot(void);
extern void EMU_TickRT(void);
extern void EMU_TickLowPrio(void);
extern void EMU_Tick1mS(void);
extern s32  EMU_TasksStart(void);
extern void EMU_TasksStop(void);
extern void EMU_TasksStatsPrint(FILE *f);
extern void EMU_TasksStatsPrintInterval(FILE *f);

// emu_midi.c
extern s32  EMU_MIDI_Init(const char *client_name);
extern void EMU_MIDI_Exit(void);
extern void EMU_MIDI_DebugOutputEnable(int enable);
extern void EMU_MIDI_TerminalInput(const char *line);
extern void EMU_MIDI_TxStatsGet(u32 *note_on, u32 *clock);

// emu_timer.c
extern void EMU_TIMER_ManualModeSet(int enable);
extern void EMU_TIMER_Advance(u32 us);
extern void EMU_TIMER_Stop(void);
extern u32  EMU_TIMER_ResyncsGet(void);

// emu_lcd.cpp
extern void EMU_LCD_Setup(void);
extern s32  EMU_LCD_LineGet(u8 device, u8 line, char *str);
extern void EMU_LCD_Dump(FILE *f);

#ifdef __cplusplus
}
#endif

#endif /* _EMU_H */
