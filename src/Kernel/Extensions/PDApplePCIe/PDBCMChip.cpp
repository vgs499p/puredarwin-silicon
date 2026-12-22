// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Registers, record layouts and ordering follow brcmfmac's pcie.c and chip.c (ISC) as Asahi Linux
 * runs them on this chip.
 */
#include "PDBCMChip.h"

#include <string.h>

enum { kChipCommon = 0x800, kRadio = 0x812, kPMU = 0x827, kPCIe = 0x83c, kCR4 = 0x83e, kGCI = 0x840, kCA7 = 0x847, kSysMem = 0x849 };
#define kEnumBase           0x18000000u
#define kWindowSize         0x1000u

/* chip common */
#define kCCIntStatus        0x20
#define kCCWatchdog         0x80
#define kCCCoreList         0xfc

/* wrapper: a core's clock and reset */
#define kIOControl          0x408
#define kIOClock            1u
#define kIOForceClock       2u
#define kIOHalt             0x20u           /* the CPUs */
#define kIOPhyClock         0x4u            /* the radio core */
#define kIOPhyReset         0x8u
#define kResetControl       0x800

/* core list descriptors */
#define kDescComponent      1u
#define kDescMasterPort     3u
#define kDescAddress        5u
#define kDescWide           8u              /* an address, with its upper half next */
#define kDescEnd            15u

/* PCIe core */
#define kPCIeConfigAddress  0x120
#define kPCIeConfigData     0x124
#define kPCIeMask           0x4c
#define kPCIeStatus         0x48
#define kPCIeMask64         0xc34           /* from revision 64 */
#define kPCIeStatus64       0xc30

/* config space */
#define kCfgCommand         0x04
#define kCfgBAR0            0x10
#define kCfgBAR2            0x18
#define kCfgWindow          0x80
#define kCfgInterruptMask   0x94
#define kCfgLinkControl     0xbc

/* what lies under the settings at the top of the chip's memory, each ending in length and type */
#define kRecordSeed         0xfeedc0deu
#define kRecordSignature    0xfeedfe51u
#define kRecordMap          0xfeedfe53u
#define kRecordStatus       0xfeedfe54u
#define kRecordEnd          0xfeed0e2du
#define kStatusLength       0x28
enum { kMapStatus = 4, kMapCode = 5, kMapSignature = 6, kMapHeap = 7, kMapRegions = 11 };
#define kHeapGap            0x1000
#define kHeapSize           0x10000

/* the structure the running firmware points to */
#define kSharedConsole      20
#define kConsoleBuffer      8
#define kConsoleSize        12
#define kConsoleIndex       16

static uint32_t
le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t
align4(uint32_t v)
{
    return (v + 3) & ~3u;
}

static uint32_t
crc32(const uint8_t *data, uint32_t length)
{
    uint32_t crc = ~0u;

    while (length-- != 0) {
        crc ^= *data++;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
        }
    }
    return ~crc;
}

bool
PDWLANFirmware::parse(const uint8_t *file, uint32_t length)
{
    static const char tags[][5] = { "FW  ", "SIG ", "NVRM", "CLM ", "TXCP" };
    PDBlob *blobs[] = { &code, &signature, &settings, &regulatory, &txCap };
    uint32_t count;

    memset(this, 0, sizeof(*this));
    if (length < 16 || memcmp(file, "PDWF", 4) != 0 || le32(file + 4) != 1 || le32(file + 12) != length) {
        return false;
    }
    count = le32(file + 8);
    if (count > 16 || 16 + 16 * count > length) {
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *entry = file + 16 + 16 * i;
        uint32_t offset = le32(entry + 4), size = le32(entry + 8);

        if (offset > length || size > length - offset || crc32(file + offset, size) != le32(entry + 12)) {
            return false;
        }
        for (uint32_t t = 0; t < sizeof(tags) / sizeof(tags[0]); t++) {
            if (memcmp(entry, tags[t], 4) == 0) {
                blobs[t]->data = file + offset;
                blobs[t]->length = size;
            }
        }
    }
    return code.length >= 0x1000 && code.length < 0x1000000 && signature.length != 0 && signature.length < 0x1000 &&
        settings.length >= 8 && settings.length <= 64000 && (settings.length & 3) == 0;
}

