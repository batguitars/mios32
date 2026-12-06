// $Id$
/*
 * Linux emulation: CV/gate monitor (--cv)
 *
 * The firmware's AOUT module runs as on the hardware (modules/aout/aout.c,
 * core/seq_cv.c), only the SPI transfers to the DACs go nowhere. This file
 * provides the values for the panel's CV section:
 *
 *  - CV: AOUT_PinGet() = channel value after the slew rate, before
 *    calibration and inversion (which only correct for the DAC hardware):
 *    0x0c << 9 = 1 V (see caliValue() in aout.c), i.e. value / 6144 V
 *  - gates: AOUT_DigitalPinsGet() (with gate inversion, undone here), one
 *    per CV channel; also forwarded to the gate SRs and J5 by seq_cv.c
 *  - clock outputs: the clock SR (CLK_SR in MBSEQ_HW.V4); the DIN sync clock
 *    of the hardware (J5C.A8/J10) is the same signal as clock output 1.
 *    Start/stop (J5C.A9/J10, only with J5_ENABLED): SEQ_BPM_IsRunning(),
 *    like seq_cv.c (which has no J5/J10 output in the emulation)
 *
 * Gates and clocks are sampled with each SRIO scan (1 mS) and stretched to
 * at least STRETCH_MS, otherwise clock pulses of a few mS couldn't be seen
 * at 30 frames per second (so a clock faster than that, e.g. 24 ppqn, keeps
 * its LED lit). The rate of each clock output is measured from the time
 * between its pulses: EMU_CV_ClockRateGet() = pulses per quarter note.
 */

#include <mios32.h>
#include <aout.h>

#include "seq_bpm.h"
#include "seq_cv.h"
#include "seq_hwcfg.h"

#include "emu.h"

#define STRETCH_MS 50

static u32 scan_ctr;                          // mS (one SRIO scan per mS)
static u32 gates_now;                         // logical gates of the last scan
static u32 clocks_now;                        // bit 0..7: clock SR, 8: start/stop
static u32 gate_last_on[32];                  // scan_ctr + 1 when last seen on (0: never)
static u32 clock_last_on[EMU_CV_NUM_CLOCKS];
static u32 clock_last_edge[8];                // scan_ctr at the last rising edge
static u32 clock_interval16[8];               // average time between edges, 1/16 mS
static u32 bpm_x100;                          // tempo sampled with the scan (for the panel thread)
// CV values and configuration sampled with the scan: the panel thread only
// reads these copies, never the firmware's variables
static u16 cv_value[32];
static u8 cv_curve[32];
static u8 cv_num;

// called after each SRIO scan (RT thread)
void EMU_CV_Scan(void)
{
  u32 t = __atomic_add_fetch(&scan_ctr, 1, __ATOMIC_RELAXED);

  u32 gates = AOUT_DigitalPinsGet() ^ SEQ_CV_GateInversionAllGet();
  u32 clocks = 0;
  if( seq_hwcfg_clk_sr && seq_hwcfg_clk_sr <= MIOS32_SRIO_NUM_SR ) {
    s32 v = MIOS32_DOUT_SRGet(seq_hwcfg_clk_sr - 1);
    if( v > 0 )
      clocks = (u32)v & 0xff;
  }
  if( SEQ_BPM_IsRunning() )
    clocks |= 1 << 8;
  __atomic_store_n(&bpm_x100, (u32)(SEQ_BPM_EffectiveGet() * 100.0f + 0.5f), __ATOMIC_RELAXED);

  int n = SEQ_CV_NumChnGet();
  if( n > 32 )
    n = 32;
  __atomic_store_n(&cv_num, (u8)n, __ATOMIC_RELAXED);
  for(int i=0; i<n; ++i) {
    s32 v = AOUT_PinGet((u8)i);
    __atomic_store_n(&cv_value[i], (u16)(v < 0 ? 0 : v), __ATOMIC_RELAXED);
    __atomic_store_n(&cv_curve[i], SEQ_CV_CurveGet((u8)i), __ATOMIC_RELAXED);
  }

  for(int i=0; i<32; ++i)
    if( gates & (1u << i) )
      __atomic_store_n(&gate_last_on[i], t, __ATOMIC_RELAXED);
  for(int i=0; i<EMU_CV_NUM_CLOCKS; ++i)
    if( clocks & (1u << i) )
      __atomic_store_n(&clock_last_on[i], t, __ATOMIC_RELAXED);

  // rate of the clock outputs (only this thread writes these)
  u32 rising = clocks & ~__atomic_load_n(&clocks_now, __ATOMIC_RELAXED);
  for(int i=0; i<8; ++i)
    if( rising & (1u << i) ) {
      u32 last = __atomic_load_n(&clock_last_edge[i], __ATOMIC_RELAXED);
      u32 avg = __atomic_load_n(&clock_interval16[i], __ATOMIC_RELAXED);
      u32 interval16 = (t - last) * 16;
      if( !last || !avg || interval16 > 2*avg || 2*interval16 < avg )
        avg = interval16; // first pulse, or the rate has changed
      else
        avg = (avg * 7 + interval16) / 8;
      __atomic_store_n(&clock_interval16[i], last ? avg : 0, __ATOMIC_RELAXED);
      __atomic_store_n(&clock_last_edge[i], t, __ATOMIC_RELAXED);
    }

  __atomic_store_n(&gates_now, gates, __ATOMIC_RELAXED);
  __atomic_store_n(&clocks_now, clocks, __ATOMIC_RELAXED);
}

