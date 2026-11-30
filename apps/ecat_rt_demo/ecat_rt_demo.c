/*
 * ecat_rt_demo - a hard-real-time EtherCAT control loop on QNX OS 8.0.
 *
 * What it does, every cycle (default 1 ms):
 *   1. sleeps until an absolute deadline with clock_nanosleep(TIMER_ABSTIME)
 *      in a SCHED_FIFO thread, and records how late it woke up;
 *   2. computes outputs: a running-light pattern for digital-output slaves
 *      and a closed-loop position controller for each servo axis
 *      (two axes trace a circle: axis 1 follows sin, axis 2 follows cos);
 *   3. exchanges the process image with all slaves in one LRW frame
 *      (ecx_send_processdata / ecx_receive_processdata) and records the
 *      round-trip time and the working counter;
 *   4. checks that digital inputs wired back to the outputs (the "io" slave)
 *      return exactly the pattern sent in the previous cycle.
 *
 * At the end it prints a latency/round-trip report with percentiles, so the
 * same binary can be used to compare QNX against a general-purpose OS on the
 * same hardware.
 *
 * QNX-specific features (guarded by __QNX__):
 *   -T pulse  (default on QNX) wake the loop with a periodic timer that sends a
 *             pulse to a private channel (timer_create + SIGEV_PULSE +
 *             MsgReceivePulse). Timers expire on the system tick; a periodic
 *             timer stays phase-locked to it, while a clock_nanosleep()
 *             deadline lands at a random tick phase and wakes up to one tick
 *             late. (The tick is not exactly 1 ms on PC hardware, so pulse
 *             mode has no absolute deadline; the report's cycle-period jitter,
 *             measured in both modes, is the fair comparison.)
 *   -T sleep  clock_nanosleep(TIMER_ABSTIME) as on other systems;
 *   -t <ns>   try to set the system tick with ClockPeriod() (QNX OS 8.0 on
 *             the QEMU image answers "Not supported");
 *   -C <cpu>  pin the control thread with ThreadCtl(_NTO_TCTL_RUNMASK);
 *   memory is locked with mlockall() so no page fault can hit the loop.
 *
 * Usage: ecat_rt_demo <ifname> [-c cycle_us] [-d seconds] [-p prio]
 *                     [-C cpu] [-T pulse|sleep] [-t tick_ns] [-o trace.csv] [-q]
 *   ifname is a NIC (e.g. vtnet1) or udp:<ip>:<port> for the simulator.
 *
 * Part of soem-qnx (https://github.com/softkleenex/soem-qnx). GPLv3.
 */

#include "soem/soem.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNX__
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#endif

#if defined(__APPLE__)
/* macOS (host-side testing only) lacks clock_nanosleep() */
#ifndef TIMER_ABSTIME
#define TIMER_ABSTIME 1
#endif
static int clock_nanosleep(clockid_t clk, int flags, const struct timespec *t, struct timespec *rem)
{
   struct timespec now, rel;
   (void)rem;
   if (!(flags & TIMER_ABSTIME))
      return nanosleep(t, NULL);
   clock_gettime(clk, &now);
   rel.tv_sec = t->tv_sec - now.tv_sec;
   rel.tv_nsec = t->tv_nsec - now.tv_nsec;
   if (rel.tv_nsec < 0)
   {
      rel.tv_sec--;
      rel.tv_nsec += 1000000000L;
   }
   return rel.tv_sec < 0 ? 0 : nanosleep(&rel, NULL);
}
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define IO_PRODUCT    0x00010001u
#define AXIS_PRODUCT  0x00020001u
#define MAX_AXES      4
#define HIST_US       20000 /* histogram range: 0..20 ms in 1 us bins */
#define RT_STACK_SIZE (256 * 1024)

