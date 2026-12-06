// $Id$
/*
 * Linux emulation: firmware boot and task scheduling
 *
 * EMU_Boot() follows the init sequence of programming_models/traditional/main.c
 *
 * The FreeRTOS tasks are mapped to threads by their priority on the target
 * (programming_models/traditional/main.c, ../mios32/tasks.c):
 *
 *  RT thread  (SCHED_FIFO if permitted, every 1 mS, absolute deadlines):
 *     tick hook (timestamp, SRIO scan), TASK_MIDI (prio +4)
 *     -> everything which determines the sequencer timing
 *
 *  Hooks and MIDI hooks threads (SCHED_FIFO below the RT thread if
 *  permitted, every 1 mS like vTaskDelayUntil(), after the RT tick):
 *     TASK_Hooks (prio +3): DIN/ENC handlers (buttons, encoders)
 *     TASK_MIDI_Hooks (prio +3): MIDI receive handler
 *     On the target the MIDI task preempts them: a button handler which
 *     saves a pattern (~1500 file accesses) or a program change which loads
 *     a song doesn't stop the sequencer. In the RT thread they did.
 *
 *  Period1mS thread (normal priority, every 1 mS, after the RT tick):
 *     TASK_Period1mS (prio +2): pattern changes, LED/menu handlers.
 *     Like on the target, where the MIDI task runs first after the tick
 *     interrupt, a run starts when the RT thread has finished its tick (at
 *     the latest 2 mS after the previous run, e.g. while the RT thread waits
 *     for the SD Card). Started at the same time as the tick, the pattern
 *     handler could take the SD Card mutex just before the MIDI file player
 *     needs it, and then wait for MIDI OUT in its critical section (see
 *     emu_rtos.c): a deadlock which needs exact timing on the target.
 *     It takes the SD Card mutex every mS (SEQ_PATTERN_Handler), so it
 *     must not run in the RT thread: saving or creating a session holds
 *     the mutex for a second (on the target it has the same priority as
 *     the task which accesses the SD Card).
 *
 *  LowPrio thread (normal priority, 1 mS delay between runs):
 *     TASK_Period1mS_LowPrio (prio +2, incl. SD Card access, LCD),
 *     Period1S, idle hook
 *
 * Period1mS and LowPrio have the same priority on the target: on the
 * single core they are time-sliced, but never run at the same time. Here
 * they take turns via prio2_mutex (one run of each at a time), which avoids
 * races between them that can't happen on the hardware (e.g. the menu
 * handler vs. the LCD handler). The RT thread never takes this mutex.
 *
 * Like vTaskDelayUntil() in main.c, the RT thread catches up after short
 * delays and resynchronises if it is more than 5 mS behind.
 *
 * On the target the RT tasks are never interrupted by the low priority
 * task; here both threads can run in parallel. Shared data is protected by
 * the firmware's own critical sections and mutexes (emu_rtos.c), which are
 * real locks in this emulation.
 *
 * EMU_Tick1mS() runs both parts sequentially (deterministic --selftest).
 */

#include <errno.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <mios32.h>
#include <app.h>
#include "tasks.h"

#include "emu.h"

#define NSEC_PER_MS 1000000L

static atomic_int tasks_running;
static pthread_t rt_thread, period1ms_thread, lowprio_thread, hooks_thread, midi_hooks_thread;
static int hooks_threads_started;
static int rt_thread_is_fifo;

// timing statistics of the RT thread
static atomic_uint stat_ticks;
static atomic_uint stat_late_ticks;    // started more than 1 mS late
static atomic_uint stat_resyncs;       // more than 5 mS late -> resynchronised
static long stat_max_late_us;
static atomic_long stat_interval_max_late_us; // reset by EMU_TasksStatsPrintInterval()

static u16 lowprio_ms_ctr;

// tasks with priority +2 (Period1mS, LowPrio) take turns, see above
static pthread_mutex_t prio2_mutex = PTHREAD_MUTEX_INITIALIZER;

// how late Period1mS runs (waiting for LowPrio or the SD Card mutex is normal)
static long stat_p1ms_max_late_us;

// end of each RT tick, for the Period1mS thread
static pthread_mutex_t rt_done_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rt_done_cond;
static u32 rt_done_ctr;


