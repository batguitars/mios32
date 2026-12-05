// $Id$
/*
 * Linux emulation: replacements for FreeRTOS primitives, MIOS32_IRQ and the
 * mutexes declared in core/tasks.h
 *
 * Unlike the MacOS emulation, portENTER_CRITICAL()/portEXIT_CRITICAL() are not
 * empty: they share one recursive mutex with MIOS32_IRQ_Disable()/Enable(),
 * since on the target both prevent the sequencer tasks from preempting each
 * other, and the emulation runs those tasks in real threads.
 *
 * Lock order: an outermost portENTER_CRITICAL() takes the MIDI OUT mutex
 * before the IRQ mutex. SEQ_TASK_MIDI holds MIDI OUT and then disables IRQs
 * (SEQ_BPM_ChkReq*()), while SEQ_PATTERN_Handler() sends MIDI from within its
 * critical section (mixer map coupling, debug messages): with the opposite
 * order both threads would wait for each other forever. On the target a
 * lower priority task only runs while the MIDI task waits, so MIDI OUT is
 * always free there - waiting for it here gives the same situation.
 * MIOS32_IRQ_Disable() doesn't do this: the timer/SRIO "interrupts" use it
 * and must not wait for the MIDI task.
 */

#include <dlfcn.h> // dladdr(): -D_GNU_SOURCE in the Makefile (the prelude includes system headers first)
#include <stdio.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>

#include <mios32.h>
#include "tasks.h"

static pthread_mutex_t irq_mutex;
static pthread_mutex_t sdcard_mutex;
static pthread_mutex_t midiin_mutex;
static pthread_mutex_t midiout_mutex;
static pthread_mutex_t lcd_mutex;

// Diagnostics (EMU_LOCK_DEBUG=1): reports locks which are held for more
// than 20 mS, with the code address of the outermost lock call
// (resolve with: addr2line -f -e build/mbseq_emu <offset>)
typedef struct {
  const char *name;
  int depth;          // only modified by the owner
  void *caller;
  struct timespec t0;
} lock_info_t;

// per thread: IRQ mutex nesting, and for each nested critical section
// whether it took the MIDI OUT mutex (bit 0 = innermost)
static __thread int irq_depth;
static __thread unsigned long long crit_took_midiout;

static lock_info_t irq_info = { "IRQ/critical" }, sdcard_info = { "SD Card" },
  midiin_info = { "MIDI IN" }, midiout_info = { "MIDI OUT" }, lcd_info = { "LCD" };
static int lock_debug = -1;

static void report(const char *what, lock_info_t *li, long us, void *caller)
{
  Dl_info dl;
  unsigned long off = (unsigned long)caller;
  if( dladdr(caller, &dl) && dl.dli_fbase )
    off -= (unsigned long)dl.dli_fbase;
  fprintf(stderr, "[EMU_LOCK_DEBUG] %s lock %s %ld mS, at offset 0x%lx\n", li->name, what, us / 1000, off);
}

static inline void lock_dbg(pthread_mutex_t *m, lock_info_t *li, void *caller)
{
  if( lock_debug ) {
    struct timespec w0, w1;
    clock_gettime(CLOCK_MONOTONIC, &w0);
    pthread_mutex_lock(m);
    clock_gettime(CLOCK_MONOTONIC, &w1);
    long us = (w1.tv_sec - w0.tv_sec) * 1000000L + (w1.tv_nsec - w0.tv_nsec) / 1000;
    if( us > 20000 )
      report("waited for", li, us, caller);
  } else {
    pthread_mutex_lock(m);
  }
  if( lock_debug && li->depth++ == 0 ) {
    li->caller = caller;
    clock_gettime(CLOCK_MONOTONIC, &li->t0);
  }
}

static inline void unlock_dbg(pthread_mutex_t *m, lock_info_t *li)
{
  if( lock_debug && --li->depth == 0 ) {
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long us = (t1.tv_sec - li->t0.tv_sec) * 1000000L + (t1.tv_nsec - li->t0.tv_nsec) / 1000;
    if( us > 20000 )
      report("held", li, us, li->caller);
  }
  pthread_mutex_unlock(m);
}

