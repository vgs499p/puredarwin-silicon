// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleAGX - the GPU of the M4 MacBook Air (j713, t8132), so far without rendering:
 *   pdgpu=1  check what the boot loader hands over, power the GPU on and identify it
 *   pdgpu=2  then also start its firmware and keep answering it
 *   pdgpu=3  then also add memory to its address space, and let an add-on give it its settings
 *   pdgpu=4  then also run two small jobs, and let graphics drivers use it (PDAGXGPU.h)
 *   pdgpu=5  then, before it lets them, also run two drawings of nothing
 * The loader puts its device tree in /chosen as pd-fdt. A step that goes wrong can take the Mac
 * down, so each is announced and given time to reach the log on the disk (pd-dmesg-save writes
 * every two seconds); pdgpuwait=N starts N seconds after boot instead of 40.
 */
#include "PDAGXClient.h"

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#define LOG(fmt, ...) IOLog("PDAppleAGX: " fmt "\n", ##__VA_ARGS__)

class PDKernelAGXBus : public AGXBus
{
public:
    IOMemoryMap *maps[kAGXWindowCount];

    bool map(void)
    {
        for (UInt32 i = 0; i < kAGXWindowCount; i++) {
            IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(kAGXWindows[i].phys, kAGXWindowSize,
                kIODirectionInOut);

            maps[i] = md != NULL ? md->map(kIOMapInhibitCache) : NULL;
            OSSafeReleaseNULL(md);
            if (maps[i] == NULL) {
                LOG("cannot map 0x%llx", kAGXWindows[i].phys);
                return false;
            }
        }
        return true;
    }
    volatile UInt32 *address(Region region, uint32_t offset)
    {
        for (UInt32 i = 0; i < kAGXWindowCount; i++) {
            if (kAGXWindows[i].region == region && offset >= kAGXWindows[i].offset &&
                offset - kAGXWindows[i].offset < kAGXWindowSize) {
                return (volatile UInt32 *)(maps[i]->getVirtualAddress() + (offset - kAGXWindows[i].offset));
            }
        }
        panic("PDAppleAGX: register %d+0x%x is not mapped", region, offset);
    }
    uint32_t read32(Region region, uint32_t offset) override
    {
        uint32_t value = *address(region, offset);

        __asm__ volatile("dsb sy" ::: "memory");
        return value;
    }
    void write32(Region region, uint32_t offset, uint32_t value) override
    {
        __asm__ volatile("dsb sy" ::: "memory");
        *address(region, offset) = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    uint64_t read64(Region region, uint32_t offset) override
    {
        uint64_t value = *(volatile UInt64 *)address(region, offset);

        __asm__ volatile("dsb sy" ::: "memory");
        return value;
    }
    void write64(Region region, uint32_t offset, uint64_t value) override
    {
        __asm__ volatile("dsb sy" ::: "memory");
        *(volatile UInt64 *)address(region, offset) = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    /* the thread has nothing else to do, and the firmware's start takes a while */
    void delayUS(uint32_t us) override { us >= 1000 ? IOSleep(us / 1000) : IODelay(us); }
    void log(const char *text) override { LOG("%s", text); }
};

#define kChunkSize      0x100000        /* new memory comes in pieces of this */
#define kChunkCount     512

/* the five pieces of memory the loader hands over, and what we add */
class PDKernelAGXMemory : public AGXMemory
{
public:
    const AGXHandoff *handoff;
    IOMemoryMap *maps[AGXHandoff::kRegions];
    struct { vm_address_t va; uint64_t phys; } chunks[kChunkCount];
    UInt32 chunkCount, chunkUsed;
    uint64_t freed;         /* the first free page; each one starts with the address of the next */

    bool map(const AGXHandoff *h)
    {
        const boot_args *args = (const boot_args *)PE_state.bootArgs;

        handoff = h;
        for (UInt32 i = 0; i < AGXHandoff::kRegions; i++) {
            UInt64 base = h->regions[i].base, size = h->regions[i].size;

            /* it must be the GPU's alone: writing to memory the kernel gave out would corrupt it */
            if (base < args->physBase + args->memSize && args->physBase < base + size) {
                LOG("memory 0x%llx+0x%llx is in the kernel's range 0x%llx+0x%llx", base, size, args->physBase,
                    args->memSize);
                return false;
            }
            IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(base, size, kIODirectionInOut);

            maps[i] = md != NULL ? md->map(kIOMapWriteCombineCache) : NULL;
            OSSafeReleaseNULL(md);
            if (maps[i] == NULL) {
                LOG("cannot map 0x%llx", base);
                return false;
            }
        }
        /* what earlier boot stages left in the CPU's caches must not land on top of ours later */
        for (UInt32 i = AGXHandoff::kTTBs; i <= AGXHandoff::kMailbox; i++) {
            for (UInt64 at = 0; at < h->regions[i].size; at += 64) {
                __asm__ volatile("dc civac, %0" :: "r"(maps[i]->getVirtualAddress() + at) : "memory");
            }
        }
        __asm__ volatile("dsb sy" ::: "memory");
        return true;
    }
    volatile UInt64 *address(uint64_t phys)
    {
        for (UInt32 i = 0; i < AGXHandoff::kRegions; i++) {
            if (phys >= handoff->regions[i].base && phys - handoff->regions[i].base < handoff->regions[i].size) {
                return (volatile UInt64 *)(maps[i]->getVirtualAddress() + (phys - handoff->regions[i].base));
            }
        }
        for (UInt32 i = 0; i < chunkCount; i++) {
            if (phys >= chunks[i].phys && phys - chunks[i].phys < kChunkSize) {
                return (volatile UInt64 *)(chunks[i].va + (phys - chunks[i].phys));
            }
        }
        return NULL;
    }
    volatile UInt64 *checked(uint64_t phys)
    {
        volatile UInt64 *at = address(phys);

        if (at == NULL) {
            panic("PDAppleAGX: memory 0x%llx is not mapped", (unsigned long long)phys);
        }
        return at;
    }
    bool reaches(uint64_t page) override { return address(page) != NULL; }
    void barrier(void) override { __asm__ volatile("dsb sy" ::: "memory"); }
    void freePage(uint64_t page) override
    {
        *checked(page) = freed;
        freed = page;
    }
    void clear(volatile UInt64 *page)
    {
        for (UInt32 i = 0; i < 0x4000 / 8; i++) {
            page[i] = 0;
        }
    }
    /* chunks stay the GPU's for as long as the machine is up; their pages go around */
    bool newPage(uint64_t *result) override
    {
        if (freed != 0) {
            volatile UInt64 *page = checked(freed);

            *result = freed;
            freed = *page;
            clear(page);
            return true;
        }
        if (chunkCount == 0 || chunkUsed == kChunkSize) {
            if (chunkCount == kChunkCount) {
                LOG("the GPU has used up its %u MB", kChunkCount * (kChunkSize >> 20));
                return false;
            }
            IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, kChunkSize,
                0x3ffffffc000ULL);

            if (md == NULL || md->prepare() != kIOReturnSuccess) {
                OSSafeReleaseNULL(md);
                return false;
            }
            uint64_t phys = md->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);

            if (phys == 0 || (phys & 0x3fff) != 0) {
                md->complete();
                md->release();
                return false;
            }
            chunks[chunkCount].va = (vm_address_t)md->getBytesNoCopy();
            chunks[chunkCount].phys = phys;
            chunkCount++;
            chunkUsed = 0;
        }
        *result = chunks[chunkCount - 1].phys + chunkUsed;
        clear((volatile UInt64 *)(chunks[chunkCount - 1].va + chunkUsed));
        chunkUsed += 0x4000;
        return true;
    }
    uint64_t read64(uint64_t phys) override { return *checked(phys); }
    void write64(uint64_t phys, uint64_t value) override { *checked(phys) = value; }
    void publish(void) override
    {
        /* tlbi vmalle1os: the GPU's address translation listens to the CPU's invalidations */
        __asm__ volatile("dsb sy\n .inst 0xd508811f\n dsb sy\n isb" ::: "memory");
    }
};