/////////////////////////////////////////////////////////////////////////////
// Called by APP_Init() to start the application tasks (see ../mios32/tasks.c)
// The threads are started by EMU_TasksStart() after the boot has finished.
/////////////////////////////////////////////////////////////////////////////
s32 TASKS_Init(u32 mode)
{
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// SRIO scan notification (programming_models/traditional/main.c)
/////////////////////////////////////////////////////////////////////////////
static void SRIO_ServiceFinish(void)
{
  MIOS32_ENC_UpdateStates();
  APP_SRIO_ServiceFinish();
}


/////////////////////////////////////////////////////////////////////////////
// Initialisation sequence of programming_models/traditional/main.c
/////////////////////////////////////////////////////////////////////////////
void EMU_Boot(void)
{
  MIOS32_TIMESTAMP_Init(0);
  MIOS32_SRIO_Init(0);
  MIOS32_DIN_Init(0);
  MIOS32_DOUT_Init(0);
  MIOS32_ENC_Init(0);
  MIOS32_MIDI_Init(0);
  MIOS32_OSC_Init(0);

  EMU_LCD_Setup();
  MIOS32_LCD_Init(0);

  APP_Init();
}


// test hook: function executed once in the context of TASK_Hooks (like a
// button handler), see EMU_TasksCallInHooks()
static void (*_Atomic hooks_call)(void);

void EMU_TasksCallInHooks(void (*fn)(void))
{
  atomic_store(&hooks_call, fn);
}

int EMU_TasksHooksCallPending(void)
{
  return atomic_load(&hooks_call) != NULL;
}


/////////////////////////////////////////////////////////////////////////////
// One millisecond of the high priority tasks
/////////////////////////////////////////////////////////////////////////////
// vApplicationTickHook()
static void tick_hook(void)
{
  MIOS32_TIMESTAMP_Inc();
  APP_SRIO_ServicePrepare();
  MIOS32_IRQ_Disable(); // the scan runs in IRQ context on the target
  MIOS32_SRIO_ScanStart(SRIO_ServiceFinish);
  MIOS32_IRQ_Enable();
  EMU_MATRIX_RTHook(); // --blm/--tpd configuration after MBSEQ_HW.V4 (SRIO setup)
}

void EMU_TickRT(void)
{
  // the other threads don't enter critical sections or take the task
  // mutexes while the tick runs (like on the target, see emu_rtos.c)
  EMU_RTOS_RTTaskBegin();
  tick_hook();
  SEQ_TASK_MIDI(); // ../mios32/tasks.c: TASK_MIDI()
  EMU_RTOS_RTTaskEnd();
}


/////////////////////////////////////////////////////////////////////////////
// One run of TASK_Hooks / TASK_MIDI_Hooks (prio +3)
/////////////////////////////////////////////////////////////////////////////
void EMU_TickHooks(void)
{
  MIOS32_DIN_Handler(APP_DIN_NotifyToggle);
  MIOS32_ENC_Handler(APP_ENC_NotifyChange);
  EMU_INPUT_Hook(); // encoders of the emulated control surface
  void (*fn)(void) = atomic_exchange(&hooks_call, NULL);
  if( fn )
    fn();
}

void EMU_TickMIDIHooks(void)
{
  MIOS32_MIDI_Periodic_mS();
  MIOS32_MIDI_Receive_Handler(APP_MIDI_NotifyPackage);
}


/////////////////////////////////////////////////////////////////////////////
// One run of TASK_Period1mS (see the thread mapping above)
/////////////////////////////////////////////////////////////////////////////
// test hook: function executed once in the context of the Period1mS task
// (like a request of the UI), see EMU_TasksCallInUI()
static void (*_Atomic ui_call)(void);

void EMU_TasksCallInUI(void (*fn)(void))
{
  atomic_store(&ui_call, fn);
}

int EMU_TasksUICallPending(void)
{
  return atomic_load(&ui_call) != NULL;
}

void EMU_TickPeriod1mS(void)
{
  SEQ_TASK_Period1mS();

  void (*fn)(void) = atomic_exchange(&ui_call, NULL);
  if( fn )
    fn();
}


/////////////////////////////////////////////////////////////////////////////
// One run of the low priority task + idle hook
/////////////////////////////////////////////////////////////////////////////
void EMU_TickLowPrio(void)
{
  // ../mios32/tasks.c: TASK_Period1mS_LowPrio()
  SEQ_TASK_Period1mS_LowPrio();
  if( ++lowprio_ms_ctr >= 1000 ) {
    lowprio_ms_ctr = 0;
    SEQ_TASK_Period1S();
  }

  // vApplicationIdleHook()
  APP_Background();
}


/////////////////////////////////////////////////////////////////////////////
// Deterministic single-threaded variant (--selftest)
/////////////////////////////////////////////////////////////////////////////
void EMU_Tick1mS(void)
{
  EMU_TIMER_Advance(1000); // timers in manual mode
  // same order as the threads: tick hook, hooks, MIDI task
  EMU_RTOS_RTTaskBegin();
  tick_hook();
  EMU_RTOS_RTTaskEnd();
  EMU_TickHooks();
  EMU_TickMIDIHooks();
  EMU_RTOS_RTTaskBegin();
  SEQ_TASK_MIDI();
  EMU_RTOS_RTTaskEnd();
  EMU_TickPeriod1mS();
  EMU_TickLowPrio();
}


/////////////////////////////////////////////////////////////////////////////
// Threads
/////////////////////////////////////////////////////////////////////////////
static void timespec_add_ns(struct timespec *t, long ns)
{
  t->tv_nsec += ns;
  while( t->tv_nsec >= 1000000000L ) {
    t->tv_nsec -= 1000000000L;
    ++t->tv_sec;
  }
}

static long timespec_diff_us(const struct timespec *a, const struct timespec *b)
{
  return (long)((a->tv_sec - b->tv_sec) * 1000000L + (a->tv_nsec - b->tv_nsec) / 1000);
}

static void *rt_thread_func(void *arg)
{
  struct timespec next, now;

  clock_gettime(CLOCK_MONOTONIC, &next);

  while( tasks_running ) {
    long late_us;

    timespec_add_ns(&next, NSEC_PER_MS);
    while( clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR );

    clock_gettime(CLOCK_MONOTONIC, &now);
    late_us = timespec_diff_us(&now, &next);
    ++stat_ticks;
    if( late_us > stat_max_late_us )
      stat_max_late_us = late_us;
    if( late_us > stat_interval_max_late_us )
      stat_interval_max_late_us = late_us;
    if( late_us > 1000 )
      ++stat_late_ticks;
    if( late_us > 5000 ) { // like main.c: don't try to catch up after long stalls
      next = now;
      ++stat_resyncs;
    }

    EMU_TickRT();

    pthread_mutex_lock(&rt_done_mutex);
    ++rt_done_ctr;
    pthread_cond_signal(&rt_done_cond);
    pthread_mutex_unlock(&rt_done_mutex);
  }

  return NULL;
}

// TASK_Hooks/TASK_MIDI_Hooks of main.c: vTaskDelayUntil() with 1 mS,
// skips the gap after more than 5 mS
static void *hooks_thread_func(void *arg)
{
  void (*tick)(void) = (void (*)(void))arg;
  struct timespec next, now;

  clock_gettime(CLOCK_MONOTONIC, &next);
  while( tasks_running ) {
    timespec_add_ns(&next, NSEC_PER_MS);
    while( clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR );
    clock_gettime(CLOCK_MONOTONIC, &now);
    if( timespec_diff_us(&now, &next) > 5000 )
      next = now;
    tick();
  }

  return NULL;
}

// SCHED_FIFO with the given priority if permitted, otherwise normal priority
static int thread_create_prio(pthread_t *t, void *(*fn)(void *), void *arg, int prio)
{
  pthread_attr_t attr;
  struct sched_param param;
  pthread_attr_init(&attr);
  pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
  pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
  memset(&param, 0, sizeof(param));
  param.sched_priority = prio;
  pthread_attr_setschedparam(&attr, &param);
  int err = pthread_create(t, &attr, fn, arg);
  pthread_attr_destroy(&attr);
  if( err != 0 )
    err = pthread_create(t, NULL, fn, arg);
  return err;
}

static void *period1ms_thread_func(void *arg)
{
  struct timespec last, now, deadline;
  u32 seen = 0;

  clock_gettime(CLOCK_MONOTONIC, &last);

  while( tasks_running ) {
    // next RT tick done, at the latest 2 mS after the previous run
    deadline = last;
    timespec_add_ns(&deadline, 2 * NSEC_PER_MS);
    pthread_mutex_lock(&rt_done_mutex);
    while( rt_done_ctr == seen && tasks_running &&
           pthread_cond_timedwait(&rt_done_cond, &rt_done_mutex, &deadline) != ETIMEDOUT );
    seen = rt_done_ctr;
    pthread_mutex_unlock(&rt_done_mutex);

    pthread_mutex_lock(&prio2_mutex);
    clock_gettime(CLOCK_MONOTONIC, &now);
    long late_us = timespec_diff_us(&now, &last) - 1000; // vs. the 1 mS period
    if( late_us > stat_p1ms_max_late_us )
      stat_p1ms_max_late_us = late_us;
    last = now;

    EMU_TickPeriod1mS();
    pthread_mutex_unlock(&prio2_mutex);
  }

  return NULL;
}

static void *lowprio_thread_func(void *arg)
{
  const struct timespec delay = { 0, NSEC_PER_MS };

  while( tasks_running ) {
    nanosleep(&delay, NULL); // vTaskDelay(): no catch up
    pthread_mutex_lock(&prio2_mutex);
    EMU_TickLowPrio();
    pthread_mutex_unlock(&prio2_mutex);
  }

  return NULL;
}

s32 EMU_TasksStart(void)
{
  pthread_attr_t attr;
  struct sched_param param;

  tasks_running = 1;

  pthread_condattr_t cattr;
  pthread_condattr_init(&cattr);
  pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
  pthread_cond_init(&rt_done_cond, &cattr);
  pthread_condattr_destroy(&cattr);

  // try real-time scheduling for the sequencer timing
  pthread_attr_init(&attr);
  pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
  pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
  memset(&param, 0, sizeof(param));
  param.sched_priority = 40;
  pthread_attr_setschedparam(&attr, &param);
  rt_thread_is_fifo = (pthread_create(&rt_thread, &attr, rt_thread_func, NULL) == 0);
  pthread_attr_destroy(&attr);

  if( !rt_thread_is_fifo ) {
    printf("Timing: no permission for real-time scheduling, using normal priority\n"
           "        (allow it with e.g. \"@audio - rtprio 95\" in /etc/security/limits.d/)\n");
    if( pthread_create(&rt_thread, NULL, rt_thread_func, NULL) != 0 ) {
      tasks_running = 0;
      return -1;
    }
  } else {
    printf("Timing: real-time scheduling (SCHED_FIFO)\n");
  }

  if( pthread_create(&period1ms_thread, NULL, period1ms_thread_func, NULL) != 0 ) {
    tasks_running = 0;
    pthread_join(rt_thread, NULL);
    return -1;
  }

  if( pthread_create(&lowprio_thread, NULL, lowprio_thread_func, NULL) != 0 ) {
    tasks_running = 0;
    pthread_join(rt_thread, NULL);
    pthread_join(period1ms_thread, NULL);
    return -1;
  }

  // below the RT thread (40), like prio +3 below the MIDI task
  int hooks_ok = thread_create_prio(&hooks_thread, hooks_thread_func, (void *)EMU_TickHooks, 35) == 0;
  int midi_hooks_ok = hooks_ok &&
    thread_create_prio(&midi_hooks_thread, hooks_thread_func, (void *)EMU_TickMIDIHooks, 35) == 0;
  if( !midi_hooks_ok ) {
    tasks_running = 0;
    pthread_join(rt_thread, NULL);
    pthread_join(period1ms_thread, NULL);
    pthread_join(lowprio_thread, NULL);
    if( hooks_ok )
      pthread_join(hooks_thread, NULL);
    return -1;
  }
  hooks_threads_started = 1;

  return 0;
}

void EMU_TasksStop(void)
{
  if( !tasks_running )
    return;

  tasks_running = 0;
  pthread_join(rt_thread, NULL);
  pthread_join(period1ms_thread, NULL);
  pthread_join(lowprio_thread, NULL);
  if( hooks_threads_started ) {
    pthread_join(hooks_thread, NULL);
    pthread_join(midi_hooks_thread, NULL);
    hooks_threads_started = 0;
  }
}

// prints the statistics of the interval since the last call
void EMU_TasksStatsPrintInterval(FILE *f)
{
  static u32 prev_ticks, prev_late, prev_resyncs;
  u32 ticks = stat_ticks, late = stat_late_ticks, resyncs = stat_resyncs;
  long max_late = stat_interval_max_late_us;

  stat_interval_max_late_us = 0; // racy reset is fine for statistics
  fprintf(f, "Timing: %u ticks, %u started >1 mS late, %u resyncs, max. delay %ld uS\n",
          (unsigned)(ticks - prev_ticks), (unsigned)(late - prev_late), (unsigned)(resyncs - prev_resyncs), max_late);
  prev_ticks = ticks;
  prev_late = late;
  prev_resyncs = resyncs;
}

void EMU_TasksStatsPrint(FILE *f)
{
  fprintf(f, "Timing: %u ticks, %u started >1 mS late, %u resyncs (>5 mS), max. delay %ld uS%s; BPM timer resyncs: %u\n",
          (unsigned)stat_ticks, (unsigned)stat_late_ticks, (unsigned)stat_resyncs, stat_max_late_us,
          rt_thread_is_fifo ? " (SCHED_FIFO)" : "", (unsigned)EMU_TIMER_ResyncsGet());
  fprintf(f, "        Period1mS task: max. delay %ld uS (UI/LED handling, not the sequencer)\n", stat_p1ms_max_late_us);
  if( EMU_MIDI_TxDroppedGet() )
    fprintf(f, "        MIDI OUT: %u events not accepted by ALSA (receiver too slow?)\n", (unsigned)EMU_MIDI_TxDroppedGet());
}
