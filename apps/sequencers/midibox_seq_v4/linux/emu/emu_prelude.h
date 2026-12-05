// $Id$
/*
 * Force-included into every emulation compile unit (see Makefile: -include).
 *
 * On the target these declarations come from the FreeRTOS headers, which
 * are not used by the emulation. The core calls some of them without
 * including a header, which gcc >= 14 rejects (implicit declaration).
 */

#ifndef _EMU_PRELUDE_H
#define _EMU_PRELUDE_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>  // modules/file/file.c calls unlink() in emulation mode

#ifdef __cplusplus
extern "C" {
#endif

// FreeRTOS replacements (emu/emu_rtos.c)
extern void *pvPortMalloc(size_t xWantedSize);
extern void vPortFree(void *pv);
extern void portENTER_CRITICAL(void);
extern void portEXIT_CRITICAL(void);
extern void taskYIELD(void);

#ifdef __cplusplus
}
#endif

// strtol() with the range of a 32bit "long" like on the target:
// the config file parsers rely on saturation, e.g. "0xffffffff" becomes
// 0x7fffffff on the MCU, but -1 after truncation of a 64bit long to s32
// (-> "invalid value" for MIDI_OUT_MClock_Ports in MBSEQ_C.V4)
static inline long EMU_strtol32(const char *str, char **endptr, int base)
{
  long long v = strtoll(str, endptr, base);
  if( v > INT32_MAX ) { errno = ERANGE; return INT32_MAX; }
  if( v < INT32_MIN ) { errno = ERANGE; return INT32_MIN; }
  return (long)v;
}
#define strtol EMU_strtol32

#endif /* _EMU_PRELUDE_H */
