// $Id$
/*
 * Defines data types for 32bit processors
 * compatible with stm32f10x.h
 *
 * ==========================================================================
 *
 *  Copyright (C) 2008 Thorsten Klose (tk@midibox.org)
 *  Licensed for personal non-commercial use only.
 *  All other rights reserved.
 * 
 * ==========================================================================
 */

#ifndef _MIOS32_DATATYPES_H
#define _MIOS32_DATATYPES_H

// following check to ensure that typedefs won't be declared again from stm32f10x.h
#if !defined(__STM32F10x_H) && !defined(__STM32F4xx_H)

// 32bit types have to stay 32bit on 64bit hosts (emulation): "long" is
// 64bit on LP64 systems (Linux, MacOS), but the firmware relies on
// 32bit wrap-around, struct/union layouts ("u32 ALL") and file formats.
// Only for the Linux emulation: the MacOS/JUCE builds keep their types.
// On the 32bit MCUs nothing changes.
#if defined(__LP64__) && defined(MIOS32_BOARD_LINUX)
# define MIOS32_DATATYPE_32BIT int
#else
# define MIOS32_DATATYPE_32BIT long
#endif

typedef signed MIOS32_DATATYPE_32BIT  s32;
typedef signed short s16;
typedef signed char  s8;

typedef signed MIOS32_DATATYPE_32BIT  const sc32;  /* Read Only */
typedef signed short const sc16;  /* Read Only */
typedef signed char  const sc8;   /* Read Only */

typedef volatile signed MIOS32_DATATYPE_32BIT  vs32;
typedef volatile signed short vs16;
typedef volatile signed char  vs8;

typedef volatile signed MIOS32_DATATYPE_32BIT  const vsc32;  /* Read Only */
typedef volatile signed short const vsc16;  /* Read Only */
typedef volatile signed char  const vsc8;   /* Read Only */

typedef unsigned MIOS32_DATATYPE_32BIT  u32;
typedef unsigned short u16;
typedef unsigned char  u8;

typedef unsigned MIOS32_DATATYPE_32BIT  const uc32;  /* Read Only */
typedef unsigned short const uc16;  /* Read Only */
typedef unsigned char  const uc8;   /* Read Only */

typedef volatile unsigned MIOS32_DATATYPE_32BIT  vu32;
typedef volatile unsigned short vu16;
typedef volatile unsigned char  vu8;

typedef volatile unsigned MIOS32_DATATYPE_32BIT  const vuc32;  /* Read Only */
typedef volatile unsigned short const vuc16;  /* Read Only */
typedef volatile unsigned char  const vuc8;   /* Read Only */

#define U8_MAX     ((u8)255)
#define S8_MAX     ((s8)127)
#define S8_MIN     ((s8)-128)
#define U16_MAX    ((u16)65535u)
#define S16_MAX    ((s16)32767)
#define S16_MIN    ((s16)-32768)
#define U32_MAX    ((u32)4294967295uL)
#define S32_MAX    ((s32)2147483647)
#define S32_MIN    ((s32)-2147483648)

#endif

#endif /* _MIOS32_DATATYPES_H */