#define LOCK(m, li)   lock_dbg(&m, &li, __builtin_return_address(0))
#define UNLOCK(m, li) unlock_dbg(&m, &li)

// all mutexes are recursive (like the FreeRTOS recursive semaphores and the
// NSRecursiveLock of the MacOS emulation); initialised before main()
__attribute__((constructor))
static void EMU_RTOS_Init(void)
{
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  // the RT thread takes the IRQ and MIDI OUT mutexes too: avoid priority inversion
  pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
  pthread_mutex_init(&irq_mutex, &attr);
  pthread_mutex_init(&sdcard_mutex, &attr);
  pthread_mutex_init(&midiin_mutex, &attr);
  pthread_mutex_init(&midiout_mutex, &attr);
  pthread_mutex_init(&lcd_mutex, &attr);
  pthread_mutexattr_destroy(&attr);

  const char *dbg = getenv("EMU_LOCK_DEBUG");
  lock_debug = dbg && dbg[0] && dbg[0] != '0';
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_IRQ
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_IRQ_Disable(void)
{
  LOCK(irq_mutex, irq_info);
  ++irq_depth;
  return 0;
}

s32 MIOS32_IRQ_Enable(void)
{
  --irq_depth;
  UNLOCK(irq_mutex, irq_info);
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// FreeRTOS
/////////////////////////////////////////////////////////////////////////////
void *pvPortMalloc(size_t xWantedSize)
{
  return malloc(xWantedSize);
}

void vPortFree(void *pv)
{
  free(pv);
}

void portENTER_CRITICAL(void)
{
  // lock order MIDI OUT -> IRQ (see top of file); not if IRQs are already
  // disabled by this thread, since that would reverse the order
  int take_midiout = (irq_depth == 0);
  if( take_midiout )
    LOCK(midiout_mutex, midiout_info);
  LOCK(irq_mutex, irq_info);
  ++irq_depth;
  crit_took_midiout = (crit_took_midiout << 1) | (unsigned)take_midiout;
}

void portEXIT_CRITICAL(void)
{
  int took_midiout = crit_took_midiout & 1;
  crit_took_midiout >>= 1;
  --irq_depth;
  UNLOCK(irq_mutex, irq_info);
  if( took_midiout )
    UNLOCK(midiout_mutex, midiout_info);
}

void taskYIELD(void)
{
  sched_yield();
}


/////////////////////////////////////////////////////////////////////////////
// Mutexes of core/tasks.h
/////////////////////////////////////////////////////////////////////////////
void TASKS_SDCardSemaphoreTake(void) { LOCK(sdcard_mutex, sdcard_info); }
void TASKS_SDCardSemaphoreGive(void) { UNLOCK(sdcard_mutex, sdcard_info); }

void TASKS_MIDIINSemaphoreTake(void) { LOCK(midiin_mutex, midiin_info); }
void TASKS_MIDIINSemaphoreGive(void) { UNLOCK(midiin_mutex, midiin_info); }

void TASKS_MIDIOUTSemaphoreTake(void) { LOCK(midiout_mutex, midiout_info); }
void TASKS_MIDIOUTSemaphoreGive(void) { UNLOCK(midiout_mutex, midiout_info); }

void TASKS_LCDSemaphoreTake(void) { LOCK(lcd_mutex, lcd_info); }
void TASKS_LCDSemaphoreGive(void) { UNLOCK(lcd_mutex, lcd_info); }

// used by BLM_SCALAR_MASTER (see mios32_config.h)
void TASKS_MUTEX_MIDIOUT_Take(void)   { TASKS_MIDIOUTSemaphoreTake(); }
void TASKS_MUTEX_MIDIOUT_Give(void)   { TASKS_MIDIOUTSemaphoreGive(); }
