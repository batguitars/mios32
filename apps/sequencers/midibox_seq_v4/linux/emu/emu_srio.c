// $Id$
/*
 * Linux emulation: MIOS32_SRIO
 *
 * Port of ../../macos/Classes/MIOS32_SRIO_Wrapper.m
 *
 * There is no physical chain: the front panel (and later the virtual BLM/TPD)
 * reads mios32_srio_dout[] and writes button states into
 * mios32_srio_din_buffer[]. A "scan" copies the buffered DIN values and
 * calls the notification hook immediately.
 */

#include <mios32.h>

#include "emu.h"

// DOUT SR registers in reversed (!) order (since DMA doesn't provide a decrement address function)
// Note that also the bits are in reversed order compared to PIC based MIOS
volatile u8 mios32_srio_dout[MIOS32_SRIO_NUM_DOUT_PAGES][MIOS32_SRIO_NUM_SR];

// DIN values of last scan
volatile u8 mios32_srio_din[MIOS32_SRIO_NUM_SR];

// DIN values of ongoing scan (written by the emulated hardware)
volatile u8 mios32_srio_din_buffer[MIOS32_SRIO_NUM_SR];

// change notification flags
volatile u8 mios32_srio_din_changed[MIOS32_SRIO_NUM_SR];

static u8 num_sr = MIOS32_SRIO_NUM_SR;


s32 MIOS32_SRIO_Init(u32 mode)
{
  int page, i;

  if( mode != 0 )
    return -1; // unsupported mode

  for(page=0; page<MIOS32_SRIO_NUM_DOUT_PAGES; ++page)
    for(i=0; i<MIOS32_SRIO_NUM_SR; ++i)
      mios32_srio_dout[page][i] = 0x00; // passive state (LEDs off)

  for(i=0; i<MIOS32_SRIO_NUM_SR; ++i) {
    mios32_srio_din[i] = 0xff;        // passive state (Buttons depressed)
    mios32_srio_din_buffer[i] = 0xff; // passive state (Buttons depressed)
    mios32_srio_din_changed[i] = 0;   // no change
  }

  return 0;
}


s32 MIOS32_SRIO_ScanStart(void *_notify_hook)
{
  void (*srio_scan_finished_hook)(void) = _notify_hook;
  int i;

  // virtual BLM: drive the button matrix with the previously latched DOUTs
  EMU_MATRIX_ScanBegin();

  // in emulation, we can report new values immediately
  for(i=0; i<MIOS32_SRIO_NUM_SR; ++i) {
    mios32_srio_din_changed[i] |= mios32_srio_din[i] ^ mios32_srio_din_buffer[i];
    mios32_srio_din[i] = mios32_srio_din_buffer[i];
  }

  // the DOUT values of the scan are latched now: virtual BLM/TPD LEDs
  EMU_MATRIX_ScanEnd();
  EMU_CV_Scan(); // gates and clock outputs for the CV monitor

  if( srio_scan_finished_hook != NULL )
    srio_scan_finished_hook();

  return 0;
}


// debouncing is not required: emulated buttons don't bounce
s32 MIOS32_SRIO_DebounceStart(void)            { return 0; }
s32 MIOS32_SRIO_DebounceSet(u16 debounce_time) { return 0; }

s32 MIOS32_SRIO_ScanNumSet(u8 new_num_sr)
{
  if( new_num_sr < 1 || new_num_sr > MIOS32_SRIO_NUM_SR )
    return -1;
  __atomic_store_n(&num_sr, new_num_sr, __ATOMIC_RELAXED); // read by the panel thread
  return 0;
}

u8 MIOS32_SRIO_ScanNumGet(void)
{
  return __atomic_load_n(&num_sr, __ATOMIC_RELAXED);
}
