// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The M4's SSD controller (ANS): an NVMe controller run by an RTKit coprocessor. This half is
 * plain C++ over a small bus interface, so tools/j713/test_ans.cpp can run it against a model.
 *
 * macOS is on the same disk, so it is read-only until allowWrites() finds the one partition that
 * is PureDarwin's root. After that, Write is checked against that partition right where commands
 * are issued, whatever the layers above asked for. No command here trims, formats or deletes.
 *
 * hideOthers() also takes Apple's partitions (iBoot's system container, macOS, Recovery) out of
 * the partition table that readVisible() shows, and refuses to read their blocks.
 */
#ifndef PD_APPLE_ANS_H
#define PD_APPLE_ANS_H

#include <stdint.h>
#include <stddef.h>

struct ANSMemory {
    volatile uint8_t *va;
    uint64_t phys;
    uint32_t size;
};

class ANSBus {
public:
    enum Region { kPMGR, kCoproc, kNVMe, kIdle, kSART };

    virtual uint32_t read32(Region region, uint32_t offset) = 0;
    virtual void write32(Region region, uint32_t offset, uint32_t value) = 0;
    virtual uint64_t read64(Region region, uint32_t offset) = 0;
    virtual void write64(Region region, uint32_t offset, uint64_t value) = 0;
    /* zeroed, physically contiguous, 16 KiB aligned, uncached; never freed */
    virtual bool allocate(ANSMemory *memory, uint32_t size) = 0;
    virtual void barrier(void) = 0;
    virtual void delayUS(uint32_t us) = 0;
    virtual void log(const char *text) = 0;

protected:
    ~ANSBus() {}
};

class PDAppleANS {
public:
    enum { kMaxTransfer = 128 * 1024 };

    bool start(ANSBus *bus);
    /* one Read command, whole blocks, at most maxTransfer() bytes; the data is in data() */
    bool read(uint64_t block, uint32_t blocks);
    /*
     * Opens the partition of Linux type whose ext4 file system has this UUID for writing. The
     * partition table must be sound, that partition must overlap no other, and it must be the
     * only match; otherwise nothing changes.
     */
    bool allowWrites(const uint8_t uuid[16]);
    bool writable(uint64_t block, uint64_t blocks) const;
    /* leaves only EFI and Linux partitions in sight; false, with nothing in sight, if the table is unsound */
    bool hideOthers(void);
    bool visible(uint64_t block, uint64_t blocks) const;
    uint32_t hiddenCount(void) const { return fHiddenCount; }
    /* read() for everything outside this driver: visible blocks only, with the hidden partitions left out */
    bool readVisible(uint64_t block, uint32_t blocks);
    bool anyWritable(void) const { return fWriteBlocks != 0; }
    uint64_t writeStart(void) const { return fWriteStart; }
    uint64_t writeBlocks(void) const { return fWriteBlocks; }
    /* one Write command, from buffer(), under the same limits as read() */
    bool write(uint64_t block, uint32_t blocks);
    bool flush(void);
    /* before the power goes: what is in the cache is written, then the controller stops for good */
    bool stop(void);
    volatile uint8_t *buffer(void) { return fData.va; }

    /* answers the firmware's log messages; call it now and then */
    void poll(void);

    const volatile uint8_t *data(void) const { return fData.va; }
    uint32_t maxTransfer(void) const { return fMaxTransfer; }
    uint32_t blockSize(void) const { return fBlockSize; }
    uint64_t blockCount(void) const { return fBlockCount; }
    const char *model(void) const { return fModel; }
    const char *firmware(void) const { return fFirmware; }
    bool dead(void) const { return fDead; }

private:
    struct Queue {
        ANSMemory sq, cq, tcb;
        uint32_t depth, head, phase;
        uint32_t sqDoorbell, cqDoorbell;
        uint32_t tag;
    };
    struct Command {
        uint8_t opcode;
        uint32_t nsid;
        uint64_t prp1, prp2;
        uint64_t lba;                   /* cdw10-11 */
        uint32_t cdw12;
    };

    ANSBus *fBus;
    Queue fAdmin, fIO;
    ANSMemory fData, fPRPList;
    ANSMemory fShared[16];              /* RTKit buffers by endpoint */
    uint32_t fEndpoints;
    bool fEPMapDone, fIOPAck, fAPAck, fDead;
    uint32_t fSARTProtected, fSARTUsed;
    uint32_t fMaxTransfer, fBlockSize;
    uint64_t fBlockCount;
    uint64_t fWriteStart, fWriteBlocks;
    struct Partition { uint64_t first, last; bool linux, efi; } fPartitions[128];
    uint32_t fPartitionCount, fTableEntries, fTableBlocks, fHiddenCount;
    uint64_t fTable, fFirstUsable;
    ANSMemory fMasked;                  /* the header block, then the table, as others see them */
    bool fHiding;
    char fModel[41], fFirmware[9];

    void say(const char *format, ...) __attribute__((format(printf, 2, 3)));
    bool waitFlag(const bool *flag, uint32_t ms);
    bool powerOn(uint32_t offset, const char *name);
    void forbidIdleGating(void);
    void readSART(void);
    bool allowSART(uint64_t phys, uint32_t size);

    bool send(uint8_t endpoint, uint64_t message);
    void receive(uint8_t endpoint, uint64_t message);
    void management(uint64_t message);
    void giveBuffer(uint8_t endpoint, uint64_t message);
    bool bootCoprocessor(void);

    bool allocateQueues(void);
    bool enableController(void);
    bool createIOQueues(void);
    bool identify(void);
    bool execute(Queue *queue, const Command &command);
    bool transfer(uint8_t opcode, uint64_t block, uint32_t blocks);
    bool mayIssue(const Command &command) const;
    /* on success the table is still in data() */
    bool readPartitions(void);
};

#endif
