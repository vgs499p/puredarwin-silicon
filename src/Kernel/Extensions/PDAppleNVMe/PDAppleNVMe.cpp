// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleNVMe - the internal SSD of the M4 MacBook Air (j713, t8132).
 *
 *   pdssd=1   read-only
 *   pdssd=2   writes too, but only inside the partition whose ext4 UUID is boot-uuid
 *   pdssdall=1   also shows Apple's partitions, which are otherwise hidden and unreadable
 *
 * macOS lives on this disk. PDAppleANS enforces the limit on every command it issues; the checks
 * here only turn a refusal into a clean error. Off without the boot-arg.
 */
#include "PDAppleANS.h"

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorage.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <uuid/uuid.h>

#define LOG(fmt, ...) IOLog("PDAppleNVMe: " fmt "\n", ##__VA_ARGS__)

/* power-management@, nvme@ (three ranges; the mailbox is at +0x8000 of the second) and sart@
 * of the J713 device tree, in ANSBus::Region order */
static const struct { UInt64 phys; UInt32 size; } kRegions[] = {
    { 0x380700000ULL, 0x4000 },
    { 0x481600000ULL, 0xc000 },
    { 0x4c5cc0000ULL, 0x60000 },
    { 0x483000000ULL, 0x4000 },
    { 0x485c50000ULL, 0x4000 },
};
#define kRegionCount (sizeof(kRegions) / sizeof(kRegions[0]))

class PDKernelANSBus : public ANSBus
{
public:
    IOMemoryMap *maps[kRegionCount];
    volatile UInt8 *regs[kRegionCount];

    bool map(void)
    {
        for (UInt32 i = 0; i < kRegionCount; i++) {
            IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(kRegions[i].phys, kRegions[i].size,
                kIODirectionInOut);

            maps[i] = md != NULL ? md->map(kIOMapInhibitCache) : NULL;
            OSSafeReleaseNULL(md);
            if (maps[i] == NULL) {
                LOG("cannot map 0x%llx", kRegions[i].phys);
                return false;
            }
            regs[i] = (volatile UInt8 *)maps[i]->getVirtualAddress();
        }
        return true;
    }
    uint32_t read32(Region region, uint32_t offset) override
    {
        uint32_t value = *(volatile uint32_t *)(regs[region] + offset);
        barrier();
        return value;
    }
    void write32(Region region, uint32_t offset, uint32_t value) override
    {
        barrier();
        *(volatile uint32_t *)(regs[region] + offset) = value;
        barrier();
    }
    uint64_t read64(Region region, uint32_t offset) override
    {
        uint64_t value = *(volatile uint64_t *)(regs[region] + offset);
        barrier();
        return value;
    }
    void write64(Region region, uint32_t offset, uint64_t value) override
    {
        barrier();
        *(volatile uint64_t *)(regs[region] + offset) = value;
        barrier();
    }
    /* the firmware may use these for as long as the machine is up, so they are never released */
    bool allocate(ANSMemory *memory, uint32_t size) override
    {
        uint32_t rounded = (size + 0x3fff) & ~0x3fffu;
        IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, rounded,
            0x00000ffffffffc000ULL);

        if (md == NULL) {
            return false;
        }
        if (md->prepare() != kIOReturnSuccess) {
            md->release();
            return false;
        }
        memory->va = (volatile uint8_t *)md->getBytesNoCopy();
        memory->phys = md->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
        memory->size = rounded;
        for (uint32_t i = 0; i < rounded; i += 8) {
            *(volatile uint64_t *)(memory->va + i) = 0;
        }
        barrier();
        return memory->phys != 0;
    }
    void barrier(void) override { __asm__ volatile ("dsb sy" ::: "memory"); }
    void delayUS(uint32_t us) override
    {
        if (us >= 1000) {
            IOSleep(us / 1000);
        } else {
            IODelay(us);
        }
    }
    void log(const char *text) override { LOG("%s", text); }
};

struct DiskRequest {
    enum Kind { kRead, kWrite, kWriteThrough, kFlush, kStop } kind;
    DiskRequest *next;
    IOMemoryDescriptor *buffer;
    UInt64 block, blocks;
    IOStorageCompletion completion;
};

class PDAppleNVMe;

