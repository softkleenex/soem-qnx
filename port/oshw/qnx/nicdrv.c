/*
 * SOEM NIC driver for QNX OS 8.0 (io-sock).
 *
 * Derived from SOEM's oshw/linux/nicdrv.c (GPLv3). The frame bookkeeping
 * (index buffers, redundancy handling) is unchanged from upstream; what is
 * new is the transport underneath it.
 *
 * Why a new transport is needed: Linux SOEM sends and receives EtherCAT
 * frames through an AF_PACKET raw socket. QNX does not have AF_PACKET.
 * QNX 8.0's networking stack, io-sock, is derived from FreeBSD and exposes
 * raw link-layer access through the Berkeley Packet Filter device /dev/bpf
 * (bpf(4)). This driver therefore:
 *
 *   - opens /dev/bpf (or /dev/bpfN), binds it to the NIC with BIOCSETIF,
 *     puts the NIC in promiscuous mode with BIOCPROMISC and enables
 *     immediate mode (BIOCIMMEDIATE) so every frame is delivered at once;
 *   - installs a 4-instruction BPF program that only accepts EtherType
 *     0x88A4 (EtherCAT), so the stack copies nothing else to user space;
 *   - only listens to inbound frames (BIOCSDIRECTION / BIOCSSEESENT), so the
 *     master never mistakes its own transmitted frame for the returned one;
 *   - writes complete Ethernet frames (BIOCSHDRCMPLT keeps our source MAC,
 *     which SOEM uses to tell primary and secondary frames apart);
 *   - unpacks the bpf_hdr-prefixed capture buffer, which may hold several
 *     frames per read(), into SOEM's single-frame receive path.
 *
 * A second transport, selected with an interface name of the form
 * "udp:<ipv4>:<port>", tunnels each Ethernet frame in one UDP datagram.
 * That is exactly the framing used by QEMU's "-netdev dgram" backend, and it
 * lets the master talk to the virtual EtherCAT segment in sim/ecatsim.py
 * from any host (Linux, macOS, or a QNX target over IP) for testing.
 *
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx).
 * Licensed under GPLv3, the same license as SOEM. See LICENSE.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/select.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__QNX__) || defined(__APPLE__) || defined(__FreeBSD__) || \
    defined(__NetBSD__) || defined(__OpenBSD__)
#define ECX_HAVE_BPF 1
#include <net/bpf.h>
#endif

#include "oshw.h"
#include "osal.h"

/** Redundancy modes */
enum
{
   /** No redundancy, single NIC mode */
   ECT_RED_NONE,
   /** Double redundant NIC connection */
   ECT_RED_DOUBLE
};

/** Primary source MAC address used for EtherCAT.
 * This address is not the MAC address used from the NIC.
 * EtherCAT does not care about MAC addressing, but it is used here to
 * differentiate the route the packet traverses through the EtherCAT
 * segment. This is needed to find out the packet flow in redundant
 * configurations. */
const uint16 priMAC[3] = EC_PRIMARY_MAC_ARRAY;
/** Secondary source MAC address used for EtherCAT. */
const uint16 secMAC[3] = EC_SECONDARY_MAC_ARRAY;

/** second MAC word is used for identification */
#define RX_PRIM priMAC[1]
/** second MAC word is used for identification */
#define RX_SEC  secMAC[1]

/** Requested BPF capture buffer size. Must hold at least one full frame plus
 * its bpf_hdr; a few frames' worth avoids drops when several are in flight. */
#define ECX_BPF_BUFLEN 32768

/** poll granularity while waiting for a frame, in microseconds */
#define ECX_POLL_USEC 50

static void ecx_clear_rxbufstat(int *rxbufstat)
{
   int i;
   for (i = 0; i < EC_MAXBUF; i++)
   {
      rxbufstat[i] = EC_BUF_EMPTY;
   }
}

static void ecx_rawq_reset(ec_rawqt *q)
{
   q->kind = ECX_TRANSPORT_NONE;
   q->buf = NULL;
   q->buflen = 0;
   q->pos = 0;
   q->end = 0;
}

