// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleUSB - the two Type-C ports of the M4 MacBook Air (j713, t8132) as USB 2 hosts.
 *
 * Each port is a DesignWare usb31 core behind two DARTs. m1n1 powers the PHY and routes the
 * core's SuperSpeed side to a dummy PIPE, which leaves a working USB 2 host; U-Boot uses the
 * ports in that state. This driver tells the port's power controller that the system is on, so
 * that it powers devices, re-powers the port, puts its DARTs in bypass, resets the core into
 * host mode and publishes a "snps,dwc3" nub that RavynXHCIPort attaches to. It then watches the
 * power controllers and DARTs, and logs what they see.
 *
 * Off unless booted with pdusb=1. No interrupt is given to the nub, so the xhci is polled.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "PDTypeC.h"

#define LOG(fmt, ...) IOLog("PDAppleUSB: " fmt "\n", ##__VA_ARGS__)

/* power domains: target state [3:0], actual state [7:4], write-1-to-clear flags [9:8] */
#define kPMGRMain           0x380700000ULL
#define kPMGRMainSize       0x14000
#define kPMGRMini           0x388280000ULL
#define kPMGRMiniSize       0x4000
#define kPSTarget           0x0000000fu
#define kPSActual(v)        (((v) >> 4) & 0xf)
#define kPSFlags            0x00000300u
#define kPSActive           0xfu

/* t8110-style DART */
#define kDARTParams2        0x04
#define kDARTParams2Bypass  (1u << 0)
#define kDARTParams4        0x0c
#define kDARTParams4Streams 0x1ffu
#define kDARTTLBCmd         0x80
#define kDARTTLBCmdBusy     (1u << 31)
#define kDARTError          0x100
#define kDARTErrorFlag      (1u << 31)
#define kDARTErrorAddrLo    0x170
#define kDARTErrorAddrHi    0x174
#define kDARTProtect        0x200
#define kDARTProtectTCR     (1u << 0)
#define kDARTEnableStreams  0xc00
#define kDARTTCR(sid)       (0x1000 + 4 * (sid))
#define kDARTTCRTranslate   (1u << 0)
#define kDARTTCRBypass      (1u << 1)
#define kDARTTCRBypassDAPF  (1u << 2)   /* reads back 0 where there is no address filter to skip */
#define kDARTSize           0x4000

/* dwc3 global registers */
#define kCoreSize           0xcd00
#define kGCTL               0xc110
#define kGCTLCoreReset      (1u << 11)
#define kGCTLPortMask       (3u << 12)
#define kGCTLPortHost       (1u << 12)
#define kGSNPSID            0xc120
#define kGUSB2PHYCFG        0xc200
#define kGUSB2Suspend       (1u << 6)
#define kGUSB3PIPECTL       0xc2c0
#define kGUSB3Suspend       (1u << 17)
#define kPHYReset           (1u << 31)

struct AppleUSBPort {
    UInt64 core;
    UInt64 dart[2];
    UInt32 psCommon;    /* in the main PMGR */
    UInt32 psAON;       /* in the mini PMGR, as is psUSB */
    UInt32 psUSB;
    UInt8 typeC;        /* SPMI address of the power controller */
};

/* usb@, iommu@, power-controller@ and usb-pd@ nodes of the J713 device tree */
static const AppleUSBPort kPorts[] = {
    { 0x402280000ULL, { 0x402f00000ULL, 0x402f80000ULL }, 0x378, 0xb0, 0xc0, 0xc },
    { 0x40a280000ULL, { 0x40af00000ULL, 0x40af80000ULL }, 0x428, 0xb8, 0xc8, 0xa },
};

#define kPortCount            (sizeof(kPorts) / sizeof(kPorts[0]))
#define kPSTypeCBus         0x68        /* nub_spmi_a0 in the mini PMGR */

class PDAppleXHCINub : public IOService
{
    OSDeclareDefaultStructors(PDAppleXHCINub)
};

class PDAppleUSB : public IOService
{
    OSDeclareDefaultStructors(PDAppleUSB)

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;

private:
    static void threadMain(void *arg, wait_result_t wr);
    void run(void);
    bool powerOn(volatile UInt8 *pmgr, UInt32 offset, const char *name);
    bool bypassDART(UInt64 phys);
    void watch(PDTypeC *typeC, bool *present);
    bool startCore(UInt64 phys);
    bool publishNub(const AppleUSBPort &port);
};

