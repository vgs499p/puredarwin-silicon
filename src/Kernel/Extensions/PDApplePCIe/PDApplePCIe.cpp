// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDApplePCIe - the M4 MacBook Air's internal PCIe bus (j713, t8132), first step towards Wi-Fi:
 * with pdwifi=1, switch the Broadcom chip on, bring up its link and identify it. With pdwifi=2,
 * also start its firmware, which the loader passes from \EFI\BOOT\wififw.bin (tools/j713/
 * wififw.py). With pdwifi=3, give it some memory of the Mac, behind the DART, and ask the firmware
 * who it is. With pdwifi=4, the whole thing: PDAppleWiFi, a network interface.
 */
#include "PDAPCIeDART.h"
#include "PDAppleWiFi.h"
#include "../PDAppleMTP/PDAppleSMC.h"

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <sys/random.h>
#include <pexpert/pexpert.h>

#define LOG(fmt, ...) IOLog("PDApplePCIe: " fmt "\n", ##__VA_ARGS__)

#define kWLANPowerGPIO  0x13        /* gP13 */

static volatile UInt8 *
mapDevice(UInt64 phys, UInt32 size)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
    IOMemoryMap *map = md != NULL ? md->map(kIOMapInhibitCache) : NULL;     /* kept for good */

    OSSafeReleaseNULL(md);
    if (map == NULL) {
        LOG("cannot map 0x%llx", phys);
        return NULL;
    }
    return (volatile UInt8 *)map->getVirtualAddress();
}

static void
pause(UInt32 us)
{
    if (us >= 1000) {
        IOSleep((us + 999) / 1000);
    } else {
        IODelay(us);
    }
}

class PDWiFiSMCBus : public PDSMCBus
{
public:
    volatile UInt8 *mbox, *sram;

    uint32_t mbox32(uint32_t o) override { return *(volatile UInt32 *)(mbox + o); }
    uint64_t mbox64(uint32_t o) override { return *(volatile UInt64 *)(mbox + o); }
    void mboxWrite64(uint32_t o, uint64_t v) override
    {
        __asm__ volatile ("dsb sy" ::: "memory");
        *(volatile UInt64 *)(mbox + o) = v;
    }
    void sramWrite32(uint32_t o, uint32_t v) override { *(volatile UInt32 *)(sram + o) = v; }
    void delayUS(uint32_t us) override { pause(us); }
    void log(const char *what, uint64_t value) override { LOG("smc: %s (0x%llx)", what, value); }
};

class PDKernelAPCIeBus : public PDAPCIeBus
{
public:
    volatile UInt8 *base[8];
    PDWiFiSMCBus smcBus;
    PDAppleSMC smc;

    bool map(void)
    {
        base[kConfig] = mapDevice(kPDAPCIeConfigPhys, kPDAPCIeConfigSize);
        base[kPort] = mapDevice(kPDAPCIePortPhys, kPDAPCIePortSize);
        base[kPHY] = mapDevice(kPDAPCIePHYPhys, kPDAPCIePHYSize);
        base[kPMGR] = mapDevice(kPDAPCIePMGRPhys, kPDAPCIePMGRSize);
        base[kGPIO] = mapDevice(kPDAPCIeGPIOPhys, kPDAPCIeGPIOSize);
        base[kChip] = mapDevice(kPDAPCIeChipPhys, kPDAPCIeChipSize);
        base[kChipRAM] = mapDevice(kPDAPCIeChipRAMPhys, kPDAPCIeChipRAMSize);
        base[kDART] = mapDevice(kPDAPCIeDARTPhys, kPDAPCIeDARTSize);
        smcBus.mbox = mapDevice(kPDSMCMailboxPhys, kPDSMCMailboxSize);
        smcBus.sram = mapDevice(kPDSMCSRAMPhys, kPDSMCSRAMSize);
        for (UInt32 i = 0; i < 8; i++) {
            if (base[i] == NULL) return false;
        }
        return smcBus.mbox != NULL && smcBus.sram != NULL;
    }
    uint32_t read32(Region region, uint32_t offset) override
    {
        uint32_t value = *(volatile UInt32 *)(base[region] + offset);

        __asm__ volatile ("dsb sy" ::: "memory");
        return value;
    }
    void write32(Region region, uint32_t offset, uint32_t value) override
    {
        __asm__ volatile ("dsb sy" ::: "memory");
        *(volatile UInt32 *)(base[region] + offset) = value;
        __asm__ volatile ("dsb sy" ::: "memory");
    }
    void delayUS(uint32_t us) override { pause(us); }
    void log(const char *what, uint32_t value) override { LOG("%s 0x%x", what, value); }
    bool chipPower(bool *wasOn) override
    {
        bool ok = false;

        if (smc.open(&smcBus)) {
            if (smc.getGPIO(kWLANPowerGPIO, wasOn)) {
                LOG("the chip's power was %s", *wasOn ? "on" : "off");
            }
            ok = smc.setGPIO(kWLANPowerGPIO, true);
        }
        smc.close();
        return ok;
    }
};