typedef struct
{
   /* configuration */
   const char *ifname;
   int cycle_us;
   int duration_s;
   int prio;
   int cpu;
   long tick_ns;
   int use_pulse; /* QNX: periodic timer pulse instead of clock_nanosleep */
   const char *trace_path;
   int quiet;

   /* EtherCAT */
   ecx_contextt ctx;
   uint8 iomap[4096];
   int expected_wkc;
   int io_slave;
   int axis_slave[MAX_AXES];
   int naxes;

   /* statistics, written by the RT thread only */
   volatile long cycles;
   volatile long wkc_errors;
   volatile long overruns;
   long stall_max; /* longest gap between two consecutive wake-ups */
   long per_min, per_max, per_n;
   double per_sum;
   uint32 per_hist[HIST_US + 1]; /* |period - cycle| in us */
   volatile long loop_errors;
   volatile long loop_checked;
   volatile int last_wkc;
   volatile int32 last_pos[MAX_AXES];
   volatile double track_err_max;
   double track_err_sq;
   long lat_min, lat_max, rtt_min, rtt_max;
   double lat_sum, rtt_sum;
   uint32 lat_hist[HIST_US + 1];
   uint32 rtt_hist[HIST_US + 1];
   FILE *trace;
   volatile int stop;
} demo_t;

static demo_t demo;

static void on_signal(int sig)
{
   (void)sig;
   demo.stop = 1;
}

static long ts_diff_ns(const struct timespec *a, const struct timespec *b)
{
   return (long)(a->tv_sec - b->tv_sec) * 1000000000L + (a->tv_nsec - b->tv_nsec);
}

static void ts_add_ns(struct timespec *t, long ns)
{
   t->tv_nsec += ns;
   while (t->tv_nsec >= 1000000000L)
   {
      t->tv_nsec -= 1000000000L;
      t->tv_sec++;
   }
}

static void hist_add(uint32 *hist, long us)
{
   if (us < 0)
      us = 0;
   if (us > HIST_US)
      us = HIST_US;
   hist[us]++;
}

static long hist_percentile(const uint32 *hist, long total, double p)
{
   long target = (long)ceil(total * p);
   long acc = 0;
   int i;
   for (i = 0; i <= HIST_US; i++)
   {
      acc += hist[i];
      if (acc >= target)
         return i;
   }
   return HIST_US;
}

/* ------------------------------------------------------------------------ */
/* Process data helpers                                                     */
/* ------------------------------------------------------------------------ */

static int32 rd_i32(const uint8 *p)
{
   return (int32)((uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24));
}
static void wr_u16(uint8 *p, uint16 v)
{
   p[0] = (uint8)v;
   p[1] = (uint8)(v >> 8);
}
static void wr_i32(uint8 *p, int32 v)
{
   uint32 u = (uint32)v;
   p[0] = (uint8)u;
   p[1] = (uint8)(u >> 8);
   p[2] = (uint8)(u >> 16);
   p[3] = (uint8)(u >> 24);
}

/* Axis process image (see sim/ecatsim.py AxisDevice):
 *   outputs: controlword u16, target velocity i32
 *   inputs:  statusword u16, actual position i32, actual velocity i32 */
#define AXIS_AMPLITUDE 200000.0 /* counts */
#define AXIS_FREQ_HZ   0.25
#define AXIS_KP        20.0 /* 1/s, position loop gain */

#define AXIS_RAMP_S    2.0 /* s, amplitude fade-in so the motion starts smoothly */

static double axis_reference(int n, double t, double *dref)
{
   double w = 2.0 * M_PI * AXIS_FREQ_HZ;
   double phase = (n % 2) ? M_PI / 2.0 : 0.0; /* axis 2 = cos -> circle */
   double u = t / AXIS_RAMP_S, r = 1.0, dr = 0.0;
   if (u < 1.0)
   {
      /* smoothstep ramp r(u) = 3u^2 - 2u^3, zero slope at both ends */
      r = u * u * (3.0 - 2.0 * u);
      dr = 6.0 * u * (1.0 - u) / AXIS_RAMP_S;
   }
   *dref = AXIS_AMPLITUDE * (r * w * cos(w * t + phase) + dr * sin(w * t + phase));
   return AXIS_AMPLITUDE * r * sin(w * t + phase);
}

/* ------------------------------------------------------------------------ */
/* The real-time cycle                                                      */
/* ------------------------------------------------------------------------ */

static void *rt_thread(void *arg)
{
   demo_t *d = arg;
   struct timespec next, now, done, start, last;
   int have_last = 0;
   long cycle_ns = (long)d->cycle_us * 1000L;
   long max_cycles = (long)d->duration_s * 1000000L / d->cycle_us;
   uint8 pattern = 0x01, prev_pattern = 0;
   int have_prev = 0;
   int i;

#ifdef __QNX__
   if (d->cpu >= 0)
   {
      if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << d->cpu)) == -1)
         perror("ThreadCtl(_NTO_TCTL_RUNMASK)");
   }
