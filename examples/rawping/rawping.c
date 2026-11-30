/*
 * rawping - minimal raw-Ethernet round-trip test for QNX OS 8.0 (io-sock BPF).
 *
 * Companion example for docs/CODELAB.md. It sends N Ethernet frames with
 * EtherType 0x88B5 (IEEE 802 "local experimental") through /dev/bpf on the
 * given NIC and waits for each one to come back from a peer that swaps the
 * MAC addresses (examples/rawping/echo_peer.py, wired to the NIC with QEMU's
 * -netdev dgram). It prints min/avg/max round-trip time.
 *
 *   rawping <ifname> [count] [interval_us]
 *
 * Builds unchanged on QNX 8.0, FreeBSD and macOS (all provide bpf(4)).
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx). GPLv3.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <net/bpf.h>
#include <net/if.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ETHERTYPE_EXP 0x88B5

static int bpf_open(const char *ifname, u_int *buflen)
{
   /* accept only our EtherType */
   static struct bpf_insn filter[] = {
       BPF_STMT(BPF_LD + BPF_H + BPF_ABS, 12),
       BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, ETHERTYPE_EXP, 0, 1),
       BPF_STMT(BPF_RET + BPF_K, (u_int)-1),
       BPF_STMT(BPF_RET + BPF_K, 0),
   };
   struct bpf_program prog = {sizeof(filter) / sizeof(filter[0]), filter};
   struct ifreq ifr;
   u_int one = 1;
   int fd = open("/dev/bpf", O_RDWR);
   int i;

   for (i = 0; fd < 0 && i < 64; i++) /* systems without a cloning /dev/bpf */
   {
      char dev[16];
      snprintf(dev, sizeof(dev), "/dev/bpf%d", i);
      fd = open(dev, O_RDWR);
   }
   if (fd < 0)
   {
      perror("open /dev/bpf");
      return -1;
   }
   memset(&ifr, 0, sizeof(ifr));
   strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
   if (ioctl(fd, BIOCSETIF, &ifr) < 0 ||    /* attach to the NIC */
       ioctl(fd, BIOCIMMEDIATE, &one) < 0 || /* no batching */
       ioctl(fd, BIOCSHDRCMPLT, &one) < 0 || /* we write the source MAC */
       ioctl(fd, BIOCPROMISC, NULL) < 0 ||   /* replies go to our made-up MAC */
       ioctl(fd, BIOCSETF, &prog) < 0 ||     /* kernel-side filter */
       ioctl(fd, BIOCGBLEN, buflen) < 0)     /* read() must use this size */
   {
      perror("bpf ioctl");
      close(fd);
      return -1;
   }
#ifdef BIOCSDIRECTION
   {
      u_int dir = BPF_D_IN; /* don't capture our own transmissions */
      ioctl(fd, BIOCSDIRECTION, &dir);
   }
#endif
   return fd;
}

static double now_us(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

int main(int argc, char *argv[])
{
   const char *ifname;
   int count, interval_us, fd, seq, got = 0;
   u_int buflen;
   uint8_t frame[64], *buf;
   double rtt, sum = 0, min = 1e12, max = 0;

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s <ifname> [count] [interval_us]\n", argv[0]);
      return 2;
   }
   ifname = argv[1];
   count = argc > 2 ? atoi(argv[2]) : 10;
   interval_us = argc > 3 ? atoi(argv[3]) : 100000;
   fd = bpf_open(ifname, &buflen);
   if (fd < 0)
      return 1;
   buf = malloc(buflen);

   for (seq = 0; seq < count; seq++)
   {
      double t0 = now_us(), deadline = t0 + 1e6;
      int done = 0;

      memset(frame, 0, sizeof(frame));
      memset(frame, 0xff, 6);                                         /* dst: broadcast */
      memcpy(frame + 6, "\x02\x00\x00\x00\x00\x01", 6);               /* src: local MAC */
      frame[12] = ETHERTYPE_EXP >> 8;
      frame[13] = ETHERTYPE_EXP & 0xff;
      memcpy(frame + 14, &seq, sizeof(seq));
      if (write(fd, frame, sizeof(frame)) != (ssize_t)sizeof(frame))
      {
         perror("write");
         return 1;
      }
      while (!done && now_us() < deadline)
      {
         fd_set rf;
         struct timeval tv = {0, 100000};
         ssize_t n, off = 0;
         FD_ZERO(&rf);
         FD_SET(fd, &rf);
         if (select(fd + 1, &rf, NULL, NULL, &tv) <= 0)
            continue;
         n = read(fd, buf, buflen);
         /* one read() may return several packets, each with a bpf_hdr */
         while (off + (ssize_t)sizeof(struct bpf_hdr) <= n)
         {
            struct bpf_hdr *bh = (struct bpf_hdr *)(buf + off);
            uint8_t *pkt = buf + off + bh->bh_hdrlen;
            int rseq;
            memcpy(&rseq, pkt + 14, sizeof(rseq));
            if (bh->bh_caplen >= 18 && rseq == seq && pkt[0] == 0x02)
            {
               rtt = now_us() - t0;
               sum += rtt;
               if (rtt < min)
                  min = rtt;
               if (rtt > max)
                  max = rtt;
               got++;
               done = 1;
               printf("reply seq=%d rtt=%.1f us\n", seq, rtt);
            }
            off += BPF_WORDALIGN(bh->bh_hdrlen + bh->bh_caplen);
         }
      }
      if (!done)
         printf("timeout seq=%d\n", seq);
      usleep(interval_us);
   }
   printf("%s: %d/%d replies", ifname, got, count);
   if (got)
      printf(", rtt min/avg/max = %.1f/%.1f/%.1f us", min, sum / got, max);
   printf("\n");
   close(fd);
   free(buf);
   return got == count ? 0 : 1;
}
