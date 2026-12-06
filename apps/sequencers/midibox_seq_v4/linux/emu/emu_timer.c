// $Id$
/*
 * Linux emulation: MIOS32_TIMER
 *
 * On the target the timers are interrupts; SEQ_BPM uses one with the
 * highest priority as the sequencer clock (250..65536 uS period, changed
 * with every BPM change).
 *
 * Here each initialised timer gets a thread with absolute deadlines. The
 * callback runs in "ISR context" (emu_rtos.c): like the interrupt above the
 * RTOS priority, it runs during critical sections of the tasks, but not
 * while a task has disabled the IRQs (MIOS32_IRQ_Disable()). After short
 * delays the thread catches up (the number of clock ticks per second stays
 * correct), after more than 20 mS it resynchronises.
 *
 * Manual mode (--selftest): no threads, EMU_TIMER_Advance() runs the
 * callbacks deterministically from the 1 mS tick.
 */

#include <errno.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <mios32.h>

#include "emu.h"

#define NUM_TIMERS 3
#define RESYNC_US  20000

typedef void (*timer_callback_t)(void);

typedef struct {
  _Atomic(timer_callback_t) callback;
  atomic_uint period_us;
  pthread_t thread;
  u8 thread_started;
  u32 manual_acc_us;
} emu_timer_t;

static emu_timer_t timers[NUM_TIMERS];
static atomic_int timers_running = 1;
static int manual_mode;
static atomic_uint stat_resyncs;


static void *timer_thread(void *arg)
{
  emu_timer_t *t = (emu_timer_t *)arg;
  struct timespec next, now;

  clock_gettime(CLOCK_MONOTONIC, &next);

  while( atomic_load(&timers_running) ) {
    timer_callback_t cb;
    long late_us;

    next.tv_nsec += (long)atomic_load(&t->period_us) * 1000;
    while( next.tv_nsec >= 1000000000L ) {
      next.tv_nsec -= 1000000000L;
      ++next.tv_sec;
    }
    while( clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR );

    clock_gettime(CLOCK_MONOTONIC, &now);
    late_us = (now.tv_sec - next.tv_sec) * 1000000L + (now.tv_nsec - next.tv_nsec) / 1000;
    if( late_us > RESYNC_US ) {
      next = now;
      atomic_fetch_add(&stat_resyncs, 1);
    }

    if( (cb = atomic_load(&t->callback)) != NULL ) {
      EMU_RTOS_ISRBegin();
      cb();
      EMU_RTOS_ISREnd();
    }
  }

  return NULL;
}

static void timer_thread_start(emu_timer_t *t)
{
  pthread_attr_t attr;
  struct sched_param param;

  if( t->thread_started || manual_mode )
    return;

  // like an interrupt: above the RT task thread (emu_tasks.c), if permitted
  pthread_attr_init(&attr);
  pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
  pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
  memset(&param, 0, sizeof(param));
  param.sched_priority = 45;
  pthread_attr_setschedparam(&attr, &param);
  int err = pthread_create(&t->thread, &attr, timer_thread, t);
  if( err != 0 ) // no permission for SCHED_FIFO: normal priority
    err = pthread_create(&t->thread, NULL, timer_thread, t);
  pthread_attr_destroy(&attr);

  if( err != 0 ) {
    fprintf(stderr, "ERROR: failed to start timer thread %d (%s) - the sequencer clock won't run\n",
            (int)(t - timers), strerror(err));
    return; // thread_started stays 0: EMU_TIMER_Stop() doesn't join it
  }
  t->thread_started = 1;
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_TIMER API
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_TIMER_Init(u8 timer, u32 period, void (*_irq_handler)(void), u8 irq_priority)
{
  if( timer >= NUM_TIMERS )
    return -1;
  if( period < 1 || period >= 65537 )
    return -2;

  atomic_store(&timers[timer].period_us, period);
  atomic_store(&timers[timer].callback, _irq_handler);
  timers[timer].manual_acc_us = 0;
  timer_thread_start(&timers[timer]);

  return 0;
}

s32 MIOS32_TIMER_ReInit(u8 timer, u32 period)
{
  if( timer >= NUM_TIMERS )
    return -1;
  if( period < 1 || period >= 65537 )
    return -2;

  atomic_store(&timers[timer].period_us, period);
  return 0;
}

s32 MIOS32_TIMER_DeInit(u8 timer)
{
  if( timer >= NUM_TIMERS )
    return -1;

  atomic_store(&timers[timer].callback, NULL); // the thread keeps running idle
  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// Emulation control
/////////////////////////////////////////////////////////////////////////////
void EMU_TIMER_ManualModeSet(int enable)
{
  manual_mode = enable;
}

// manual mode: advance all timers by the given time
void EMU_TIMER_Advance(u32 us)
{
  int i;

  for(i=0; i<NUM_TIMERS; ++i) {
    emu_timer_t *t = &timers[i];
    timer_callback_t cb;
    if( !atomic_load(&t->callback) || !atomic_load(&t->period_us) )
      continue;

    t->manual_acc_us += us;
    while( (cb = atomic_load(&t->callback)) != NULL && t->manual_acc_us >= atomic_load(&t->period_us) ) {
      t->manual_acc_us -= atomic_load(&t->period_us);
      EMU_RTOS_ISRBegin();
      cb();
      EMU_RTOS_ISREnd();
    }
  }
}

void EMU_TIMER_Stop(void)
{
  int i;

  atomic_store(&timers_running, 0);
  for(i=0; i<NUM_TIMERS; ++i)
    if( timers[i].thread_started ) {
      pthread_join(timers[i].thread, NULL);
      timers[i].thread_started = 0;
    }
}

u32 EMU_TIMER_ResyncsGet(void)
{
  return atomic_load(&stat_resyncs);
}