#endif

#ifdef __QNX__
   int chid = -1, coid = -1;
   timer_t timer;
   struct _pulse pulse;
   if (d->use_pulse)
   {
      struct sigevent ev;
      struct itimerspec its;
      chid = ChannelCreate(_NTO_CHF_PRIVATE);
      coid = chid == -1 ? -1 : ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
      SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL, 0);
      its.it_value.tv_sec = its.it_interval.tv_sec = 0;
      its.it_value.tv_nsec = its.it_interval.tv_nsec = cycle_ns;
      if (coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 ||
          timer_settime(timer, 0, &its, NULL) == -1)
      {
         perror("periodic pulse timer (falling back to clock_nanosleep)");
         d->use_pulse = 0;
      }
      else
      {
         /* anchor the ideal cycle grid at the first expiry */
         MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL);
         clock_gettime(CLOCK_MONOTONIC, &next);
      }
   }
   if (!d->use_pulse)
#endif
   {
      clock_gettime(CLOCK_MONOTONIC, &next);
      ts_add_ns(&next, cycle_ns);
   }
   start = next;

   while (!d->stop && (max_cycles <= 0 || d->cycles < max_cycles))
   {
      long lat_ns, rtt_ns;
      int wkc;
      double t;

      long lat_abs, jit_ns = 0;
#ifdef __QNX__
      if (d->use_pulse)
         MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL);
      else
#endif
         clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
      clock_gettime(CLOCK_MONOTONIC, &now);
      lat_ns = ts_diff_ns(&now, &next);
      if (have_last)
      {
         /* cycle-period jitter, the same measure in both wake-up modes */
         long period = ts_diff_ns(&now, &last), pj = period - cycle_ns;
         if (pj < 0)
            pj = -pj;
         if (pj < d->per_min)
            d->per_min = pj;
         if (pj > d->per_max)
            d->per_max = pj;
         if (period > d->stall_max)
            d->stall_max = period;
         d->per_sum += pj;
         d->per_n++;
         hist_add(d->per_hist, pj / 1000);
         jit_ns = pj;
#ifdef __QNX__
         /* a pending timer pulse is not queued twice: count merged expiries */
         if (d->use_pulse && period > cycle_ns + cycle_ns / 2)
            d->overruns += (period + cycle_ns / 2) / cycle_ns - 1;
#endif
      }
      last = now;
      have_last = 1;
#ifdef __QNX__
      if (d->use_pulse)
      {
         lat_ns = 0; /* no absolute deadline in pulse mode */
         next = now;
      }
