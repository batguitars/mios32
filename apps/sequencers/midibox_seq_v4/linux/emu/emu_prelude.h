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

#include <stddef.h>
#include <unistd.h>  // modules/file/file.c calls unlink() in emulation mode

#ifdef __cplusplus
extern "C" {
#endif

// FreeRTOS replacements (emu/freertos.c)
extern void *pvPortMalloc(size_t xWantedSize);
extern void vPortFree(void *pv);
extern void portENTER_CRITICAL(void);
extern void portEXIT_CRITICAL(void);
extern void taskYIELD(void);

#ifdef __cplusplus
}
#endif

#endif /* _EMU_PRELUDE_H */