static int ecx_set_nonblocking(int fd)
{
   int flags = fcntl(fd, F_GETFL, 0);
   if (flags < 0)
   {
      return -1;
   }
   return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* ------------------------------------------------------------------------ */
/* UDP tunnel transport ("udp:<ipv4>:<port>[:<localport>]")                 */
/* ------------------------------------------------------------------------ */

/** Parse "udp:<ipv4>:<port>[:<localport>]".
 * @return 1 on success, 0 if the name is not a UDP endpoint or is malformed */
static int ecx_parse_udp_name(const char *ifname, struct sockaddr_in *remote, int *localport)
{
   char host[64];
   const char *p, *q;
   char *endp;
   long port, lport = 0;
   size_t hl;

   if (strncmp(ifname, "udp:", 4) != 0)
   {
      return 0;
   }
   p = ifname + 4;
   q = strchr(p, ':');
   if (q == NULL)
   {
      return 0;
   }
   hl = (size_t)(q - p);
   if (hl == 0 || hl >= sizeof(host))
   {
      return 0;
   }
   memcpy(host, p, hl);
   host[hl] = '\0';
   port = strtol(q + 1, &endp, 10);
   if (port <= 0 || port > 65535)
   {
      return 0;
   }
   if (*endp == ':')
   {
      lport = strtol(endp + 1, &endp, 10);
      if (lport <= 0 || lport > 65535)
      {
         return 0;
      }
   }
   if (*endp != '\0')
   {
      return 0;
   }
   memset(remote, 0, sizeof(*remote));
   remote->sin_family = AF_INET;
   remote->sin_port = htons((uint16)port);
   if (inet_pton(AF_INET, host, &remote->sin_addr) != 1)
   {
      return 0;
   }
   *localport = (int)lport;
   return 1;
}

static int ecx_open_udp(const char *ifname, ec_rawqt *q)
{
   struct sockaddr_in remote, local;
   int localport = 0;
   int fd;

   if (!ecx_parse_udp_name(ifname, &remote, &localport))
   {
      return -1;
   }
   fd = socket(AF_INET, SOCK_DGRAM, 0);
   if (fd < 0)
   {
      return -1;
   }
   if (localport)
   {
      memset(&local, 0, sizeof(local));
      local.sin_family = AF_INET;
      local.sin_port = htons((uint16)localport);
      local.sin_addr.s_addr = htonl(INADDR_ANY);
      if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0)
      {
         close(fd);
         return -1;
      }
   }
   /* connect() so that recv() only returns datagrams from the segment */
   if (connect(fd, (struct sockaddr *)&remote, sizeof(remote)) < 0 ||
       ecx_set_nonblocking(fd) < 0)
   {
      close(fd);
      return -1;
   }
   q->kind = ECX_TRANSPORT_UDP;
   return fd;
}

/* ------------------------------------------------------------------------ */
/* BPF transport (QNX io-sock, also FreeBSD/macOS)                          */
/* ------------------------------------------------------------------------ */

#ifdef ECX_HAVE_BPF
static int ecx_open_bpf_device(void)
{
   char dev[32];
   int fd, i;

   /* io-sock (like FreeBSD) provides a cloning /dev/bpf */
   fd = open("/dev/bpf", O_RDWR);
   if (fd >= 0)
   {
      return fd;
   }
   for (i = 0; i < 256; i++)
   {
      snprintf(dev, sizeof(dev), "/dev/bpf%d", i);
      fd = open(dev, O_RDWR);
      if (fd >= 0)
      {
         return fd;
      }
      if (errno != EBUSY)
      {
         break;
      }
   }
   return -1;
}

static int ecx_open_bpf(const char *ifname, ec_rawqt *q)
{
   /* accept only EtherType 0x88A4 (EtherCAT) */
   static struct bpf_insn ecat_filter[] = {
       BPF_STMT(BPF_LD + BPF_H + BPF_ABS, 12),
       BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, ETH_P_ECAT, 0, 1),
       BPF_STMT(BPF_RET + BPF_K, (u_int)-1),
       BPF_STMT(BPF_RET + BPF_K, 0),
   };
   struct bpf_program prog;
   struct ifreq ifr;
   u_int blen, one = 1;
   int fd, r = 0;

   fd = ecx_open_bpf_device();
   if (fd < 0)
   {
      return -1;
   }

   /* buffer length must be set before the device is attached */
   blen = ECX_BPF_BUFLEN;
   if (ioctl(fd, BIOCSBLEN, &blen) < 0)
   {
      /* keep the default size */
   }
   memset(&ifr, 0, sizeof(ifr));
   strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
   r |= ioctl(fd, BIOCSETIF, &ifr);
   r |= ioctl(fd, BIOCGBLEN, &blen);
   /* deliver frames as soon as they arrive instead of when the buffer fills */
   r |= ioctl(fd, BIOCIMMEDIATE, &one);
   /* we provide the complete Ethernet header, including our source MAC */
   r |= ioctl(fd, BIOCSHDRCMPLT, &one);
   /* only capture inbound frames, never our own transmissions */