#endif
      lat_abs = lat_ns < 0 ? -lat_ns : lat_ns;
      t = ts_diff_ns(&next, &start) * 1e-9;

      /* --- compute outputs --- */
      if (d->io_slave)
      {
         ec_slavet *s = &d->ctx.slavelist[d->io_slave];
         s->outputs[0] = pattern;
      }
      for (i = 0; i < d->naxes; i++)
      {
         ec_slavet *s = &d->ctx.slavelist[d->axis_slave[i]];
         double dref, ref = axis_reference(i, t, &dref);
         int32 pos = rd_i32(s->inputs + 2);
         double err = ref - pos;
         double vcmd = dref + AXIS_KP * err;
         wr_u16(s->outputs, 0x0001); /* enable */
         wr_i32(s->outputs + 2, (int32)vcmd);
         if (t > 0.2) /* skip the first cycles while the loop settles */
         {
            double ae = fabs(err);
            if (ae > d->track_err_max)
               d->track_err_max = ae;
            d->track_err_sq += err * err;
         }
         d->last_pos[i] = pos;
      }

      /* --- exchange process data --- */
      ecx_send_processdata(&d->ctx);
      wkc = ecx_receive_processdata(&d->ctx, EC_TIMEOUTRET);
      clock_gettime(CLOCK_MONOTONIC, &done);
      rtt_ns = ts_diff_ns(&done, &now);

      /* --- checks and statistics --- */
      d->last_wkc = wkc;
      if (wkc < d->expected_wkc)
         d->wkc_errors++;
      if (d->io_slave && wkc >= d->expected_wkc)
      {
         uint8 in = d->ctx.slavelist[d->io_slave].inputs[0];
         if (have_prev)
         {
            d->loop_checked++;
            if (in != prev_pattern)
               d->loop_errors++;
         }
         prev_pattern = pattern;
         have_prev = 1;
      }
      else
      {
         have_prev = 0;
      }
      pattern = (uint8)((pattern << 1) | (pattern >> 7));

      if (lat_abs < d->lat_min)
         d->lat_min = lat_abs;
      if (lat_abs > d->lat_max)
         d->lat_max = lat_abs;
      if (rtt_ns < d->rtt_min)
         d->rtt_min = rtt_ns;
      if (rtt_ns > d->rtt_max)
         d->rtt_max = rtt_ns;
      d->lat_sum += lat_abs;
      d->rtt_sum += rtt_ns;
      hist_add(d->lat_hist, lat_abs / 1000);
      hist_add(d->rtt_hist, rtt_ns / 1000);
      if (d->trace && d->naxes)
      {
         fprintf(d->trace, "%.6f,%ld,%ld,%d", t, lat_ns, rtt_ns, wkc);
         for (i = 0; i < d->naxes; i++)
            fprintf(d->trace, ",%d", (int)d->last_pos[i]);
         fprintf(d->trace, ",%ld\n", jit_ns);
      }
      d->cycles++;

      /* --- next deadline; count and skip missed cycles --- */
      ts_add_ns(&next, cycle_ns);
      clock_gettime(CLOCK_MONOTONIC, &now);
#ifdef __QNX__
      if (d->use_pulse)
         continue; /* late cycles show up as merged pulses (see above) */
#endif
      while (ts_diff_ns(&now, &next) > 0)
      {
         d->overruns++;
         ts_add_ns(&next, cycle_ns);
      }
   }
#ifdef __QNX__
   if (d->use_pulse)
   {
      timer_delete(timer);
      ConnectDetach(coid);
      ChannelDestroy(chid);
   }
#endif
   d->stop = 1;
   return NULL;
}

/* ------------------------------------------------------------------------ */
/* Setup                                                                    */
/* ------------------------------------------------------------------------ */

static int bring_up(demo_t *d)
{
   ecx_contextt *ctx = &d->ctx;
   ec_groupt *grp = &ctx->grouplist[0];
   int i;

   if (!ecx_init(ctx, d->ifname))
   {
      fprintf(stderr, "ecx_init(%s) failed: no access to the NIC/transport\n", d->ifname);
      return 0;
   }
   if (ecx_config_init(ctx) <= 0)
   {
      fprintf(stderr, "no EtherCAT slaves found on %s\n", d->ifname);
      return 0;
   }
   ecx_config_map_group(ctx, d->iomap, 0);
   ecx_configdc(ctx);
   d->expected_wkc = grp->outputsWKC * 2 + grp->inputsWKC;

   printf("%d slave(s) on %s, process image %u out + %u in bytes, expected WKC %d\n",
          ctx->slavecount, d->ifname, grp->Obytes, grp->Ibytes, d->expected_wkc);
   for (i = 1; i <= ctx->slavecount; i++)
   {
      ec_slavet *s = &ctx->slavelist[i];
      const char *role = "";
      if (s->eep_id == IO_PRODUCT && !d->io_slave)
      {
         d->io_slave = i;
         role = "  <- digital I/O loopback";
      }
      else if (s->eep_id == AXIS_PRODUCT && d->naxes < MAX_AXES)
      {
         d->axis_slave[d->naxes++] = i;
         role = d->naxes == 1 ? "  <- axis X" : (d->naxes == 2 ? "  <- axis Y" : "  <- axis");
      }
      printf("  #%d %-24s vendor 0x%08x product 0x%08x  %3u/%3u bits%s\n", i, s->name,
             (unsigned)s->eep_man, (unsigned)s->eep_id, s->Obits, s->Ibits, role);
   }

   ecx_statecheck(ctx, 0, EC_STATE_SAFE_OP, EC_TIMEOUTSTATE * 4);
   ecx_send_processdata(ctx);
   ecx_receive_processdata(ctx, EC_TIMEOUTRET);
   ctx->slavelist[0].state = EC_STATE_OPERATIONAL;
   ecx_writestate(ctx, 0);
   for (i = 0; i < 40; i++)
   {
      ecx_send_processdata(ctx);
      ecx_receive_processdata(ctx, EC_TIMEOUTRET);
      ecx_statecheck(ctx, 0, EC_STATE_OPERATIONAL, 50000);
      if (ctx->slavelist[0].state == EC_STATE_OPERATIONAL)
      {
         printf("all slaves OPERATIONAL\n");
         return 1;
      }
   }
   ecx_readstate(ctx);
   for (i = 1; i <= ctx->slavecount; i++)
   {
      ec_slavet *s = &ctx->slavelist[i];
      if (s->state != EC_STATE_OPERATIONAL)
         fprintf(stderr, "slave %d state 0x%02x AL status 0x%04x (%s)\n", i, s->state,
                 s->ALstatuscode, ec_ALstatuscode2string(s->ALstatuscode));
   }
   return 0;
}