class PDAppleSSDDisk : public IOBlockStorageDevice
{
    OSDeclareDefaultStructors(PDAppleSSDDisk)

public:
    PDAppleNVMe *owner;
    PDAppleANS *ans;

    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks,
        IOStorageAttributes *attributes, IOStorageCompletion *completion) override;
    IOReturn doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions) override;
    IOReturn doEjectMedia(void) override { return kIOReturnUnsupported; }
    IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
    UInt32 doGetFormatCapacities(UInt64 *capacities, UInt32 count) const override
    {
        if (capacities != NULL && count != 0) {
            capacities[0] = ans->blockCount() * ans->blockSize();
        }
        return 1;
    }
    char *getVendorString(void) override { return (char *)"Apple"; }
    char *getProductString(void) override { return (char *)ans->model(); }
    char *getRevisionString(void) override { return (char *)ans->firmware(); }
    char *getAdditionalDeviceInfoString(void) override { return (char *)(ans->anyWritable() ? "one partition writable" : "read-only"); }
    IOReturn reportBlockSize(UInt64 *size) override { *size = ans->blockSize(); return kIOReturnSuccess; }
    IOReturn reportEjectability(bool *yes) override { *yes = false; return kIOReturnSuccess; }
    IOReturn reportMaxValidBlock(UInt64 *block) override { *block = ans->blockCount() - 1; return kIOReturnSuccess; }
    IOReturn reportMediaState(bool *present, bool *changed) override
    {
        *present = true;
        if (changed != NULL) {
            *changed = false;
        }
        return kIOReturnSuccess;
    }
    IOReturn reportRemovability(bool *yes) override { *yes = false; return kIOReturnSuccess; }
    IOReturn reportWriteProtection(bool *yes) override { *yes = !ans->anyWritable(); return kIOReturnSuccess; }
};


class PDAppleNVMe : public IOService
{
    OSDeclareDefaultStructors(PDAppleNVMe)

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    IOReturn submitRequest(DiskRequest::Kind kind, IOMemoryDescriptor *buffer, UInt64 block, UInt64 blocks,
        IOStorageCompletion *completion);
    IOReturn flushAndWait(DiskRequest::Kind kind = DiskRequest::kFlush);

private:
    PDKernelANSBus fBus;
    PDAppleANS fANS;
    IOLock *fLock;
    bool fWrites, fServing;
    DiskRequest *fFirst;
    DiskRequest **fLast;

    static void threadMain(void *arg, wait_result_t wr);
    static IOReturn powerChange(void *target, void *, UInt32 message, IOService *, void *, vm_size_t);
    void run(void);
    bool publishDisk(void);
    void serve(DiskRequest *request);
};

OSDefineMetaClassAndStructors(PDAppleSSDDisk, IOBlockStorageDevice)

#define super IOService
OSDefineMetaClassAndStructors(PDAppleNVMe, IOService)

/* an error return means "not started": the caller completes the request itself */
IOReturn
PDAppleSSDDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *attributes,
    IOStorageCompletion *completion)
{
    if (buffer == NULL || completion == NULL) {
        return kIOReturnBadArgument;
    }
    IODirection direction = buffer->getDirection();
    bool write = direction == kIODirectionOut;

    if (direction != kIODirectionIn && direction != kIODirectionOut) {
        return kIOReturnBadArgument;
    }
    if (nblks == 0 || block >= ans->blockCount() || nblks > ans->blockCount() - block ||
        buffer->getLength() < nblks * ans->blockSize()) {
        return kIOReturnBadArgument;
    }
    if (!ans->visible(block, nblks)) {
        return kIOReturnNotPermitted;
    }
    if (write && !ans->writable(block, nblks)) {
        return kIOReturnNotWritable;
    }
    bool through = write && attributes != NULL && (attributes->options & kIOStorageOptionForceUnitAccess);

    return owner->submitRequest(!write ? DiskRequest::kRead : through ? DiskRequest::kWriteThrough : DiskRequest::kWrite,
        buffer, block, nblks, completion);
}

IOReturn
PDAppleSSDDisk::doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions)
{
    return ans->anyWritable() ? owner->flushAndWait() : kIOReturnSuccess;
}

