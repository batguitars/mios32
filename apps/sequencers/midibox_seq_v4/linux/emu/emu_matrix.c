// $Id$
/*
 * Linux emulation: virtual 16x4 BLM, TPD (track position display) and
 * BPM display (4 digit 7-segment LED display) + tempo encoder
 *
 * Both are emulated at the shift register level, like the hardware sees
 * them: the firmware multiplexes them in APP_SRIO_ServicePrepare() (BLM:
 * one of 4 rows per scan, TPD: one of 8 rows per scan) and the virtual
 * devices look at the DOUT registers after each scan.
 *
 * Timing of a real SRIO chain, which matters for the BLM buttons: the DIN
 * registers are loaded at the beginning of a scan, while the DOUT values
 * of the *previous* scan are still latched. BLM_GetRow() relies on this
 * (it assigns the DIN values to the column before the current one). So in
 * EMU_MATRIX_ScanBegin() the button matrix is driven by the latched DOUT
 * values of the previous scan, and EMU_MATRIX_ScanEnd() latches the new
 * values and samples the LEDs.
 *
 * Configuration (the shift registers are looked up in the firmware's
 * hardware config, so a MBSEQ_HW.V4 file is followed):
 *  - by default the devices are shown if MBSEQ_HW.V4 enables them
 *  - EMU_MATRIX_Force*() (--blm / --tpd / --bpm) wire them to SR 17..29
 *    once the hardware config has been read, overriding BLM_* / TPD_* /
 *    BPM_DIGITS_* of the file
 *
 * BLM8X8 button/LED matrices of the front panel (Wilba, MIDIphy; up to 3,
 * SEQ_BLM8X8_NUM): the firmware selects one of 8 rows per scan with the
 * row select DOUT SR (SEQ_BLM8X8_PrepareRow()), drives the LEDs of that
 * row with the LED DOUT SR and reads its buttons with the DIN SR
 * (SEQ_BLM8X8_GetRow(), again one scan later). Buttons and LEDs on the
 * matrix are pins 256.. (256 + 64*matrix + 8*row + column, "M<row+1>[A-C]
 * <column>" in MBSEQ_HW.V4); the panel uses them via emu_input.c and
 * EMU_MATRIX_Blm8x8LedGet(). The inversion masks of the configuration are
 * undone, so the emulated matrix fits any configuration.
 *
 * The tempo encoder (encoder 17 of the firmware) is not wired to pins: like
 * the other encoders its increments are injected (emu_input.c). It is shown
 * with --bpm, or if MBSEQ_HW.V4 defines ENC_BPM.
 *
 * Threads: ScanBegin/ScanEnd run in the RT thread with the IRQ lock taken;
 * the panel reads the LED state and sets buttons from the main thread
 * (byte/word sized atomics).
 */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include <mios32.h>
#include <blm.h>

#include "seq_hwcfg.h"
#include "seq_file_hw.h"
#include "seq_blm8x8.h"

#include "emu.h"

extern volatile u8 mios32_srio_dout[MIOS32_SRIO_NUM_DOUT_PAGES][MIOS32_SRIO_NUM_SR];
extern volatile u8 mios32_srio_din_buffer[MIOS32_SRIO_NUM_SR];

// SR assignment of --blm / --tpd (1-based, behind the 16 SRs of the front panel)
#define FORCED_BLM_DOUT_CATHODES_SR 17
#define FORCED_BLM_DOUT_L1_SR       18
#define FORCED_BLM_DOUT_R1_SR       19
#define FORCED_BLM_DOUT_L2_SR       20
#define FORCED_BLM_DOUT_R2_SR       21
#define FORCED_BLM_DIN_L_SR         17
#define FORCED_BLM_DIN_R_SR         18
#define FORCED_TPD_COLUMNS_SR_L     22
#define FORCED_TPD_COLUMNS_SR_R     23
#define FORCED_TPD_ROWS_GREEN_L     24
#define FORCED_TPD_ROWS_GREEN_R     25
#define FORCED_TPD_ROWS_RED_L       26
#define FORCED_TPD_ROWS_RED_R       27
#define FORCED_BPM_SEGMENTS_SR      28
#define FORCED_BPM_COMMONS_SR       29          // pins D0..D3 = digit 1..4
#define FORCED_NUM_SR               32