static void shut_down(demo_t *d)
{
   d->ctx.slavelist[0].state = EC_STATE_INIT;
   ecx_writestate(&d->ctx, 0);
   ecx_close(&d->ctx);
}

static void report(demo_t *d)
{
   long n = d->cycles;
   if (n == 0)
   {
      printf("no cycles executed\n");
      return;
   }
   printf("\n=== ecat_rt_demo report: %ld cycles of %d us on %s ===\n", n, d->cycle_us, d->ifname);
   if (d->per_n)
      printf("cycle jitter     min %6.1f  avg %6.1f  p99 %6ld  p99.9 %6ld  max %7.1f us  (|period - %d us|)\n",
             d->per_min / 1000.0, d->per_sum / d->per_n / 1000.0,
             hist_percentile(d->per_hist, d->per_n, 0.99), hist_percentile(d->per_hist, d->per_n, 0.999),
             d->per_max / 1000.0, d->cycle_us);
   if (!d->use_pulse)
      printf("wake-up latency  min %6.1f  avg %6.1f  p99 %6ld  p99.9 %6ld  max %7.1f us  (after the deadline)\n",
             d->lat_min / 1000.0, d->lat_sum / n / 1000.0, hist_percentile(d->lat_hist, n, 0.99),
             hist_percentile(d->lat_hist, n, 0.999), d->lat_max / 1000.0);
   printf("frame round-trip min %6.1f  avg %6.1f  p99 %6ld  p99.9 %6ld  max %7.1f us\n",
          d->rtt_min / 1000.0, d->rtt_sum / n / 1000.0, hist_percentile(d->rtt_hist, n, 0.99),
          hist_percentile(d->rtt_hist, n, 0.999), d->rtt_max / 1000.0);
   printf("overruns %ld   WKC errors %ld (expected WKC %d)\n", d->overruns, d->wkc_errors,
          d->expected_wkc);
   printf("longest gap      %.1f us between two cycles\n", d->stall_max / 1000.0);
   if (d->io_slave)
      printf("I/O loopback     %ld checked, %ld mismatches\n", d->loop_checked, d->loop_errors);
   if (d->naxes)
   {
      long tracked = n - (long)(0.2e6 / d->cycle_us);
      double rms = tracked > 0 ? sqrt(d->track_err_sq / (tracked * d->naxes)) : 0.0;
      printf("axis tracking    rms %.0f  max %.0f counts (amplitude %.0f)\n", rms, d->track_err_max,
             AXIS_AMPLITUDE);
   }
}

static void usage(const char *prog)
{
   fprintf(stderr,
           "usage: %s <ifname|udp:ip:port> [-c cycle_us] [-d seconds] [-p prio]\n"
           "          [-C cpu] [-T pulse|sleep] [-t tick_ns] [-o trace.csv] [-q]\n",
           prog);
}