#if defined(BIOCSDIRECTION) && defined(BPF_D_IN)
   {
      u_int dir = BPF_D_IN;
      r |= ioctl(fd, BIOCSDIRECTION, &dir);
   }
#elif defined(BIOCSSEESENT)
   {
      u_int seesent = 0;
      r |= ioctl(fd, BIOCSSEESENT, &seesent);
   }
#endif
   /* EtherCAT frames are broadcast with a fake source MAC: go promiscuous */
   if (ioctl(fd, BIOCPROMISC, NULL) < 0)
   {
      r = -1;
   }
   prog.bf_len = sizeof(ecat_filter) / sizeof(ecat_filter[0]);
   prog.bf_insns = ecat_filter;
   r |= ioctl(fd, BIOCSETF, &prog);
   /* drop anything captured before the filter was in place */
   r |= ioctl(fd, BIOCFLUSH, NULL);
   if (r != 0 || ecx_set_nonblocking(fd) < 0)
   {
      close(fd);
      return -1;
   }
   q->buf = (uint8 *)malloc(blen);
   if (q->buf == NULL)
   {
      close(fd);
      return -1;
   }
   q->buflen = (int)blen;
   q->pos = 0;
   q->end = 0;
   q->kind = ECX_TRANSPORT_BPF;
   return fd;
}
#endif /* ECX_HAVE_BPF */

/** Open the transport named by ifname. */
static int ecx_open_transport(const char *ifname, ec_rawqt *q)
{
   ecx_rawq_reset(q);
   if (strncmp(ifname, "udp:", 4) == 0)
   {
      return ecx_open_udp(ifname, q);
   }
#ifdef ECX_HAVE_BPF
   return ecx_open_bpf(ifname, q);
#else
   return -1;
#endif
}

static void ecx_close_transport(int fd, ec_rawqt *q)
{
   if (fd >= 0)
   {
      close(fd);
   }
   free(q->buf);
   ecx_rawq_reset(q);
}

/** Frames already read from the device but not yet handed to SOEM? */
static int ecx_rawq_pending(const ec_rawqt *q)
{
   return q->kind == ECX_TRANSPORT_BPF && q->pos < q->end;
}

/** Non-blocking read of one Ethernet frame into dst.
 * @return number of bytes, or 0 if nothing is available */
static int ecx_raw_recv(int fd, ec_rawqt *q, void *dst, int dstlen)
{
   int n;

   if (q->kind == ECX_TRANSPORT_UDP)
   {
      n = (int)recv(fd, dst, (size_t)dstlen, 0);
      return n > 0 ? n : 0;
   }
#ifdef ECX_HAVE_BPF
   if (q->kind == ECX_TRANSPORT_BPF)
   {
      while (1)
      {
         if (q->pos >= q->end)
         {
            n = (int)read(fd, q->buf, (size_t)q->buflen);
            if (n <= 0)
            {
               q->pos = q->end = 0;
               return 0;
            }
            q->pos = 0;
            q->end = n;
         }
         if (q->end - q->pos < (int)sizeof(struct bpf_hdr))
         {
            q->pos = q->end; /* truncated tail, discard */
            continue;
         }
         {
            struct bpf_hdr bh;
            int caplen, start;
            memcpy(&bh, q->buf + q->pos, sizeof(bh));
            caplen = (int)bh.bh_caplen;
            start = q->pos + (int)bh.bh_hdrlen;
            q->pos += (int)BPF_WORDALIGN(bh.bh_hdrlen + bh.bh_caplen);
            if (start + caplen > q->end || bh.bh_caplen != bh.bh_datalen)
            {
               /* truncated capture, skip it */
               continue;
            }
            if (caplen > dstlen)
            {
               caplen = dstlen;
            }
            memcpy(dst, q->buf + start, (size_t)caplen);
            return caplen;
         }
      }
   }
#endif
   return 0;
}