static int force_blm, force_tpd, force_bpm;
static int config_applied;

// DOUT values as latched by the last scan (logical SR order, like MIOS32_DOUT_SRGet())
static u8 latched_dout[MIOS32_SRIO_NUM_SR];
static u8 latched_num_sr;

// BLM: 4 rows x 16 columns
static atomic_ushort blm_buttons[4];          // pressed = 1 (written by the panel)
static atomic_ushort blm_led[2][4];           // [green/red][row], latched while the row is selected
static atomic_int blm_active;

// BLM8X8: 8 rows x 8 columns per matrix
static atomic_uchar m8_buttons[SEQ_BLM8X8_NUM][8]; // pressed = 1 (written by the panel)
static atomic_uchar m8_led[SEQ_BLM8X8_NUM][8];     // latched while the row is selected

// TPD: 8 rows x 16 columns
static atomic_ushort tpd_led[2][8];           // [green/red][row]
static atomic_int tpd_active;

// BPM display: 4 digits, segments as written by SEQ_LED_DigitPatternGet() (bit 7 = dot)
// index 0 = 1st common pin = tenths, ..., 3 = hundreds
static atomic_uchar bpm_digits[4];
static atomic_int bpm_display_active;
static atomic_int bpm_encoder_visible;


/////////////////////////////////////////////////////////////////////////////
// Helpers
/////////////////////////////////////////////////////////////////////////////

// latched value of a DOUT SR (1-based, 0 = not connected); -1 if not in the chain
static int dout_sr(u8 sr)
{
  if( !sr || sr > latched_num_sr )
    return -1;
  return latched_dout[sr-1];
}


/////////////////////////////////////////////////////////////////////////////
// Configuration
/////////////////////////////////////////////////////////////////////////////

void EMU_MATRIX_ForceBLM(int enable) { force_blm = enable; }
void EMU_MATRIX_ForceTPD(int enable) { force_tpd = enable; }
void EMU_MATRIX_ForceBPM(int enable) { force_bpm = enable; }
int  EMU_MATRIX_Forced(void)         { return force_blm || force_tpd || force_bpm; } // affects the window size
int  EMU_MATRIX_ConfigApplied(void)  { return __atomic_load_n(&config_applied, __ATOMIC_ACQUIRE); }

// will the devices be shown? (valid after EMU_MATRIX_ConfigApplied())
int  EMU_MATRIX_Configured(void)
{
  return seq_hwcfg_blm.enabled || seq_hwcfg_tpd.enabled || seq_hwcfg_bpm_digits.enabled ||
         MIOS32_ENC_ConfigGet(17).cfg.sr != 0;
}