OSDefineMetaClassAndStructors(PDAppleXHCINub, IOService)

#define super IOService
OSDefineMetaClassAndStructors(PDAppleUSB, IOService)

static inline UInt32 r32(volatile UInt8 *base, UInt32 off) { return *(volatile UInt32 *)(base + off); }
static inline void w32(volatile UInt8 *base, UInt32 off, UInt32 v)
{
    *(volatile UInt32 *)(base + off) = v;
    __asm__ volatile ("dsb sy" ::: "memory");
}

static volatile UInt8 *
mapRegs(UInt64 phys, UInt64 size, IOMemoryMap **map)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);

    *map = md != NULL ? md->map(kIOMapInhibitCache) : NULL;
    OSSafeReleaseNULL(md);
    if (*map == NULL) {
        LOG("cannot map 0x%llx", phys);
        return NULL;
    }
    return (volatile UInt8 *)(*map)->getVirtualAddress();
}

bool
PDAppleUSB::powerOn(volatile UInt8 *pmgr, UInt32 offset, const char *name)
{
    UInt32 before = r32(pmgr, offset);

    if (kPSActual(before) != kPSActive || (before & kPSTarget) != kPSActive) {
        w32(pmgr, offset, (before & ~(kPSFlags | kPSTarget)) | kPSActive);
        for (int i = 0; i < 1000 && kPSActual(r32(pmgr, offset)) != kPSActive; i++) {
            IODelay(10);
        }
    }
    LOG("power %s 0x%08x -> 0x%08x", name, before, r32(pmgr, offset));
    /* touching a block whose domain is off would take the whole machine down */
    return kPSActual(r32(pmgr, offset)) == kPSActive;
}

static bool
bypassed(UInt32 tcr)
{
    return (tcr & (kDARTTCRBypass | kDARTTCRTranslate)) == kDARTTCRBypass;
}

bool
PDAppleUSB::bypassDART(UInt64 phys)
{
    IOMemoryMap *map;
    volatile UInt8 *dart = mapRegs(phys, kDARTSize, &map);
    bool ok = false;

    if (dart == NULL) {
        return false;
    }
    UInt32 params2 = r32(dart, kDARTParams2);
    UInt32 protect = r32(dart, kDARTProtect);
    UInt32 tcr0 = r32(dart, kDARTTCR(0));
    UInt32 streams = r32(dart, kDARTParams4) & kDARTParams4Streams;

    LOG("dart 0x%llx params2 0x%x streams %u protect 0x%x tcr0 0x%x", phys, params2, streams, protect, tcr0);
    if (!(params2 & kDARTParams2Bypass)) {
        LOG("dart has no bypass support; this port needs page tables (not done yet)");
    } else if (protect & kDARTProtectTCR) {
        ok = bypassed(tcr0);
        LOG("dart is locked, %s", ok ? "already in bypass" : "not in bypass");
    } else {
        for (UInt32 sid = 0; sid < streams; sid++) {
            w32(dart, kDARTTCR(sid), kDARTTCRBypass | kDARTTCRBypassDAPF);
        }
        for (UInt32 sid = 0; sid < streams; sid += 32) {
            UInt32 left = streams - sid;

            w32(dart, kDARTEnableStreams + sid / 8, left >= 32 ? ~0u : (1u << left) - 1);
        }
        w32(dart, kDARTTLBCmd, 0);      /* flush all */
        for (int i = 0; i < 1000 && (r32(dart, kDARTTLBCmd) & kDARTTLBCmdBusy); i++) {
            IODelay(10);
        }
        w32(dart, kDARTError, r32(dart, kDARTError));   /* old faults, so a new one stands out */
        ok = streams != 0;
        for (UInt32 sid = 0; sid < streams; sid++) {
            ok = ok && bypassed(r32(dart, kDARTTCR(sid)));
        }
        LOG("dart bypass %s, tcr0 0x%x", ok ? "on" : "did not stick", r32(dart, kDARTTCR(0)));
    }
    map->release();
    return ok;
}