static int ecx_raw_send(int fd, ec_rawqt *q, const void *frame, int len)
{
   if (q->kind == ECX_TRANSPORT_UDP)
   {
      return (int)send(fd, frame, (size_t)len, 0);
   }
   if (q->kind == ECX_TRANSPORT_BPF)
   {
      return (int)write(fd, frame, (size_t)len);
   }
   errno = ENOTCONN;
   return -1;
}

/* ------------------------------------------------------------------------ */
/* SOEM NIC API                                                             */
/* ------------------------------------------------------------------------ */

/** Basic setup to connect NIC to socket.
 * @param[in] port        = port context struct
 * @param[in] ifname      = Name of NIC device, f.e. "vtnet1", or
 *                          "udp:127.0.0.1:6001" for the UDP tunnel
 * @param[in] secondary   = if >0 then use secondary stack instead of primary
 * @return >0 if succeeded
 */
int ecx_setupnic(ecx_portt *port, const char *ifname, int secondary)
{
   int i;
   int *psock;
   ec_rawqt *pq;
   pthread_mutexattr_t mutexattr;

   if (secondary)
   {
      /* secondary port struct available? */
      if (port->redport)
      {
         /* when using secondary socket it is automatically a redundant setup */
         psock = &(port->redport->sockhandle);
         pq = &(port->redport->rawq);
         *psock = -1;
         port->redstate = ECT_RED_DOUBLE;
         port->redport->stack.sock = &(port->redport->sockhandle);
         port->redport->stack.rawq = &(port->redport->rawq);
         port->redport->stack.txbuf = &(port->txbuf);
         port->redport->stack.txbuflength = &(port->txbuflength);
         port->redport->stack.tempbuf = &(port->redport->tempinbuf);
         port->redport->stack.rxbuf = &(port->redport->rxbuf);
         port->redport->stack.rxbufstat = &(port->redport->rxbufstat);
         port->redport->stack.rxsa = &(port->redport->rxsa);
         ecx_clear_rxbufstat(&(port->redport->rxbufstat[0]));
      }
      else
      {
         /* fail */
         return 0;
      }
   }
   else
   {
      pthread_mutexattr_init(&mutexattr);
      pthread_mutexattr_setprotocol(&mutexattr, PTHREAD_PRIO_INHERIT);
      pthread_mutex_init(&(port->getindex_mutex), &mutexattr);
      pthread_mutex_init(&(port->tx_mutex), &mutexattr);
      pthread_mutex_init(&(port->rx_mutex), &mutexattr);
      pthread_mutexattr_destroy(&mutexattr);
      port->sockhandle = -1;
      port->lastidx = 0;
      port->redstate = ECT_RED_NONE;
      port->stack.sock = &(port->sockhandle);
      port->stack.rawq = &(port->rawq);
      port->stack.txbuf = &(port->txbuf);
      port->stack.txbuflength = &(port->txbuflength);
      port->stack.tempbuf = &(port->tempinbuf);
      port->stack.rxbuf = &(port->rxbuf);
      port->stack.rxbufstat = &(port->rxbufstat);
      port->stack.rxsa = &(port->rxsa);
      ecx_clear_rxbufstat(&(port->rxbufstat[0]));
      psock = &(port->sockhandle);
      pq = &(port->rawq);
   }

   *psock = ecx_open_transport(ifname, pq);
   if (*psock < 0)
   {
      return 0;
   }

   /* setup ethernet headers in tx buffers so we don't have to repeat it */
   for (i = 0; i < EC_MAXBUF; i++)
   {
      ec_setupheader(&(port->txbuf[i]));
      port->rxbufstat[i] = EC_BUF_EMPTY;
   }
   ec_setupheader(&(port->txbuf2));

   return 1;
}

/** Close sockets used
 * @param[in] port        = port context struct
 * @return 0
 */
int ecx_closenic(ecx_portt *port)
{
   ecx_close_transport(port->sockhandle, &port->rawq);
   port->sockhandle = -1;
   if (port->redport)
   {
      ecx_close_transport(port->redport->sockhandle, &port->redport->rawq);
      port->redport->sockhandle = -1;
   }

   return 0;
}