// RT thread: applies --blm/--tpd once the firmware has read MBSEQ_HW.V4
// (doing it earlier would be overwritten by the file)
void EMU_MATRIX_RTHook(void)
{
  if( config_applied || !SEQ_FILE_HW_ConfigLocked() )
    return;

  if( (force_blm || force_tpd || force_bpm) && MIOS32_SRIO_ScanNumGet() < FORCED_NUM_SR )
    MIOS32_SRIO_ScanNumSet(FORCED_NUM_SR);

  if( force_blm ) {
    if( seq_hwcfg_blm.enabled )
      printf("[EMU] --blm overrides the BLM_* settings of MBSEQ_HW.V4\n");
    blm_config_t config = BLM_ConfigGet();
    config.dout_cathodes_sr1 = FORCED_BLM_DOUT_CATHODES_SR;
    config.dout_cathodes_sr2 = 0;
    config.cathodes_inv_mask = 0x00;
    config.dout_l1_sr = FORCED_BLM_DOUT_L1_SR;
    config.dout_r1_sr = FORCED_BLM_DOUT_R1_SR;
    config.dout_l2_sr = FORCED_BLM_DOUT_L2_SR;
    config.dout_r2_sr = FORCED_BLM_DOUT_R2_SR;
    config.din_l_sr = FORCED_BLM_DIN_L_SR;
    config.din_r_sr = FORCED_BLM_DIN_R_SR;
    BLM_ConfigSet(config);
    seq_hwcfg_blm.dout_duocolour = 1;
    seq_hwcfg_blm.buttons_enabled = 1;
    seq_hwcfg_blm.enabled = 1;
  }

  if( force_tpd ) {
    if( seq_hwcfg_tpd.enabled )
      printf("[EMU] --tpd overrides the TPD_* settings of MBSEQ_HW.V4\n");
    seq_hwcfg_tpd.columns_sr[0] = FORCED_TPD_COLUMNS_SR_L;
    seq_hwcfg_tpd.columns_sr[1] = FORCED_TPD_COLUMNS_SR_R;
    seq_hwcfg_tpd.rows_sr_green[0] = FORCED_TPD_ROWS_GREEN_L;
    seq_hwcfg_tpd.rows_sr_green[1] = FORCED_TPD_ROWS_GREEN_R;
    seq_hwcfg_tpd.rows_sr_red[0] = FORCED_TPD_ROWS_RED_L;
    seq_hwcfg_tpd.rows_sr_red[1] = FORCED_TPD_ROWS_RED_R;
    seq_hwcfg_tpd.enabled = 1; // common cathode rows, no inversion
  }

  if( force_bpm ) {
    if( seq_hwcfg_bpm_digits.enabled )
      printf("[EMU] --bpm overrides the BPM_DIGITS_* settings of MBSEQ_HW.V4\n");
    seq_hwcfg_bpm_digits.segments_sr = FORCED_BPM_SEGMENTS_SR;
    seq_hwcfg_bpm_digits.common1_pin = (FORCED_BPM_COMMONS_SR-1)*8 + 0;
    seq_hwcfg_bpm_digits.common2_pin = (FORCED_BPM_COMMONS_SR-1)*8 + 1;
    seq_hwcfg_bpm_digits.common3_pin = (FORCED_BPM_COMMONS_SR-1)*8 + 2;
    seq_hwcfg_bpm_digits.common4_pin = (FORCED_BPM_COMMONS_SR-1)*8 + 3;
    seq_hwcfg_bpm_digits.enabled = 1; // common cathode
  }

  // tempo encoder: --bpm or ENC_BPM in MBSEQ_HW.V4
  atomic_store(&bpm_encoder_visible, force_bpm || MIOS32_ENC_ConfigGet(17).cfg.sr != 0);

  __atomic_store_n(&config_applied, 1, __ATOMIC_RELEASE);
}


/////////////////////////////////////////////////////////////////////////////
// SRIO scan (emu_srio.c, RT thread, IRQ lock taken)
/////////////////////////////////////////////////////////////////////////////

// row selected by the row select SR of a BLM8X8 (0..7), -1 if none or more than one
static int m8_selected_row(const seq_blm8x8_config_t *config)
{
  int v = dout_sr(config->rowsel_dout_sr);
  if( v < 0 )
    return -1;
  u8 sel = (u8)v ^ config->rowsel_inv_mask; // active low after undoing the inversion
  int row = -1;
  for(int r=0; r<8; ++r)
    if( !(sel & (1 << r)) ) {
      if( row >= 0 )
        return -1;
      row = r;
    }
  return row;
}