static int stretched(u32 now_bits, int bit, const u32 *last_on)
{
  if( now_bits & (1u << bit) )
    return 1;
  u32 last = __atomic_load_n(&last_on[bit], __ATOMIC_RELAXED);
  u32 t = __atomic_load_n(&scan_ctr, __ATOMIC_RELAXED);
  return last && (u32)(t - last) < STRETCH_MS;
}

// number of CV channels of the configured AOUT interface (0: none)
int EMU_CV_NumChannels(void)
{
  return __atomic_load_n(&cv_num, __ATOMIC_RELAXED);
}

// raw 16 bit value (for the note number: value >> 9 with V/Oct)
int EMU_CV_ValueGet(int cv)
{
  if( cv < 0 || cv >= 32 )
    return 0;
  return __atomic_load_n(&cv_value[cv], __ATOMIC_RELAXED);
}

// nominal output voltage of a CV channel (0..10.67 V)
float EMU_CV_VoltageGet(int cv)
{
  return (float)EMU_CV_ValueGet(cv) / 6144.0f;
}

// 0: V/Oct, 1: Hz/V, bit 1: inverted (SEQ_CV_CurveGet())
int EMU_CV_CurveGet(int cv)
{
  if( cv < 0 || cv >= 32 )
    return 0;
  return __atomic_load_n(&cv_curve[cv], __ATOMIC_RELAXED);
}

// gate of a CV channel (stretched to >= STRETCH_MS)
int EMU_CV_GateGet(int gate)
{
  if( gate < 0 || gate >= 32 )
    return 0;
  return stretched(__atomic_load_n(&gates_now, __ATOMIC_RELAXED), gate, gate_last_on);
}

// clock output 0..7 (clock SR), 8: start/stop;
// -1 if not connected (no CLK_SR, J5 disabled)
int EMU_CV_ClockGet(int clk)
{
  if( clk < 0 || clk >= EMU_CV_NUM_CLOCKS )
    return -1;
  if( clk < 8 ? !seq_hwcfg_clk_sr : !seq_hwcfg_j5_enabled )
    return -1;
  return stretched(__atomic_load_n(&clocks_now, __ATOMIC_RELAXED), clk, clock_last_on);
}

// measured rate of clock output 0..7 in pulses per quarter note (rounded),
// 0 if it doesn't pulse (or the sequencer doesn't run)
int EMU_CV_ClockRateGet(int clk)
{
  if( clk < 0 || clk >= 8 || !(__atomic_load_n(&clocks_now, __ATOMIC_RELAXED) & (1 << 8)) )
    return 0; // the sequencer doesn't run (sampled by EMU_CV_Scan())
  u32 t = __atomic_load_n(&scan_ctr, __ATOMIC_RELAXED);
  u32 last = __atomic_load_n(&clock_last_edge[clk], __ATOMIC_RELAXED);
  u32 avg16 = __atomic_load_n(&clock_interval16[clk], __ATOMIC_RELAXED);
  float bpm = (float)__atomic_load_n(&bpm_x100, __ATOMIC_RELAXED) / 100.0f;
  if( !last || !avg16 || bpm <= 0.0f || (t - last) * 16 > 2*avg16 + 16*100 )
    return 0; // no pulse for longer than twice the interval
  return (int)(60000.0f * 16.0f / (bpm * (float)avg16) + 0.5f);
}