class PDAppleAGX : public IOService
{
    OSDeclareDefaultStructors(PDAppleAGX);

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3,
        void *p4) APPLE_KEXT_OVERRIDE;

private:
    PDKernelAGXBus fBus;
    PDKernelAGXMemory fMemory;
    PDAGXDevice fDevice;
    PDAGXFirmware fFirmware;
    PDAGXSpace fSpace;
    UInt32 fMode;
    AGXHandoff fHandoff;
    AGXIdentity fIdentity;
    void * volatile fAddOn;
    /* from here on, fLock guards the firmware, the address spaces and the client */
    IOLock *fLock;
    PDAGXRunner fRunner;
    PDAGXState fStates[AGXHandoff::kMaxStates];
    PDAGXServices fServices;
    PDAGXClient fClient;
    PDAGXGPU fGPU;
    volatile bool fOffered;

    void announce(const char *step);
    bool settle(const PDAGXAddOn *addOn);
    int patiently(int (PDAGXClient::*what)(uint32_t, uint64_t), uint32_t queue, uint64_t job, UInt32 milliseconds);
    static void gpuDescribe(void *, PDAGXDescription *);
    static int gpuOpenProgram(void *, uint64_t, uint32_t *);
    static void gpuCloseProgram(void *, uint32_t);
    static int gpuMap(void *, uint32_t, uint64_t, uint64_t, uint64_t, int);
    static int gpuUnmap(void *, uint32_t, uint64_t, uint64_t);
    static int gpuOpenQueue(void *, uint32_t, uint32_t *);
    static void gpuCloseQueue(void *, uint32_t);
    static int gpuCompute(void *, uint32_t, const void *, const void *, uint32_t, const uint64_t *, uint64_t *);
    static int gpuRender(void *, uint32_t, const void *, const uint64_t *, uint64_t *);
    static int gpuWait(void *, uint32_t, uint64_t, uint32_t);
    static int gpuTimes(void *, uint32_t, uint64_t, uint64_t *);
    static void threadMain(void *arg, wait_result_t);
    void run(void);
    bool readHandoff(void);
};