// BLM8X8_DOUT_GP_MAPPING 3 (Antilog/MIDIphy): only D0..D3 of the DIN SR of
// the third matrix belong to it (SEQ_BLM8X8_GetRow()), D4..D7 are normal DINs
static u8 m8_din_mask(int blm)
{
  return (blm == 2 && seq_hwcfg_blm8x8.dout_gp_mapping == 3) ? 0x0f : 0xff;
}

// BLM8X8 buttons: pressed buttons of the selected row pull the DIN pins to 0
static void m8_scan_begin(void)
{
  if( !seq_hwcfg_blm8x8.enabled )
    return;

  for(int blm=0; blm<SEQ_BLM8X8_NUM; ++blm) {
    seq_blm8x8_config_t config = SEQ_BLM8X8_ConfigGet(blm);
    if( !config.button_din_sr || config.button_din_sr > MIOS32_SRIO_NUM_SR )
      continue;
    int row = m8_selected_row(&config);
    u8 pressed = (row >= 0) ? atomic_load(&m8_buttons[blm][row]) : 0;
    u8 mask = m8_din_mask(blm);
    volatile u8 *din = &mios32_srio_din_buffer[config.button_din_sr-1];
    if( mask == 0xff ) {
      *din = ~pressed;
    } else { // other pins of the SR may be set by the panel thread at the same time
      u8 v = ~pressed & mask;
      __atomic_fetch_or(din, v, __ATOMIC_RELAXED);
      __atomic_fetch_and(din, (u8)(~mask | v), __ATOMIC_RELAXED);
    }
  }
}

// BLM8X8 LEDs: anodes of the selected row
static void m8_scan_end(void)
{
  if( !seq_hwcfg_blm8x8.enabled )
    return;

  for(int blm=0; blm<SEQ_BLM8X8_NUM; ++blm) {
    seq_blm8x8_config_t config = SEQ_BLM8X8_ConfigGet(blm);
    int row = m8_selected_row(&config);
    int leds = dout_sr(config.led_dout_sr);
    if( row >= 0 && leds >= 0 )
      atomic_store(&m8_led[blm][row], (u8)leds ^ config.col_inv_mask);
  }
}

// before the DIN values are taken over: drive the BLM button matrix with
// the cathode selection which is still latched from the previous scan
void EMU_MATRIX_ScanBegin(void)
{
  m8_scan_begin();

  if( !seq_hwcfg_blm.enabled )
    return;

  blm_config_t config = BLM_ConfigGet();
  int cathodes = dout_sr(config.dout_cathodes_sr1);
  if( cathodes < 0 )
    cathodes = dout_sr(config.dout_cathodes_sr2);

  u16 pressed = 0;
  int selected_rows = 0;
  if( cathodes >= 0 ) {
    u8 sel = (u8)cathodes ^ config.cathodes_inv_mask;
    for(int row=0; row<4; ++row)
      if( !(sel & (0x10 << row)) ) { // button rows: D4..D7, active low
        pressed |= atomic_load(&blm_buttons[row]);
        ++selected_rows;
      }
  }
  if( selected_rows > 1 )
    pressed = 0; // invalid selection (e.g. inversion mask mismatch): nothing readable

  // pressed buttons pull the DIN pins to 0
  if( config.din_l_sr && config.din_l_sr <= MIOS32_SRIO_NUM_SR )
    mios32_srio_din_buffer[config.din_l_sr-1] = ~(u8)(pressed & 0xff);
  if( config.din_r_sr && config.din_r_sr <= MIOS32_SRIO_NUM_SR )
    mios32_srio_din_buffer[config.din_r_sr-1] = ~(u8)(pressed >> 8);
}

