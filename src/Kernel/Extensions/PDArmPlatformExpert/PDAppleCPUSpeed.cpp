// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Core cluster speeds on the M4 MacBook Air (j713, t8132).
 *
 * m1n1 leaves the clusters at a middle level (E 2172 MHz, P 2352 MHz) and nothing changed that. Each
 * cluster has one register at its base + 0x20020: a level in the low five bits, taken when bit 25 is
 * set with it, and bit 31 while the change is under way (facts from m1n1's src/cpufreq.c). The hardware
 * picks the voltage for a level.
 *
 * Ten times a second each cluster's work is added up: half a core's worth in the last interval takes
 * the cluster to the fast level at once, a second with less than a fifth of a core's takes it back.
 * The Air has no fan, so the fast levels stay below the table's top ones.
 *
 * pdcpufreq=1 turns this on, 2 only logs the levels found. pdcpue=N and pdcpup=N set the fast levels.
 */
#include <IOKit/IOCPU.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <arm/machine_routines.h>
#include <pexpert/pexpert.h>
#include "PDAppleCPUSpeed.h"
#include "PDAppleWatchdog.h"

extern "C" kern_return_t processor_info(processor_t, processor_flavor_t, host_t *, processor_info_t, mach_msg_type_number_t *);

#define kLevelReg	0x20
#define kLevelMask	0x1fULL
#define kLevelSet	(1ULL << 25)
#define kLevelBusy	(1ULL << 31)
#define kIntervalMs	100
#define kQuietIntervals	10
#define kMaxCores	10

struct speed_cluster {
	const char *name;
	uint64_t phys;
	cluster_type_t type;
	const uint16_t *mhz;	// by level, from 1
	unsigned int levels;	// highest level this driver sets
	unsigned int fast, slow, now, quiet;
	volatile uint64_t *reg;
};

// t8132.dtsi's opp-table-e and opp-table-p, without the levels it marks turbo
static const uint16_t kMhzE[] = { 0, 900, 1080, 1476, 1860, 2172, 2496, 2808 };
static const uint16_t kMhzP[] = { 0, 912, 1260, 1512, 1800, 2088, 2352, 2616, 2868, 3096, 3300, 3468, 3624, 3756,
	3876, 3936, 3984, 4044, 4104 };

static struct speed_cluster sClusters[] = {
	{ "E", 0x210e20000ULL, CLUSTER_TYPE_E, kMhzE, 7, 7 },
	{ "P", 0x211e20000ULL, CLUSTER_TYPE_P, kMhzP, 18, 14 },
};
static processor_t sCores[kMaxCores];
static struct speed_cluster *sCoreCluster[kMaxCores];
static uint32_t sIdle[kMaxCores], sTotal[kMaxCores];
static unsigned int sCount;
static thread_call_t sTick;

static bool
level_settled(struct speed_cluster *c)
{
	for (int t = 0; t < 400; t++) {
		if ((*c->reg & kLevelBusy) == 0) return true;
		IODelay(1);
	}
	return false;
}

static bool
level_set(struct speed_cluster *c, unsigned int level)
{
	if (level == c->now) return true;
	if (!level_settled(c)) return false;
	*c->reg = (*c->reg & ~kLevelMask) | kLevelSet | level;
	__asm__ volatile ("dsb sy" ::: "memory");
	if (!level_settled(c)) return false;
	c->now = level;
	return true;
}

static void
tick_again(void)
{
	uint64_t deadline;

	clock_interval_to_deadline(kIntervalMs, NSEC_PER_MSEC, &deadline);
	thread_call_enter_delayed(sTick, deadline);
}

static void
speed_tick(thread_call_param_t, thread_call_param_t)
{
	unsigned int work[2] = { 0, 0 };

	for (unsigned int i = 0; i < sCount; i++) {
		processor_cpu_load_info_data_t load;
		mach_msg_type_number_t n = PROCESSOR_CPU_LOAD_INFO_COUNT;
		host_t host;

		if (sCores[i] == NULL || processor_info(sCores[i], PROCESSOR_CPU_LOAD_INFO, &host, (processor_info_t)&load, &n) != KERN_SUCCESS)
			continue;

		uint32_t idle = load.cpu_ticks[CPU_STATE_IDLE];
		uint32_t total = idle + load.cpu_ticks[CPU_STATE_USER] + load.cpu_ticks[CPU_STATE_SYSTEM];
		// a core that never left its thread has not been accounted yet: no idle time means it was busy
		uint32_t spent = total - sTotal[i], rested = idle - sIdle[i];
		uint32_t interval = kIntervalMs / 10;	// the counters are in 10 ms ticks
		unsigned int busy = rested >= interval ? 0 : 100 - rested * 100 / interval;

		if (spent > interval && rested < spent) busy = 100 - rested * 100 / spent;
		sTotal[i] = total;
		sIdle[i] = idle;

		work[sCoreCluster[i] - sClusters] += busy;
	}
	for (unsigned int k = 0; k < 2; k++) {
		struct speed_cluster *c = &sClusters[k];
		unsigned int want = c->now;

		if (work[k] >= 50) {
			want = c->fast;
			c->quiet = 0;
		} else if (work[k] >= 20) {
			c->quiet = 0;
		} else if (++c->quiet >= kQuietIntervals) {
			want = c->slow;
		}
		if (!level_set(c, want)) {
			IOLog("PDAppleCPUSpeed: %s cluster did not take level %u (0x%llx), leaving the speeds alone\n",
			    c->name, want, (unsigned long long)*c->reg);
			return;
		}
	}
	tick_again();
}

void
PDAppleCPUSpeed_start(IOCPU *const *cpus, unsigned int count)
{
	const ml_topology_info_t *topo = ml_get_topology_info();
	uint32_t mode = 0;

	if (!PDAppleWatchdog_isOnlyReset() || !PE_parse_boot_argn("pdcpufreq", &mode, sizeof(mode)) || mode == 0)
		return;
	if (topo == NULL || topo->num_cpus < count) return;
	PE_parse_boot_argn("pdcpue", &sClusters[0].fast, sizeof(sClusters[0].fast));
	PE_parse_boot_argn("pdcpup", &sClusters[1].fast, sizeof(sClusters[1].fast));

	for (struct speed_cluster &c : sClusters) {
		IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(c.phys, 0x1000, kIODirectionInOut);
		IOMemoryMap *map = md != NULL ? md->map(kIOMapInhibitCache) : NULL;

		OSSafeReleaseNULL(md);
		if (map == NULL) {
			IOLog("PDAppleCPUSpeed: cannot map the %s cluster\n", c.name);
			return;
		}
		c.reg = (volatile uint64_t *)(map->getVirtualAddress() + kLevelReg);
		c.now = c.slow = (unsigned int)(*c.reg & kLevelMask);
		if (c.fast > c.levels) c.fast = c.levels;
		if (c.now == 0 || c.now > c.levels || c.fast < c.now) {
			IOLog("PDAppleCPUSpeed: %s cluster is at an unexpected level (0x%llx), leaving the speeds alone\n",
			    c.name, (unsigned long long)*c.reg);
			return;
		}
		IOLog("PDAppleCPUSpeed: %s cluster at %u MHz, %u MHz when busy\n", c.name, c.mhz[c.now], c.mhz[c.fast]);
	}
	if (mode != 1) return;

	for (unsigned int i = 0; i < count && i < kMaxCores; i++) {
		sCores[i] = cpus[i] != NULL ? cpus[i]->getMachProcessor() : NULL;
		sCoreCluster[i] = topo->cpus[i].cluster_type == CLUSTER_TYPE_P ? &sClusters[1] : &sClusters[0];
		sCount = i + 1;
	}
	sTick = thread_call_allocate_with_options(speed_tick, NULL, THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
	if (sTick != NULL) tick_again();
}
