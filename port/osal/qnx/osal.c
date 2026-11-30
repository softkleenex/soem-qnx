/*
 * SOEM OS abstraction layer for QNX OS 8.0.
 *
 * QNX is a POSIX RTOS, so most of this maps directly onto POSIX calls.
 * The QNX-specific parts are:
 *  - real-time threads are created with explicit SCHED_FIFO attributes
 *    (PTHREAD_EXPLICIT_SCHED) instead of changing policy after creation,
 *    so the thread never runs a single instruction at the wrong priority;
 *  - all mutexes use priority inheritance, which QNX implements natively
 *    in the microkernel.
 *
 * The file is plain POSIX and also builds on Linux/macOS, which is how the
 * host-side regression tests in this repository exercise it.
 *
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx).
 * Licensed under GPLv3, the same license as SOEM. See LICENSE.
 */

#include <osal.h>
#include <errno.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__APPLE__)
/* macOS has no clock_nanosleep(); emulate it for host-side testing only. */
static int osal_host_clock_nanosleep(int abstime, const struct timespec *ts)
{
   struct timespec rel, now;
   if (abstime)
   {
      clock_gettime(CLOCK_MONOTONIC, &now);
      rel.tv_sec = ts->tv_sec - now.tv_sec;
      rel.tv_nsec = ts->tv_nsec - now.tv_nsec;
      if (rel.tv_nsec < 0)
      {
         rel.tv_sec--;
         rel.tv_nsec += 1000000000;
      }
      if (rel.tv_sec < 0)
      {
         return 0;
      }
   }
   else
   {
      rel = *ts;
   }
   return nanosleep(&rel, NULL) == 0 ? 0 : errno;
}
#define OSAL_SLEEP_REL(ts) osal_host_clock_nanosleep(0, (ts))
#define OSAL_SLEEP_ABS(ts) osal_host_clock_nanosleep(1, (ts))
#else
#define OSAL_SLEEP_REL(ts) clock_nanosleep(CLOCK_MONOTONIC, 0, (ts), NULL)
#define OSAL_SLEEP_ABS(ts) clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, (ts), NULL)
#endif

void osal_get_monotonic_time(ec_timet *ts)
{
   clock_gettime(CLOCK_MONOTONIC, ts);
}

ec_timet osal_current_time(void)
{
   struct timespec ts;

   clock_gettime(CLOCK_REALTIME, &ts);
   return ts;
}

void osal_time_diff(ec_timet *start, ec_timet *end, ec_timet *diff)
{
   osal_timespecsub(end, start, diff);
}

void osal_timer_start(osal_timert *self, uint32 timeout_usec)
{
   struct timespec start_time;
   struct timespec timeout;

   osal_get_monotonic_time(&start_time);
   osal_timespec_from_usec(timeout_usec, &timeout);
   osal_timespecadd(&start_time, &timeout, &self->stop_time);
}

boolean osal_timer_is_expired(osal_timert *self)
{
   struct timespec current_time;
   int is_not_yet_expired;

   osal_get_monotonic_time(&current_time);
   is_not_yet_expired = osal_timespeccmp(&current_time, &self->stop_time, <);

   return is_not_yet_expired == FALSE;
}

int osal_usleep(uint32 usec)
{
   struct timespec ts;

   osal_timespec_from_usec(usec, &ts);
   return OSAL_SLEEP_REL(&ts) == 0 ? 0 : -1;
}

int osal_monotonic_sleep(ec_timet *ts)
{
   return OSAL_SLEEP_ABS(ts) == 0 ? 0 : -1;
}

void *osal_malloc(size_t size)
{
   return malloc(size);
}

void osal_free(void *ptr)
{
   free(ptr);
}

int osal_thread_create(void *thandle, int stacksize, void *func, void *param)
{
   int ret;
   pthread_attr_t attr;
   pthread_t *threadp = thandle;

   pthread_attr_init(&attr);
   pthread_attr_setstacksize(&attr, (size_t)stacksize);
   ret = pthread_create(threadp, &attr, (void *(*)(void *))func, param);
   pthread_attr_destroy(&attr);

   return ret == 0 ? 1 : 0;
}

int osal_thread_create_rt(void *thandle, int stacksize, void *func, void *param)
{
   int ret;
   pthread_attr_t attr;
   struct sched_param schparam;
   pthread_t *threadp = thandle;

   pthread_attr_init(&attr);
   pthread_attr_setstacksize(&attr, (size_t)stacksize);
   memset(&schparam, 0, sizeof(schparam));
   schparam.sched_priority = OSAL_QNX_RT_PRIORITY;
   /* Set policy and priority in the attributes so that the thread starts
    * life as a SCHED_FIFO thread. */
   pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
   pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
   pthread_attr_setschedparam(&attr, &schparam);
   ret = pthread_create(threadp, &attr, (void *(*)(void *))func, param);
   if (ret == EPERM)
   {
      /* Not allowed to use SCHED_FIFO at that priority (e.g. an
       * unprivileged host test run): fall back to a normal thread. */
      pthread_attr_setinheritsched(&attr, PTHREAD_INHERIT_SCHED);
      ret = pthread_create(threadp, &attr, (void *(*)(void *))func, param);
   }
   pthread_attr_destroy(&attr);

   return ret == 0 ? 1 : 0;
}

void *osal_mutex_create(void)
{
   pthread_mutexattr_t mutexattr;
   osal_mutext *mutex;

   mutex = (osal_mutext *)osal_malloc(sizeof(osal_mutext));
   if (mutex)
   {
      pthread_mutexattr_init(&mutexattr);
      pthread_mutexattr_setprotocol(&mutexattr, PTHREAD_PRIO_INHERIT);
      pthread_mutex_init(mutex, &mutexattr);
      pthread_mutexattr_destroy(&mutexattr);
   }
   return (void *)mutex;
}

void osal_mutex_destroy(void *mutex)
{
   pthread_mutex_destroy((osal_mutext *)mutex);
   osal_free(mutex);
}

void osal_mutex_lock(void *mutex)
{
   pthread_mutex_lock((osal_mutext *)mutex);
}

void osal_mutex_unlock(void *mutex)
{
   pthread_mutex_unlock((osal_mutext *)mutex);
}
