// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Apple SoC watchdog on the M4 MacBook Air (j713, t8132).
 *
 * m1n1 turns the watchdog off, then U-Boot starts it again and expects the OS to take over. With
 * nobody feeding it the SoC resets about a minute into the boot, and macOS then reports
 * "Unexpected SoC (system) watchdog reset". It is switched off rather than fed so that a hang or
 * a panic stays on the screen; pdapplewdt=0 leaves it alone.
 *
 * Register layout from Linux's drivers/watchdog/apple_wdt.c: three timers 0x10 apart, each with
 * a counter, a bite (reset) time, a bark (interrupt) time and a control register.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <pexpert/pexpert.h>
#include "PDAppleWatchdog.h"

/* the loader's device tree has no wdt node; ADT /arm-io/wdt reg 0 */
#define kJ713WDT		0x3882b0000ULL
#define kJ713WDTSize		0x4000
#define kWDTimers		3
#define kWDCurTime(n)		(0x10 * (n) + 0x00)
#define kWDBiteTime(n)		(0x10 * (n) + 0x04)
#define kWDCtrl(n)		(0x10 * (n) + 0x0c)
#define kWDCtrlResetEn		(1u << 2)
#define kWDSystem		1	/* the one that resets the whole SoC */

static IOMemoryMap *gAppleWdtMap;
static volatile uint32_t *gAppleWdt;
static bool gIsJ713;

static bool
is_j713(void)
{
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	OSData *compat = root != NULL ? OSDynamicCast(OSData, root->getProperty("compatible")) : NULL;
	const char *s = compat != NULL ? (const char *)compat->getBytesNoCopy() : NULL;
	unsigned int len = compat != NULL ? compat->getLength() : 0;
	bool found = false;

	for (unsigned int o = 0; !found && s != NULL && o < len; o += strnlen(s + o, len - o) + 1) {
		found = strncmp(s + o, "J713AP", len - o) == 0;
	}
	OSSafeReleaseNULL(root);
	return found;
}

static uint32_t
wdt_read(uint32_t off)
{
	return gAppleWdt[off / 4];
}

static void
wdt_write(uint32_t off, uint32_t value)
{
	gAppleWdt[off / 4] = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

void
PDAppleWatchdog_start(void)
{
	uint32_t off = 1;

	gIsJ713 = is_j713();
	if (!gIsJ713) return;

	IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(kJ713WDT, kJ713WDTSize, kIODirectionInOut);
	if (md != NULL) {
		gAppleWdtMap = md->map(kIOMapInhibitCache);
		md->release();
	}
	if (gAppleWdtMap == NULL) {
		IOLog("PDAppleWatchdog: cannot map the watchdog, the SoC may reset itself\n");
		return;
	}
	gAppleWdt = (volatile uint32_t *)gAppleWdtMap->getVirtualAddress();

	if (PE_parse_boot_argn("pdapplewdt", &off, sizeof(off)) && off == 0) {
		IOLog("PDAppleWatchdog: left alone by pdapplewdt=0\n");
		return;
	}
	for (uint32_t n = 0; n < kWDTimers; n++) {
		uint32_t ctrl = wdt_read(kWDCtrl(n));

		IOLog("PDAppleWatchdog: timer %u ctrl 0x%x count 0x%x bite 0x%x\n", n, ctrl,
		    wdt_read(kWDCurTime(n)), wdt_read(kWDBiteTime(n)));
		if (ctrl & kWDCtrlResetEn) {
			wdt_write(kWDCtrl(n), 0);
			IOLog("PDAppleWatchdog: timer %u was armed, now off (ctrl 0x%x)\n", n, wdt_read(kWDCtrl(n)));
		}
	}
}

bool
PDAppleWatchdog_isOnlyReset(void)
{
	return gIsJ713;
}

void
PDAppleWatchdog_reset(void)
{
	if (gAppleWdt == NULL) return;
	/* m1n1's order: armed last, with the deadline and the count already in place */
	wdt_write(kWDBiteTime(kWDSystem), 0x100000);
	wdt_write(kWDCurTime(kWDSystem), 0);
	wdt_write(kWDCtrl(kWDSystem), kWDCtrlResetEn);
	(void)wdt_read(kWDCurTime(kWDSystem));
	IODelay(200000);
}