#define super IOService
OSDefineMetaClassAndStructors(PDAppleAGX, IOService);

bool
PDAppleAGX::readHandoff(void)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *blob = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("pd-fdt")) : NULL;
    PDFDT tree;
    bool ok = false;

    if (blob == NULL) {
        LOG("the boot loader passed no device tree; it needs a newer BOOTAA64.EFI");
    } else if (!tree.open(blob->getBytesNoCopy(), blob->getLength())) {
        LOG("the boot loader's device tree is damaged (%u bytes)", blob->getLength());
    } else {
        ok = fDevice.parse(tree, &fHandoff);
    }
    OSSafeReleaseNULL(chosen);
    return ok;
}

void
PDAppleAGX::run(void)
{
    /* mapping device memory before the platform expert is up deadlocks with it */
    OSDictionary *match = serviceMatching("IOPlatformExpert");
    IOService *platform = match != NULL ? waitForMatchingService(match, 30ULL * NSEC_PER_SEC) : NULL;

    OSSafeReleaseNULL(match);
    if (platform == NULL) {
        LOG("the platform expert never came up");
        return;
    }
    platform->release();
    fDevice.init(&fBus);

    bool handoff = readHandoff();

    if (!fBus.map() || !fDevice.identify(&fIdentity)) {
        return;
    }
    setProperty("gpu-id", fIdentity.version, 32);
    setProperty("gpu-core-mask", fIdentity.coreMask, 32);
    /* what About, Settings and fastfetch show, under macOS's names */
    setProperty("model", "Apple M4");
    setProperty("gpu-core-count", (UInt64)__builtin_popcount(fIdentity.coreMask), 32);
    LOG("identified; %s", handoff ? "the handoff is complete" :
        "without a complete handoff its firmware cannot be started");
    if (fMode < 2 || !handoff) {
        return;
    }
    UInt32 after = 40;
    clock_sec_t now;
    clock_usec_t us;

    PE_parse_boot_argn("pdgpuwait", &after, sizeof(after));
    for (clock_get_system_microtime(&now, &us); now < after && after <= 600; clock_get_system_microtime(&now, &us)) {
        IOSleep(500);
    }
    announce("starting its firmware");
    if (!fMemory.map(&fHandoff) || !fFirmware.start(&fBus, &fMemory, &fHandoff)) {
        LOG("its firmware did not start");
        return;
    }
    LOG("its firmware runs");
    setProperty("firmware-running", true);
    if (fMode >= 3) {
        announce("adding memory");
    }
    if (fMode >= 3 && (!fSpace.open(&fBus, &fMemory, &fHandoff) || !fSpace.check())) {
        LOG("the GPU's memory is not usable");
        fMode = 2;
    }
    if (fMode >= 3) {
        registerService();      /* for the add-on, when there is one */
    }
    bool given = false, offered = false;

    while (fFirmware.running()) {
        const PDAGXAddOn *addOn = (const PDAGXAddOn *)fAddOn;

        IOLockLock(fLock);
        if (addOn != NULL && !given) {
            given = true;
            fOffered = offered = settle(addOn);
        }
        fFirmware.poll();
        IOLockUnlock(fLock);
        if (offered) {
            /* drivers for it match now: PDDRMasahi */
            offered = false;
            setProperty("PDAGXGPUReady", kOSBooleanTrue);
            registerService();
        }
        IOSleep(20);
    }
    setProperty("firmware-running", false);
}