class PDApplePCIe : public IOService
{
    OSDeclareDefaultStructors(PDApplePCIe);

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;

private:
    PDKernelAPCIeBus fBus;
    PDAPCIePort fPort;
    PDBCMChip fChip;
    PDAPCIeDART fDART;
    PDBCMRings fRings;
    PDAppleWiFi *fWiFi;
    UInt8 *fMemory;
    UInt32 fMode;

    static void threadMain(void *arg, wait_result_t);
    void run(void);
    void startFirmware(void);
    bool shareMemory(void);
    void askFirmware(void);
    void startNetwork(const PDWLANFirmware &firmware);
    void logFault(void);
    void logLink(void);
    void logConsole(void);
};

#define super IOService
OSDefineMetaClassAndStructors(PDApplePCIe, IOService);

void
PDApplePCIe::logConsole(void)
{
    static const UInt32 kLogSize = 4096;
    char *text = (char *)IOMalloc(kLogSize);

    if (text == NULL) {
        return;
    }
    fChip.console(text, kLogSize);
    for (char *line = text, *end; line != NULL && *line != 0; line = end) {
        end = strchr(line, '\n');
        if (end != NULL) *end++ = 0;
        if (*line != 0) LOG("chip: %s", line);
    }
    IOFree(text, kLogSize);
}

void
PDApplePCIe::logFault(void)
{
    UInt32 error;
    UInt64 address;

    if (fDART.fault(&error, &address)) {
        LOG("the chip reached for memory it was not given: 0x%llx (0x%08x)", address, error);
    }
}

/* command and status words of both ends: a refused request leaves its mark in one of them */
void
PDApplePCIe::logLink(void)
{
    LOG("link: root port %08x, below it %08x, device %08x; chip %08x, device %08x",
        fBus.read32(PDAPCIeBus::kConfig, 0x04), fBus.read32(PDAPCIeBus::kConfig, 0x1c),
        fBus.read32(PDAPCIeBus::kConfig, 0x78), fBus.read32(PDAPCIeBus::kConfig, 0x100004),
        fBus.read32(PDAPCIeBus::kConfig, 0x1000b4));
}

/* the only memory the chip will ever see; it is never freed, so a late write hits
 * nothing else. Write-combined is Normal non-cacheable, as for the SSD and the trackpad */
bool
PDApplePCIe::shareMemory(void)
{
    static const UInt32 kTables = kPDDARTTables * kPDDARTPageSize;
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        kIODirectionInOut | kIOMapWriteCombineCache, kTables + kPDRingsSize, kPDDARTPageSize);
    UInt64 phys[kPDDARTTables];

    if (md == NULL || md->prepare() != kIOReturnSuccess) {
        LOG("no memory for the Wi-Fi chip");
        OSSafeReleaseNULL(md);
        return false;
    }
    UInt8 *bytes = (UInt8 *)md->getBytesNoCopy();
    bzero(bytes, kTables + kPDRingsSize);
    for (UInt32 i = 0; i < kPDDARTTables; i++) {
        phys[i] = md->getPhysicalSegment(i * kPDDARTPageSize, NULL, kIOMemoryMapperNone);
    }
    fDART.init(&fBus, (uint64_t *)bytes, phys[0], (uint64_t *)(bytes + kPDDARTPageSize), phys[1]);
    for (UInt32 at = 0; at < kPDRingsSize; at += kPDDARTPageSize) {
        IOByteCount length = 0;
        UInt64 page = md->getPhysicalSegment(kTables + at, &length, kIOMemoryMapperNone);

        if (length < kPDDARTPageSize || !fDART.map(kPDRingsAddress + at, page)) {
            LOG("the Wi-Fi memory is in pieces");
            return false;
        }
    }
    fMemory = bytes + kTables;
    return fDART.enable();
}

void
PDApplePCIe::askFirmware(void)
{
    char version[256] = {};
    UInt8 address[6] = {};
    int got;

    if (!fRings.start(&fBus, &fChip, fMemory, NULL)) {
        return;
    }
    got = fRings.getVariable("cur_etheraddr", address, sizeof(address));
    if (got == (int)sizeof(address)) {
        /* the maker's half only: the rest identifies this Mac */
        LOG("the firmware answers: address %02x:%02x:%02x:xx:xx:xx", address[0], address[1], address[2]);
        setProperty("wlan-firmware-answers", kOSBooleanTrue);
    } else {
        LOG("no address from the firmware (%d)", got);
    }
    if (got > -1000) {
        got = fRings.getVariable("ver", version, sizeof(version) - 1);
        if (got > 0) {
            char *end = strchr(version, '\n');

            if (end != NULL) *end = 0;
            LOG("firmware: %s", version);
        } else {
            LOG("no version from the firmware (%d)", got);
        }
    }
    LOG("%u events from the firmware", fRings.eventCount);
}

