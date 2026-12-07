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

// emu_rtos.c: the RT thread runs a tick (see there)
extern void EMU_RTOS_RTTaskBegin(void);
extern void EMU_RTOS_RTTaskEnd(void);
extern void EMU_RTOS_ISRBegin(void);
extern void EMU_RTOS_ISREnd(void);
extern void EMU_TickHooks(void);
extern void EMU_TickMIDIHooks(void);
extern void EMU_TickPeriod1mS(void);
extern void EMU_TickLowPrio(void);
extern void EMU_Tick1mS(void);
extern s32  EMU_TasksStart(void);
extern void EMU_TasksStop(void);
extern void EMU_TasksStatsPrint(FILE *f);
extern void EMU_TasksStatsPrintInterval(FILE *f);
extern void EMU_TasksCallInUI(void (*fn)(void));
extern void EMU_TasksCallInHooks(void (*fn)(void));
extern int  EMU_TasksHooksCallPending(void);
extern int  EMU_TasksUICallPending(void);

// emu_midi.c
extern s32  EMU_MIDI_Init(const char *client_name);
extern void EMU_MIDI_Exit(void);
extern u32  EMU_MIDI_TxDroppedGet(void);
extern void EMU_MIDI_DebugOutputEnable(int enable);
extern void EMU_MIDI_TerminalInput(const char *line);
extern void EMU_MIDI_TxStatsGet(u32 *note_on, u32 *clock);
extern u32 EMU_MIDI_TxNoteOnsGet(mios32_midi_port_t port);
typedef struct {
  u32 tick;      // SEQ_BPM_TickGet() when sent
  u8  chn;
  u8  note;
  u8  velocity;  // 0 = note off; CC: the value
  u8  is_cc;     // 1: CC (note = CC number), only with EMU_MIDI_TxCaptureStartCC()
} emu_midi_note_t;
extern void EMU_MIDI_TxCaptureStart(mios32_midi_port_t port);
extern void EMU_MIDI_TxCaptureStartCC(mios32_midi_port_t port); // notes and CCs
extern int  EMU_MIDI_TxCaptureGet(emu_midi_note_t *notes, int max);
extern long EMU_MIDI_ClockGapMaxGet(int reset);

// emu_timer.c
extern void EMU_TIMER_ManualModeSet(int enable);
extern void EMU_TIMER_Advance(u32 us);
extern void EMU_TIMER_Stop(void);
extern u32  EMU_TIMER_ResyncsGet(void);

// emu_lcd.cpp
#define EMU_LCD_NUM     2
#define EMU_LCD_COLUMNS 40
#define EMU_LCD_LINES   2
extern void EMU_LCD_Setup(void);
extern s32  EMU_LCD_LineGet(u8 device, u8 line, char *str);
extern void EMU_LCD_Dump(FILE *f);
extern s32  EMU_LCD_GlyphGet(u8 device, u8 line, u8 column, u8 rows[8]);
extern void EMU_LCD_FontGlyphGet(u8 c, u8 rows[8]);
extern void EMU_LCD_ColorsGet(u8 device, u8 bg[3], u8 fg[3]);

// emu_input.c
extern s32  EMU_INPUT_ButtonSet(u32 pin, int pressed);
extern s32  EMU_INPUT_ButtonAvailable(u32 pin);
extern s32  EMU_INPUT_EncoderAdd(u32 encoder, s32 incrementer);
extern void EMU_INPUT_Hook(void);

// emu_matrix.c (virtual 16x4 BLM, TPD, BPM display, BLM8X8 front panel matrices)
extern void EMU_MATRIX_ForceBLM(int enable);
extern void EMU_MATRIX_ForceTPD(int enable);
extern void EMU_MATRIX_ForceBPM(int enable);
extern int  EMU_MATRIX_BPMDisplayActive(void);
extern int  EMU_MATRIX_BPMEncoderVisible(void);
extern u8   EMU_MATRIX_BPMDigitGet(int digit);
extern int  EMU_MATRIX_Forced(void);
extern int  EMU_MATRIX_ConfigApplied(void);
extern int  EMU_MATRIX_Configured(void);
extern void EMU_MATRIX_RTHook(void);
extern void EMU_MATRIX_ScanBegin(void);
extern void EMU_MATRIX_ScanEnd(void);
extern int  EMU_MATRIX_BLMActive(void);
extern int  EMU_MATRIX_TPDActive(void);
extern void EMU_MATRIX_BLMButtonSet(int row, int col, int pressed);
extern int  EMU_MATRIX_BLMLedGet(int row, int col);
extern int  EMU_MATRIX_TPDLedGet(int row, int col);
extern int  EMU_MATRIX_Blm8x8ButtonAvailable(u32 pin);
extern s32  EMU_MATRIX_Blm8x8ButtonSet(u32 pin, int pressed);
extern int  EMU_MATRIX_Blm8x8LedGet(u32 pin);
extern int  EMU_MATRIX_GPLedGet(int gp, int *colour1, int *colour2);
extern int  EMU_MATRIX_SelLedGet(int sel, int *colour1, int *colour2);

// emu_panel.c (SDL2 front panel)
extern s32  EMU_PANEL_Init(int scale);
extern void EMU_PANEL_ShowUnconnected(int enable); // greyed out instead of hidden (before Init)
extern void EMU_PANEL_ShowCV(int enable);          // CV/gate monitor section (before Init)

// CV/gate monitor (emu_cv.c)
#define EMU_CV_NUM_CLOCKS 9 // 8 clock SR outputs, start/stop
extern void  EMU_CV_Scan(void);
extern int   EMU_CV_NumChannels(void);
extern float EMU_CV_VoltageGet(int cv);
extern int   EMU_CV_ValueGet(int cv);
extern int   EMU_CV_CurveGet(int cv);
extern int   EMU_CV_GateGet(int gate);
extern int   EMU_CV_ClockGet(int clk);
extern int   EMU_CV_ClockRateGet(int clk);
extern s32  EMU_PANEL_Poll(void);              // < 0: window closed
extern void EMU_PANEL_Render(void);
extern s32  EMU_PANEL_Screenshot(const char *bmp_path);
extern void EMU_PANEL_Exit(void);
extern s32  EMU_PANEL_TestEventPush(const char *label, int is_encoder, int value, int phase);

#ifdef __cplusplus
}
#endif

#endif /* _EMU_H */