/* says what comes next and waits until that is on the disk, still answering the firmware */
void
PDAppleAGX::announce(const char *step)
{
    LOG("next: %s", step);
    for (UInt32 ms = 0; ms < 5000; ms += 20) {
        if (fFirmware.running()) {
            fFirmware.poll();
        }
        IOSleep(20);
    }
}

/* lets the add-on do its part. Returns whether graphics drivers may use the GPU */
bool
PDAppleAGX::settle(const PDAGXAddOn *addOn)
{
    if (!PDAGXRunner::fits(addOn)) {
        LOG("the add-on is for another version of this driver");
        return false;
    }
    fRunner.bus = &fBus;
    fRunner.memory = &fMemory;
    fRunner.firmware = &fFirmware;
    fRunner.space = &fSpace;
    fRunner.handoff = &fHandoff;
    fRunner.identity = &fIdentity;
    fRunner.offer(&fServices, fStates, random());

    announce("giving the firmware its settings");
    int result = addOn->start(&fServices);

    setProperty("add-on-result", (UInt64)(SInt64)result, 32);
    LOG("the add-on %s (%d)", result == 0 ? "gave the firmware its settings" : "failed", result);
    if (result != 0 || fMode < 4) {
        return false;
    }
    announce(fMode >= 5 ? "running the test jobs and drawings" : "running the test jobs");
    void *queue = IOMallocZero(addOn->queueBytes);

    result = queue != NULL ? addOn->test(&fServices, queue, fMode >= 5) : -1;
    if (queue != NULL) {
        IOFree(queue, addOn->queueBytes);
    }
    setProperty("job-test-result", (UInt64)(SInt64)result, 32);
    LOG("the test jobs %s (%d)", result == 0 ? "ran" : "failed", result);
    if (result != 0 || !fClient.open(&fRunner, addOn, &fServices)) {
        return false;
    }
    fGPU.version = kPDAGXGPUVersion;
    fGPU.context = this;
    fGPU.describe = gpuDescribe;
    fGPU.openProgram = gpuOpenProgram;
    fGPU.closeProgram = gpuCloseProgram;
    fGPU.map = gpuMap;
    fGPU.unmap = gpuUnmap;
    fGPU.openQueue = gpuOpenQueue;
    fGPU.closeQueue = gpuCloseQueue;
    fGPU.compute = gpuCompute;
    fGPU.render = gpuRender;
    fGPU.wait = gpuWait;
    fGPU.times = gpuTimes;
    __asm__ volatile("dmb ish" ::: "memory");       /* the table before the word that it is there */
    return true;
}

#define ME          ((PDAppleAGX *)context)
#define LOCKED(call) \
    IOLockLock(ME->fLock); \
    int result = ME->fClient.call; \
    IOLockUnlock(ME->fLock); \
    return result

void PDAppleAGX::gpuDescribe(void *context, PDAGXDescription *d) { ME->fClient.describe(d); }
int PDAppleAGX::gpuOpenProgram(void *context, uint64_t kernel, uint32_t *program) { LOCKED(openProgram(kernel, program)); }
int PDAppleAGX::gpuUnmap(void *context, uint32_t p, uint64_t at, uint64_t size) { LOCKED(unmap(p, at, size)); }
int PDAppleAGX::gpuOpenQueue(void *context, uint32_t program, uint32_t *queue) { LOCKED(openQueue(program, queue)); }