/** Fill buffer with ethernet header structure.
 * Destination MAC is always broadcast.
 * Ethertype is always ETH_P_ECAT.
 * @param[out] p = buffer
 */
void ec_setupheader(void *p)
{
   ec_etherheadert *bp;
   bp = p;
   bp->da0 = htons(0xffff);
   bp->da1 = htons(0xffff);
   bp->da2 = htons(0xffff);
   bp->sa0 = htons(priMAC[0]);
   bp->sa1 = htons(priMAC[1]);
   bp->sa2 = htons(priMAC[2]);
   bp->etype = htons(ETH_P_ECAT);
}

/** Get new frame identifier index and allocate corresponding rx buffer.
 * @param[in] port        = port context struct
 * @return new index.
 */
uint8 ecx_getindex(ecx_portt *port)
{
   uint8 idx;
   uint8 cnt;

   pthread_mutex_lock(&(port->getindex_mutex));

   idx = port->lastidx + 1;
   /* index can't be larger than buffer array */
   if (idx >= EC_MAXBUF)
   {
      idx = 0;
   }
   cnt = 0;
   /* try to find unused index */
   while ((port->rxbufstat[idx] != EC_BUF_EMPTY) && (cnt < EC_MAXBUF))
   {
      idx++;
      cnt++;
      if (idx >= EC_MAXBUF)
      {
         idx = 0;
      }
   }
   port->rxbufstat[idx] = EC_BUF_ALLOC;
   if (port->redstate != ECT_RED_NONE)
      port->redport->rxbufstat[idx] = EC_BUF_ALLOC;
   port->lastidx = idx;

   pthread_mutex_unlock(&(port->getindex_mutex));

   return idx;
}

/** Set rx buffer status.
 * @param[in] port        = port context struct
 * @param[in] idx      = index in buffer array
 * @param[in] bufstat  = status to set
 */
void ecx_setbufstat(ecx_portt *port, uint8 idx, int bufstat)
{
   port->rxbufstat[idx] = bufstat;
   if (port->redstate != ECT_RED_NONE)
      port->redport->rxbufstat[idx] = bufstat;
}

/** Transmit buffer over socket (non blocking).
 * @param[in] port        = port context struct
 * @param[in] idx         = index in tx buffer array
 * @param[in] stacknumber  = 0=Primary 1=Secondary stack
 * @return socket send result
 */
int ecx_outframe(ecx_portt *port, uint8 idx, int stacknumber)
{
   int lp, rval;
   ec_stackT *stack;

   if (!stacknumber)
   {
      stack = &(port->stack);
   }
   else
   {
      stack = &(port->redport->stack);
   }
   lp = (*stack->txbuflength)[idx];
   (*stack->rxbufstat)[idx] = EC_BUF_TX;
   rval = ecx_raw_send(*stack->sock, stack->rawq, (*stack->txbuf)[idx], lp);
   if (rval == -1)
   {
      (*stack->rxbufstat)[idx] = EC_BUF_EMPTY;
   }

   return rval;
}

/** Transmit buffer over socket (non blocking).
 * @param[in] port        = port context struct
 * @param[in] idx = index in tx buffer array
 * @return socket send result
 */
int ecx_outframe_red(ecx_portt *port, uint8 idx)
{
   ec_comt *datagramP;
   ec_etherheadert *ehp;
   int rval;

   ehp = (ec_etherheadert *)&(port->txbuf[idx]);
   /* rewrite MAC source address 1 to primary */
   ehp->sa1 = htons(priMAC[1]);
   /* transmit over primary socket*/
   rval = ecx_outframe(port, idx, 0);
   if (port->redstate != ECT_RED_NONE)
   {
      pthread_mutex_lock(&(port->tx_mutex));
      ehp = (ec_etherheadert *)&(port->txbuf2);
      /* use dummy frame for secondary socket transmit (BRD) */
      datagramP = (ec_comt *)&(port->txbuf2[ETH_HEADERSIZE]);
      /* write index to frame */
      datagramP->index = idx;
      /* rewrite MAC source address 1 to secondary */
      ehp->sa1 = htons(secMAC[1]);
      /* transmit over secondary socket */
      port->redport->rxbufstat[idx] = EC_BUF_TX;
      if (ecx_raw_send(port->redport->sockhandle, &port->redport->rawq,
                       &(port->txbuf2), port->txbuflength2) == -1)
      {
         port->redport->rxbufstat[idx] = EC_BUF_EMPTY;
      }
      pthread_mutex_unlock(&(port->tx_mutex));
   }

   return rval;
}