void
PDApplePCIe::startNetwork(const PDWLANFirmware &firmware)
{
    PDAppleWiFi *wifi = new PDAppleWiFi;

    if (wifi == NULL || !wifi->initWithChip(&fBus, &fChip, &fRings, &fDART, fMemory)) {
        OSSafeReleaseNULL(wifi);
        return;
    }
    if (!wifi->startRadio(firmware)) {
        LOG("the radio does not start");
    } else if (!wifi->attach(this)) {
        LOG("no place for the Wi-Fi interface");
    } else if (!wifi->start(this)) {
        LOG("the Wi-Fi interface does not start");
        wifi->detach(this);
    } else {
        fWiFi = wifi;
        setProperty("wlan-interface", kOSBooleanTrue);
        return;
    }
    wifi->release();
}

void
PDApplePCIe::startFirmware(void)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *file = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("pd-wifi-firmware")) : NULL;
    PDWLANFirmware firmware;
    UInt8 seed[kPDSeedLength];
    bool shared = false;

    if (file == NULL) {
        LOG("no Wi-Fi firmware from the loader");
    } else if (!firmware.parse((const uint8_t *)file->getBytesNoCopy(), file->getLength())) {
        LOG("wififw.bin is damaged (%u bytes)", file->getLength());
    } else if (fChip.attach(&fBus)) {
        LOG("chip memory: %u KB at 0x%x", fChip.ramSize / 1024, fChip.ramBase);
        if (fMode >= 3) {
            shared = shareMemory();
            LOG("memory for the chip: %s", shared ? "ready" : "failed, starting without");
            if (shared) fChip.allowDMA(true);
        }
        read_random(seed, sizeof(seed));
        if (fChip.boot(firmware, seed)) {
            LOG("the firmware runs: interface version %u, flags 0x%x", fChip.sharedFlags & 0xff, fChip.sharedFlags);
            setProperty("wlan-firmware-running", kOSBooleanTrue);
            if (shared && fMode >= 4) {
                startNetwork(firmware);
            } else if (shared) {
                askFirmware();
            }
        }
        logConsole();
        if (shared) logFault();
        if (shared && fWiFi == NULL) logLink();
        if (fWiFi != NULL) {
            fWiFi->run();       /* for good */
        }
    }
    OSSafeReleaseNULL(chosen);
}

void
PDApplePCIe::run(void)
{
    /* mapping device memory before the platform expert is up deadlocks with it */
    OSDictionary *match = serviceMatching("IOPlatformExpert");
    IOService *service = match != NULL ? waitForMatchingService(match, 30ULL * NSEC_PER_SEC) : NULL;
    PDWLANIdentity id = {};
    UInt32 mtp = 0;

    OSSafeReleaseNULL(match);
    if (service == NULL) {
        LOG("the platform expert never came up");
        return;
    }
    service->release();

    /* the SMC takes one user at a time; PDAppleMTP says when it is done with it */
    if (PE_parse_boot_argn("pdmtp", &mtp, sizeof(mtp)) && mtp != 0) {
        match = resourceMatching("PDAppleSMCFree");
        service = match != NULL ? waitForMatchingService(match, 60ULL * NSEC_PER_SEC) : NULL;
        OSSafeReleaseNULL(match);
        if (service == NULL) {
            LOG("the trackpad still has the SMC, giving up");
            return;
        }
        service->release();
    }

    fPort.init(&fBus);
    bool up = fBus.map() && fPort.linkUp();
    publishResource("PDAppleWLANPowerDone", kOSBooleanTrue);    /* PDAppleSMCBattery waits for this */
    if (!up || !fPort.identify(&id)) {
        LOG("Wi-Fi chip not identified");
        return;
    }
    setProperty("wlan-chip", id.chip, 32);
    setProperty("wlan-chip-revision", id.chipRevision, 32);
    LOG("PCI %04x:%04x rev %u (subsystem %04x), link gen %u x%u", id.vendor, id.device, id.revision,
        id.subsystem, id.linkSpeed, id.linkWidth);
    LOG("Wi-Fi chip BCM%x revision %u, Bluetooth %08x", id.chip, id.chipRevision,
        id.bluetooth);
    if (fMode >= 2 && id.chip == 0x4388) {
        startFirmware();
    }
}

void
PDApplePCIe::threadMain(void *arg, wait_result_t)
{
    PDApplePCIe *self = (PDApplePCIe *)arg;

    self->run();
    self->release();
    thread_terminate(current_thread());
}

bool
PDApplePCIe::start(IOService *provider)
{
    UInt32 enable = 0;
    thread_t thread;

    if (!super::start(provider)) {
        return false;
    }
    if (!PE_parse_boot_argn("pdwifi", &enable, sizeof(enable)) || enable == 0) {
        LOG("present; boot with pdwifi=1 to identify the Wi-Fi chip");
        return false;
    }
    fMode = enable;
    retain();       /* for the thread */
    if (kernel_thread_start(&PDApplePCIe::threadMain, this, &thread) != KERN_SUCCESS) {
        release();
        return false;
    }
    thread_deallocate(thread);
    return true;
}
