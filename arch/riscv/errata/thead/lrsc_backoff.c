// SPDX-License-Identifier: GPL-2.0-only
/*
 * LR/SC contention backoff
 *
 * Each LR/SC sequence increments a counter that its address hashes to, and
 * decrements it at the end. When many sequences on the same counter are in
 * progress, a new sequence waits for a short time before it starts. The
 * counters use AMOs, so they cannot become contended LR/SC sequences.
 */
#include <linux/cache.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/time64.h>
#include <asm/csr.h>
#include <asm/errata_list.h>

#define LRSC_BACKOFF_COUNTERS	128
#define LRSC_BACKOFF_THRESHOLD	64
/* The delay is between 1 and 5 units of 100 ns. */
#define LRSC_BACKOFF_DELAY_STEPS	5
#define LRSC_BACKOFF_DELAY_NS	100

static struct {
	int count;
} ____cacheline_aligned_in_smp lrsc_backoff_counters[LRSC_BACKOFF_COUNTERS];

/* Thomas Wang's 64-bit integer hash */
static __always_inline unsigned long lrsc_backoff_hash(unsigned long key)
{
	key = (~key) + (key << 21);
	key ^= key >> 24;
	key = (key + (key << 3)) + (key << 8);
	key ^= key >> 14;
	key = (key + (key << 2)) + (key << 4);
	key ^= key >> 28;
	return key + (key << 31);
}

/* Wait without calling functions that can be traced. */
static __always_inline void lrsc_backoff_delay(unsigned int steps)
{
	unsigned long ticks = steps * riscv_timebase /
			      (NSEC_PER_SEC / LRSC_BACKOFF_DELAY_NS);
	unsigned long start = csr_read(CSR_TIME);

	while (csr_read(CSR_TIME) - start < ticks)
		barrier();
}

static __always_inline int *lrsc_backoff_counter(unsigned long addr)
{
	return &lrsc_backoff_counters[lrsc_backoff_hash(addr) %
				     LRSC_BACKOFF_COUNTERS].count;
}

/* Called through lrsc_backoff_enter_tramp. */
noinstr void lrsc_backoff_enter(unsigned long addr)
{
	int *count = lrsc_backoff_counter(addr);
	int old;

	asm volatile("amoadd.w %0, %2, %1"
		     : "=r" (old), "+A" (*count) : "r" (1) : "memory");

	if (unlikely(old + 1 >= LRSC_BACKOFF_THRESHOLD))
		lrsc_backoff_delay((old + 1) % LRSC_BACKOFF_DELAY_STEPS + 1);
}

/* Called through lrsc_backoff_exit_tramp. */
noinstr void lrsc_backoff_exit(unsigned long addr)
{
	asm volatile("amoadd.w zero, %1, %0"
		     : "+A" (*lrsc_backoff_counter(addr)) : "r" (-1) : "memory");
}