/** Non blocking read of socket. Put frame in temporary buffer.
 * @param[in] port        = port context struct
 * @param[in] stacknumber = 0=primary 1=secondary stack
 * @return >0 if frame is available and read
 */
static int ecx_recvpkt(ecx_portt *port, int stacknumber)
{
   int lp, bytesrx;
   ec_stackT *stack;

   if (!stacknumber)
   {
      stack = &(port->stack);
   }
   else
   {
      stack = &(port->redport->stack);
   }
   lp = sizeof(port->tempinbuf);
   bytesrx = ecx_raw_recv(*stack->sock, stack->rawq, (*stack->tempbuf), lp);
   port->tempinbufs = bytesrx;

   return (bytesrx > 0);
}

/** Non blocking receive frame function. Uses RX buffer and index to combine
 * read frame with transmitted frame. To compensate for received frames that
 * are out-of-order all frames are stored in their respective indexed buffer.
 * If a frame was placed in the buffer previously, the function retrieves it
 * from that buffer index without calling ec_recvpkt. If the requested index
 * is not already in the buffer it calls ec_recvpkt to fetch it. There are
 * three options now, 1 no frame read, so exit. 2 frame read but other
 * than requested index, store in buffer and exit. 3 frame read with matching
 * index, store in buffer, set completed flag in buffer status and exit.
 *
 * @param[in] port        = port context struct
 * @param[in] idx         = requested index of frame
 * @param[in] stacknumber = 0=primary 1=secondary stack
 * @return Workcounter if a frame is found with corresponding index, otherwise
 * EC_NOFRAME or EC_OTHERFRAME.
 */
int ecx_inframe(ecx_portt *port, uint8 idx, int stacknumber)
{
   uint16 l;
   int rval;
   uint8 idxf;
   ec_etherheadert *ehp;
   ec_comt *ecp;
   ec_stackT *stack;
   ec_bufT *rxbuf;

   if (!stacknumber)
   {
      stack = &(port->stack);
   }
   else
   {
      stack = &(port->redport->stack);
   }
   rval = EC_NOFRAME;
   rxbuf = &(*stack->rxbuf)[idx];
   /* check if requested index is already in buffer ? */
   if ((idx < EC_MAXBUF) && ((*stack->rxbufstat)[idx] == EC_BUF_RCVD))
   {
      l = (*rxbuf)[0] + ((uint16)((*rxbuf)[1] & 0x0f) << 8);
      /* return WKC - offset was bounds-checked on buffer insertion */
      rval = ((*rxbuf)[l] + ((uint16)(*rxbuf)[l + 1] << 8));
      /* mark as completed */
      (*stack->rxbufstat)[idx] = EC_BUF_COMPLETE;
   }
   else
   {
      pthread_mutex_lock(&(port->rx_mutex));
      /* check again if requested index is already in buffer ?
       * other task might have reveived it befor we grabbed mutex */
      if ((idx < EC_MAXBUF) && ((*stack->rxbufstat)[idx] == EC_BUF_RCVD))
      {
         l = (*rxbuf)[0] + ((uint16)((*rxbuf)[1] & 0x0f) << 8);
         /* return WKC - offset was bounds-checked on buffer insertion */
         rval = ((*rxbuf)[l] + ((uint16)(*rxbuf)[l + 1] << 8));
         /* mark as completed */
         (*stack->rxbufstat)[idx] = EC_BUF_COMPLETE;
      }
      /* non blocking call to retrieve frame from socket */
      else if (ecx_recvpkt(port, stacknumber))
      {
         rval = EC_OTHERFRAME;
         ehp = (ec_etherheadert *)(stack->tempbuf);
         /* check if it is an EtherCAT frame */
         if (ehp->etype == htons(ETH_P_ECAT))
         {
            stack->rxcnt++;
            ecp = (ec_comt *)(&(*stack->tempbuf)[ETH_HEADERSIZE]);
            l = etohs(ecp->elength) & 0x0fff;
            if (l <= EC_BUFSIZE - 2) /* Drop packet if wkc offset is outside bounds */
            {
               idxf = ecp->index;
               /* found index equals requested index ? */
               if (idxf == idx)
               {
                  /* yes, put it in the buffer array (strip ethernet header) */
                  memcpy(rxbuf, &(*stack->tempbuf)[ETH_HEADERSIZE], (*stack->txbuflength)[idx] - ETH_HEADERSIZE);
                  /* return WKC */
                  rval = ((*rxbuf)[l] + ((uint16)((*rxbuf)[l + 1]) << 8));
                  /* mark as completed */
                  (*stack->rxbufstat)[idx] = EC_BUF_COMPLETE;
                  /* store MAC source word 1 for redundant routing info */
                  (*stack->rxsa)[idx] = ntohs(ehp->sa1);
               }
               else
               {
                  /* check if index exist and someone is waiting for it */
                  if (idxf < EC_MAXBUF && (*stack->rxbufstat)[idxf] == EC_BUF_TX)
                  {
                     rxbuf = &(*stack->rxbuf)[idxf];
                     /* put it in the buffer array (strip ethernet header) */
                     memcpy(rxbuf, &(*stack->tempbuf)[ETH_HEADERSIZE], (*stack->txbuflength)[idxf] - ETH_HEADERSIZE);
                     /* mark as received */
                     (*stack->rxbufstat)[idxf] = EC_BUF_RCVD;
                     (*stack->rxsa)[idxf] = ntohs(ehp->sa1);
                  }
                  else
                  {
                     /* strange things happened */
                  }
               }
            }
         }
      }
      pthread_mutex_unlock(&(port->rx_mutex));
   }

   /* WKC if matching frame found */
   return rval;
}

