// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleSMCBattery - the battery of the M4 MacBook Air (j713, t8132), read from the SMC and
 * published as macOS does: an IOPMPowerSource with AppleSmartBattery's keys, which IOKit's power
 * sources API reads, and with it the battery menu, Settings and pmset.
 *
 * It also turns the Mac off at Shut Down, as the SMC has one user at a time and this is the one that stays:
 * the power chip is told to stay off (without that the Mac starts again), then the SMC to cut the power.
 * pdbatt=0 leaves it all out, pdpoweroff=0 the turning off.
 */
#include "PDSMCBattery.h"
#include "../PDAppleMTP/PDApplePMUBus.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#define LOG(fmt, ...) IOLog("PDAppleSMCBattery: " fmt "\n", ##__VA_ARGS__)

#define kReadSeconds    10      /* the SMC is kept open, and answered every second, in between */

class PDBatterySMCBus : public PDSMCBus
{
public:
    volatile UInt8 *mbox, *sram;
    bool atHalt;                /* nothing sleeps any more */

    static volatile UInt8 *map(UInt64 phys, UInt32 size)
    {
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
        IOMemoryMap *map = md != NULL ? md->map(kIOMapInhibitCache) : NULL;     /* kept for good */

        OSSafeReleaseNULL(md);
        return map != NULL ? (volatile UInt8 *)map->getVirtualAddress() : NULL;
    }
    uint32_t mbox32(uint32_t o) override { return *(volatile UInt32 *)(mbox + o); }
    uint64_t mbox64(uint32_t o) override { return *(volatile UInt64 *)(mbox + o); }
    void mboxWrite64(uint32_t o, uint64_t v) override
    {
        __asm__ volatile ("dsb sy" ::: "memory");
        *(volatile UInt64 *)(mbox + o) = v;
    }
    void sramWrite32(uint32_t o, uint32_t v) override { *(volatile UInt32 *)(sram + o) = v; }
    void delayUS(uint32_t us) override
    {
        us >= 1000 && !atHalt ? IOSleep((us + 999) / 1000) : IODelay(us);
    }
    void log(const char *what, uint64_t value) override { LOG("smc: %s (0x%llx)", what, value); }
};

class PDSMCPowerSource : public IOPMPowerSource
{
    OSDeclareDefaultStructors(PDSMCPowerSource);

public:
    void update(const PDBatteryState *s);
    void gone(void);

private:
    void number(const char *key, UInt32 value);
    void flag(const char *key, bool value);
};

OSDefineMetaClassAndStructors(PDSMCPowerSource, IOPMPowerSource);

void
PDSMCPowerSource::number(const char *key, UInt32 value)
{
    const OSSymbol *k = OSSymbol::withCString(key);
    OSNumber *n = OSNumber::withNumber(value, 32);

    if (k != NULL && n != NULL) {
        setPSProperty(k, n);
    }
    OSSafeReleaseNULL(n);
    OSSafeReleaseNULL(k);
}

void
PDSMCPowerSource::flag(const char *key, bool value)
{
    const OSSymbol *k = OSSymbol::withCString(key);

    if (k != NULL) {
        setPSProperty(k, value ? kOSBooleanTrue : kOSBooleanFalse);
        k->release();
    }
}

void
PDSMCPowerSource::update(const PDBatteryState *s)
{
    const bool discharging = s->current < 0;
    const UInt32 toEmpty = discharging ? s->toEmpty : kPDBatteryNoTime;
    const UInt32 toFull = s->charging || s->full ? s->toFull : kPDBatteryNoTime;

    setBatteryInstalled(true);
    setExternalConnected(s->external);
    setExternalChargeCapable(s->external);
    setIsCharging(s->charging);
    /* the percentage is worked out from these two, so they carry the one the SMC shows, not the raw charge */
    setCurrentCapacity((s->capacity * s->percent + 50) / 100);
    setMaxCapacity(s->capacity);
    if (s->design != 0) {
        number(kIOPMPSDesignCapacityKey, s->design);
    }
    setVoltage(s->voltage);
    setAmperage(s->current);
    setCycleCount(s->cycles);
    flag("FullyCharged", s->full);
    number("AvgTimeToEmpty", toEmpty);
    number("InstantTimeToEmpty", toEmpty);
    number("AvgTimeToFull", toFull);
    setTimeRemaining(discharging ? toEmpty : s->charging ? toFull : 0);
    number("AppleRawCurrentCapacity", s->remaining);
    number("AppleRawMaxCapacity", s->capacity);
    setAtWarnLevel(!s->external && s->percent <= 10);
    setAtCriticalLevel(!s->external && s->percent <= 3);
    updateStatus();
}

/* a number that no longer changes would be worse than none */
void
PDSMCPowerSource::gone(void)
{
    setBatteryInstalled(false);
    setIsCharging(false);
    updateStatus();
}

class PDAppleSMCBattery : public IOService
{
    OSDeclareDefaultStructors(PDAppleSMCBattery);

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;

private:
    PDBatterySMCBus fBus;
    PDAppleSMC fSMC;

    PDPMUHardwareBus fPMUBus;
    volatile bool fHalting, fParked;

    static void threadMain(void *arg, wait_result_t);
    static int haltRestart(unsigned int type);
    void preparePowerOff(void);
    void powerOff(void);
    void park(void);
    bool waitForSMC(void);
    void run(void);
};

OSDefineMetaClassAndStructors(PDAppleSMCBattery, IOService);

