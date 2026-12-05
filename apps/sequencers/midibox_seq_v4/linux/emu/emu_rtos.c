// $Id$
/*
 * Linux emulation: replacements for FreeRTOS primitives, MIOS32_IRQ and the
 * mutexes declared in core/tasks.h
 *
 * Unlike the MacOS emulation, portENTER_CRITICAL()/portEXIT_CRITICAL() are not
 * empty: they share one recursive mutex with MIOS32_IRQ_Disable()/Enable(),
 * since on the target both prevent the sequencer tasks from preempting each
 * other, and the emulation runs those tasks in real threads.
 */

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

// all mutexes are recursive (like the FreeRTOS recursive semaphores and the
// NSRecursiveLock of the MacOS emulation); initialised before main()
__attribute__((constructor))
static void EMU_RTOS_Init(void)
{
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&irq_mutex, &attr);
  pthread_mutex_init(&sdcard_mutex, &attr);
  pthread_mutex_init(&midiin_mutex, &attr);
  pthread_mutex_init(&midiout_mutex, &attr);
  pthread_mutex_init(&lcd_mutex, &attr);
  pthread_mutexattr_destroy(&attr);
}


/////////////////////////////////////////////////////////////////////////////
// MIOS32_IRQ
/////////////////////////////////////////////////////////////////////////////
s32 MIOS32_IRQ_Disable(void)
{
  pthread_mutex_lock(&irq_mutex);
  return 0;
}

s32 MIOS32_IRQ_Enable(void)
{
  pthread_mutex_unlock(&irq_mutex);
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
  pthread_mutex_lock(&irq_mutex);
}

void portEXIT_CRITICAL(void)
{
  pthread_mutex_unlock(&irq_mutex);
}

void taskYIELD(void)
{
  sched_yield();
}


/////////////////////////////////////////////////////////////////////////////
// Mutexes of core/tasks.h
/////////////////////////////////////////////////////////////////////////////
void TASKS_SDCardSemaphoreTake(void)  { pthread_mutex_lock(&sdcard_mutex); }
void TASKS_SDCardSemaphoreGive(void)  { pthread_mutex_unlock(&sdcard_mutex); }

void TASKS_MIDIINSemaphoreTake(void)  { pthread_mutex_lock(&midiin_mutex); }
void TASKS_MIDIINSemaphoreGive(void)  { pthread_mutex_unlock(&midiin_mutex); }

void TASKS_MIDIOUTSemaphoreTake(void) { pthread_mutex_lock(&midiout_mutex); }
void TASKS_MIDIOUTSemaphoreGive(void) { pthread_mutex_unlock(&midiout_mutex); }

void TASKS_LCDSemaphoreTake(void)     { pthread_mutex_lock(&lcd_mutex); }
void TASKS_LCDSemaphoreGive(void)     { pthread_mutex_unlock(&lcd_mutex); }

// used by BLM_SCALAR_MASTER (see mios32_config.h)
void TASKS_MUTEX_MIDIOUT_Take(void)   { TASKS_MIDIOUTSemaphoreTake(); }
void TASKS_MUTEX_MIDIOUT_Give(void)   { TASKS_MIDIOUTSemaphoreGive(); }