/** Wait up to ECX_POLL_USEC for any of the sockets to become readable.
 * Frames already buffered from an earlier BPF read count as readable. */
static void ecx_wait_readable(ecx_portt *port)
{
   fd_set rfds;
   struct timeval tv;
   int maxfd;

   if (ecx_rawq_pending(&port->rawq) ||
       ((port->redstate != ECT_RED_NONE) && ecx_rawq_pending(&port->redport->rawq)))
   {
      return;
   }
   FD_ZERO(&rfds);
   FD_SET(port->sockhandle, &rfds);
   maxfd = port->sockhandle;
   if (port->redstate != ECT_RED_NONE)
   {
      FD_SET(port->redport->sockhandle, &rfds);
      if (port->redport->sockhandle > maxfd)
      {
         maxfd = port->redport->sockhandle;
      }
   }
   tv.tv_sec = 0;
   tv.tv_usec = ECX_POLL_USEC;
   (void)select(maxfd + 1, &rfds, NULL, NULL, &tv);
}

/** Blocking redundant receive frame function. If redundant mode is not active then
 * it skips the secondary stack and redundancy functions. In redundant mode it waits
 * for both (primary and secondary) frames to come in. The result goes in an decision
 * tree that decides, depending on the route of the packet and its possible missing arrival,
 * how to reroute the original packet to get the data in an other try.
 *
 * @param[in] port        = port context struct
 * @param[in] idx = requested index of frame
 * @param[in] timer = absolute timeout time
 * @return Workcounter if a frame is found with corresponding index, otherwise
 * EC_NOFRAME.
 */