/* the reset order is U-Boot's dwc3_core_soft_reset(): core held, PHYs pulsed, core released */
bool
PDAppleUSB::startCore(UInt64 phys)
{
    IOMemoryMap *map;
    volatile UInt8 *core = mapRegs(phys, kCoreSize, &map);

    if (core == NULL) {
        return false;
    }
    UInt32 id = r32(core, kGSNPSID);

    LOG("core 0x%llx id 0x%08x gctl 0x%08x usb2 0x%08x usb3 0x%08x", phys, id, r32(core, kGCTL),
        r32(core, kGUSB2PHYCFG), r32(core, kGUSB3PIPECTL));
    if ((id >> 16) != 0x3331) {
        LOG("not a usb31 core, leaving it alone");
        map->release();
        return false;
    }
    w32(core, kGCTL, r32(core, kGCTL) | kGCTLCoreReset);
    w32(core, kGUSB3PIPECTL, r32(core, kGUSB3PIPECTL) | kPHYReset);
    w32(core, kGUSB2PHYCFG, r32(core, kGUSB2PHYCFG) | kPHYReset);
    IOSleep(100);
    w32(core, kGUSB3PIPECTL, r32(core, kGUSB3PIPECTL) & ~(kPHYReset | kGUSB3Suspend));
    w32(core, kGUSB2PHYCFG, r32(core, kGUSB2PHYCFG) & ~(kPHYReset | kGUSB2Suspend));
    IOSleep(100);
    w32(core, kGCTL, r32(core, kGCTL) & ~kGCTLCoreReset);
    w32(core, kGCTL, (r32(core, kGCTL) & ~kGCTLPortMask) | kGCTLPortHost);
    IOSleep(100);
    LOG("host mode, gctl 0x%08x", r32(core, kGCTL));
    map->release();
    return true;
}

bool
PDAppleUSB::publishNub(const AppleUSBPort &port)
{
    PDAppleXHCINub *nub = OSTypeAlloc(PDAppleXHCINub);
    IODeviceMemory *mem = IODeviceMemory::withRange(port.core, kCoreSize);
    OSArray *list = mem != NULL ? OSArray::withObjects((const OSObject **)&mem, 1) : NULL;
    bool ok = nub != NULL && list != NULL && nub->init();

    if (ok) {
        nub->setName("snps,dwc3");
        nub->setDeviceMemory(list);
        ok = nub->attach(this);
    }
    if (ok) {
        nub->registerService();
    }
    OSSafeReleaseNULL(list);
    OSSafeReleaseNULL(mem);
    OSSafeReleaseNULL(nub);
    return ok;
}

class TypeCRegs : public PDTypeCBus {
public:
    volatile UInt8 *regs;
    UInt32 port;

    uint32_t read32(uint32_t offset) override { return r32(regs, offset); }
    void write32(uint32_t offset, uint32_t value) override { w32(regs, offset, value); }
    void delayMS(uint32_t ms) override { IOSleep(ms); }
    void log(const char *what, uint64_t value) override { LOG("port %u power: %s (0x%llx)", port, what, value); }
};

/* nothing here has an interrupt; once a second is enough to say what happened to a port */
void
PDAppleUSB::watch(PDTypeC *typeC, bool *present)
{
    IOMemoryMap *map[kPortCount][2] = {};
    UInt32 last[kPortCount] = {};
    UInt32 logged = 0;

    for (UInt32 i = 0; i < kPortCount; i++) {
        for (UInt32 d = 0; d < 2; d++) {
            mapRegs(kPorts[i].dart[d], kDARTSize, &map[i][d]);
        }
    }
    for (bool first = true; logged < 60; first = false) {
        for (UInt32 i = 0; i < kPortCount; i++) {
            UInt32 status;

            if (present[i] && !typeC[i].status(&status)) {
                present[i] = false;
                LOG("port %u power: lost contact with its controller", i);
            } else if (present[i] && (first || status != last[i])) {
                LOG("port %u power: %s, %s power (0x%08x)", i, status & 1 ? "plugged in" : "empty",
                    status & 0x20 ? "supplying" : "not supplying", status);
                last[i] = status;
                logged++;
            }
            for (UInt32 d = 0; d < 2; d++) {
                volatile UInt8 *dart = map[i][d] != NULL ? (volatile UInt8 *)map[i][d]->getVirtualAddress() : NULL;
                UInt32 error = dart != NULL ? r32(dart, kDARTError) : 0;

                if (error & kDARTErrorFlag) {
                    LOG("port %u dart %u fault 0x%08x at 0x%x%08x", i, d, error, r32(dart, kDARTErrorAddrHi),
                        r32(dart, kDARTErrorAddrLo));
                    w32(dart, kDARTError, error);
                    logged++;
                }
            }
        }
        IOSleep(1000);
    }
    LOG("no more port messages will be logged");
    for (UInt32 i = 0; i < kPortCount; i++) {
        OSSafeReleaseNULL(map[i][0]);
        OSSafeReleaseNULL(map[i][1]);
    }
}