/* points the BAR0 window at a page of the chip's internal bus */
uint32_t
PDBCMChip::select(uint32_t address)
{
    uint32_t page = address & ~(kWindowSize - 1);

    if (page != fWindow) {
        setConfig(kCfgWindow, page);
        config(kCfgWindow);         /* so the write has arrived */
        fWindow = page;
    }
    return address & (kWindowSize - 1);
}

const PDBCMChip::Core *
PDBCMChip::core(uint32_t id) const
{
    for (uint32_t i = 0; i < fCoreCount; i++) {
        if (fCores[i].id == id) {
            return &fCores[i];
        }
    }
    return nullptr;
}

const PDBCMChip::Core *
PDBCMChip::cpu(void) const
{
    const Core *c = core(kCR4);

    return c != nullptr ? c : core(kCA7);
}

/* the list of cores: a pair of component words, then the core's ports and address ranges */
bool
PDBCMChip::scan(void)
{
    uint32_t at = read(kEnumBase + kCCCoreList), end = at + 0x1000;
    Core *c = nullptr;
    uint32_t wrapperKind = 0;

    fCoreCount = 0;
    if ((at & 3) != 0 || at < kEnumBase || at > kEnumBase + 0x8000000) {
        fBus->log("the core list is nowhere, at", at);
        return false;
    }
    while (at < end) {
        uint32_t word = read(at), type = word & 15;

        at += 4;
        if (type == kDescEnd) {
            uint32_t kept = 0;

            for (uint32_t i = 0; i < fCoreCount; i++) {
                if (fCores[i].base != 0) {
                    fCores[kept++] = fCores[i];
                }
            }
            fCoreCount = kept;
            return kept != 0;
        }
        if (type == kDescComponent) {
            uint32_t second = read(at);

            at += 4;
            c = nullptr;
            if ((second & 15) != kDescComponent) {
                fBus->log("the core list is damaged", second);
                return false;
            }
            uint32_t id = (word >> 8) & 0xfff;
            bool wrapped = ((second >> 14) & 0x3ff) != 0;       /* master and slave wrapper counts */

            if ((wrapped || id == kPMU || id == kGCI) && fCoreCount < kMaxCores) {
                c = &fCores[fCoreCount++];
                *c = { id, second >> 24, 0, 0 };
                /* a core with master ports has its wrapper there */
                wrapperKind = (read(at) & 15) == kDescMasterPort ? 3 : 2;
            }
            continue;
        }
        if ((type & ~kDescWide) != kDescAddress) {
            continue;
        }
        uint32_t size = (word >> 4) & 3, kind = (word >> 6) & 3;

        if (type & kDescWide) {
            at += 4;
        }
        if (size == 3) {
            uint32_t extent = read(at);

            at += (extent & kDescWide) ? 8 : 4;
        }
        if (c == nullptr || size > 1) {
            continue;
        }
        if (kind == 0 && c->base == 0) {
            c->base = word & 0xfffff000;
        } else if (kind == wrapperKind && c->wrapper == 0) {
            c->wrapper = word & 0xfffff000;
        }
    }
    fBus->log("the core list does not end", at);
    return false;
}

void
PDBCMChip::disableCore(const Core *c, uint32_t before, uint32_t during)
{
    if (!(read(c->wrapper + kResetControl) & 1)) {
        write(c->wrapper + kIOControl, before | kIOForceClock | kIOClock);
        read(c->wrapper + kIOControl);
        write(c->wrapper + kResetControl, 1);
        fBus->delayUS(20);
        for (int i = 0; i < 30 && !(read(c->wrapper + kResetControl) & 1); i++) {
            fBus->delayUS(10);
        }
    }
    write(c->wrapper + kIOControl, during | kIOForceClock | kIOClock);
    read(c->wrapper + kIOControl);
}

