// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// PDDRMasahi.cpp - gives pd_asahi_drv.c the GPU: attaches to PDAppleAGX once that runs jobs (boot-arg pdgpu=4).
// PDFBSD_CLASS is PDDRMasahi, from add_fbsdkpi_driver()

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <sys/errno.h>
#include <IOKit/IODeviceTreeSupport.h>

#include "pd_fbsd_os.h"
#include "pd_fbsd_attach.h"
#include "pd_fbsd_driver.h"
#include "pd_fbsd_xnu.h"
#include "../PDAppleAGX/PDAGXGPU.h"
#include "../IOGOPFramebuffer/PDGOPScreen.h"

extern "C" const struct PDAGXGPU *pd_asahi_gpu;

class PDFBSD_CLASS : public IOService
{
	OSDeclareDefaultStructors(PDFBSD_CLASS);

public:
	bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(PDFBSD_CLASS, IOService);

// The device tree's node for the GPU, by which Mesa finds it. The J713 loader's tree has none: add the one
// that Apple's has
static IORegistryEntry *
gpu_node(void)
{
	IORegistryEntry *node = IORegistryEntry::fromPath("/arm-io/sgx", gIODTPlane);

	if (node != NULL)
		return node;
	IORegistryEntry *soc = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	if (soc != NULL && (node = new IORegistryEntry) != NULL) {
		if (node->init()) {
			node->setName("sgx");
			node->setProperty("name", (void *)"sgx", sizeof("sgx"));
			node->setProperty("compatible", (void *)"gpu,t8132", sizeof("gpu,t8132"));
		}
		if (!node->attachToParent(soc, gIODTPlane))
			OSSafeReleaseNULL(node);
	}
	OSSafeReleaseNULL(soc);
	return node;
}

// for pd_asahi_drv.c. Whoever may draw here draws over everything on screen
extern "C" int
pd_asahi_screen(uint64_t *phys, uint32_t *width, uint32_t *height, uint32_t *pitch, uint32_t *deep)
{
	PDGOPScreen screen = {};
	IOReturn result = kIOReturnNotFound;

	if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
		return -EPERM;
	OSDictionary *match = IOService::serviceMatching("IOGOPFramebuffer");
	IOService *framebuffer = match != NULL ? IOService::copyMatchingService(match) : NULL;

	OSSafeReleaseNULL(match);
	if (framebuffer != NULL)
		result = framebuffer->callPlatformFunction(kPDGOPScreenFunction, false, &screen, NULL, NULL, NULL);
	OSSafeReleaseNULL(framebuffer);
	if (result != kIOReturnSuccess)
		return -ENODEV;
	*phys = screen.physical;
	*width = screen.width;
	*height = screen.height;
	*pitch = screen.pitch;
	*deep = screen.deep;
	return 0;
}

bool
PDFBSD_CLASS::start(IOService *provider)
{
	struct pd_fbsd_platform pd = {};
	const struct PDAGXGPU *gpu = NULL;

	if (!IOService::start(provider))
		return false;
	if (provider->callPlatformFunction(kPDAGXGPUFunction, false, (void *)&gpu, NULL, NULL, NULL) != kIOReturnSuccess) {
		IOLog("PDDRMasahi: the GPU is not ready\n");
		return false;
	}
	// Mesa looks for a device that the device tree names. Registers and interrupts stay PDAppleAGX's
	IORegistryEntry *node = gpu_node();
	if (node == NULL) {
		IOLog("PDDRMasahi: no place for the GPU in the device tree\n");
		return false;
	}
	pd_asahi_gpu = gpu;
	pd.nub = provider;
	pd.node = node;		// kept for good, like the driver
	pdos_xnu_init();
	pd_fbsd_driver_enter(pd_fbsd_driver_record());
	void *device = pd_fbsd_attach_platform_device(&pd);
	pd_fbsd_driver_leave();
	IOLog("PDDRMasahi: %s\n", device != NULL ? "attached" : "did not attach");
	if (device == NULL)
		return false;
	registerService();
	return true;
}