void
PDAppleUSB::run(void)
{
    /* mapping device memory before the platform expert is up deadlocks with it */
    OSDictionary *match = serviceMatching("IOPlatformExpert");
    IOService *platform = match != NULL ? waitForMatchingService(match, 30ULL * NSEC_PER_SEC) : NULL;
    IOMemoryMap *mainMap = NULL, *miniMap = NULL, *spmiMap = NULL;
    PDTypeC typeC[kPortCount];
    TypeCRegs regs[kPortCount];
    bool present[kPortCount] = {};
    UInt32 powered = 0;

    OSSafeReleaseNULL(match);
    if (platform == NULL) {
        LOG("the platform expert never came up");
        return;
    }
    platform->release();

    volatile UInt8 *pmgrMain = mapRegs(kPMGRMain, kPMGRMainSize, &mainMap);
    volatile UInt8 *pmgrMini = mapRegs(kPMGRMini, kPMGRMiniSize, &miniMap);

    if (pmgrMain == NULL || pmgrMini == NULL) {
        return;
    }
    if (powerOn(pmgrMini, kPSTypeCBus, "nub_spmi_a0")) {
        volatile UInt8 *spmi = mapRegs(kPDTypeCSPMIPhys, kPDTypeCSPMISize, &spmiMap);

        for (UInt32 i = 0; spmi != NULL && i < kPortCount; i++) {
            regs[i].regs = spmi;
            regs[i].port = i;
            present[i] = typeC[i].open(&regs[i], kPorts[i].typeC);
        }
    }
    for (UInt32 i = 0; i < kPortCount; i++) {
        const AppleUSBPort &port = kPorts[i];

        LOG("port %u", i);
        if (!powerOn(pmgrMain, port.psCommon, "atc_common") || !powerOn(pmgrMini, port.psAON, "usb_aon") ||
            !powerOn(pmgrMini, port.psUSB, "usb")) {
            LOG("port %u has no power", i);
            continue;
        }
        powered++;
        if (bypassDART(port.dart[0]) && bypassDART(port.dart[1]) && startCore(port.core) && publishNub(port)) {
            LOG("port %u handed to the xhci driver", i);
        } else {
            LOG("port %u stays off", i);
        }
    }
    /* watching reads both ports' DARTs, so only when both are powered */
    if (powered == kPortCount) {
        watch(typeC, present);
    }
    OSSafeReleaseNULL(spmiMap);
    OSSafeReleaseNULL(mainMap);
    OSSafeReleaseNULL(miniMap);
}

void
PDAppleUSB::threadMain(void *arg, wait_result_t)
{
    PDAppleUSB *self = (PDAppleUSB *)arg;

    self->run();
    self->release();
    thread_terminate(current_thread());
}

bool
PDAppleUSB::start(IOService *provider)
{
    UInt32 enable = 0;
    thread_t thread;

    if (!super::start(provider)) {
        return false;
    }
    if (!PE_parse_boot_argn("pdusb", &enable, sizeof(enable)) || enable == 0) {
        LOG("present; boot with pdusb=1 to start the Type-C ports");
        return false;
    }
    retain();       /* for the thread */
    if (kernel_thread_start(&PDAppleUSB::threadMain, this, &thread) != KERN_SUCCESS) {
        release();
        return false;
    }
    thread_deallocate(thread);
    return true;
}
