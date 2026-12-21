// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleAIC - the Apple Interrupt Controller, as an IOInterruptController.
 */
#include "PDAppleAIC.h"
#include <IOKit/IOInterruptController.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/OSAtomic.h>

/* AIC registers; see pexpert/pexpert/arm/AIC.h for the full map. */
#define kAICInfo                 0x0004
#define kAICInfoNumIRQ(v)        ((v) & 0x3FF)
#define kAICInfoNumCPU(v)        ((((v) >> 16) & 0x1F) + 1)
#define kAICEvent                0x2004
#define kAICEventType(v)         (((v) >> 16) & 0x7)
#define kAICEventTypeSpurious    0
#define kAICEventTypeExtInt      1
#define kAICEventNum(v)          ((v) & 0x3FF)
#define kAICTargetCPU(n)         (0x3000 + (n) * 4)
#define kAICIntMaskSet(n)        (0x4100 + (n) * 4)
#define kAICIntMaskClr(n)        (0x4180 + (n) * 4)
/* AIC2/AIC3 (Linux irq-apple-aic.c) */
#define kAIC2Info3               0x000c
#define kAIC2Config              0x0014
#define kAIC2ConfigEnable        (1u << 0)
#define kAIC3IrqCfg              0x10000

class PDAppleAIC : public IOInterruptController
{
	OSDeclareDefaultStructors(PDAppleAIC)

private:
	IOMemoryMap      *aicMap;
	volatile uint8_t *aic;
	uint32_t          numIRQs;
	uint32_t          numCPUs;
	bool              aic3;
	uint32_t          eventOffset;
	uint32_t          maskSetOffset;
	uint32_t          maskClearOffset;
	uint32_t          swClearOffset;

	uint32_t
	read32(uint32_t off) const
	{
		return *(volatile uint32_t *)(aic + off);
	}
	void
	write32(uint32_t off, uint32_t val) const
	{
		*(volatile uint32_t *)(aic + off) = val;
	}

public:
	bool     initAIC(void);