/* the SMC takes one user at a time: first the trackpad's reset line, then the Wi-Fi chip's power, then us */
bool
PDAppleSMCBattery::waitForSMC(void)
{
    static const struct { const char *arg, *resource; } before[] = {
        { "pdmtp", "PDAppleSMCFree" }, { "pdwifi", "PDAppleWLANPowerDone" },
    };

    for (UInt32 i = 0; i < 2; i++) {
        UInt32 on = 0;

        if (!PE_parse_boot_argn(before[i].arg, &on, sizeof(on)) || on == 0) {
            continue;
        }
        OSDictionary *match = resourceMatching(before[i].resource);
        IOService *service = match != NULL ? waitForMatchingService(match, 120ULL * NSEC_PER_SEC) : NULL;

        OSSafeReleaseNULL(match);
        if (service == NULL) {
            LOG("%s never came, the SMC is not ours", before[i].resource);
            return false;
        }
        service->release();
    }
    return true;
}

static PDAppleSMCBattery *sPowerOff;
static int (*sHaltRestart)(unsigned int type);

/* what the platform expert does at a halt, with turning the power off before it */
int
PDAppleSMCBattery::haltRestart(unsigned int type)
{
    if (type == kPEHaltCPU) {
        sPowerOff->powerOff();
    }
    return sHaltRestart(type);
}

void
PDAppleSMCBattery::preparePowerOff(void)
{
    UInt32 enable = 1;

    if ((PE_parse_boot_argn("pdpoweroff", &enable, sizeof(enable)) && enable == 0) || PE_halt_restart == NULL) {
        return;
    }
    if (!fPMUBus.map()) {
        LOG("no power chip, Shut Down will not turn the Mac off");
        return;
    }
    sPowerOff = this;
    sHaltRestart = PE_halt_restart;
    PE_halt_restart = &PDAppleSMCBattery::haltRestart;
}

/* the last thing the Mac does; it returns only where that did not work */
void
PDAppleSMCBattery::powerOff(void)
{
    PDApplePMU pmu(&fPMUBus);

    /* the thread may be in the middle of asking for a key */
    fHalting = true;
    for (UInt32 ms = 0; ms < 3000 && !fParked; ms++) {
        IODelay(1000);
    }
    __sync_synchronize();
    fBus.atHalt = true;
    if (!fSMC.pump() && !fSMC.open(&fBus)) {
        LOG("the SMC does not answer, the Mac stays on");
        return;
    }
    if (!fSMC.setPower("offw")) {
        LOG("the SMC does not take the shutdown, the Mac stays on");
        return;
    }
    if (!pmu.stayOff()) {
        LOG("the power chip does not take the shutdown, the Mac stays on");
        return;
    }
    LOG("turning the Mac off");
    fSMC.setPower("off1");
    IODelay(3000000);
    LOG("the SMC did not turn the Mac off");
}

/* at a halt the SMC belongs to powerOff() */
void
PDAppleSMCBattery::park(void)
{
    if (!fHalting) {
        return;
    }
    __sync_synchronize();
    fParked = true;
    for (;;) {
        IOSleep(1000);
    }
}

void
PDAppleSMCBattery::run(void)
{
    PDBatteryState state = {};

    if (!waitForSMC()) {
        return;
    }
    fBus.mbox = PDBatterySMCBus::map(kPDSMCMailboxPhys, kPDSMCMailboxSize);
    fBus.sram = PDBatterySMCBus::map(kPDSMCSRAMPhys, kPDSMCSRAMSize);
    if (fBus.mbox == NULL || fBus.sram == NULL || !fSMC.open(&fBus)) {
        LOG("the SMC does not answer, no battery");
        return;
    }
    preparePowerOff();
    if (!PDSMCReadBattery(&fSMC, &state)) {
        LOG("the SMC has no battery to show");
        fSMC.close();
        return;
    }
    PDSMCPowerSource *source = OSTypeAlloc(PDSMCPowerSource);
    if (source == NULL || !source->init()) {
        OSSafeReleaseNULL(source);
        fSMC.close();
        return;
    }
    source->setName("AppleSmartBattery");
    source->update(&state);
    if (!source->attach(this)) {
        source->release();
        fSMC.close();
        return;
    }
    source->registerService();
    LOG("%u%%, %u of %u mAh (new: %u), %u mV, %d mA, %u cycles, charger %s", state.percent, state.remaining,
        state.capacity, state.design, state.voltage, state.current, state.cycles, state.external ? "on" : "off");

    for (UInt32 seconds = 1, missed = 0; missed < 6; seconds++) {
        bool external = state.external;

        IOSleep(1000);
        park();
        if (!fSMC.pump()) {
            break;
        }
        if (seconds % kReadSeconds != 0) {
            continue;
        }
        if (!PDSMCReadBattery(&fSMC, &state)) {
            missed++;
            continue;
        }
        missed = 0;
        if (state.external != external) {
            LOG("charger %s at %u%%", state.external ? "on" : "off", state.percent);
        }
        source->update(&state);
    }
    LOG("the SMC stopped answering, the battery is no longer shown");
    source->gone();
    source->release();
    fSMC.close();
}

void
PDAppleSMCBattery::threadMain(void *arg, wait_result_t)
{
    PDAppleSMCBattery *self = (PDAppleSMCBattery *)arg;

    self->run();
    self->release();
    thread_terminate(current_thread());
}

bool
PDAppleSMCBattery::start(IOService *provider)
{
    UInt32 enable = 1;
    thread_t thread;

    if (PE_parse_boot_argn("pdbatt", &enable, sizeof(enable)) && enable == 0) {
        return false;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    retain();       /* for the thread */
    if (kernel_thread_start(&PDAppleSMCBattery::threadMain, this, &thread) != KERN_SUCCESS) {
        release();
        return false;
    }
    thread_deallocate(thread);
    return true;
}