bool
PDBCMChip::resetCore(const Core *c, uint32_t before, uint32_t during, uint32_t after)
{
    disableCore(c, before, during);
    for (int i = 0; read(c->wrapper + kResetControl) & 1; i++) {
        if (i > 50) {
            fBus->log("a core stays in reset", c->id);
            return false;
        }
        write(c->wrapper + kResetControl, 0);
        fBus->delayUS(50);
    }
    write(c->wrapper + kIOControl, after | kIOClock);
    read(c->wrapper + kIOControl);
    return true;
}

bool
PDBCMChip::halt(void)
{
    const Core *c = cpu();

    if (!resetCore(c, read(c->wrapper + kIOControl) & kIOHalt, kIOHalt, kIOHalt)) {
        return false;
    }
    /* the firmware takes the radio out of reset itself */
    for (uint32_t i = 0; i < fCoreCount; i++) {
        if (fCores[i].id == kRadio && fCores[i].wrapper != 0) {
            disableCore(&fCores[i], kIOPhyReset | kIOPhyClock, kIOPhyClock);
        }
    }
    return true;
}

/* the chip's own watchdog resets everything but its PCIe link */
bool
PDBCMChip::resetChip(void)
{
    const Core *common = core(kChipCommon), *pcie = core(kPCIe);
    uint32_t bar0 = config(kCfgBAR0), bar2 = config(kCfgBAR2), command = config(kCfgCommand) & 0xffff;
    uint32_t link = config(kCfgLinkControl), ids = 0xffffffff;

    setConfig(kCfgLinkControl, link & ~3u);         /* no link power saving during the reset */
    if (common->revision >= 65) {
        uint32_t mask = 0x10000000u | (pcie->revision < 66 ? 0x80000000u : 0);
        uint32_t watchdog = (read(common->base + kCCWatchdog) & 0x0fffffff) | mask;

        write(common->base + kCCWatchdog, watchdog);
        write(common->base + kCCWatchdog, (watchdog & 0xf0000000) | 4);
        fBus->delayUS(10000);
    } else {
        write(common->base + kCCWatchdog, 4);
        fBus->delayUS(100000);
    }
    fWindow = 1;                                    /* no page: whatever it was, it is gone */
    for (int i = 0; i < 100 && ids == 0xffffffff; i++) {
        ids = config(0);
        fBus->delayUS(1000);
    }
    if (ids == 0xffffffff) {
        fBus->log("the chip does not return from its reset", ids);
        return false;
    }
    setConfig(kCfgBAR0, bar0);
    setConfig(kCfgBAR2, bar2);
    setConfig(kCfgCommand, command);
    if (common->revision >= 65) {
        uint32_t mask = 0x10000000u | (pcie->revision < 66 ? 0x80000000u : 0);

        write(common->base + kCCIntStatus, read(common->base + kCCIntStatus) | mask);
    }
    setConfig(kCfgLinkControl, link);
    return true;
}

