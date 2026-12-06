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
 * The RT task mutex models the priorities of the target, where the MIDI
 * task (prio +4, emu_tasks.c: EMU_TickRT()) preempts the other tasks:
 *  - the RT thread holds it while it runs a tick, and releases it while it
 *    waits for one of the mutexes below (on the target, lower priority
 *    tasks run while the MIDI task waits)
 *  - an outermost portENTER_CRITICAL() takes it before the IRQ mutex: no
 *    critical section runs in parallel to the RT tick (on the target the
 *    MIDI task doesn't run during a critical section). Without this, the
 *    RT thread could hold MIDI OUT and wait for the IRQ mutex
 *    (SEQ_BPM_ChkReq*()) while a critical section waits for MIDI OUT
 *    (SEQ_PATTERN_Load() sends program changes).
 *  - other threads take a mutex only at a moment when the RT tick doesn't
 *    run (on the target a lower priority task can't take one while the MIDI
 *    task runs). Otherwise SEQ_PATTERN_Handler() could take the SD Card
 *    mutex during the tick and then wait for the critical section, while
 *    the MIDI file player (SEQ_MIDPLY_Tick(), MIDI OUT taken) waits for the
 *    SD Card mutex: SEQ_PATTERN_Load() would then wait for MIDI OUT within
 *    the critical section forever. On the target this needs the MIDI task to
 *    start exactly between MUTEX_SDCARD_TAKE and portENTER_CRITICAL() in
 *    SEQ_PATTERN_Handler(); the emulation keeps that window as small.
 * Earlier versions took the MIDI OUT mutex in portENTER_CRITICAL(), which
 * deadlocked with the MIDI file player (SD Card -> MIDI OUT in the 1 mS
 * task, MIDI OUT -> SD Card in the RT thread).
 * MIOS32_IRQ_Disable() doesn't take the RT task mutex: the "interrupt-like"
 * users (SRIO scan in the RT thread, MIDI receive and panel threads) must not
 * wait for the MIDI task. The timer callbacks don't use the IRQ mutex at all
 * (see below).
 *
 * Interrupts above the RTOS priority (the BPM timer, MIOS32_IRQ_PRIO_HIGHEST):
 * on the target portENTER_CRITICAL() only raises BASEPRI to
 * configMAX_SYSCALL_INTERRUPT_PRIORITY, while MIOS32_IRQ_Disable() sets
 * PRIMASK (all interrupts). So the timer interrupt runs during critical
 * sections (e.g. while SEQ_PATTERN_Handler() loads patterns from the SD
 * Card), but not while a task has disabled the IRQs. Here the timer
 * callbacks run in "ISR context" (EMU_RTOS_ISRBegin()/End()) and only take
 * the PRIMASK mutex, which tasks take within MIOS32_IRQ_Disable() (lock order
 * IRQ -> PRIMASK; the timer callbacks take nothing else).
 */

#include <dlfcn.h> // dladdr(): -D_GNU_SOURCE in the Makefile (the prelude includes system headers first)
#include <stdio.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>

#include <mios32.h>
#include "tasks.h"
#include "emu.h"

static pthread_mutex_t irq_mutex;
static pthread_mutex_t sdcard_mutex;
static pthread_mutex_t midiin_mutex;
static pthread_mutex_t midiout_mutex;
static pthread_mutex_t lcd_mutex;
static pthread_mutex_t rt_task_mutex; // see above
static pthread_mutex_t primask_mutex; // see above

// Diagnostics (EMU_LOCK_DEBUG=1): reports locks which are held for more
// than 20 mS, with the code address of the outermost lock call
// (resolve with: addr2line -f -e build/mbseq_emu <offset>)
typedef struct {
  const char *name;
  int depth;          // only modified by the owner
  void *caller;
  struct timespec t0;
} lock_info_t;

// per thread: IRQ mutex nesting, whether the outermost critical section
// took the RT task mutex, and how often the thread holds the RT task mutex
static __thread int irq_depth;
static __thread int crit_took_rt_task;
static __thread int rt_task_depth;
// per thread: runs an "interrupt" above the RTOS priority (see above)
static __thread int isr_context;
// per thread nesting of the task mutexes (for recursive takes)
static __thread int sdcard_depth, midiin_depth, midiout_depth, lcd_depth;

static lock_info_t irq_info = { "IRQ/critical" }, sdcard_info = { "SD Card" },
  midiin_info = { "MIDI IN" }, midiout_info = { "MIDI OUT" }, lcd_info = { "LCD" },
  rt_task_info = { "RT task" }, primask_info = { "PRIMASK" };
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
  pthread_mutex_init(&rt_task_mutex, &attr);
  pthread_mutex_init(&primask_mutex, &attr);
  pthread_mutexattr_destroy(&attr);

  const char *dbg = getenv("EMU_LOCK_DEBUG");
  lock_debug = dbg && dbg[0] && dbg[0] != '0';
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_IRQ
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_IRQ_Disable(void)
{
  if( !isr_context ) {
    LOCK(irq_mutex, irq_info);
    ++irq_depth;
  }
  LOCK(primask_mutex, primask_info);
  return 0;
}

s32 MIOS32_IRQ_Enable(void)
{
  UNLOCK(primask_mutex, primask_info);
  if( !isr_context ) {
    --irq_depth;
    UNLOCK(irq_mutex, irq_info);
  }
  return 0;
}

// interrupt above the RTOS priority (see top of file): waits only for tasks
// which have disabled the IRQs, not for critical sections
void EMU_RTOS_ISRBegin(void)
{
  ++isr_context;
  LOCK(primask_mutex, primask_info);
}

void EMU_RTOS_ISREnd(void)
{
  UNLOCK(primask_mutex, primask_info);
  --isr_context;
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

/////////////////////////////////////////////////////////////////////////////
// RT task mutex (see top of file)
/////////////////////////////////////////////////////////////////////////////
void EMU_RTOS_RTTaskBegin(void)
{
  LOCK(rt_task_mutex, rt_task_info);
  ++rt_task_depth;
}

void EMU_RTOS_RTTaskEnd(void)
{
  --rt_task_depth;
  UNLOCK(rt_task_mutex, rt_task_info);
}

void portENTER_CRITICAL(void)
{
  // lock order RT task -> IRQ; only the outermost level (if IRQs are already
  // disabled by this thread, waiting for the RT task would reverse the order)
  int take_rt_task = (irq_depth == 0);
  if( take_rt_task ) {
    LOCK(rt_task_mutex, rt_task_info);
    ++rt_task_depth;
  }
  LOCK(irq_mutex, irq_info);
  if( irq_depth++ == 0 )
    crit_took_rt_task = take_rt_task;
}

void portEXIT_CRITICAL(void)
{
  int release_rt_task = (--irq_depth == 0) && crit_took_rt_task;
  if( irq_depth == 0 )
    crit_took_rt_task = 0;
  UNLOCK(irq_mutex, irq_info);
  if( release_rt_task ) {
    --rt_task_depth;
    UNLOCK(rt_task_mutex, rt_task_info);
  }
}

void taskYIELD(void)
{
  sched_yield();
}


/////////////////////////////////////////////////////////////////////////////
// Mutexes of core/tasks.h
/////////////////////////////////////////////////////////////////////////////
// Takes a task mutex like a task of the given priority would on the target
// (see top of file). Never blocks on one mutex while holding the other, so
// these waits can't deadlock with each other.
static void task_mutex_take(pthread_mutex_t *m, lock_info_t *li, int *depth, void *caller)
{
  if( *depth > 0 || irq_depth > 0 ) {
    // recursive take, or within a critical section / with IRQs disabled:
    // there the target can't switch tasks either
    lock_dbg(m, li, caller);
  } else if( rt_task_depth > 0 ) {
    // RT thread (critical sections have irq_depth > 0): if the mutex isn't
    // free, let the other threads run while waiting for it
    if( pthread_mutex_trylock(m) == 0 ) {
      lock_dbg(m, li, caller); // recursive: no wait (for the lock diagnostics)
      pthread_mutex_unlock(m); // drop the count of the trylock
    } else {
      int n = rt_task_depth;
      for(int i=0; i<n; ++i)
        UNLOCK(rt_task_mutex, rt_task_info);
      rt_task_depth = 0;
      for(;;) {
        lock_dbg(m, li, caller);
        if( pthread_mutex_trylock(&rt_task_mutex) == 0 )
          break; // both taken
        // a critical section of another thread runs: wait for its end
        // without holding m (it may take m)
        unlock_dbg(m, li);
        pthread_mutex_lock(&rt_task_mutex);
        pthread_mutex_unlock(&rt_task_mutex);
      }
      // hold the RT task mutex n times again (recursive: no wait), then drop
      // the extra count of the trylock
      for(int i=0; i<n; ++i)
        LOCK(rt_task_mutex, rt_task_info);
      pthread_mutex_unlock(&rt_task_mutex);
      rt_task_depth = n;
    }
  } else {
    // other threads: take it at a moment when the RT tick doesn't run
    for(;;) {
      lock_dbg(m, li, caller);
      if( pthread_mutex_trylock(&rt_task_mutex) == 0 ) {
        pthread_mutex_unlock(&rt_task_mutex);
        break;
      }
      unlock_dbg(m, li);
      pthread_mutex_lock(&rt_task_mutex); // wait for the end of the tick
      pthread_mutex_unlock(&rt_task_mutex);
    }
  }
  ++*depth;
}

static void task_mutex_give(pthread_mutex_t *m, lock_info_t *li, int *depth)
{
  --*depth;
  unlock_dbg(m, li);
}

#define TASK_TAKE(name) task_mutex_take(&name##_mutex, &name##_info, &name##_depth, __builtin_return_address(0))
#define TASK_GIVE(name) task_mutex_give(&name##_mutex, &name##_info, &name##_depth)

void TASKS_SDCardSemaphoreTake(void) { TASK_TAKE(sdcard); }
void TASKS_SDCardSemaphoreGive(void) { TASK_GIVE(sdcard); }

// MUTEX_*_TRYTAKE(): 1 if taken without waiting, 0 if busy. Like
// task_mutex_take(): another thread can't take it while the RT tick runs
// (on the target a lower priority task doesn't run then)
static int task_mutex_trytake(pthread_mutex_t *m, lock_info_t *li, int *depth, void *caller)
{
  if( pthread_mutex_trylock(m) != 0 )
    return 0;
  if( *depth == 0 && irq_depth == 0 && rt_task_depth == 0 ) {
    if( pthread_mutex_trylock(&rt_task_mutex) != 0 ) {
      pthread_mutex_unlock(m);
      return 0; // the RT tick runs
    }
    pthread_mutex_unlock(&rt_task_mutex);
  }
  lock_dbg(m, li, caller); // recursive: no wait (for the lock diagnostics)
  pthread_mutex_unlock(m); // drop the count of the trylock
  ++*depth;
  return 1;
}

int TASKS_SDCardSemaphoreTryTake(void)
{
  return task_mutex_trytake(&sdcard_mutex, &sdcard_info, &sdcard_depth, __builtin_return_address(0));
}

void TASKS_MIDIINSemaphoreTake(void) { TASK_TAKE(midiin); }
void TASKS_MIDIINSemaphoreGive(void) { TASK_GIVE(midiin); }

void TASKS_MIDIOUTSemaphoreTake(void) { TASK_TAKE(midiout); }
void TASKS_MIDIOUTSemaphoreGive(void) { TASK_GIVE(midiout); }
int TASKS_MIDIOUTSemaphoreTryTake(void)
{
  return task_mutex_trytake(&midiout_mutex, &midiout_info, &midiout_depth, __builtin_return_address(0));
}

void TASKS_LCDSemaphoreTake(void) { TASK_TAKE(lcd); }
void TASKS_LCDSemaphoreGive(void) { TASK_GIVE(lcd); }

// used by BLM_SCALAR_MASTER (see mios32_config.h)
void TASKS_MUTEX_MIDIOUT_Take(void)   { TASKS_MIDIOUTSemaphoreTake(); }
void TASKS_MUTEX_MIDIOUT_Give(void)   { TASKS_MIDIOUTSemaphoreGive(); }