IOReturn
PDAppleNVMe::submitRequest(DiskRequest::Kind kind, IOMemoryDescriptor *buffer, UInt64 block, UInt64 blocks,
    IOStorageCompletion *completion)
{
    if (fANS.dead()) {
        return kIOReturnNotReady;
    }
    DiskRequest *request = IONew(DiskRequest, 1);

    if (request == NULL) {
        return kIOReturnNoMemory;
    }
    if (buffer != NULL) {
        buffer->retain();
    }
    request->kind = kind;
    request->next = NULL;
    request->buffer = buffer;
    request->block = block;
    request->blocks = blocks;
    request->completion = *completion;
    IOLockLock(fLock);
    *fLast = request;
    fLast = &request->next;
    IOLockWakeup(fLock, &fFirst, true);
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

struct FlushWait {
    IOLock *lock;
    bool done;
    IOReturn status;
};

static void
flushDone(void *target, void *, IOReturn status, UInt64)
{
    FlushWait *wait = (FlushWait *)target;

    IOLockLock(wait->lock);
    wait->status = status;
    wait->done = true;
    IOLockWakeup(wait->lock, wait, true);
    IOLockUnlock(wait->lock);
}

IOReturn
PDAppleNVMe::flushAndWait(DiskRequest::Kind kind)
{
    FlushWait wait = { fLock, false, kIOReturnSuccess };
    IOStorageCompletion completion = { &wait, flushDone, NULL };
    IOReturn status = submitRequest(kind, NULL, 0, 0, &completion);

    if (status != kIOReturnSuccess) {
        return status;
    }
    IOLockLock(fLock);
    while (!wait.done) {
        IOLockSleep(fLock, &wait, THREAD_UNINT);
    }
    IOLockUnlock(fLock);
    return wait.status;
}

/* the file systems are closed by now; the SSD still has what they wrote last in its cache */
IOReturn
PDAppleNVMe::powerChange(void *target, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    PDAppleNVMe *self = (PDAppleNVMe *)target;

    if (self->fServing && message == kIOMessageSystemWillPowerOff) {
        LOG("%s", self->flushAndWait(DiskRequest::kStop) == kIOReturnSuccess ? "stopped" : "did not stop cleanly");
    } else if (self->fServing && self->fANS.anyWritable() && message == kIOMessageSystemWillRestart) {
        self->flushAndWait();
    }
    return kIOReturnSuccess;
}

void
PDAppleNVMe::serve(DiskRequest *request)
{
    UInt32 most = fANS.maxTransfer() / fANS.blockSize();
    UInt64 done = 0;
    IOReturn status = kIOReturnSuccess;

    while (done < request->blocks) {
        UInt32 now = request->blocks - done > most ? most : (UInt32)(request->blocks - done);
        IOByteCount bytes = (IOByteCount)now * fANS.blockSize();

        IOByteCount at = done * fANS.blockSize();
        bool ok;

        if (request->kind == DiskRequest::kRead) {
            ok = fANS.readVisible(request->block + done, now) &&
                request->buffer->writeBytes(at, (const void *)fANS.data(), bytes) == bytes;
        } else {
            ok = request->buffer->readBytes(at, (void *)fANS.buffer(), bytes) == bytes &&
                fANS.write(request->block + done, now);
        }
        if (!ok) {
            LOG("%s of %u blocks at %llu failed", request->kind == DiskRequest::kRead ? "read" : "write", now,
                request->block + done);
            status = kIOReturnIOError;
            break;
        }
        done += now;
    }
    if (status == kIOReturnSuccess &&
        (request->kind == DiskRequest::kFlush || request->kind == DiskRequest::kWriteThrough) && !fANS.flush()) {
        LOG("flush failed");
        status = kIOReturnIOError;
    }
    if (request->kind == DiskRequest::kStop && !fANS.stop()) {
        status = kIOReturnIOError;
    }
    OSSafeReleaseNULL(request->buffer);
    IOStorage::complete(&request->completion, status, done * fANS.blockSize());
    IODelete(request, DiskRequest, 1);
}

bool
PDAppleNVMe::publishDisk(void)
{
    PDAppleSSDDisk *disk = OSTypeAlloc(PDAppleSSDDisk);
    bool ok = false;

    if (disk != NULL) {
        disk->owner = this;
        disk->ans = &fANS;
        if (disk->init(NULL)) {
            disk->setProperty(kIOBlockStorageDeviceTypeKey, kIOBlockStorageDeviceTypeGeneric);
            disk->setName("AppleSSD");
            if (disk->attach(this)) {
                ok = disk->start(this);
                if (!ok) {
                    disk->detach(this);
                }
            }
        }
    }
    if (ok) {
        disk->registerService();
    }
    OSSafeReleaseNULL(disk);
    return ok;
}

void
PDAppleNVMe::run(void)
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
    if (!fBus.map() || !fANS.start(&fBus)) {
        LOG("the SSD stays off");
        return;
    }
    LOG("%s, firmware %s, %llu blocks of %u bytes, %u KB per read", fANS.model(), fANS.firmware(),
        fANS.blockCount(), fANS.blockSize(), fANS.maxTransfer() / 1024);

    /* prove the I/O queue with the partition table before anything else sees the disk */
    if (!fANS.read(1, 1)) {
        LOG("cannot read the partition table; the SSD stays off");
        return;
    }
    const volatile UInt8 *d = fANS.data();
    bool gpt = d[0] == 'E' && d[1] == 'F' && d[2] == 'I' && d[3] == ' ' && d[4] == 'P' && d[5] == 'A';

    LOG("block 1 read, %s", gpt ? "it is a GPT header" : "but it is not a GPT header");
    if (gpt && fWrites) {
        char text[40] = "";
        uuid_t uuid;

        if (!PE_parse_boot_argn("boot-uuid", text, sizeof(text)) || uuid_parse(text, uuid) != 0) {
            LOG("pdssd=2 without a boot-uuid; staying read-only");
        } else if (fANS.allowWrites(uuid)) {
            LOG("writes allowed only in blocks %llu to %llu", fANS.writeStart(),
                fANS.writeStart() + fANS.writeBlocks() - 1);
        }
    }
    UInt32 all = 0;

    if (gpt && !(PE_parse_boot_argn("pdssdall", &all, sizeof(all)) && all != 0)) {
        gpt = fANS.hideOthers();
        if (gpt) {
            LOG("%u of Apple's partitions hidden; pdssdall=1 shows them", fANS.hiddenCount());
        } else {
            LOG("cannot tell Apple's partitions apart, so nothing is shown");
        }
    }
    if (!gpt || !publishDisk()) {
        LOG("the disk is not published");
        return;
    }
    fServing = true;
    registerPrioritySleepWakeInterest(&PDAppleNVMe::powerChange, this, NULL);
    LOG("disk published %s", fANS.anyWritable() ? "with one writable partition" : "read-only");

    for (;;) {
        AbsoluteTime deadline;
        DiskRequest *request;

        IOLockLock(fLock);
        if (fFirst == NULL) {
            clock_interval_to_deadline(100, kMillisecondScale, &deadline);
            IOLockSleepDeadline(fLock, &fFirst, deadline, THREAD_UNINT);
        }
        request = fFirst;
        if (request != NULL) {
            fFirst = request->next;
            if (fFirst == NULL) {
                fLast = &fFirst;
            }
        }
        IOLockUnlock(fLock);
        if (request != NULL) {
            serve(request);
        }
        fANS.poll();
    }
}

void
PDAppleNVMe::threadMain(void *arg, wait_result_t)
{
    PDAppleNVMe *self = (PDAppleNVMe *)arg;

    self->run();
    self->release();
    thread_terminate(current_thread());
}

bool
PDAppleNVMe::start(IOService *provider)
{
    UInt32 enable = 0;
    thread_t thread;

    if (!super::start(provider)) {
        return false;
    }
    if (!PE_parse_boot_argn("pdssd", &enable, sizeof(enable)) || enable == 0) {
        LOG("present; boot with pdssd=1 to read the internal SSD");
        return false;
    }
    fWrites = enable == 2;
    fFirst = NULL;
    fLast = &fFirst;
    fLock = IOLockAlloc();
    if (fLock == NULL) {
        return false;
    }
    retain();       /* for the thread, which runs for as long as the machine does */
    if (kernel_thread_start(&PDAppleNVMe::threadMain, this, &thread) != KERN_SUCCESS) {
        IOLockFree(fLock);
        fLock = NULL;
        release();
        return false;
    }
    thread_deallocate(thread);
    return true;
}