bool
PDBCMChip::measureRAM(void)
{
    const Core *c = core(kCR4);
    uint32_t banks, first = 0, bankIndex = 0x40, bankInfo = 0x44;

    if (c != nullptr) {
        uint32_t cap = read(c->base + 4);

        banks = (cap & 15) + ((cap >> 4) & 15);
    } else if ((c = core(kSysMem)) != nullptr) {
        /* resetChip() leaves this core in reset, where every read is all ones */
        if (c->wrapper == 0) {
            fBus->log("the memory core has no wrapper", c->base);
            return false;
        }
        if ((read(c->wrapper + kIOControl) & (kIOForceClock | kIOClock)) != kIOClock ||
            (read(c->wrapper + kResetControl) & 1)) {
            if (!resetCore(c, 0, 0, 0)) {
                return false;
            }
        }
        uint32_t info = read(c->base);

        banks = c->revision >= 12 ? (info >> 16) & 0xff : info & 0x1f;
        first = c->revision >= 12 ? info >> 24 : (info >> 5) & 0x1f;        /* ROM banks come first */
        bankIndex = 0x10;
        bankInfo = 0x40;
    } else {
        fBus->log("no memory core", 0);
        return false;
    }
    ramBase = 0x200000;             /* BCM4388 */
    ramSize = 0;
    for (uint32_t i = 0; i < banks; i++) {
        write(c->base + bankIndex, first + i);
        uint32_t info = read(c->base + bankInfo);

        ramSize += ((info & 0x7f) + 1) * (c->id == kCR4 && (info & 0x200) ? 1024 : 8192);
    }
    if (ramSize < 0x100000 || ramSize > 0x400000) {
        fBus->log("implausible memory size", ramSize);
        return false;
    }
    return true;
}

bool
PDBCMChip::attach(PDAPCIeBus *bus)
{
    memset((void *)this, 0, sizeof(*this));
    fBus = bus;
    fWindow = 1;
    if (!scan()) {
        return false;
    }
    if (core(kChipCommon) == nullptr || core(kPCIe) == nullptr) {
        fBus->log("a core is missing, found", fCoreCount);
        return false;
    }
    if (cpu() == nullptr || cpu()->wrapper == 0) {
        fBus->log("no CPU in the chip", fCoreCount);
        return false;
    }
    return halt() && resetChip() && halt() && measureRAM();
}

void
PDBCMChip::copyToRAM(uint32_t address, const uint8_t *data, uint32_t length)
{
    for (uint32_t i = 0; i < length; i += 4) {
        uint8_t last[4] = {};

        if (length - i < 4) {
            memcpy(last, data + i, length - i);
        }
        setRAM(address + i, le32(length - i < 4 ? last : data + i));
    }
}

/* reserves a record that ends at `top`; its data goes to the address returned */
uint32_t
PDBCMChip::record(uint32_t top, uint32_t type, uint32_t length, bool checked)
{
    length = align4(length);
    setRAM(top - 4, type);
    setRAM(top - 8, checked ? length | ((length ^ 0xffff) << 16) : length);
    return top - 8 - length;
}

bool
PDBCMChip::inRAM(uint32_t address, uint32_t length) const
{
    return (address & 3) == 0 && address >= ramBase && length <= ramSize && address - ramBase <= ramSize - length;
}

void
PDBCMChip::allowDMA(bool allow)
{
    uint32_t command = config(kCfgCommand) & 0xffff & ~4u;

    setConfig(kCfgCommand, command | (allow ? 4 : 0));
    config(kCfgCommand);
}

void
PDBCMChip::writePCIe(uint32_t offset, uint32_t value)
{
    write(core(kPCIe)->base + offset, value);
}

