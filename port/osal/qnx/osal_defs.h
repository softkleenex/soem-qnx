/*
 * SOEM OS abstraction layer for QNX OS 8.0.
 *
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx).
 * Licensed under GPLv3, the same license as SOEM. See LICENSE.
 */

#ifndef _osal_defs_
#define _osal_defs_

#ifdef __cplusplus
extern "C" {
#endif

#include <pthread.h>
#include <sys/time.h>
#include <time.h>

/* define if debug printf is needed */
#ifdef EC_DEBUG
#include <stdio.h>
#define EC_PRINT printf
#else
#define EC_PRINT(...) \
   do                 \
   {                  \
   } while (0)
#endif

#ifndef OSAL_PACKED
#define OSAL_PACKED_BEGIN
#define OSAL_PACKED __attribute__((__packed__))
#define OSAL_PACKED_END
#endif

#define ec_timet            struct timespec

#define OSAL_THREAD_HANDLE  pthread_t *
#define OSAL_THREAD_FUNC    void
#define OSAL_THREAD_FUNC_RT void

#define osal_mutext         pthread_mutex_t

/** Default priority used by osal_thread_create_rt().
 * QNX priorities range 1..255; unprivileged processes are limited to 1..63
 * unless the PROCMGR_AID_PRIORITY ability is granted. */
#ifndef OSAL_QNX_RT_PRIORITY
#define OSAL_QNX_RT_PRIORITY 40
#endif

#ifdef __cplusplus
}
#endif

#endif
