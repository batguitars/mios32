// $Id$
/*
 * Linux emulation: startup and task scheduling
 *
 * EMU_Boot() follows programming_models/traditional/main.c, EMU_Tick1mS()
 * runs everything the FreeRTOS tasks of main.c and ../mios32/tasks.c run
 * within one millisecond, in a fixed order.
 *
 * Phase 0: only the headless, single-threaded --selftest mode exists.
 * Phase 1 adds the threaded real-time mode (one pthread per firmware task).
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <mios32.h>
#include <app.h>
#include "tasks.h"

#include "emu.h"

// the firmware relies on 32bit wrap-around and struct layouts
_Static_assert(sizeof(u32) == 4, "u32 must be 32bit - see mios32_datatypes.h");
_Static_assert(sizeof(s32) == 4, "s32 must be 32bit - see mios32_datatypes.h");

static u32 emu_ms_ctr;


/////////////////////////////////////////////////////////////////////////////
// Called by APP_Init() to start the application tasks (see ../mios32/tasks.c)
/////////////////////////////////////////////////////////////////////////////
s32 TASKS_Init(u32 mode)
{
  // Phase 0: tasks are driven by EMU_Tick1mS()
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// SRIO scan notification (programming_models/traditional/main.c)
/////////////////////////////////////////////////////////////////////////////
static void SRIO_ServiceFinish(void)
{
  MIOS32_ENC_UpdateStates();
  APP_SRIO_ServiceFinish();
}


/////////////////////////////////////////////////////////////////////////////
// Initialisation sequence of programming_models/traditional/main.c
/////////////////////////////////////////////////////////////////////////////
void EMU_Boot(void)
{
  MIOS32_TIMESTAMP_Init(0);
  MIOS32_SRIO_Init(0);
  MIOS32_DIN_Init(0);
  MIOS32_DOUT_Init(0);
  MIOS32_ENC_Init(0);
  MIOS32_MIDI_Init(0);
  MIOS32_OSC_Init(0);

  EMU_LCD_Setup();
  MIOS32_LCD_Init(0);

  APP_Init();
}


/////////////////////////////////////////////////////////////////////////////
// One millisecond of firmware execution
/////////////////////////////////////////////////////////////////////////////
void EMU_Tick1mS(void)
{
  // vApplicationTickHook()
  MIOS32_TIMESTAMP_Inc();
  APP_SRIO_ServicePrepare();
  MIOS32_IRQ_Disable(); // the scan runs in IRQ context on the target
  MIOS32_SRIO_ScanStart(SRIO_ServiceFinish);
  MIOS32_IRQ_Enable();

  // TASK_Hooks()
  MIOS32_DIN_Handler(APP_DIN_NotifyToggle);
  MIOS32_ENC_Handler(APP_ENC_NotifyChange);

  // TASK_MIDI_Hooks()
  MIOS32_MIDI_Periodic_mS();
  MIOS32_MIDI_Receive_Handler(APP_MIDI_NotifyPackage);

  // ../mios32/tasks.c
  SEQ_TASK_MIDI();
  SEQ_TASK_Period1mS();
  SEQ_TASK_Period1mS_LowPrio();
  if( (emu_ms_ctr % 1000) == 999 )
    SEQ_TASK_Period1S();

  // vApplicationIdleHook()
  if( (emu_ms_ctr % 10) == 0 )
    APP_Background();

  ++emu_ms_ctr;
}


/////////////////////////////////////////////////////////////////////////////
// Headless smoke test: boot, run 3 seconds of firmware time, check the LCD
/////////////////////////////////////////////////////////////////////////////
static int selftest(void)
{
  char line[41];
  int ms, device, y, printable = 0;

  EMU_Boot();
  for(ms=0; ms<3000; ++ms)
    EMU_Tick1mS();

  EMU_LCD_Dump(stdout);

  for(device=0; device<2; ++device)
    for(y=0; y<2; ++y) {
      EMU_LCD_LineGet(device, y, line);
      for(char *p=line; *p; ++p)
        if( *p != ' ' )
          ++printable;
    }

  if( !printable ) {
    fprintf(stderr, "SELFTEST FAILED: LCDs are blank after boot\n");
    return 1;
  }

  printf("SELFTEST PASSED (%u ms emulated)\n", (unsigned)emu_ms_ctr);
  return 0;
}


static void usage(const char *prog)
{
  fprintf(stderr,
          "usage: %s --selftest\n"
          "\n"
          "  --selftest   boot the firmware headless, run 3s and check the LCD output\n"
          "\n"
          "The interactive emulation (front panel, MIDI, SD card) follows in Phase 1/2.\n",
          prog);
}


int main(int argc, char *argv[])
{
  if( argc == 2 && strcmp(argv[1], "--selftest") == 0 )
    return selftest();

  usage(argv[0]);
  return 2;
}