int main(int argc, char *argv[])
{
   demo_t *d = &demo;
   pthread_attr_t attr;
   struct sched_param sp;
   pthread_t th;
   int opt, rc;

   memset(d, 0, sizeof(*d));
   d->cycle_us = 1000;
   d->duration_s = 10;
   d->prio = 60;
   d->cpu = -1;
#ifdef __QNX__
   d->use_pulse = 1;
#endif
   d->lat_min = d->rtt_min = d->per_min = 1L << 40;
   if (argc < 2 || argv[1][0] == '-')
   {
      usage(argv[0]);
      return 2;
   }
   d->ifname = argv[1];
   optind = 2;
   while ((opt = getopt(argc, argv, "c:d:p:C:T:t:o:q")) != -1)
   {
      switch (opt)
      {
      case 'c': d->cycle_us = atoi(optarg); break;
      case 'd': d->duration_s = atoi(optarg); break;
      case 'p': d->prio = atoi(optarg); break;
      case 'C': d->cpu = atoi(optarg); break;
      case 't': d->tick_ns = atol(optarg); break;
      case 'T': d->use_pulse = strcmp(optarg, "pulse") == 0; break;
      case 'o': d->trace_path = optarg; break;
      case 'q': d->quiet = 1; break;
      default: usage(argv[0]); return 2;
      }
   }
   if (d->cycle_us < 100)
   {
      fprintf(stderr, "cycle must be >= 100 us\n");
      return 2;
   }
   signal(SIGINT, on_signal);
   signal(SIGTERM, on_signal);

#if defined(MCL_CURRENT) && defined(MCL_FUTURE)
   if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
      perror("mlockall (continuing without locked memory)");
#endif
#ifdef __QNX__
   if (d->tick_ns > 0)
   {
      struct _clockperiod cp = {(unsigned long)d->tick_ns, 0};
      if (ClockPeriod(CLOCK_REALTIME, &cp, NULL, 0) == -1)
         perror("ClockPeriod");
      else
         printf("system tick set to %ld ns\n", d->tick_ns);
   }
#endif

   if (!bring_up(d))
   {
      ecx_close(&d->ctx);
      return 1;
   }
   if (d->trace_path)
   {
      d->trace = fopen(d->trace_path, "w");
      if (d->trace)
         fprintf(d->trace, "t,latency_ns,rtt_ns,wkc%s%s,jitter_ns\n", d->naxes > 0 ? ",x" : "",
                 d->naxes > 1 ? ",y" : "");
   }

   pthread_attr_init(&attr);
   /* With mlockall(MCL_FUTURE) every page of the stack is locked up front, so
    * use a small explicit stack instead of the (often 8 MiB) default, which
    * can exceed the locked-memory limit and make pthread_create fail. */
   pthread_attr_setstacksize(&attr, RT_STACK_SIZE);
   pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
   pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
   memset(&sp, 0, sizeof(sp));
   sp.sched_priority = d->prio;
   pthread_attr_setschedparam(&attr, &sp);
   rc = pthread_create(&th, &attr, rt_thread, d);
   if (rc == EPERM)
   {
      fprintf(stderr, "warning: no permission for SCHED_FIFO priority %d, running at normal priority\n",
              d->prio);
      pthread_attr_setinheritsched(&attr, PTHREAD_INHERIT_SCHED);
      rc = pthread_create(&th, &attr, rt_thread, d);
   }
   pthread_attr_destroy(&attr);
   if (rc != 0)
   {
      fprintf(stderr, "pthread_create: %s\n", strerror(rc));
      shut_down(d);
      return 1;
   }
   printf("control loop running: %d us cycle, SCHED_FIFO priority %d, %d s, woken by %s\n",
          d->cycle_us, d->prio, d->duration_s,
          d->use_pulse ? "a periodic timer pulse" : "clock_nanosleep");

   while (!d->stop)
   {
      sleep(1);
      if (!d->quiet)
      {
         int i;
         printf("t=%5.1fs cycles=%-7ld wkc=%d/%d late(max)=%6.1fus rtt(max)=%6.1fus ovr=%ld",
                d->cycles * d->cycle_us / 1e6, d->cycles, d->last_wkc, d->expected_wkc,
                d->lat_max / 1000.0, d->rtt_max / 1000.0, d->overruns);
         for (i = 0; i < d->naxes; i++)
            printf(" %c=%+7d", i == 0 ? 'X' : (i == 1 ? 'Y' : 'Z'), (int)d->last_pos[i]);
         printf("\n");
         fflush(stdout);
      }
   }
   pthread_join(th, NULL);
   if (d->trace)
      fclose(d->trace);
   report(d);
   shut_down(d);
   return (d->wkc_errors == 0 && d->loop_errors == 0) ? 0 : 3;
}
