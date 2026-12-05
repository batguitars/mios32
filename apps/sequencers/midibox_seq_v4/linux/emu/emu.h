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

// emu_main.c
extern void EMU_Boot(void);
extern void EMU_Tick1mS(void);

// emu_lcd.cpp
extern void EMU_LCD_Setup(void);
extern s32  EMU_LCD_LineGet(u8 device, u8 line, char *str);
extern void EMU_LCD_Dump(FILE *f);

#ifdef __cplusplus
}
#endif

#endif /* _EMU_H */
