/*
 * SOEM hardware abstraction for QNX OS 8.0 (io-sock).
 *
 * Derived from SOEM's oshw/linux/oshw.h (GPLv3).
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx).
 * Licensed under GPLv3, the same license as SOEM. See LICENSE.
 */
/** \file
 * \brief
 * Headerfile for ethercatbase.c
 */

#ifndef _oshw_
#define _oshw_

#ifdef __cplusplus
extern "C" {
#endif

#include "soem/soem.h"
#include "nicdrv.h"

uint16 oshw_htons(uint16 hostshort);
uint16 oshw_ntohs(uint16 networkshort);
ec_adaptert *oshw_find_adapters(void);
void oshw_free_adapters(ec_adaptert *adapter);

#ifdef __cplusplus
}
#endif

#endif