// after the scan: latch the new DOUT values and sample the LEDs
void EMU_MATRIX_ScanEnd(void)
{
  latched_num_sr = MIOS32_SRIO_ScanNumGet();
  for(int sr=0; sr<latched_num_sr; ++sr)
    latched_dout[sr] = mios32_dout_reverse_tab[mios32_srio_dout[0][latched_num_sr - sr - 1]];

  m8_scan_end();

  // BLM: LED rows D0..D3 of the cathode SR, active low; anodes active high
  atomic_store(&blm_active, seq_hwcfg_blm.enabled);
  if( seq_hwcfg_blm.enabled ) {
    blm_config_t config = BLM_ConfigGet();
    int cathodes = dout_sr(config.dout_cathodes_sr1);
    if( cathodes < 0 )
      cathodes = dout_sr(config.dout_cathodes_sr2);
    if( cathodes >= 0 ) {
      u8 sel = (u8)cathodes ^ config.cathodes_inv_mask;
      for(int row=0; row<4; ++row)
        if( !(sel & (1 << row)) ) {
          int l1 = dout_sr(config.dout_l1_sr), r1 = dout_sr(config.dout_r1_sr);
          int l2 = dout_sr(config.dout_l2_sr), r2 = dout_sr(config.dout_r2_sr);
          atomic_store(&blm_led[0][row], (u16)((l1 < 0 ? 0 : l1) | ((r1 < 0 ? 0 : r1) << 8)));
          atomic_store(&blm_led[1][row], (u16)((l2 < 0 ? 0 : l2) | ((r2 < 0 ? 0 : r2) << 8)));
        }
    }
  }

  // BPM display (see APP_SRIO_ServicePrepare()): mode 1 = common cathode
  // (selected common pin = 0), mode 2 = common anode (selected pin = 1,
  // segments inverted). The firmware cycles through 7 slots, digits 0..3.
  u8 bpm_mode = seq_hwcfg_bpm_digits.enabled;
  atomic_store(&bpm_display_active, bpm_mode != 0);
  if( bpm_mode ) {
    const u16 commons[4] = { seq_hwcfg_bpm_digits.common1_pin, seq_hwcfg_bpm_digits.common2_pin,
                             seq_hwcfg_bpm_digits.common3_pin, seq_hwcfg_bpm_digits.common4_pin };
    int seg = dout_sr(seq_hwcfg_bpm_digits.segments_sr);
    int selected = -1, num_selected = 0;
    for(int d=0; d<4; ++d) {
      int v = dout_sr(commons[d]/8 + 1);
      if( v >= 0 && ((v >> (commons[d] & 7)) & 1) == (bpm_mode == 2) ) {
        selected = d;
        ++num_selected;
      }
    }
    if( seg >= 0 && num_selected == 1 )
      atomic_store(&bpm_digits[selected], (u8)(seg ^ ((bpm_mode == 2) ? 0xff : 0x00)));
  }

  // TPD (see SEQ_TPD_LED_Update()): mode 1 = row select active low,
  // mode 2 = row select active high + inverted patterns, mode 3 = row select active high
  u8 mode = seq_hwcfg_tpd.enabled;
  atomic_store(&tpd_active, mode != 0);
  if( mode ) {
    u8 inv_row = (mode == 1) ? 0x00 : 0xff;
    u8 inv_pat = (mode == 2) ? 0xff : 0x00;
    for(int half=0; half<2; ++half) {
      int sel = dout_sr(seq_hwcfg_tpd.columns_sr[half]);
      if( sel < 0 )
        sel = dout_sr(seq_hwcfg_tpd.columns_sr[0]); // one select SR for both halves
      if( sel < 0 )
        continue;
      // the firmware writes bit-reversed values: bit 0 of the pattern = left LED
      u8 rows = mios32_dout_reverse_tab[sel] ^ inv_row;
      int g = dout_sr(seq_hwcfg_tpd.rows_sr_green[half]);
      int r = dout_sr(seq_hwcfg_tpd.rows_sr_red[half]);
      u8 green = (g < 0) ? 0 : (mios32_dout_reverse_tab[g] ^ inv_pat);
      u8 red   = (r < 0) ? 0 : (mios32_dout_reverse_tab[r] ^ inv_pat);
      for(int row=0; row<8; ++row)
        if( !(rows & (1 << row)) ) {
          u16 mask = 0xff << (8*half);
          atomic_store(&tpd_led[0][row], (atomic_load(&tpd_led[0][row]) & ~mask) | (u16)(green << (8*half)));
          atomic_store(&tpd_led[1][row], (atomic_load(&tpd_led[1][row]) & ~mask) | (u16)(red << (8*half)));
        }
    }
  }
}