	IOReturn handleInterrupt(void *refCon, IOService *nub, int source) APPLE_KEXT_OVERRIDE;
	bool     vectorCanBeShared(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;
	int      getVectorType(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;
	void     disableVectorHard(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;
	void     enableVector(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;
};

#define super IOInterruptController
OSDefineMetaClassAndStructors(PDAppleAIC, IOInterruptController);

static PDAppleAIC *gAIC;

/*
 * The AIC's "reg" is an offset into the arm-io range, exactly as pexpert reads
 * it in pe_arm_map_interrupt_controller(). The device tree is walked directly
 * rather than waiting for a nub, because this runs while the platform expert
 * is still starting.
 */
static bool
aic_find_registers(IOPhysicalAddress *outPhys, IOByteCount *outSize, bool *outAIC3, uint32_t *outEvent)
{
	IORegistryEntry *armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	if (armio == NULL) {
		IOLog("PDAppleAIC: no /arm-io node in the device tree\n");
		return false;
	}

	OSData *ranges = OSDynamicCast(OSData, armio->getProperty("ranges"));
	if (ranges == NULL || ranges->getLength() < 2 * sizeof(uint64_t)) {
		IOLog("PDAppleAIC: /arm-io has no usable ranges property\n");
		armio->release();
		return false;
	}
	/* child address, parent (physical) address, size */
	uint64_t socPhys = ((const uint64_t *)ranges->getBytesNoCopy())[1];

	IORegistryEntry *aicNode = NULL;
	OSIterator *children = armio->getChildIterator(gIODTPlane);
	if (children != NULL) {
		while (OSObject *next = children->getNextObject()) {
			IORegistryEntry *child = OSDynamicCast(IORegistryEntry, next);
			if (child == NULL) {
				continue;
			}
			OSData *kind = OSDynamicCast(OSData, child->getProperty("interrupt-controller"));
			if (kind != NULL &&
			    strncmp((const char *)kind->getBytesNoCopy(), "master", kind->getLength()) == 0) {
				aicNode = child;
				break;
			}
		}
		children->release();
	}
	armio->release();

	if (aicNode == NULL) {
		IOLog("PDAppleAIC: no interrupt-controller/master node under /arm-io\n");
		return false;
	}

	OSData *reg = OSDynamicCast(OSData, aicNode->getProperty("reg"));
	if (reg == NULL || reg->getLength() < 2 * sizeof(uint64_t)) {
		IOLog("PDAppleAIC: interrupt controller has no usable reg property\n");
		return false;
	}
	const uint64_t *r = (const uint64_t *)reg->getBytesNoCopy();

	/* The J713 Apple device tree records a 64-bit IACK offset. */
	OSData *compat = OSDynamicCast(OSData, aicNode->getProperty("compatible"));
	*outAIC3 = compat && compat->getLength() >= 5 &&
	    !memcmp(compat->getBytesNoCopy(), "aic,3", 5);
	*outEvent = kAICEvent;
	if (*outAIC3) {
		OSData *ack = OSDynamicCast(OSData, aicNode->getProperty("aic-iack-offset"));
		uint64_t offset = 0;
		if (!ack || ack->getLength() != sizeof(offset)) {
			return false;
		}
		memcpy(&offset, ack->getBytesNoCopy(), sizeof(offset));
		/* J713-specific geometry, corroborated by macOS IORegistry. */
		if (r[1] != 0x1cc000 || offset != 0x40000) {
			IOLog("PDAppleAIC: unfamiliar AIC3 register geometry\n");
			return false;
		}
		*outEvent = (uint32_t)offset;
	}

	*outPhys = (IOPhysicalAddress)(socPhys + r[0]);
	*outSize = (IOByteCount)r[1];
	return true;
}

bool
PDAppleAIC::initAIC(void)
{
	IOPhysicalAddress phys = 0;
	IOByteCount       size = 0;

	if (!aic_find_registers(&phys, &size, &aic3, &eventOffset)) {
		return false;
	}

	IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
		phys, size, kIODirectionOutIn);
	if (desc == NULL) {
		return false;
	}
	aicMap = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
	desc->release();
	if (aicMap == NULL) {
		IOLog("PDAppleAIC: failed to map registers at 0x%llx\n", (uint64_t)phys);
		return false;
	}
	aic = (volatile uint8_t *)aicMap->getVirtualAddress();

	uint32_t info = read32(kAICInfo);
	if (aic3) {
		/*
		 * AIC2/AIC3 capability registers, as Linux's irq-apple-aic reads them:
		 * INFO1 (0x4): NR_IRQ [15:0], LAST_DIE [27:24]
		 * INFO3 (0xc): MAX_IRQ [15:0], MAX_DIE [27:24]
		 * The M4 reports MAX_DIE 2 (0x02001000) with one die implemented; only
		 * die 0's banks are used here. The per-die banks start at IRQ_CFG
		 * (0x10000): IRQ_CFG[max], SW_SET, SW_CLR, MASK_SET, MASK_CLR, HW_STATE.
		 */
		uint32_t info3 = read32(kAIC2Info3);
		uint32_t maxIRQ = info3 & 0xffff;
		numIRQs = info & 0xffff;
		numCPUs = 1; /* First boot keeps routing as configured by firmware. */
		IOLog("PDAppleAIC: AIC3 info1 0x%08x info3 0x%08x config 0x%08x\n",
		    info, info3, read32(kAIC2Config));
		if (maxIRQ == 0 || maxIRQ > 4096 || (maxIRQ & 31)) {
			IOLog("PDAppleAIC: unusable AIC3 MAX_IRQ %u\n", maxIRQ);
			return false;
		}
		if (numIRQs == 0 || numIRQs > maxIRQ) {
			IOLog("PDAppleAIC: AIC3 NR_IRQ %u unusable, using MAX_IRQ %u\n", numIRQs, maxIRQ);
			numIRQs = maxIRQ;
		}
		uint32_t bank = kAIC3IrqCfg + 4 * maxIRQ;  /* SW_SET */
		swClearOffset = bank + (maxIRQ / 8);       /* SW_CLR */
		maskSetOffset = bank + 2 * (maxIRQ / 8);   /* MASK_SET */
		maskClearOffset = bank + 3 * (maxIRQ / 8); /* MASK_CLR */
	} else {
		numIRQs = kAICInfoNumIRQ(info);
		numCPUs = kAICInfoNumCPU(info);
		maskSetOffset = kAICIntMaskSet(0);
		maskClearOffset = kAICIntMaskClr(0);
	}
	if (!numIRQs) {
		IOLog("PDAppleAIC: controller reports no interrupt sources (info 0x%x)\n", info);
		return false;
	}

	/* Mask sources before attaching handlers. Keep firmware AIC3 routing. */
	for (uint32_t i = 0; i < (numIRQs + 31) / 32; i++) {
		write32(maskSetOffset + 4 * i, ~0u);
	}
	if (!aic3) {
		for (uint32_t i = 0; i < numIRQs; i++) {
			write32(kAICTargetCPU(i), 1);
		}
	} else {
		/* Drop stale software-raised IRQs, then turn delivery on, as Linux does. */
		for (uint32_t i = 0; i < (numIRQs + 31) / 32; i++) {
			write32(swClearOffset + 4 * i, ~0u);
		}
		write32(kAIC2Config, read32(kAIC2Config) | kAIC2ConfigEnable);
	}
	for (uint32_t i = 0; i < numIRQs; i++) {
		if (read32(eventOffset) == 0) {
			break;
		}
	}

	vectors = (IOInterruptVector *)IOMalloc(numIRQs * sizeof(IOInterruptVector));
	if (vectors == NULL) {
		return false;
	}
	bzero(vectors, numIRQs * sizeof(IOInterruptVector));

	controllerLock = IOSimpleLockAlloc();
	if (controllerLock == NULL) {
		return false;
	}
	for (uint32_t i = 0; i < numIRQs; i++) {
		vectors[i].interruptLock = IOLockAlloc();
		if (vectors[i].interruptLock == NULL) {
			return false;
		}
	}

	/*
	 * Publish under the name device tree nubs will look for - IODeviceTree
	 * builds "IOInterruptController%08X" from the controller node's phandle -
	 * and as the primary controller, which is the fallback for nubs with no
	 * explicit interrupt parent.
	 */
	getPlatform()->registerInterruptController(
		(OSSymbol *)gIODTDefaultInterruptController, this);

	/*
	 * Take the CPU's external interrupt. IOCPUInterruptController registered
	 * itself under this name from PDArmCPU::startCommon(); its vector for CPU 0
	 * is what sleh_irq ends up calling.
	 */
	IOInterruptController *cpuIC = OSDynamicCast(IOInterruptController,
	    getPlatform()->lookUpInterruptController(gPlatformInterruptControllerName));
	if (cpuIC == NULL) {
		IOLog("PDAppleAIC: no CPU interrupt controller to attach to\n");
		return false;
	}

	IOInterruptHandler handler = OSMemberFunctionCast(IOInterruptHandler,
	    this, &PDAppleAIC::handleInterrupt);
	if (cpuIC->registerInterrupt(this, 0, this, handler, NULL) != kIOReturnSuccess) {
		IOLog("PDAppleAIC: could not register with the CPU interrupt controller\n");
		return false;
	}
	cpuIC->enableInterrupt(this, 0);

	IOLog("PDAppleAIC: up at 0x%llx, %u sources, %u cpus (all masked)\n",
	    (uint64_t)phys, numIRQs, numCPUs);
	return true;
}

IOReturn
PDAppleAIC::handleInterrupt(void * /*refCon*/, IOService * /*nub*/, int /*source*/)
{
	for (;;) {
		uint32_t event = read32(eventOffset);
		uint32_t type = aic3 ? ((event >> 16) & 0xff) : kAICEventType(event);

		if (type == kAICEventTypeSpurious) {
			break;
		}
		if (type != kAICEventTypeExtInt) {
			/* IPIs and timer events are not delivered through this path. */
			continue;
		}

		uint32_t irq = aic3 ? (event & 0xffff) : kAICEventNum(event);
		if (irq >= numIRQs) {
			continue;
		}

		IOInterruptVector *vector = &vectors[irq];
		vector->interruptActive = 1;
		// Pair with the wait in disableInterrupt and unregisterInterrupt.
		OSMemoryBarrier();

		if (!vector->interruptDisabledSoft && vector->interruptRegistered) {
			vector->handler(vector->target, vector->refCon,
			    vector->nub, vector->source);
			/* The AIC3 event read masks the source until EOI. */
			if (aic3 && !vector->interruptDisabledSoft &&
			    !vector->interruptDisabledHard && vector->interruptRegistered) {
				enableVector(irq, vector);
			}
		} else {
			vector->interruptDisabledHard = 1;
			disableVectorHard(irq, vector);
		}

		OSMemoryBarrier();
		vector->interruptActive = 0;
	}

	return kIOReturnSuccess;
}

bool
PDAppleAIC::vectorCanBeShared(IOInterruptVectorNumber /*vectorNumber*/,
    IOInterruptVector * /*vector*/)
{
	return true;
}

int
PDAppleAIC::getVectorType(IOInterruptVectorNumber /*vectorNumber*/,
    IOInterruptVector * /*vector*/)
{
	return kIOInterruptTypeLevel;
}

void
PDAppleAIC::disableVectorHard(IOInterruptVectorNumber vectorNumber,
    IOInterruptVector * /*vector*/)
{
	write32(maskSetOffset + 4 * (vectorNumber / 32), 1u << (vectorNumber % 32));
}

void
PDAppleAIC::enableVector(IOInterruptVectorNumber vectorNumber,
    IOInterruptVector * /*vector*/)
{
	write32(maskClearOffset + 4 * (vectorNumber / 32), 1u << (vectorNumber % 32));
}

bool
PDAppleAIC_init(void)
{
	if (gAIC != NULL) {
		return true;
	}

	PDAppleAIC *aic = new PDAppleAIC;
	if (aic == NULL) {
		return false;
	}
	if (!aic->init() || !aic->initAIC()) {
		aic->release();
		return false;
	}

	gAIC = aic;
	return true;
}
