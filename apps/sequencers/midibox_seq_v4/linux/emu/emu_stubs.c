// $Id$
/*
 * Linux emulation: Phase 0 placeholders
 *
 * Every function in this file is a stand-in that lets the firmware link and
 * boot headless. They are replaced module by module in Phase 1:
 *   SYS/STOPWATCH/DELAY are complete (clock_gettime/nanosleep)
 *   OSC                       -> emu_osc.c    (Phase 3)
 * SPI, BOARD (J5, DAC, LEDs) stay stubs: there is no such hardware to emulate.
 */

#include <string.h>
#include <time.h>

#include <mios32.h>


/////////////////////////////////////////////////////////////////////////////
// SYS
/////////////////////////////////////////////////////////////////////////////
static struct timespec sys_time_offset; // set by MIOS32_SYS_TimeSet

s32 MIOS32_SYS_Reset(void)              { return -1; } // not supported
u32 MIOS32_SYS_ChipIDGet(void)          { return 0; }
u32 MIOS32_SYS_FlashSizeGet(void)       { return 0; }
u32 MIOS32_SYS_RAMSizeGet(void)         { return 0; }

s32 MIOS32_SYS_SerialNumberGet(char *str)
{
  strcpy(str, "000000000000000000000000");
  return 0;
}

mios32_sys_time_t MIOS32_SYS_TimeGet(void)
{
  struct timespec now;
  mios32_sys_time_t t;

  clock_gettime(CLOCK_MONOTONIC, &now);
  now.tv_sec += sys_time_offset.tv_sec;
  t.seconds = (u32)now.tv_sec;
  t.fraction_ms = (u32)(now.tv_nsec / 1000000);
  return t;
}

s32 MIOS32_SYS_TimeSet(mios32_sys_time_t t)
{
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  sys_time_offset.tv_sec = (time_t)t.seconds - now.tv_sec;
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// STOPWATCH / DELAY (timers: emu_timer.c)
/////////////////////////////////////////////////////////////////////////////

static struct timespec stopwatch_start;
static u32 stopwatch_resolution = 1;

s32 MIOS32_STOPWATCH_Init(u32 resolution)
{
  stopwatch_resolution = resolution ? resolution : 1;
  return MIOS32_STOPWATCH_Reset();
}

s32 MIOS32_STOPWATCH_Reset(void)
{
  clock_gettime(CLOCK_MONOTONIC, &stopwatch_start);
  return 0;
}

u32 MIOS32_STOPWATCH_ValueGet(void)
{
  struct timespec now;
  long long us;

  clock_gettime(CLOCK_MONOTONIC, &now);
  us = (now.tv_sec - stopwatch_start.tv_sec) * 1000000LL + (now.tv_nsec - stopwatch_start.tv_nsec) / 1000;
  us /= stopwatch_resolution;
  return (us > 0xffffffffLL) ? 0xffffffff : (u32)us; // like the target: saturate
}

s32 MIOS32_DELAY_Wait_uS(u16 uS)
{
  struct timespec ts = { 0, (long)uS * 1000 };
  nanosleep(&ts, NULL);
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// SPI (no SPI devices are emulated)
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_SPI_IO_Init(u8 spi, mios32_spi_pin_driver_t spi_pin_driver) { return -1; }
s32 MIOS32_SPI_TransferModeInit(u8 spi, mios32_spi_mode_t spi_mode, mios32_spi_prescaler_t spi_prescaler) { return -1; }
s32 MIOS32_SPI_RC_PinSet(u8 spi, u8 rc_pin, u8 pin_value) { return -1; }
s32 MIOS32_SPI_TransferByte(u8 spi, u8 b) { return -1; }


/////////////////////////////////////////////////////////////////////////////
// BOARD (status LED, J5 pins, DAC)
/////////////////////////////////////////////////////////////////////////////
static u32 board_leds;

s32 MIOS32_BOARD_LED_Init(u32 leds)              { return 0; }
s32 MIOS32_BOARD_LED_Set(u32 leds, u32 value)    { board_leds = (board_leds & ~leds) | (value & leds); return 0; }
s32 MIOS32_BOARD_J5_PinInit(u8 pin, mios32_board_pin_mode_t mode) { return -1; }
s32 MIOS32_BOARD_J5_PinSet(u8 pin, u8 value)     { return -1; }
s32 MIOS32_BOARD_DAC_PinInit(u8 chn, u8 enable)  { return -1; }
s32 MIOS32_BOARD_DAC_PinSet(u8 chn, u16 value)   { return -1; }


/////////////////////////////////////////////////////////////////////////////
// OSC (Phase 3)
/////////////////////////////////////////////////////////////////////////////
s32 OSC_SERVER_SendPacket(u8 con, u8 *packet, u32 len)                { return -1; }
s32 OSC_CLIENT_SendMIDIEvent(u8 osc_port, mios32_midi_package_t p)    { return -1; }
