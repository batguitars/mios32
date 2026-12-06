// $Id$
/*
 * Local MIOS32 configuration file for the Linux emulation
 *
 * Based on ../macos/mios32_config.h, updated to the switches which are used
 * by the current firmware configuration (../mios32/mios32_config.h).
 * Available switches are listed in $MIOS32_PATH/modules/mios32/MIOS32_CONFIG.txt
 *
 */

#ifndef _MIOS32_CONFIG_H
#define _MIOS32_CONFIG_H

// the emulation is a V4+ (like the STM32F4 firmware): session files of a V4+
// keep their V4+ settings (DrumCC, 32 CV channels with calibration) when saved
#define MBSEQV4P

// The boot message which is print during startup and returned on a SysEx query
//                                <---------------------->
#define MIOS32_LCD_BOOT_MSG_DELAY 0 // we delay the boot and print a message inside the app
#define MIOS32_LCD_BOOT_MSG_LINE1 "MBSEQ V4+.098 Emu"
#define MIOS32_LCD_BOOT_MSG_LINE2 "(C) 2026 T. Klose"

// function used to output debug messages (must be printf compatible!)
extern void APP_SendDebugMessage(char *format, ...);
#define DEBUG_MSG APP_SendDebugMessage


// not supported by the emulation:
#define MIOS32_DONT_USE_IRQ
#define MIOS32_DONT_USE_AIN
#define MIOS32_DONT_USE_MF
#define MIOS32_DONT_USE_SPI_MIDI
#define MIOS32_DONT_USE_DELAY
#define MIOS32_DONT_USE_ENC28J60


#define MIOS32_MIDI_DEFAULT_PORT USB0

// USB0..3 and UART0..3 are ALSA sequencer ports (emu/emu_midi.c)
// USB0 is the debug/terminal port, like on the hardware
#define MIOS32_USB_MIDI_NUM_PORTS 4
#define MIOS32_MIDI_DEBUG_PORT USB0

#define MIOS32_UART_NUM 4

// IIC0..3 (MBHP_IIC_MIDI, OUT only) are ALSA sequencer ports, too
// (emu/emu_midi.c). MIOS32_IIC itself isn't emulated, only the MIDI layer.
#define MIOS32_IIC_MIDI_NUM 4
#define MIOS32_IIC_MIDI0_ENABLED    1
#define MIOS32_IIC_MIDI1_ENABLED    1
#define MIOS32_IIC_MIDI2_ENABLED    1
#define MIOS32_IIC_MIDI3_ENABLED    1

// AOUT interface like the V4+ firmware: calibration for up to 12 octaves,
// up to 32 channels (4 AOUT modules). There is no CV output in the emulation,
// but the settings are kept and stored.
#define AOUT_NUM_CALI_POINTS_X 12
#define AOUT_NUM_CALI_POINTS_Y_INTERVAL (12*0x200)
#define AOUT_NUM_CHANNELS 32
#define MIOS32_UART_RX_BUFFER_SIZE 4096
#define MIOS32_UART_TX_BUFFER_SIZE 4096

// The emulated front panel uses SR 1..16 (see seq_hwcfg.c, MIOS32_FAMILY_EMULATION),
// the remaining SRs are reserved for the virtual 16x4 BLM and TPD.
#define MIOS32_SRIO_NUM_SR 32
#define MIOS32_ENC_NUM_MAX 32


// memory alloccation method:
// 0: internal static allocation with one byte for each flag
// 1: internal static allocation with 8bit flags
// 2: internal static allocation with 16bit flags
// 3: internal static allocation with 32bit flags
// 4: FreeRTOS based pvPortMalloc
// 5: malloc provided by library
#define SEQ_MIDI_OUT_MALLOC_METHOD 0

// max number of scheduled events which will allocate memory
// each event allocates 12 bytes
// MAX_EVENTS must be a power of two! (e.g. 64, 128, 256, 512, ...)
#define SEQ_MIDI_OUT_MAX_EVENTS 8192

// enable seq_midi_out_max_allocated and seq_midi_out_dropouts
#define SEQ_MIDI_OUT_MALLOC_ANALYSIS 1
#define SEQ_MIDI_OUT_SUPPORT_DELAY 1

// maximum idle counter value to be expected
#define MAX_IDLE_CTR 100
#define MEASURE_IDLE_CTR 0

#define configUSE_TRACE_FACILITY                0
#define configGENERATE_RUN_TIME_STATS           0

#define AHB_SECTION


// configure BLM driver
#define BLM_DOUT_L1_SR	255 // dummy, will be changed in seq_file_hw.c
#define BLM_DOUT_R1_SR	255 // dummy, will be changed in seq_file_hw.c
#define BLM_DOUT_CATHODES_SR1	255 // dummy, will be changed in seq_file_hw.c
#define BLM_DOUT_CATHODES_SR2	255 // dummy, will be changed in seq_file_hw.c
#define BLM_CATHODES_INV_MASK	0x00
#define BLM_DOUT_L2_SR	255 // dummy, will be changed in seq_file_hw.c
#define BLM_DOUT_R2_SR	255 // dummy, will be changed in seq_file_hw.c
#define BLM_DOUT_L3_SR	0 // not used
#define BLM_DOUT_R3_SR	0 // not used
#define BLM_DIN_L_SR	255 // dummy, will be changed in seq_file_hw.c
#define BLM_DIN_R_SR	255 // dummy, will be changed in seq_file_hw.c
#define BLM_NUM_COLOURS 2
#define BLM_NUM_ROWS    8
#define BLM_DEBOUNCE_MODE 1


// configure BLM_X driver (not supported by emulation!)
#define BLM_X_NUM_ROWS            8
#define BLM_X_BTN_NUM_COLS        8
#define BLM_X_LED_NUM_COLS        8
#define BLM_X_LED_NUM_COLORS      1
#define BLM_X_ROWSEL_DOUT_SR      255 // dummy, will be changed in seq_file_hw.c
#define BLM_X_LED_FIRST_DOUT_SR   255 // dummy, will be changed in seq_file_hw.c
#define BLM_X_BTN_FIRST_DIN_SR    255 // dummy, will be changed in seq_file_hw.c
#define BLM_X_ROWSEL_INV_MASK     0   // dummy, will be changed in seq_file_hw.c
#define BLM_X_COL_INV_MASK        0   // dummy, will be changed in seq_file_hw.c
#define BLM_X_DEBOUNCE_MODE       1


#define BLM_SCALAR_MASTER_OSC_SUPPORT 1
extern void TASKS_MUTEX_MIDIOUT_Take(void);
extern void TASKS_MUTEX_MIDIOUT_Give(void);
#define BLM_SCALAR_MASTER_MUTEX_MIDIOUT_TAKE { TASKS_MUTEX_MIDIOUT_Take(); }
#define BLM_SCALAR_MASTER_MUTEX_MIDIOUT_GIVE { TASKS_MUTEX_MIDIOUT_Give(); }

#endif /* _MIOS32_CONFIG_H */
