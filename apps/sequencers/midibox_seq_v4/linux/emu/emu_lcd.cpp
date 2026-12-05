// $Id$
/*
 * Linux emulation: access to the two 2x40 character LCDs (CLcd models of
 * modules/app_lcd/macos) from C code.
 */

#include <stdio.h>
#include <string.h>

#include <mios32.h>
#include <app_lcd.h>

#include "emu.h"

#define EMU_LCD_NUM     2
#define EMU_LCD_COLUMNS 40
#define EMU_LCD_LINES   2

extern "C" void EMU_LCD_Setup(void)
{
  for(int i=0; i<EMU_LCD_NUM; ++i) {
    CLcd *lcd = APP_LCD_GetComponentPtr(i);
    lcd->setLcdColumns(EMU_LCD_COLUMNS);
    lcd->setLcdLines(EMU_LCD_LINES);
  }
}

// copies one LCD line into str (EMU_LCD_COLUMNS chars + terminator),
// special characters (0..7) are replaced by '#'
extern "C" s32 EMU_LCD_LineGet(u8 device, u8 line, char *str)
{
  if( device >= EMU_LCD_NUM || line >= EMU_LCD_LINES )
    return -1;

  CLcd *lcd = APP_LCD_GetComponentPtr(device);
  for(int x=0; x<EMU_LCD_COLUMNS; ++x) {
    unsigned char c = lcd->lcdScreen[line][x];
    str[x] = (c < 8) ? '#' : (c < 32 || c > 126) ? ' ' : (char)c;
  }
  str[EMU_LCD_COLUMNS] = 0;
  return 0;
}

extern "C" void EMU_LCD_Dump(FILE *f)
{
  char line[EMU_LCD_COLUMNS+1];

  fprintf(f, "+%.*s+%.*s+\n", EMU_LCD_COLUMNS, "----------------------------------------", EMU_LCD_COLUMNS, "----------------------------------------");
  for(int y=0; y<EMU_LCD_LINES; ++y) {
    fputc('|', f);
    for(int d=0; d<EMU_LCD_NUM; ++d) {
      EMU_LCD_LineGet(d, y, line);
      fprintf(f, "%s|", line);
    }
    fputc('\n', f);
  }
  fprintf(f, "+%.*s+%.*s+\n", EMU_LCD_COLUMNS, "----------------------------------------", EMU_LCD_COLUMNS, "----------------------------------------");
}
