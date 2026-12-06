// $Id$
/*
 * Linux emulation: input from the emulated control surface
 *
 * Buttons are wired like on the hardware: a pressed button pulls its DIN
 * pin to 0 in mios32_srio_din_buffer[]; the next SRIO scan (RT thread)
 * picks it up, and MIOS32_DIN_Handler() calls APP_DIN_NotifyToggle().
 * The pin numbers come from the firmware's seq_hwcfg_button table, so a
 * MBSEQ_HW.V4 file which moves buttons is followed automatically. Pins
 * 256.. are buttons of a BLM8X8 matrix (emu_matrix.c).
 *
 * Encoders are not emulated at the pin level (DETENTED2 decoding would add
 * nothing). Increments are accumulated here and handed to
 * APP_ENC_NotifyChange() by EMU_INPUT_Hook() in the hooks thread, at the
 * place where MIOS32_ENC_Handler() delivers them on the target; this keeps
 * all UI callbacks in the thread that handles them on the hardware.
 *
 * All functions may be called from any thread.
 */

#include <stdatomic.h>

#include <mios32.h>
#include <app.h>

#include "emu.h"

extern volatile u8 mios32_srio_din_buffer[MIOS32_SRIO_NUM_SR];

#define NUM_ENCODERS 18 // SEQ_HWCFG_NUM_ENCODERS: datawheel, GP1..16, BPM

static atomic_int enc_acc[NUM_ENCODERS];


// pressed: 1 = pressed (pin -> 0), 0 = released (pin -> 1)
s32 EMU_INPUT_ButtonSet(u32 pin, int pressed)
{
  if( pin >= 256 )
    return EMU_MATRIX_Blm8x8ButtonSet(pin, pressed);
  if( pin >= 8*MIOS32_SRIO_NUM_SR || pin >= 8*MIOS32_SRIO_ScanNumGet() )
    return -1; // not connected to the emulated chain

  u8 mask = 1 << (pin & 7);
  volatile u8 *sr = &mios32_srio_din_buffer[pin >> 3];
  if( pressed )
    __atomic_fetch_and(sr, (u8)~mask, __ATOMIC_RELAXED);
  else
    __atomic_fetch_or(sr, mask, __ATOMIC_RELAXED);
  return 0;
}

// returns 1 if the button pin can be used (inside the scanned SR chain)
s32 EMU_INPUT_ButtonAvailable(u32 pin)
{
  if( pin >= 256 )
    return EMU_MATRIX_Blm8x8ButtonAvailable(pin);
  return pin < 8*MIOS32_SRIO_NUM_SR && pin < 8*MIOS32_SRIO_ScanNumGet();
}

s32 EMU_INPUT_EncoderAdd(u32 encoder, s32 incrementer)
{
  if( encoder >= NUM_ENCODERS )
    return -1;
  atomic_fetch_add(&enc_acc[encoder], incrementer);
  return 0;
}

// hooks thread (TASK_Hooks), after MIOS32_ENC_Handler()
void EMU_INPUT_Hook(void)
{
  for(int i=0; i<NUM_ENCODERS; ++i) {
    int inc = atomic_exchange(&enc_acc[i], 0);
    // like the hardware: big jumps arrive as several events
    while( inc != 0 ) {
      int step = inc > 3 ? 3 : (inc < -3 ? -3 : inc);
      APP_ENC_NotifyChange(i, step);
      inc -= step;
    }
  }
}