int
PDAppleAGX::gpuMap(void *context, uint32_t program, uint64_t address, uint64_t physical, uint64_t size, int writable)
{
    LOCKED(map(program, address, physical, size, writable != 0));
}

int
PDAppleAGX::gpuCompute(void *context, uint32_t queue, const void *command, const void *attachments, uint32_t count,
    const uint64_t after[2], uint64_t *job)
{
    LOCKED(compute(queue, command, attachments, count, after, job));
}

int
PDAppleAGX::gpuRender(void *context, uint32_t queue, const void *command, const uint64_t after[2], uint64_t *job)
{
    LOCKED(render(queue, command, after, job));
}

void
PDAppleAGX::gpuCloseProgram(void *context, uint32_t program)
{
    IOLockLock(ME->fLock);
    ME->fClient.closeProgram(program);
    IOLockUnlock(ME->fLock);
}

/* asks again until the answer is not kPDAGXNotYet: often at first, since most jobs are short */
int
PDAppleAGX::patiently(int (PDAGXClient::*what)(uint32_t, uint64_t), uint32_t queue, uint64_t job, UInt32 milliseconds)
{
    UInt64 now, end;

    clock_interval_to_deadline(milliseconds, kMillisecondScale, &end);
    for (UInt32 tries = 0; ; tries++) {
        IOLockLock(fLock);
        int result = (fClient.*what)(queue, job);
        IOLockUnlock(fLock);

        clock_get_uptime(&now);
        if (result != kPDAGXNotYet || now >= end) {
            return result;
        }
        if (tries < 50) {
            IODelay(10);
        } else {
            IOSleep(1);
        }
    }
}

int
PDAppleAGX::gpuTimes(void *context, uint32_t queue, uint64_t job, uint64_t times[4])
{
    LOCKED(times(queue, job, times));
}

int
PDAppleAGX::gpuWait(void *context, uint32_t queue, uint64_t job, uint32_t milliseconds)
{
    return ME->patiently(&PDAGXClient::finished, queue, job, milliseconds);
}

void
PDAppleAGX::gpuCloseQueue(void *context, uint32_t queue)
{
    /* the firmware reports a job that hangs well before this */
    if (ME->patiently(&PDAGXClient::closeIfDone, queue, 0, 30000) != kPDAGXDone) {
        LOG("queue %u did not close", queue);
    }
}

IOReturn
PDAppleAGX::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (name != NULL && name->isEqualTo(kPDAGXAddOnFunction)) {
        return p1 != NULL && OSCompareAndSwapPtr(NULL, p1, &fAddOn) ? kIOReturnSuccess : kIOReturnBusy;
    }
    if (name != NULL && name->isEqualTo(kPDAGXGPUFunction)) {
        if (p1 == NULL || !fOffered) {
            return kIOReturnNotReady;
        }
        *(const PDAGXGPU **)p1 = &fGPU;
        return kIOReturnSuccess;
    }
    return super::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

void
PDAppleAGX::threadMain(void *arg, wait_result_t)
{
    PDAppleAGX *self = (PDAppleAGX *)arg;

    self->run();
    self->release();
    thread_terminate(current_thread());
}

bool
PDAppleAGX::start(IOService *provider)
{
    thread_t thread;

    if (!super::start(provider)) {
        return false;
    }
    if (!PE_parse_boot_argn("pdgpu", &fMode, sizeof(fMode)) || fMode == 0) {
        LOG("present; pdgpu=1 identifies the GPU, pdgpu=2 also starts its firmware, pdgpu=3 also adds memory, "
            "pdgpu=4 also runs jobs, pdgpu=5 also draws");
        return false;
    }
    fLock = IOLockAlloc();
    if (fLock == NULL) {
        return false;
    }
    retain();       /* for the thread */
    if (kernel_thread_start(&PDAppleAGX::threadMain, this, &thread) != KERN_SUCCESS) {
        release();
        return false;
    }
    thread_deallocate(thread);
    return true;
}