/////////////////////////////////////////////////////////////////////////////
// Access for the panel and the self-test (any thread)
/////////////////////////////////////////////////////////////////////////////

int EMU_MATRIX_BLMActive(void) { return atomic_load(&blm_active); }
int EMU_MATRIX_BPMDisplayActive(void) { return atomic_load(&bpm_display_active); }
int EMU_MATRIX_BPMEncoderVisible(void) { return atomic_load(&bpm_encoder_visible); }

// segments of digit 0..3 from the left (= hundreds, tens, ones + dot, tenths)
u8 EMU_MATRIX_BPMDigitGet(int digit)
{
  if( digit < 0 || digit >= 4 )
    return 0;
  return atomic_load(&bpm_digits[3 - digit]);
}
int EMU_MATRIX_TPDActive(void) { return atomic_load(&tpd_active); }

void EMU_MATRIX_BLMButtonSet(int row, int col, int pressed)
{
  if( row < 0 || row >= 4 || col < 0 || col >= 16 )
    return;
  if( pressed )
    atomic_fetch_or(&blm_buttons[row], (u16)(1 << col));
  else
    atomic_fetch_and(&blm_buttons[row], (u16)~(1 << col));
}

// returns bit 0 = green, bit 1 = red
int EMU_MATRIX_BLMLedGet(int row, int col)
{
  if( row < 0 || row >= 4 || col < 0 || col >= 16 )
    return 0;
  return ((atomic_load(&blm_led[0][row]) >> col) & 1) | (((atomic_load(&blm_led[1][row]) >> col) & 1) << 1);
}

int EMU_MATRIX_TPDLedGet(int row, int col)
{
  if( row < 0 || row >= 8 || col < 0 || col >= 16 )
    return 0;
  return ((atomic_load(&tpd_led[0][row]) >> col) & 1) | (((atomic_load(&tpd_led[1][row]) >> col) & 1) << 1);
}


/////////////////////////////////////////////////////////////////////////////
// BLM8X8 access for the panel (via emu_input.c) and the self-test (any thread)
/////////////////////////////////////////////////////////////////////////////

// matrix pin (256..) -> matrix, row, column; -1 if not a matrix pin
static int m8_pin(u32 pin, int *blm, int *row, int *col)
{
  if( pin < 256 || pin >= 256 + 64*SEQ_BLM8X8_NUM )
    return -1;
  pin -= 256;
  *blm = pin / 64;
  *row = (pin % 64) / 8;
  *col = pin % 8;
  return 0;
}

// is the matrix of this button pin wired (row select + DIN inside the scanned chain)?
int EMU_MATRIX_Blm8x8ButtonAvailable(u32 pin)
{
  int blm, row, col;
  if( m8_pin(pin, &blm, &row, &col) < 0 || !seq_hwcfg_blm8x8.enabled )
    return 0;
  if( !(m8_din_mask(blm) & (1 << col)) )
    return 0; // not a matrix input
  seq_blm8x8_config_t config = SEQ_BLM8X8_ConfigGet(blm);
  u8 num_sr = MIOS32_SRIO_ScanNumGet();
  return config.rowsel_dout_sr && config.rowsel_dout_sr <= num_sr &&
         config.button_din_sr && config.button_din_sr <= num_sr;
}