static int ecx_waitinframe_red(ecx_portt *port, uint8 idx, osal_timert *timer)
{
   osal_timert timer2;
   int wkc = EC_NOFRAME;
   int wkc2 = EC_NOFRAME;
   int primrx, secrx;

   /* if not in redundant mode then always assume secondary is OK */
   if (port->redstate == ECT_RED_NONE)
      wkc2 = 0;
   do
   {
      /* block briefly in the kernel instead of spinning on the socket */
      ecx_wait_readable(port);
      /* only read frame if not already in */
      if (wkc <= EC_NOFRAME)
         wkc = ecx_inframe(port, idx, 0);
      /* only try secondary if in redundant mode */
      if (port->redstate != ECT_RED_NONE)
      {
         /* only read frame if not already in */
         if (wkc2 <= EC_NOFRAME)
            wkc2 = ecx_inframe(port, idx, 1);
      }
      /* wait for both frames to arrive or timeout */
   } while (((wkc <= EC_NOFRAME) || (wkc2 <= EC_NOFRAME)) && !osal_timer_is_expired(timer));
   /* only do redundant functions when in redundant mode */
   if (port->redstate != ECT_RED_NONE)
   {
      /* primrx if the received MAC source on primary socket */
      primrx = 0;
      if (wkc > EC_NOFRAME) primrx = port->rxsa[idx];
      /* secrx if the received MAC source on psecondary socket */
      secrx = 0;
      if (wkc2 > EC_NOFRAME) secrx = port->redport->rxsa[idx];

      /* primary socket got secondary frame and secondary socket got primary frame */
      /* normal situation in redundant mode */
      if (((primrx == RX_SEC) && (secrx == RX_PRIM)))
      {
         /* copy secondary buffer to primary */
         memcpy(&(port->rxbuf[idx]), &(port->redport->rxbuf[idx]), port->txbuflength[idx] - ETH_HEADERSIZE);
         wkc = wkc2;
      }
      /* primary socket got nothing or primary frame, and secondary socket got secondary frame */
      /* we need to resend TX packet */
      if (((primrx == 0) && (secrx == RX_SEC)) ||
          ((primrx == RX_PRIM) && (secrx == RX_SEC)))
      {
         /* If both primary and secondary have partial connection retransmit the primary received
          * frame over the secondary socket. The result from the secondary received frame is a combined
          * frame that traversed all slaves in standard order. */
         if ((primrx == RX_PRIM) && (secrx == RX_SEC))
         {
            /* copy primary rx to tx buffer */
            memcpy(&(port->txbuf[idx][ETH_HEADERSIZE]), &(port->rxbuf[idx]), port->txbuflength[idx] - ETH_HEADERSIZE);
         }
         osal_timer_start(&timer2, EC_TIMEOUTRET);
         /* resend secondary tx */
         ecx_outframe(port, idx, 1);
         do
         {
            /* retrieve frame */
            wkc2 = ecx_inframe(port, idx, 1);
         } while ((wkc2 <= EC_NOFRAME) && !osal_timer_is_expired(&timer2));
         if (wkc2 > EC_NOFRAME)
         {
            /* copy secondary result to primary rx buffer */
            memcpy(&(port->rxbuf[idx]), &(port->redport->rxbuf[idx]), port->txbuflength[idx] - ETH_HEADERSIZE);
            wkc = wkc2;
         }
      }
   }

   /* return WKC or EC_NOFRAME */
   return wkc;
}

/** Blocking receive frame function. Calls ec_waitinframe_red().
 * @param[in] port        = port context struct
 * @param[in] idx       = requested index of frame
 * @param[in] timeout   = timeout in us
 * @return Workcounter if a frame is found with corresponding index, otherwise
 * EC_NOFRAME.
 */
int ecx_waitinframe(ecx_portt *port, uint8 idx, int timeout)
{
   int wkc;
   osal_timert timer;

   osal_timer_start(&timer, timeout);
   wkc = ecx_waitinframe_red(port, idx, &timer);

   return wkc;
}

/** Blocking send and receive frame function. Used for non processdata frames.
 * A datagram is build into a frame and transmitted via this function. It waits
 * for an answer and returns the workcounter. The function retries if time is
 * left and the result is WKC=0 or no frame received.
 *
 * The function calls ec_outframe_red() and ec_waitinframe_red().
 *
 * @param[in] port        = port context struct
 * @param[in] idx      = index of frame
 * @param[in] timeout  = timeout in us
 * @return Workcounter or EC_NOFRAME
 */
int ecx_srconfirm(ecx_portt *port, uint8 idx, int timeout)
{
   int wkc = EC_NOFRAME;
   osal_timert timer1, timer2;

   osal_timer_start(&timer1, timeout);
   do
   {
      /* tx frame on primary and if in redundant mode a dummy on secondary */
      ecx_outframe_red(port, idx);
      if (timeout < EC_TIMEOUTRET)
      {
         osal_timer_start(&timer2, timeout);
      }
      else
      {
         /* normally use partial timeout for rx */
         osal_timer_start(&timer2, EC_TIMEOUTRET);
      }
      /* get frame from primary or if in redundant mode possibly from secondary */
      wkc = ecx_waitinframe_red(port, idx, &timer2);
      /* wait for answer with WKC>=0 or otherwise retry until timeout */
   } while ((wkc <= EC_NOFRAME) && !osal_timer_is_expired(&timer1));

   return wkc;
}