bool
PDBCMChip::boot(const PDWLANFirmware &fw, const uint8_t seed[kPDSeedLength])
{
    const Core *pcie = core(kPCIe);
    uint32_t top = ramBase + ramSize, codeEnd = ramBase + fw.code.length, heap = align4(codeEnd + kHeapGap);
    uint32_t records = 5 * 8 + kPDSeedLength + align4(fw.signature.length) + kStatusLength + kMapRegions * 8;
    uint32_t map[kMapRegions][2] = {}, at, before, value;

    if (fw.code.length > ramSize || heap + kHeapSize + records + fw.settings.length > top) {
        fBus->log("the firmware does not fit the chip's memory", ramSize);
        return false;
    }

    /* interrupts off, and this register is written back once, as Linux does on every start */
    write(pcie->base + kPCIeConfigAddress, 0x4e0);
    write(pcie->base + kPCIeConfigData, read(pcie->base + kPCIeConfigData));
    write(pcie->base + (pcie->revision >= 64 ? kPCIeMask64 : kPCIeMask), 0);
    write(pcie->base + (pcie->revision >= 64 ? kPCIeStatus64 : kPCIeStatus), 0xffffffff);
    setConfig(kCfgInterruptMask, 0);
    write(pcie->base + kPCIeConfigAddress, 0x814);
    write(pcie->base + kPCIeConfigData, 0xffffffff);

    copyToRAM(ramBase, fw.code.data, fw.code.length);
    at = top - fw.settings.length;
    copyToRAM(at, fw.settings.data, fw.settings.length);

    at = record(at, kRecordSeed, kPDSeedLength, false);
    copyToRAM(at, seed, kPDSeedLength);
    map[kMapSignature][1] = at;
    at = record(at, kRecordSignature, fw.signature.length, true);
    copyToRAM(at, fw.signature.data, fw.signature.length);
    map[kMapSignature][0] = map[kMapStatus][1] = at;
    at = record(at, kRecordStatus, kStatusLength, true);
    for (uint32_t i = 0; i < kStatusLength; i += 4) {
        setRAM(at + i, 0);
    }
    map[kMapStatus][0] = at;
    map[kMapCode][0] = ramBase;
    map[kMapCode][1] = codeEnd;
    map[kMapHeap][0] = heap;
    map[kMapHeap][1] = heap + kHeapSize;
    at = record(at, kRecordMap, sizeof(map), true);
    for (uint32_t i = 0; i < kMapRegions; i++) {
        setRAM(at + 8 * i, map[i][0]);
        setRAM(at + 8 * i + 4, map[i][1]);
    }
    at = record(at, kRecordEnd, 0, true);
    for (uint32_t clear = align4(codeEnd); clear < at; clear += 4) {
        setRAM(clear, 0);
    }

    /* a sample is enough to tell memory from a dead link */
    for (uint32_t i = 0; i + 4 <= fw.code.length; i += 0x1000) {
        if (ram(ramBase + i) != le32(fw.code.data + i)) {
            fBus->log("the chip's memory does not hold the firmware, at", i);
            return false;
        }
    }
    before = ram(top - 4);
    if (before != le32(fw.settings.data + fw.settings.length - 4)) {
        fBus->log("the chip's memory does not hold the settings", before);
        return false;
    }

    /* with a signature the chip finds the entry point itself */
    if (!resetCore(cpu(), kIOHalt, 0, 0)) {
        return false;
    }
    value = before;
    for (int i = 0; i < 100 && value == before; i++) {
        fBus->delayUS(50000);
        value = ram(top - 4);
    }
    if (value == before) {
        fBus->log("the firmware does not start; signature status", ram(map[kMapStatus][0]));
        return false;
    }
    if (!inRAM(value, 128)) {
        fBus->log("the firmware answers with a bad address", value);
        return false;
    }
    sharedAddress = value;
    sharedFlags = ram(value);
    return true;
}

uint32_t
PDBCMChip::console(char *text, uint32_t size)
{
    uint32_t info, buffer, length, index, count;

    text[0] = 0;
    if (sharedAddress == 0) {
        return 0;
    }
    info = ram(sharedAddress + kSharedConsole);
    if (!inRAM(info, 20)) {
        return 0;
    }
    buffer = ram(info + kConsoleBuffer);
    length = ram(info + kConsoleSize);
    index = ram(info + kConsoleIndex);
    if (length == 0 || length > 0x10000 || !inRAM(buffer, align4(length)) || index >= length) {
        return 0;
    }
    count = size - 1 < length ? size - 1 : length;
    uint32_t out = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t from = (index + length - count + i) % length;
        char ch = (char)(ram(buffer + (from & ~3u)) >> (8 * (from & 3)));

        if (ch == '\n' || (ch >= ' ' && ch <= '~')) {
            text[out++] = ch;
        }
    }
    text[out] = 0;
    return out;
}