s32 EMU_MATRIX_Blm8x8ButtonSet(u32 pin, int pressed)
{
  int blm, row, col;
  if( m8_pin(pin, &blm, &row, &col) < 0 || !EMU_MATRIX_Blm8x8ButtonAvailable(pin) )
    return -1;
  if( pressed )
    atomic_fetch_or(&m8_buttons[blm][row], (u8)(1 << col));
  else
    atomic_fetch_and(&m8_buttons[blm][row], (u8)~(1 << col));
  return 0;
}

// -1: no LED (matrix not wired), 0: off, 1: on
int EMU_MATRIX_Blm8x8LedGet(u32 pin)
{
  int blm, row, col;
  if( m8_pin(pin, &blm, &row, &col) < 0 || !seq_hwcfg_blm8x8.enabled )
    return -1;
  seq_blm8x8_config_t config = SEQ_BLM8X8_ConfigGet(blm);
  u8 num_sr = MIOS32_SRIO_ScanNumGet();
  if( !config.rowsel_dout_sr || config.rowsel_dout_sr > num_sr ||
      !config.led_dout_sr || config.led_dout_sr > num_sr )
    return -1;
  return (atomic_load(&m8_led[blm][row]) >> col) & 1;
}

// dual colour LED on a matrix: led1 = pin of the 1st colour, led2 = 2nd colour
static int m8_dual_led_get(int led1, int led2, int *colour1, int *colour2)
{
  int v1 = EMU_MATRIX_Blm8x8LedGet(led1);
  int v2 = EMU_MATRIX_Blm8x8LedGet(led2);
  if( v1 < 0 || v2 < 0 )
    return -1;
  *colour1 = v1;
  *colour2 = v2;
  return 0;
}

// BLM8X8_DOUT_GP_MAPPING 3 (Antilog, MIDIphy): LED k of a row of 16 is on
// matrix A (1..8) or B (9..16), in row first_row (1..4 of the 8) or
// first_row+4 (5..8); 1st colour on D(2*n+1), 2nd colour on D(2*n)
static int m3_dual_led_get(int first_row, int k, int *colour1, int *colour2)
{
  int blm = k / 8;
  int row = first_row + (((k % 8) >= 4) ? 4 : 0);
  int base = 256 + 64*blm + 8*row + 2*(k % 4);
  return m8_dual_led_get(base + 1, base, colour1, colour2);
}

// GP LEDs on a matrix (see SEQ_UI_LED_Handler_Periodic()):
// BLM8X8_DOUT_GP_MAPPING 1 (Wilba's front panel) or 3 (Antilog, MIDIphy).
// Returns -1 if the GP LEDs aren't on a matrix, otherwise 1st colour (green)
// in *colour1, 2nd (red) in *colour2
int EMU_MATRIX_GPLedGet(int gp, int *colour1, int *colour2)
{
  static const u8 gp_row[8] = { 4, 5, 6, 7, 3, 2, 1, 0 }; // mapping 1: GP pair -> row
  if( gp < 0 || gp >= 16 || !seq_hwcfg_blm8x8.enabled )
    return -1;
  switch( seq_hwcfg_blm8x8.dout_gp_mapping ) {
  case 1: {
    int led1 = 256 + 8*gp_row[gp/2] + ((gp & 1) ? 5 : 7);
    return m8_dual_led_get(led1, led1 - 1, colour1, colour2);
  }
  case 3:
    return m3_dual_led_get(1, gp, colour1, colour2); // rows 2 and 6
  }
  return -1;
}

// LEDs of the 16 selection buttons (DIRECT_TRACK1..16) with
// BLM8X8_DOUT_GP_MAPPING 3: like the GP LEDs, one row further
// (rows 3 and 7). Returns -1 if there are no selection LEDs.
int EMU_MATRIX_SelLedGet(int sel, int *colour1, int *colour2)
{
  if( sel < 0 || sel >= 16 || !seq_hwcfg_blm8x8.enabled || seq_hwcfg_blm8x8.dout_gp_mapping != 3 )
    return -1;
  return m3_dual_led_get(2, sel, colour1, colour2);
}
