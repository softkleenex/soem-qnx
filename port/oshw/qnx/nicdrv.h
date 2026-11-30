/*
 * SOEM NIC driver for QNX OS 8.0 (io-sock).
 *
 * Derived from SOEM's oshw/linux/nicdrv.h (GPLv3).
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx).
 * Licensed under GPLv3, the same license as SOEM. See LICENSE.
 */

/** \file
 * \brief
 * Headerfile for nicdrv.c (QNX io-sock / BPF transport)
 */

#ifndef _nicdrvh_
#define _nicdrvh_

#ifdef __cplusplus
extern "C" {
#endif

#include <pthread.h>

/** Transport kinds a port can be bound to. */
enum
{
   /** not opened */
   ECX_TRANSPORT_NONE = 0,
   /** Berkeley Packet Filter device (/dev/bpf), raw Ethernet on a NIC */
   ECX_TRANSPORT_BPF,
   /** Ethernet frames tunnelled 1:1 in UDP datagrams ("udp:host:port").
    *  Same framing as QEMU's "-netdev dgram"/"-netdev socket,udp=" backend,
    *  used to talk to the virtual EtherCAT segment simulator. */
   ECX_TRANSPORT_UDP
};

/** Receive queue for one raw socket.
 * A single read() on a BPF device can return several captured frames, each
 * prefixed by a struct bpf_hdr. Frames that were read but not consumed yet
 * are kept here until the next ecx_recvpkt() call. */
typedef struct
{
   int kind;
   uint8 *buf;
   int buflen;
   int pos;
   int end;
} ec_rawqt;

/** pointer structure to Tx and Rx stacks */
typedef struct
{
   /** socket connection used */
   int *sock;
   /** receive queue of that socket */
   ec_rawqt *rawq;
   /** tx buffer */
   ec_bufT (*txbuf)[EC_MAXBUF];
   /** tx buffer lengths */
   int (*txbuflength)[EC_MAXBUF];
   /** temporary receive buffer */
   ec_bufT *tempbuf;
   /** rx buffers */
   ec_bufT (*rxbuf)[EC_MAXBUF];
   /** rx buffer status fields */
   int (*rxbufstat)[EC_MAXBUF];
   /** received MAC source address (middle word) */
   int (*rxsa)[EC_MAXBUF];
   /** number of received frames */
   uint64 rxcnt;
} ec_stackT;

/** pointer structure to buffers for redundant port */
typedef struct
{
   ec_stackT stack;
   int sockhandle;
   ec_rawqt rawq;
   /** rx buffers */
   ec_bufT rxbuf[EC_MAXBUF];
   /** rx buffer status */
   int rxbufstat[EC_MAXBUF];
   /** rx MAC source address */
   int rxsa[EC_MAXBUF];
   /** temporary rx buffer */
   ec_bufT tempinbuf;
} ecx_redportt;

/** pointer structure to buffers, vars and mutexes for port instantiation */
typedef struct
{
   ec_stackT stack;
   int sockhandle;
   ec_rawqt rawq;
   /** rx buffers */
   ec_bufT rxbuf[EC_MAXBUF];
   /** rx buffer status */
   int rxbufstat[EC_MAXBUF];
   /** rx MAC source address */
   int rxsa[EC_MAXBUF];
   /** temporary rx buffer */
   ec_bufT tempinbuf;
   /** temporary rx buffer status */
   int tempinbufs;
   /** transmit buffers */
   ec_bufT txbuf[EC_MAXBUF];
   /** transmit buffer lengths */
   int txbuflength[EC_MAXBUF];
   /** temporary tx buffer */
   ec_bufT txbuf2;
   /** temporary tx buffer length */
   int txbuflength2;
   /** last used frame index */
   uint8 lastidx;
   /** current redundancy state */
   int redstate;
   /** pointer to redundancy port and buffers */
   ecx_redportt *redport;
   pthread_mutex_t getindex_mutex;
   pthread_mutex_t tx_mutex;
   pthread_mutex_t rx_mutex;
} ecx_portt;

extern const uint16 priMAC[3];
extern const uint16 secMAC[3];

void ec_setupheader(void *p);
int ecx_setupnic(ecx_portt *port, const char *ifname, int secondary);
int ecx_closenic(ecx_portt *port);
void ecx_setbufstat(ecx_portt *port, uint8 idx, int bufstat);
uint8 ecx_getindex(ecx_portt *port);
int ecx_outframe(ecx_portt *port, uint8 idx, int sock);
int ecx_outframe_red(ecx_portt *port, uint8 idx);
int ecx_waitinframe(ecx_portt *port, uint8 idx, int timeout);
int ecx_srconfirm(ecx_portt *port, uint8 idx, int timeout);

#ifdef __cplusplus
}
#endif

#endif
