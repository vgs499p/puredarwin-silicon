// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: (MPL-2.0 OR BSD-2-Clause) AND MIT
/*
 * PDAppleMTP - the internal keyboard of the M4 MacBook Air (j713, t8132).
 *
 * The keyboard and trackpad sit behind the multi-touch processor (MTP), an
 * ASC coprocessor whose firmware iBoot preloads. Reaching the keyboard takes:
 *
 *   dart-mtp        streams put in bypass, so the shared buffers RTKit and
 *                   the HID ring ask for can be given as physical addresses
 *   mtp (ASC)       started, then woken through RTKit over its v4 mailbox
 *   dockchannel-mtp a pair of FIFOs carrying the HID transport: commands and
 *                   acks, init/ready events, and "drain the ring" notices
 *   HID ring        2 MiB of host memory the MTP writes input frames into
 *   trackpad        its controller needs Apple's firmware first: the loader passes
 *                   \EFI\BOOT\tpmtfw.bin (tools/j713/tpfw.py) in /chosen, and without
 *                   it, or with pdtrackpad=0, the trackpad stays off
 *
 * The protocol follows Linux's drivers/soc/apple/{rtkit,rtkit-helper,mailbox,
 * dockchannel}.c, drivers/iommu/apple-dart.c and drivers/hid/dockchannel-hid
 * as Gravity Linux carries them for t8132. Everything runs on one polling
 * thread (no interrupts), which is plenty for a keyboard.
 *
 * Off unless booted with pdmtp=1: a fault in an unproven driver must not keep
 * the rest of the system from coming up.
 */
/*
 * Parts of the HID transport (ring reading, interface setup, command replies) are adapted from
 * drivers/hid/dockchannel-hid/dockchannel-hid.c, "GPL-2.0 OR MIT", used under MIT:
 *
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
 * associated documentation files (the "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the
 * following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
 * LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO
 * EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/OSAtomic.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "PDAppleMTPHID.h"
#include "PDHIDEventQueue.h"
#include "PDAppleSMC.h"
#include "PDKeyboardLight.h"
#include "../PDAppleSPITopcase/PDTopcaseTrackpad.h"

#define LOG(fmt, ...) IOLog("PDAppleMTP: " fmt "\n", ##__VA_ARGS__)

/* ---- ADT geometry ---------------------------------------------------- */
#define kASCCPUControl          0x44
#define kASCCPUControlRun       (1u << 4)
#define kASCMailbox             0x8000          /* asc-mailbox-v4 inside the ASC block */
#define kMboxA2IControl         0x110
#define kMboxA2ISend0           0x800
#define kMboxA2ISend1           0x808
#define kMboxI2AControl         0x114
#define kMboxI2ARecv0           0x830
#define kMboxI2ARecv1           0x838
#define kMboxControlFull        (1u << 16)
#define kMboxControlEmpty       (1u << 17)

#define kDARTParams2            0x04
#define kDARTParams2Bypass      (1u << 0)
#define kDARTTLBCmd             0x80
#define kDARTTLBCmdBusy         (1u << 31)
#define kDARTProtect            0x200
#define kDARTProtectTTBRTCR     (1u << 0)
#define kDARTEnableStreams      0xc00
#define kDARTTCR(sid)           (0x1000 + 4 * (sid))
#define kDARTTCRTranslate       (1u << 0)
#define kDARTTCRBypassDART      (1u << 1)
#define kDARTTCRBypassDAPF      (1u << 2)
#define kDARTTTBR(sid)          (0x1400 + 4 * (sid))
#define kDARTStreams            16              /* ADT sid-count */

#define kDCConfigRxThresh       0x4
#define kDCDataTx8              0x4
#define kDCDataTx32             0x10
#define kDCDataTxFree           0x14
#define kDCDataRx8              0x1c
#define kDCDataRx32             0x28
#define kDCDataRxCount          0x2c

/* ---- RTKit ----------------------------------------------------------- */
enum {
    kEPMgmt = 0, kEPCrashlog = 1, kEPSyslog = 2, kEPDebug = 3, kEPIOReport = 4, kEPSystem7 = 7, kEPOSLog = 8,
};
enum {
    kMgmtHello = 1, kMgmtHelloReply = 2, kMgmtStartEP = 5, kMgmtSetIOPPower = 6, kMgmtIOPPowerAck = 7,
    kMgmtEPMap = 8, kMgmtSetAPPower = 0xb,
};
#define kPowerOn                0x20
#define kPowerInit              0x220
#define kRTKitMinVersion        11
#define kRTKitMaxVersion        12
#define MGMT_TYPE(m)            (((m) >> 52) & 0xff)
#define MSG_TYPE(m)             (((m) >> 52) & 0xff)

/* ---- dockchannel HID ------------------------------------------------- */
#define kChannelNotify          0x00
#define kChannelCmd             0x11
#define kChannelReport          0x12
#define kIfaceComm              0
#define kMaxIfaces              32
#define kRingSize               (2u << 20)
#define kRingHeader             8
#define kMaxFrame               (8 + 0xfffc + 4)
#define kReportInput            0
#define kReportOutput           1
#define kReportFeature          2
#define kReqSetReport           0
#define kReqGetReport           1
#define kEventGPIOCmd           0xa0
#define kEventInit              0xf0
#define kEventReady             0xf1
#define kInitHIDDescriptor      0
#define kInitGPIORequest        1
#define kInitTerminator         2
#define kInitProductName        7
#define kCmdResetInterface      0x40
#define kCmdRegisterRing        0x91
#define kCmdSendFirmware        0x95
#define kCmdEnableInterface     0xb4
#define kCmdAckGPIO             0xa1
#define kSTMReportID            0x10
#define kSTMReportSerial        0x11

struct __attribute__((packed)) DCHdr {
    UInt8  hdrLen;
    UInt8  channel;
    UInt16 length;
    UInt8  seq;
    UInt8  iface;
    UInt16 pad;
};

struct __attribute__((packed)) DCSubHdr {
    UInt8  flags;
    UInt8  unk;
    UInt16 length;
    UInt32 retcode;
};

struct __attribute__((packed)) DCInitHdr {
    UInt8 type;
    UInt8 unk1;
    UInt8 unk2;
    UInt8 iface;
    char  name[16];
    UInt8 morePackets;
    UInt8 unkpad;
};

struct __attribute__((packed)) DCInitBlock {
    UInt16 type;
    UInt16 length;
};

struct __attribute__((packed)) DCSTMID {
    UInt8  unk;
    UInt16 vendor;
    UInt16 product;
    UInt16 version;
    UInt8  unk2;
    UInt8  unk3;
    UInt8  keyboardType;
    UInt8  serialLength;
};

/* tpmtfw.bin: this header, then the blob to upload */
struct __attribute__((packed)) TPFirmwareHdr {
    char   magic[4];                    /* "HIDF" */
    UInt32 version;
    UInt32 headerLength;
    UInt32 dataLength;
    UInt32 ifaceOffset;                 /* in the blob: the byte that takes our interface number */
};

/* a trackpad frame: this many bytes, then 30 for each finger (Linux's tp_header, tp_finger) */
#define kTouchHeader            38
#define kTouchFingerCount       22
#define kTouchButtons           23
#define kTouchFinger            30
#define kTouchMaxFingers        10
#define kFingerState            1       /* below 3 hovering, above 5 gone */
#define kFingerDown             3
#define kFingerLifting          5
#define kFingerType             2
#define kFingerPalm             7
/* PDTopcaseTrackpad reads the same fingers behind an 8 byte mouse report */
#define kTopcasePrefix          8
#define kTopcaseClick           1

struct MTPBuffer {
    IOBufferMemoryDescriptor *md;
    UInt64 phys;
    UInt32 size;
};

struct MTPIface {
    bool   present;
    char   name[17];
    UInt8  *descriptor;
    UInt32 descriptorLength;
    bool   initDone;
    bool   enabled;
    bool   started;
    bool   ready;
    bool   published;
    bool   touch;
    UInt8  txSeq;
    /* the one command in flight */
    int    outReport;
    UInt8  outFlags;
    bool   outDone;
    UInt32 retcode;
    UInt8  *respBuf;
    UInt32 respSize;
    PDAppleMTPHID *hid;
};

/* multi-touch/reset-gpios of the J713 device tree: SMC GPIO 0x1c, active low */
#define kTouchResetGPIO         0x1c

class PDKernelSMCBus : public PDSMCBus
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
    void delayUS(uint32_t us) override
    {
        if (us >= 1000) {
            IOSleep(us / 1000);
        } else {
            IODelay(us);
        }
    }
    void log(const char *what, uint64_t value) override { LOG("smc: %s (0x%llx)", what, value); }
};

class PDAppleMTP : public IOService
{
    OSDeclareDefaultStructors(PDAppleMTP)

public:
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    UInt32 backlight(void) const { return fBacklight; }
    void setBacklight(UInt32 percent);

private:
    IOMemoryMap *fASCMap, *fDARTMap, *fDCConfigMap, *fDCDataMap;
    volatile UInt8 *fASC, *fDART, *fDCConfig, *fDCData;
    IOMemoryMap *fSMCMap, *fSMCSRAMMap;
    PDKernelSMCBus fSMCBus;
    PDAppleSMC fSMC;
    bool    fSMCFree;
    volatile UInt8 *fKbdPWM;
    volatile UInt32 fBacklight;     /* percent */
    PDKeyboardLightKeys fLightKeys;
    bool    fLightsRefused;

    /* RTKit */
    UInt64  fEndpoints[4];
    bool    fHelloDone, fEPMapDone, fBootFailed;
    UInt32  fIOPPower, fAPPower;
    bool    fIOPAck, fAPAck;
    MTPBuffer fBuffers[16];
    UInt32  fSyslogEntries, fSyslogMsgSize;

    /* HID transport */
    UInt32  fFifoSize;
    MTPBuffer fRing;
    bool    fRingRegistered;
    UInt32  fRingRead;
    bool    fIDReady;
    DCSTMID fID;
    char    fSerial[64];
    MTPIface fIfaces[kMaxIfaces];
    UInt8   *fFrame;
    UInt32  fReportsLogged;
    PDTopcaseTrackpad fTrackpad;
    MTPBuffer fTouchFirmware;
    UInt32  fTouchLogged, fTouchOdd;
    UInt8   fTouchButtons;
    /* a GPIO request is answered from run(), never from inside a pump */
    UInt8   fGPIOCmd[16];
    UInt32  fGPIOLength;

    static void threadMain(void *arg, wait_result_t);
    void    run(void);

    bool    mapRegion(UInt64 phys, UInt64 size, IOMemoryMap **map, volatile UInt8 **va);
    UInt32  r32(volatile UInt8 *b, UInt32 o) { return *(volatile UInt32 *)(b + o); }
    void    w32(volatile UInt8 *b, UInt32 o, UInt32 v) { *(volatile UInt32 *)(b + o) = v; }
    UInt64  r64(volatile UInt8 *b, UInt32 o) { return *(volatile UInt64 *)(b + o); }
    void    w64(volatile UInt8 *b, UInt32 o, UInt64 v) { *(volatile UInt64 *)(b + o) = v; }

    bool    allocBuffer(MTPBuffer *buf, UInt32 size);
    bool    mapHardware(void);
    bool    setupDART(void);

    /* RTKit */
    bool    mboxSend(UInt8 ep, UInt64 msg);
    bool    mboxPoll(void);
    void    rtkitRx(UInt8 ep, UInt64 msg);
    void    rtkitMgmt(UInt64 msg);
    void    rtkitBufferRequest(UInt8 ep, UInt64 msg);
    void    mgmtSend(UInt8 type, UInt64 payload) { mboxSend(kEPMgmt, ((UInt64)type << 52) | payload); }
    bool    rtkitBoot(void);

    /* dockchannel + HID transport */
    bool    fifoSend(const void *buf, UInt32 count);
    bool    fifoRecv(void *buf, UInt32 count, UInt32 timeoutMs);
    bool    fifoPoll(void);
    void    drainRing(void);
    void    dispatch(DCHdr *hdr, UInt8 *data, bool fromFifo);
    void    handleAck(MTPIface *iface, DCHdr *hdr, UInt8 *data);
    void    handleEvent(UInt8 *p, UInt32 length);
    void    handleInit(UInt8 *p, UInt32 length);
    void    handleGPIO(UInt8 *p, UInt32 length);
    void    answerGPIO(void);
    bool    dcSend(UInt8 index, UInt8 flags, const void *msg, UInt32 size);
    int     dcCmd(UInt8 index, UInt8 type, UInt8 req, const void *data, UInt32 size, void *resp, UInt32 respSize);
    int     commCmd(const void *data, UInt32 size) { return dcCmd(kIfaceComm, kReportFeature, kReqSetReport, data, size, NULL, 0); }
    bool    registerRing(void);
    bool    enableInterface(UInt8 index);
    bool    startInterface(UInt8 index);
    void    publish(UInt8 index, const UInt8 *descriptor, UInt32 length);
    OSData  *copyTouchFirmware(void);
    bool    sendTouchFirmware(UInt8 index, OSData *firmware);
    bool    resetInterface(UInt8 index, UInt8 state);
    bool    holdTouchReset(void);
    void    startTrackpad(UInt8 index);
    void    releaseSMC(void);
    void    startBacklight(void);
    void    keyboardInput(MTPIface *iface, UInt8 *report, UInt32 length);
    void    sendLights(UInt8 index);
    void    trackpadInput(MTPIface *iface, const UInt8 *report, UInt32 length);
    void    pump(void);
    bool    pumpUntil(bool *flag, UInt32 timeoutMs);
    int     findIface(const char *name);
};

#define super IOService
OSDefineMetaClassAndStructors(PDAppleMTP, IOService);

static UInt32
checksum32(const void *p, UInt32 length)
{
    const UInt8 *b = (const UInt8 *)p;
    UInt32 sum = 0;

    for (UInt32 i = 0; i + 4 <= length; i += 4) {
        sum += (UInt32)b[i] | ((UInt32)b[i + 1] << 8) | ((UInt32)b[i + 2] << 16) | ((UInt32)b[i + 3] << 24);
    }
    return sum;
}

/* ---- setup ----------------------------------------------------------- */

/*
 * The j713 loader builds XNU's device tree itself and gives /arm-io only the AIC, so the
 * MTP blocks are mapped at their fixed physical addresses (the Mac's ADT: arm-io range
 * 0x300000000 plus each node's reg; Gravity Linux's t8132-mtp.dtsi agrees).
 */
#define kJ713MTPASC             0x394600000ULL  /* /arm-io/mtp reg 0, 0x88000 */
#define kJ713MTPASCSize         0x88000
#define kJ713DARTMTP            0x394800000ULL  /* /arm-io/dart-mtp reg 0, 0xc000 */
#define kJ713DARTMTPSize        0xc000
#define kJ713DCConfig           0x394b30000ULL  /* /arm-io/dockchannel-mtp reg 2 "config" */
#define kJ713DCData             0x394b34000ULL  /* /arm-io/dockchannel-mtp reg 3 "data" */
#define kJ713DCSize             0x1000

bool
PDAppleMTP::mapRegion(UInt64 phys, UInt64 size, IOMemoryMap **map, volatile UInt8 **va)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);

    if (md != NULL) {
        *map = md->map(kIOMapInhibitCache);
        md->release();
    }
    if (*map == NULL) {
        LOG("cannot map 0x%llx", phys);
        return false;
    }
    *va = (volatile UInt8 *)(*map)->getVirtualAddress();
    return true;
}

/*
 * Physically contiguous, zeroed: the MTP sees it through a bypassed DART. Write-combined is
 * Normal non-cacheable; kIOMapInhibitCache would be Device memory, where bzero()'s dc zva and
 * unaligned copies out of the ring take an alignment fault.
 */
bool
PDAppleMTP::allocBuffer(MTPBuffer *buf, UInt32 size)
{
    size = (size + 0x3fff) & ~0x3fffu;
    buf->md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, size, 0x00000ffffffffc000ULL);
    if (buf->md == NULL) {
        LOG("cannot allocate a %u byte shared buffer", size);
        return false;
    }
    buf->md->prepare();
    bzero(buf->md->getBytesNoCopy(), size);
    buf->phys = buf->md->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
    buf->size = size;
    return buf->phys != 0;
}

/*
 * Runs on our own thread, never in start(). Every IOMemoryDescriptor first waits for the platform
 * expert's start() to say whether there is a system IOMMU. We match the same nub as the platform
 * expert, and IOKit starts a nub's drivers one after another, so mapping from start() can wait for
 * a driver that is itself waiting for start() to return.
 */
bool
PDAppleMTP::mapHardware(void)
{
    OSDictionary *match = serviceMatching("IOPlatformExpert");
    IOService *platform = match != NULL ? waitForMatchingService(match, 30ULL * NSEC_PER_SEC) : NULL;

    OSSafeReleaseNULL(match);
    if (platform == NULL) {
        LOG("the platform expert never came up");
        return false;
    }
    platform->release();
    if (!mapRegion(kJ713MTPASC, kJ713MTPASCSize, &fASCMap, &fASC) ||
        !mapRegion(kJ713DARTMTP, kJ713DARTMTPSize, &fDARTMap, &fDART) ||
        !mapRegion(kJ713DCConfig, kJ713DCSize, &fDCConfigMap, &fDCConfig) ||
        !mapRegion(kJ713DCData, kJ713DCSize, &fDCDataMap, &fDCData)) {
        return false;
    }
    LOG("hardware mapped, ASC at 0x%llx", kJ713MTPASC);
    return true;
}

bool
PDAppleMTP::setupDART(void)
{
    UInt32 params2 = r32(fDART, kDARTParams2);
    bool locked = (r32(fDART, kDARTProtect) & kDARTProtectTTBRTCR) != 0;
    UInt32 tcr0 = r32(fDART, kDARTTCR(0));

    LOG("dart params2 0x%x protect 0x%x tcr0 0x%x ttbr0 0x%x", params2, r32(fDART, kDARTProtect), tcr0,
        r32(fDART, kDARTTTBR(0)));
    if ((tcr0 & (kDARTTCRBypassDART | kDARTTCRBypassDAPF)) == (kDARTTCRBypassDART | kDARTTCRBypassDAPF)) {
        LOG("dart already in bypass");
        return true;
    }
    if (locked) {
        LOG("dart is locked and not in bypass; shared buffers need page tables (not done yet)");
        return false;
    }
    if (!(params2 & kDARTParams2Bypass)) {
        LOG("dart has no bypass support; shared buffers need page tables (not done yet)");
        return false;
    }
    for (UInt32 sid = 0; sid < kDARTStreams; sid++) {
        w32(fDART, kDARTTCR(sid), kDARTTCRBypassDART | kDARTTCRBypassDAPF);
    }
    w32(fDART, kDARTEnableStreams, (1u << kDARTStreams) - 1);
    w32(fDART, kDARTTLBCmd, 0);         /* flush all */
    for (int i = 0; i < 1000 && (r32(fDART, kDARTTLBCmd) & kDARTTLBCmdBusy); i++) {
        IODelay(10);
    }
    LOG("dart streams 0-%u in bypass", kDARTStreams - 1);
    return true;
}

/* ---- RTKit over the ASC mailbox -------------------------------------- */

bool
PDAppleMTP::mboxSend(UInt8 ep, UInt64 msg)
{
    volatile UInt8 *mb = fASC + kASCMailbox;

    for (int i = 0; r32(mb, kMboxA2IControl) & kMboxControlFull; i++) {
        if (i > 5000) {
            LOG("mailbox stays full");
            return false;
        }
        IODelay(100);
    }
    w64(mb, kMboxA2ISend0, msg);
    w64(mb, kMboxA2ISend1, ep);
    return true;
}

bool
PDAppleMTP::mboxPoll(void)
{
    volatile UInt8 *mb = fASC + kASCMailbox;
    bool any = false;

    while (!(r32(mb, kMboxI2AControl) & kMboxControlEmpty)) {
        UInt64 msg = r64(mb, kMboxI2ARecv0);
        UInt8 ep = (UInt8)(r64(mb, kMboxI2ARecv1) & 0xff);

        rtkitRx(ep, msg);
        any = true;
    }
    return any;
}

void
PDAppleMTP::rtkitBufferRequest(UInt8 ep, UInt64 msg)
{
    MTPBuffer *buf = &fBuffers[ep & 15];
    UInt32 size;
    UInt64 iova, reply;

    if (ep == kEPOSLog) {
        size = (UInt32)((msg >> 36) & 0xfffff);
        iova = (msg & 0xfffffffffULL) << 12;
    } else {
        size = (UInt32)(((msg >> 44) & 0xff) << 12);
        iova = msg & ((1ULL << 44) - 1);
    }
    if (iova != 0) {
        LOG("ep %u wants a buffer at its own address 0x%llx, size 0x%x: not supported", ep, iova, size);
        return;
    }
    if (buf->md == NULL && (size == 0 || !allocBuffer(buf, size))) {
        LOG("ep %u buffer of 0x%x bytes failed", ep, size);
        return;
    }
    if (ep == kEPOSLog) {
        reply = (1ULL << 56) | ((UInt64)(buf->size & 0xfffff) << 36) | ((buf->phys >> 12) & 0xfffffffffULL);
    } else {
        reply = ((UInt64)(ep == kEPSystem7 ? 5 : 1) << 52) | ((UInt64)((buf->size >> 12) & 0xff) << 44) |
            (buf->phys & ((1ULL << 44) - 1));
    }
    mboxSend(ep, reply);
}

void
PDAppleMTP::rtkitMgmt(UInt64 msg)
{
    switch (MGMT_TYPE(msg)) {
    case kMgmtHello: {
        UInt32 minVer = msg & 0xffff, maxVer = (msg >> 16) & 0xffff;
        UInt32 want = maxVer < kRTKitMaxVersion ? maxVer : kRTKitMaxVersion;

        if (minVer > kRTKitMaxVersion || maxVer < kRTKitMinVersion) {
            LOG("unsupported RTKit versions %u-%u", minVer, maxVer);
            fBootFailed = true;
            return;
        }
        LOG("RTKit hello, versions %u-%u, using %u", minVer, maxVer, want);
        mgmtSend(kMgmtHelloReply, (UInt64)want | ((UInt64)want << 16));
        fHelloDone = true;
        break;
    }
    case kMgmtEPMap: {
        UInt32 bitmap = (UInt32)msg, base = (msg >> 32) & 7;
        bool last = (msg >> 51) & 1;

        for (int i = 0; i < 32; i++) {
            if (bitmap & (1u << i)) {
                UInt32 ep = 32 * base + i;
                fEndpoints[ep / 64] |= 1ULL << (ep % 64);
            }
        }
        mgmtSend(kMgmtEPMap, ((UInt64)base << 32) | (last ? (1ULL << 51) : 1));
        if (!last) break;
        LOG("RTKit endpoints 0x%llx 0x%llx", fEndpoints[0], fEndpoints[1]);
        static const UInt8 system[] = { kEPCrashlog, kEPSyslog, kEPDebug, kEPIOReport, kEPSystem7, kEPOSLog };
        for (unsigned i = 0; i < sizeof(system); i++) {
            if (fEndpoints[0] & (1ULL << system[i])) {
                mgmtSend(kMgmtStartEP, ((UInt64)system[i] << 32) | (1ULL << 1));
            }
        }
        fEPMapDone = true;
        break;
    }
    case kMgmtIOPPowerAck:
        fIOPPower = msg & 0xffff;
        fIOPAck = true;
        LOG("IOP power state 0x%x", fIOPPower);
        break;
    case kMgmtSetAPPower:
        fAPPower = msg & 0xffff;
        fAPAck = true;
        LOG("AP power state 0x%x", fAPPower);
        break;
    default:
        LOG("unknown management message 0x%llx", msg);
    }
}

void
PDAppleMTP::rtkitRx(UInt8 ep, UInt64 msg)
{
    switch (ep) {
    case kEPMgmt:
        rtkitMgmt(msg);
        break;
    case kEPCrashlog:
        if (fBuffers[kEPCrashlog].md == NULL) {
            rtkitBufferRequest(ep, msg);
        } else {
            LOG("MTP firmware crashed (crashlog message 0x%llx)", msg);
            fBootFailed = true;
        }
        break;
    case kEPSyslog:
        switch (MSG_TYPE(msg)) {
        case 1:
            rtkitBufferRequest(ep, msg);
            break;
        case 8:
            fSyslogEntries = msg & 0xff;
            fSyslogMsgSize = (msg >> 24) & 0xff;
            break;
        case 5: {
            UInt32 idx = msg & 0xff, entry = 0x20 + fSyslogMsgSize;
            MTPBuffer *b = &fBuffers[kEPSyslog];

            if (b->md != NULL && fSyslogMsgSize != 0 && idx < fSyslogEntries &&
                (idx + 1) * entry <= b->size) {
                char text[128];
                UInt32 n = fSyslogMsgSize < sizeof(text) - 1 ? fSyslogMsgSize : sizeof(text) - 1;

                memcpy(text, (UInt8 *)b->md->getBytesNoCopy() + idx * entry + 8 + 24, n);
                text[n] = 0;
                for (int k = (int)strlen(text) - 1; k >= 0 && (text[k] == '\n' || text[k] == ' '); k--) text[k] = 0;
                LOG("fw: %s", text);
            }
            mboxSend(ep, msg);
            break;
        }
        }
        break;
    case kEPIOReport:
    case kEPSystem7:
        if (MSG_TYPE(msg) == 1) {
            rtkitBufferRequest(ep, msg);
        } else if (MSG_TYPE(msg) == 8 || MSG_TYPE(msg) == 0xc) {
            mboxSend(ep, msg);
        }
        break;
    case kEPOSLog:
        if ((msg >> 56) == 1) {
            rtkitBufferRequest(ep, msg);
        } else if ((msg >> 56) == 2) {
            mboxSend(ep, msg);
        }
        break;
    default:
        LOG("message 0x%llx on endpoint %u", msg, ep);
    }
}

bool
PDAppleMTP::rtkitBoot(void)
{
    UInt32 ctl = r32(fASC, kASCCPUControl);

    LOG("ASC cpu control 0x%x", ctl);
    w32(fASC, kASCCPUControl, kASCCPUControlRun);
    mgmtSend(kMgmtSetIOPPower, kPowerInit);

    for (int ms = 0; ms < 5000 && !fBootFailed && !(fEPMapDone && fIOPAck); ms += 5) {
        if (!mboxPoll()) IOSleep(5);
    }
    if (fBootFailed || !fEPMapDone || !fIOPAck) {
        LOG("RTKit boot failed (hello %d epmap %d iop ack %d)", fHelloDone, fEPMapDone, fIOPAck);
        return false;
    }
    mgmtSend(kMgmtSetAPPower, kPowerOn);
    for (int ms = 0; ms < 2000 && !fAPAck; ms += 5) {
        if (!mboxPoll()) IOSleep(5);
    }
    if (!fAPAck || (fAPPower & 0xff) != kPowerOn) {
        LOG("no AP power ack (state 0x%x)", fAPPower);
        return false;
    }
    LOG("MTP running");
    return true;
}

/* ---- dockchannel FIFO ------------------------------------------------- */

bool
PDAppleMTP::fifoSend(const void *buf, UInt32 count)
{
    const UInt8 *p = (const UInt8 *)buf;

    for (int spins = 0; count > 0;) {
        UInt32 avail = r32(fDCData, kDCDataTxFree);

        if (avail == 0) {
            if (++spins > 2000) {
                LOG("fifo send timed out");
                return false;
            }
            IODelay(500);
            continue;
        }
        while (avail >= 4 && count >= 4) {
            w32(fDCData, kDCDataTx32, (UInt32)p[0] | ((UInt32)p[1] << 8) | ((UInt32)p[2] << 16) |
                ((UInt32)p[3] << 24));
            p += 4; count -= 4; avail -= 4;
        }
        while (avail > 0 && count > 0 && count < 4) {
            *(volatile UInt8 *)(fDCData + kDCDataTx8) = *p++;
            count--; avail--;
        }
    }
    return true;
}

bool
PDAppleMTP::fifoRecv(void *buf, UInt32 count, UInt32 timeoutMs)
{
    UInt8 *p = (UInt8 *)buf;

    for (UInt32 waited = 0; count > 0;) {
        UInt32 avail = r32(fDCData, kDCDataRxCount);

        if (avail == 0) {
            if (waited >= timeoutMs * 10) {
                return false;
            }
            IODelay(100);
            waited++;
            continue;
        }
        while (avail >= 4 && count >= 4) {
            UInt32 v = r32(fDCData, kDCDataRx32);
            p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
            p += 4; count -= 4; avail -= 4;
        }
        while (avail > 0 && count > 0 && count < 4) {
            *p++ = (UInt8)(r32(fDCData, kDCDataRx8) >> 8);
            count--; avail--;
        }
    }
    return true;
}

/* One frame from the FIFO, if one has started arriving. */
bool
PDAppleMTP::fifoPoll(void)
{
    DCHdr hdr;

    if (r32(fDCData, kDCDataRxCount) < sizeof(hdr)) {
        return false;
    }
    if (!fifoRecv(&hdr, sizeof(hdr), 100)) {
        return false;
    }
    if (hdr.hdrLen != sizeof(hdr) || (hdr.length & 3)) {
        LOG("fifo lost framing (hdr_len %u length %u)", hdr.hdrLen, hdr.length);
        /* drop whatever is queued and hope the next frame starts clean */
        while (r32(fDCData, kDCDataRxCount) >= 4) (void)r32(fDCData, kDCDataRx32);
        return true;
    }
    if (!fifoRecv(fFrame, hdr.length + 4, 200)) {
        LOG("fifo body timed out");
        return true;
    }
    dispatch(&hdr, fFrame, true);
    return true;
}

/* ---- HID transport ---------------------------------------------------- */

void
PDAppleMTP::drainRing(void)
{
    const UInt32 capacity = kRingSize - kRingHeader;
    volatile UInt32 *idx = (volatile UInt32 *)fRing.md->getBytesNoCopy();
    UInt8 *data = (UInt8 *)fRing.md->getBytesNoCopy() + kRingHeader;
    static UInt8 hdrBuf[sizeof(DCHdr)];

    while (fRingRegistered) {
        UInt32 producer = idx[0], consumer = idx[1];

        if (producer >= capacity || consumer != fRingRead || (producer & 3)) {
            LOG("ring indices bad (producer 0x%x consumer 0x%x ours 0x%x)", producer, consumer, fRingRead);
            fRingRegistered = false;
            return;
        }
        __asm__ volatile("dmb sy" ::: "memory");
        UInt32 avail = producer >= consumer ? producer - consumer : capacity - consumer + producer;
        if (avail < sizeof(DCHdr)) return;

        auto copy = [&](UInt8 *dst, UInt32 off, UInt32 len) {
            UInt32 first = len < capacity - off ? len : capacity - off;
            memcpy(dst, data + off, first);
            memcpy(dst + first, data, len - first);
        };
        copy(hdrBuf, consumer, sizeof(DCHdr));
        DCHdr *h = (DCHdr *)hdrBuf;
        if (h->hdrLen != sizeof(DCHdr) || (h->length & 3)) {
            LOG("ring lost framing");
            fRingRegistered = false;
            return;
        }
        UInt32 size = sizeof(DCHdr) + h->length + 4;
        if (avail < size) return;
        copy(fFrame, consumer, size);
        DCHdr hdr = *(DCHdr *)fFrame;
        dispatch(&hdr, fFrame + sizeof(DCHdr), false);
        consumer += size;
        if (consumer >= capacity) consumer -= capacity;
        fRingRead = consumer;
        __asm__ volatile("dmb sy" ::: "memory");
        idx[1] = consumer;
    }
}

void
PDAppleMTP::dispatch(DCHdr *hdr, UInt8 *data, bool fromFifo)
{
    if (checksum32(hdr, sizeof(*hdr)) + checksum32(data, hdr->length + 4) != 0xffffffffu) {
        LOG("checksum mismatch on iface %u channel 0x%x", hdr->iface, hdr->channel);
        return;
    }
    if (hdr->channel == kChannelNotify) {
        /* "the ring has data" */
        if (fromFifo && fRingRegistered) drainRing();
        return;
    }
    if (hdr->iface >= kMaxIfaces || hdr->length < sizeof(DCSubHdr)) {
        return;
    }
    DCSubHdr *sub = (DCSubHdr *)data;
    if (sub->length > hdr->length - sizeof(DCSubHdr)) {
        return;
    }
    MTPIface *iface = &fIfaces[hdr->iface];
    if (hdr->channel == kChannelCmd) {
        handleAck(iface, hdr, data);
        return;
    }
    if ((sub->flags >> 6) != kReportInput) {
        return;
    }
    UInt8 *payload = data + sizeof(DCSubHdr);
    if (hdr->iface == kIfaceComm) {
        handleEvent(payload, sub->length);
    } else if (iface->hid != NULL) {
        if (fReportsLogged < 4) {
            fReportsLogged++;
            LOG("%s report: %u bytes, %02x %02x %02x %02x", iface->name, sub->length, payload[0],
                sub->length > 1 ? payload[1] : 0, sub->length > 2 ? payload[2] : 0, sub->length > 3 ? payload[3] : 0);
        }
        if (iface->touch) {
            trackpadInput(iface, payload, sub->length);
        } else {
            keyboardInput(iface, payload, sub->length);
        }
    }
}

void
PDAppleMTP::handleAck(MTPIface *iface, DCHdr *hdr, UInt8 *data)
{
    DCSubHdr *sub = (DCSubHdr *)data;
    UInt8 *payload = data + sizeof(DCSubHdr);

    if (iface->outReport < 0 || sub->flags != iface->outFlags || sub->length < 1 ||
        hdr->seq != iface->txSeq || payload[0] != iface->outReport) {
        LOG("unexpected ack on %s: flags 0x%x seq %u report 0x%x", iface->name, sub->flags, hdr->seq, payload[0]);
        return;
    }
    if (iface->respBuf != NULL && iface->respSize != 0) {
        UInt32 n = sub->length - 1 < iface->respSize ? sub->length - 1 : iface->respSize;
        memcpy(iface->respBuf, payload + 1, n);
    }
    iface->respSize = sub->length;
    iface->retcode = (hdr->pad >> 8) ? 0xffffffffu : sub->retcode;
    iface->outReport = -1;
    iface->outDone = true;
}

bool
PDAppleMTP::dcSend(UInt8 index, UInt8 flags, const void *msg, UInt32 size)
{
    struct __attribute__((packed)) {
        DCHdr hdr;
        DCSubHdr sub;
    } h;
    UInt8 tail[4] = { 0, 0, 0, 0 };
    UInt32 whole = size & ~3u, rest = size - whole;
    UInt32 sum;

    bzero(&h, sizeof(h));
    h.hdr.hdrLen = sizeof(DCHdr);
    h.hdr.channel = kChannelCmd;
    h.hdr.length = (UInt16)(((size + 3) & ~3u) + sizeof(DCSubHdr));
    h.hdr.seq = fIfaces[index].txSeq;
    h.hdr.iface = index;
    h.sub.flags = flags;
    h.sub.length = (UInt16)size;
    memcpy(tail, (const UInt8 *)msg + whole, rest);
    sum = 0xffffffffu - checksum32(&h, sizeof(h)) - checksum32(msg, whole) - (rest ? checksum32(tail, 4) : 0);

    return fifoSend(&h, sizeof(h)) && fifoSend(msg, whole) && (!rest || fifoSend(tail, 4)) &&
        fifoSend(&sum, sizeof(sum));
}

int
PDAppleMTP::dcCmd(UInt8 index, UInt8 type, UInt8 req, const void *data, UInt32 size, void *resp, UInt32 respSize)
{
    MTPIface *iface = &fIfaces[index];
    int ret;

    iface->outReport = *(const UInt8 *)data;
    iface->outFlags = (UInt8)((type << 6) | (req & 0x3f));
    iface->respBuf = (UInt8 *)resp;
    iface->respSize = respSize;
    iface->outDone = false;
    iface->retcode = 0;

    if (!dcSend(index, iface->outFlags, data, size)) {
        ret = -1;
    } else if (!pumpUntil(&iface->outDone, 1000)) {
        LOG("command 0x%x to %s timed out", *(const UInt8 *)data, iface->name);
        ret = -1;
    } else if (iface->retcode != 0) {
        LOG("command 0x%x to %s failed: 0x%x", *(const UInt8 *)data, iface->name, iface->retcode);
        ret = -1;
    } else {
        ret = (int)iface->respSize;
    }
    iface->txSeq++;
    iface->outReport = -1;
    iface->respBuf = NULL;
    return ret;
}

void
PDAppleMTP::handleInit(UInt8 *p, UInt32 length)
{
    DCInitHdr *hdr = (DCInitHdr *)p;

    if (length < sizeof(*hdr) || hdr->iface >= kMaxIfaces) return;
    MTPIface *iface = &fIfaces[hdr->iface];
    iface->present = true;
    memcpy(iface->name, hdr->name, 16);
    iface->name[16] = 0;

    p += sizeof(*hdr);
    length -= sizeof(*hdr);
    while (length >= sizeof(DCInitBlock)) {
        DCInitBlock *blk = (DCInitBlock *)p;

        p += sizeof(*blk);
        length -= sizeof(*blk);
        if (blk->length > length) break;
        if (blk->type == kInitHIDDescriptor && iface->descriptor == NULL && blk->length > 0) {
            iface->descriptor = (UInt8 *)IOMalloc(blk->length);
            if (iface->descriptor != NULL) {
                memcpy(iface->descriptor, p, blk->length);
                iface->descriptorLength = blk->length;
            }
        } else if (blk->type == kInitProductName && blk->length > 0 && p[blk->length - 1] == 0) {
            LOG("%s: %s", iface->name, (const char *)p);
        }
        p += blk->length;
        length -= blk->length;
        if (blk->type == kInitTerminator) break;
    }
    if (!hdr->morePackets && iface->descriptor != NULL) {
        iface->initDone = true;
        LOG("interface %u \"%s\" described (%u byte HID descriptor)", hdr->iface, iface->name,
            iface->descriptorLength);
    }
}

void
PDAppleMTP::handleGPIO(UInt8 *p, UInt32 length)
{
    if (length > sizeof(fGPIOCmd)) length = sizeof(fGPIOCmd);
    memcpy(fGPIOCmd, p, length);
    fGPIOLength = length;
}

void
PDAppleMTP::answerGPIO(void)
{
    UInt8 *p = fGPIOCmd;
    UInt32 length = fGPIOLength;

    /* t8132 does not use host GPIOs here (Gravity: "not established"); refuse like Linux does */
    struct __attribute__((packed)) {
        UInt8 type;
        UInt32 retcode;
        UInt8 cmd[16];
    } ack;

    if (length > sizeof(ack.cmd)) length = sizeof(ack.cmd);
    ack.type = kCmdAckGPIO;
    ack.retcode = 0xe000f00d;
    memcpy(ack.cmd, p, length);
    LOG("refusing GPIO command for iface %u", length > 1 ? p[1] : 0);
    fGPIOLength = 0;
    commCmd(&ack, 5 + length);
}

void
PDAppleMTP::handleEvent(UInt8 *p, UInt32 length)
{
    if (length < 1) return;
    switch (p[0]) {
    case kEventInit:
        handleInit(p, length);
        break;
    case kEventReady:
        if (length >= 2 && p[1] < kMaxIfaces) {
            fIfaces[p[1]].ready = true;
            LOG("interface %s ready", fIfaces[p[1]].name);
        }
        break;
    case kEventGPIOCmd:
        handleGPIO(p, length);
        break;
    }
}

bool
PDAppleMTP::registerRing(void)
{
    struct __attribute__((packed)) {
        UInt8 cmd;
        UInt8 reserved[2];
        UInt64 addr;
        UInt32 size;
    } msg = { kCmdRegisterRing, { 0, 0 }, fRing.phys, kRingSize };
    UInt8 prepare[] = { 0xc1, 0x02 };

    if (fRingRegistered) return true;
    if (commCmd(prepare, sizeof(prepare)) < 0) return false;
    /* the registration's ack already arrives through the ring */
    fRingRead = 0;
    fRingRegistered = true;
    if (commCmd(&msg, sizeof(msg)) < 0) {
        fRingRegistered = false;
        return false;
    }
    LOG("HID ring registered at 0x%llx", fRing.phys);
    return true;
}

bool
PDAppleMTP::enableInterface(UInt8 index)
{
    UInt8 msg[] = { kCmdEnableInterface, index };

    if (fIfaces[index].enabled) return true;
    if (commCmd(msg, sizeof(msg)) < 0) return false;
    fIfaces[index].enabled = true;
    return true;
}

bool
PDAppleMTP::startInterface(UInt8 index)
{
    MTPIface *iface = &fIfaces[index];

    if (iface->ready) return true;
    if (!iface->started) {
        if (!registerRing()) return false;
        iface->started = true;
    }
    if (!pumpUntil(&iface->ready, 2000)) {
        LOG("interface %s did not become ready", iface->name);
        return false;
    }
    return true;
}

void
PDAppleMTP::publish(UInt8 index, const UInt8 *descriptor, UInt32 length)
{
    MTPIface *iface = &fIfaces[index];
    PDAppleMTPHID *hid = PDAppleMTPHID::withInterface(index, iface->name, descriptor, length,
        fID.vendor != 0 ? fID.vendor : 0x05ac, fID.product, fID.version, fSerial);

    iface->published = true;
    if (hid == NULL || !hid->attach(this)) {
        OSSafeReleaseNULL(hid);
        return;
    }
    if (!hid->start(this)) {
        LOG("%s did not start as a HID device", iface->name);
        hid->detach(this);
        hid->release();
        return;
    }
    iface->hid = hid;
    LOG("%s published as a HID device", iface->name);
}

/* ---- trackpad --------------------------------------------------------- */

OSData *
PDAppleMTP::copyTouchFirmware(void)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *fw = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("pd-trackpad-firmware")) : NULL;
    TPFirmwareHdr hdr;
    UInt32 length = fw != NULL ? fw->getLength() : 0;

    if (length < sizeof(hdr)) {
        LOG("no trackpad firmware from the loader; the trackpad stays off");
        OSSafeReleaseNULL(chosen);
        return NULL;
    }
    memcpy(&hdr, fw->getBytesNoCopy(), sizeof(hdr));
    if (memcmp(hdr.magic, "HIDF", 4) != 0 || hdr.version != 1 || hdr.headerLength < sizeof(hdr) ||
        hdr.headerLength > length || hdr.dataLength == 0 || hdr.dataLength > length - hdr.headerLength ||
        hdr.ifaceOffset >= hdr.dataLength) {
        LOG("trackpad firmware is malformed (%u bytes)", length);
        fw = NULL;
    } else {
        fw->retain();
    }
    OSSafeReleaseNULL(chosen);
    return fw;
}

bool
PDAppleMTP::sendTouchFirmware(UInt8 index, OSData *firmware)
{
    const UInt8 *bytes = (const UInt8 *)firmware->getBytesNoCopy();
    TPFirmwareHdr hdr;
    struct __attribute__((packed)) {
        UInt8  cmd, two, zero, iface;
        UInt64 addr;
        UInt32 size;
    } msg = { kCmdSendFirmware, 2, 0, index, 0, 0 };

    memcpy(&hdr, bytes, sizeof(hdr));
    /* kept: when the MTP is done reading it is not documented */
    if (!allocBuffer(&fTouchFirmware, hdr.dataLength)) {
        return false;
    }
    UInt8 *blob = (UInt8 *)fTouchFirmware.md->getBytesNoCopy();
    memcpy(blob, bytes + hdr.headerLength, hdr.dataLength);
    if (hdr.ifaceOffset != 0) {
        blob[hdr.ifaceOffset] = index;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    msg.addr = fTouchFirmware.phys;
    msg.size = hdr.dataLength;
    LOG("sending %u bytes of trackpad firmware", msg.size);
    return commCmd(&msg, sizeof(msg)) >= 0;
}

/* the chip has to be in reset before its firmware goes up, and stays there until state 2 */
bool
PDAppleMTP::holdTouchReset(void)
{
    bool high = false;

    if (!mapRegion(kPDSMCMailboxPhys, kPDSMCMailboxSize, &fSMCMap, &fSMCBus.mbox) ||
        !mapRegion(kPDSMCSRAMPhys, kPDSMCSRAMSize, &fSMCSRAMMap, &fSMCBus.sram)) {
        return false;
    }
    if (!fSMC.open(&fSMCBus)) {
        return false;
    }
    if (fSMC.getGPIO(kTouchResetGPIO, &high)) {
        LOG("trackpad reset line was %s", high ? "released" : "held");
    }
    return fSMC.setGPIO(kTouchResetGPIO, false);
}

/* t8132: each state is prepared, the reset line follows it, then it is committed (byte 4) */
bool
PDAppleMTP::resetInterface(UInt8 index, UInt8 state)
{
    UInt8 msg[9] = { kCmdResetInterface, 2, index, state, 0, 0, 0, 0, 0 };

    if (commCmd(msg, sizeof(msg)) < 0) {
        return false;
    }
    if (!fSMC.setGPIO(kTouchResetGPIO, state != 0)) {
        LOG("cannot move the trackpad reset line");
        return false;
    }
    if (state == 0) {
        IOSleep(50);
    }
    msg[4] = 1;
    return commCmd(msg, sizeof(msg)) >= 0;
}

/* PDApplePCIe waits for this: the SMC takes one user at a time */
void
PDAppleMTP::releaseSMC(void)
{
    if (!fSMCFree) {
        fSMCFree = true;
        publishResource("PDAppleSMCFree", kOSBooleanTrue);
    }
}

void
PDAppleMTP::startTrackpad(UInt8 index)
{
    MTPIface *iface = &fIfaces[index];
    UInt32 enable = 1, length;
    OSData *firmware;

    if (PE_parse_boot_argn("pdtrackpad", &enable, sizeof(enable)) && enable == 0) {
        LOG("pdtrackpad=0; the trackpad stays off");
        return;
    }
    firmware = copyTouchFirmware();
    if (firmware == NULL) {
        return;
    }
    bool ok = holdTouchReset() && enableInterface(index) && registerRing() && sendTouchFirmware(index, firmware) &&
        resetInterface(index, 0) && resetInterface(index, 2);
    firmware->release();
    fSMC.close();
    for (UInt32 ms = 0; ok && !iface->ready && ms < 2000; ms += 2) {
        pump();
        if (fGPIOLength != 0) answerGPIO();
        IOSleep(2);
    }
    if (!ok || !iface->ready) {
        LOG("the trackpad did not %s", ok ? "become ready" : "take its firmware");
        return;
    }
    iface->touch = true;
    const UInt8 *descriptor = PDTopcaseTrackpad::descriptor(&length);
    publish(index, descriptor, length);
    if (iface->hid != NULL) {
        PDHIDPublishMouseDevice();
    }
}

/* ---- the keyboard's lights ------------------------------------------- */

static PDAppleMTP *sBacklit;

static int
backlightSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
    int value = (int)sBacklit->backlight();
    int error = sysctl_handle_int(oidp, &value, 0, req);

    if (error != 0 || req->newptr == USER_ADDR_NULL) {
        return error;
    }
    if (value < 0 || value > 100) {
        return EINVAL;
    }
    sBacklit->setBacklight((UInt32)value);
    return 0;
}

/* the name PDAppleSPITopcase uses on the Intel MacBooks. Whoever sits at the keyboard can press its keys, so
 * any user may set it, which is what Settings does */
SYSCTL_PROC(_machdep, OID_AUTO, keyboard_backlight, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, backlightSysctl, "I",
            "Keyboard backlight in percent");

void
PDAppleMTP::setBacklight(UInt32 percent)
{
    UInt32 on = PDKbdLightCycles(percent);

    if (fKbdPWM == NULL) {
        return;
    }
    /* the block takes both only with the write to its control register */
    *(volatile UInt32 *)(fKbdPWM + kPDKbdPWMOnCycles) = on;
    *(volatile UInt32 *)(fKbdPWM + kPDKbdPWMOffCycles) = kPDKbdPWMPeriod - on;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile UInt32 *)(fKbdPWM + kPDKbdPWMControl) = percent != 0 ? kPDKbdPWMOn : 0;
    __asm__ volatile("dsb sy" ::: "memory");
    fBacklight = percent;
}

void
PDAppleMTP::startBacklight(void)
{
    IOMemoryMap *pmgrMap = NULL, *pwmMap = NULL;        /* kept for good */
    volatile UInt8 *pmgr = NULL, *pwm = NULL;
    UInt32 percent = kPDKbdLightDefault;

    if (PE_parse_boot_argn("pdkbdlight", &percent, sizeof(percent)) && percent > 100) {
        LOG("pdkbdlight=%u; the keyboard's backlight is left alone", percent);
        return;
    }
    if (!mapRegion(kPDKbdPMGRPhys, kPDKbdPMGRSize, &pmgrMap, &pmgr)) {
        return;
    }
    /* reading a block without power would stop the Mac, so that comes first */
    volatile UInt32 *power = (volatile UInt32 *)(pmgr + kPDKbdPWMPower);
    UInt32 value = *power;

    *power = (value & ~0x30fu) | 0xf;
    for (int i = 0; i < 1000 && ((*power >> 4) & 0xf) != 0xf; i++) {
        IODelay(10);
    }
    if (((*power >> 4) & 0xf) != 0xf) {
        LOG("the keyboard's backlight has no power (0x%x)", *power);
        return;
    }
    if (!mapRegion(kPDKbdPWMPhys, kPDKbdPWMSize, &pwmMap, &pwm)) {
        return;
    }
    LOG("keyboard backlight was control 0x%x, %u on, %u off", *(volatile UInt32 *)(pwm + kPDKbdPWMControl),
        *(volatile UInt32 *)(pwm + kPDKbdPWMOnCycles), *(volatile UInt32 *)(pwm + kPDKbdPWMOffCycles));
    fKbdPWM = pwm;
    setBacklight(percent);
    sBacklit = this;
    sysctl_register_oid(&sysctl__machdep_keyboard_backlight);
}

void
PDAppleMTP::keyboardInput(MTPIface *iface, UInt8 *report, UInt32 length)
{
    int step = fLightKeys.filter(report, length);

    if (step != 0 && fKbdPWM != NULL) {
        int percent = (int)fBacklight + step;

        setBacklight(percent < 0 ? 0 : percent > 100 ? 100 : (UInt32)percent);
    }
    iface->hid->input(report, length);
}

/* the lock keys' lights, from whoever keeps their state (PDHIDEventQueue) */
void
PDAppleMTP::sendLights(UInt8 index)
{
    UInt8 report[PDAppleMTPHID::kMaxOutput];
    UInt32 length = fIfaces[index].hid->takeOutput(report);

    if (length == 0 || fLightsRefused) {
        return;
    }
    if (dcCmd(index, kReportOutput, kReqSetReport, report, length, NULL, 0) < 0) {
        fLightsRefused = true;      /* each try holds the keyboard up for up to a second */
        LOG("the keyboard does not take its lights");
    }
}

/* ---- trackpad's touches ----------------------------------------------- */

void
PDAppleMTP::trackpadInput(MTPIface *iface, const UInt8 *report, UInt32 length)
{
    UInt8 frame[kTopcasePrefix + kTouchHeader + kTouchMaxFingers * kTouchFinger];
    UInt8 reports[PDTopcaseTrackpad::kMaxReports][PDTopcaseTrackpad::kReportLength];
    UInt32 count = length >= kTouchHeader ? report[kTouchFingerCount] : 0;
    UInt32 kept = 0;

    if (length < kTouchHeader || count > kTouchMaxFingers || kTouchHeader + count * kTouchFinger > length) {
        if (fTouchOdd++ < 8) {
            LOG("trackpad: %u byte report, id 0x%02x, not a touch frame", length, length ? report[0] : 0);
        }
        return;
    }
    bzero(frame, sizeof(frame));
    memcpy(frame + kTopcasePrefix, report, kTouchHeader);
    for (UInt32 i = 0; i < count; i++) {
        const UInt8 *finger = report + kTouchHeader + i * kTouchFinger;

        /* hovering fingers and palms are reported too */
        if (finger[kFingerState] < kFingerDown || finger[kFingerState] > kFingerLifting ||
            finger[kFingerType] == kFingerPalm) {
            continue;
        }
        memcpy(frame + kTopcasePrefix + kTouchHeader + kept * kTouchFinger, finger, kTouchFinger);
        kept++;
    }
    frame[kTopcaseClick] = report[kTouchButtons] & 1;
    frame[kTopcasePrefix + kTouchFingerCount] = (UInt8)kept;

    UInt32 made = fTrackpad.convert(frame, kTopcasePrefix + kTouchHeader + kept * kTouchFinger, reports);
    for (UInt32 i = 0; i < made; i++) {
        /* the text console shows no pointer, so the first event is the proof it works */
        if (fTouchLogged < 1) {
            fTouchLogged++;
            LOG("trackpad: %u finger(s), buttons 0x%x, move %d,%d, scroll %d", kept, reports[i][1],
                (SInt16)(reports[i][2] | (reports[i][3] << 8)), (SInt16)(reports[i][4] | (reports[i][5] << 8)),
                (SInt8)reports[i][6]);
        }
        fTouchButtons = reports[i][1];
        iface->hid->input(reports[i], sizeof(reports[i]));
    }
}

void
PDAppleMTP::pump(void)
{
    mboxPoll();
    while (fifoPoll()) {}
    if (fRingRegistered) drainRing();
}

bool
PDAppleMTP::pumpUntil(bool *flag, UInt32 timeoutMs)
{
    for (UInt32 ms = 0; !*flag; ms += 2) {
        if (ms >= timeoutMs) return false;
        pump();
        if (!*flag) IOSleep(2);
    }
    return true;
}

int
PDAppleMTP::findIface(const char *name)
{
    for (int i = 1; i < kMaxIfaces; i++) {
        if (fIfaces[i].present && strcmp(fIfaces[i].name, name) == 0) return i;
    }
    return -1;
}

void
PDAppleMTP::run(void)
{
    int stm = -1, kbd = -1, touch = -1;
    UInt32 waited = 0;

    if (!mapHardware() || !setupDART() || !rtkitBoot()) {
        LOG("giving up; the keyboard stays off");
        return;
    }
    if (!allocBuffer(&fRing, kRingSize)) {
        return;
    }
    LOG("waiting for the MTP's HID interfaces");

    for (;;) {
        pump();
        if (fGPIOLength != 0) answerGPIO();

        if (stm < 0) stm = findIface("stm");
        if (kbd < 0) kbd = findIface("keyboard");
        if (touch < 0) touch = findIface("multi-touch");

        /* STM first: it carries the vendor/product ids (Linux does the same) */
        if (!fIDReady && stm > 0 && fIfaces[stm].initDone) {
            if (enableInterface(stm) && startInterface(stm)) {
                UInt8 id = kSTMReportID, ser = kSTMReportSerial;

                if (dcCmd(stm, kReportFeature, kReqGetReport, &id, 1, &fID, sizeof(fID)) <= 0) {
                    bzero(&fID, sizeof(fID));
                }
                if (dcCmd(stm, kReportFeature, kReqGetReport, &ser, 1, fSerial, sizeof(fSerial) - 1) <= 0) {
                    fSerial[0] = 0;
                }
                LOG("device %04x:%04x version %x", fID.vendor, fID.product, fID.version);
            }
            fIDReady = true;
        }
        /* no STM after 3 s: carry on without ids */
        if (!fIDReady && waited > 3000) {
            LOG("no stm interface; continuing without device ids");
            fIDReady = true;
        }

        if (fIDReady && kbd > 0 && fIfaces[kbd].initDone && !fIfaces[kbd].published) {
            if (enableInterface(kbd) && startInterface(kbd)) {
                publish(kbd, fIfaces[kbd].descriptor, fIfaces[kbd].descriptorLength);
                PDHIDPublishKeyboardDevice();
                startBacklight();
            } else {
                fIfaces[kbd].published = true; /* don't retry forever */
            }
        }
        if (kbd > 0 && fIfaces[kbd].hid != NULL) {
            sendLights((UInt8)kbd);
        }
        /* after the keyboard, so a bad upload cannot keep it from starting */
        if (touch > 0 && fIfaces[touch].initDone && !fIfaces[touch].published && kbd > 0 && fIfaces[kbd].published) {
            fIfaces[touch].published = true;    /* one try */
            startTrackpad(touch);
            releaseSMC();
        } else if (!fSMCFree && waited > 15000) {
            if (touch > 0) fIfaces[touch].published = true;     /* too late: the SMC is given away */
            releaseSMC();
        }

        IOSleep(5);
        waited += 5;
    }
}

void
PDAppleMTP::threadMain(void *arg, wait_result_t)
{
    ((PDAppleMTP *)arg)->run();
    ((PDAppleMTP *)arg)->releaseSMC();
    thread_terminate(current_thread());
}

bool
PDAppleMTP::start(IOService *provider)
{
    UInt32 enable = 0;
    thread_t thread;

    if (!super::start(provider)) {
        return false;
    }
    if (!PE_parse_boot_argn("pdmtp", &enable, sizeof(enable)) || enable == 0) {
        LOG("present; boot with pdmtp=1 to start the keyboard");
        return false;
    }
    fFifoSize = 0x800;                  /* ADT dockchannel-mtp fifo-size */
    fFrame = (UInt8 *)IOMalloc(kMaxFrame);
    if (fFrame == NULL) {
        return false;
    }
    for (int i = 0; i < kMaxIfaces; i++) {
        fIfaces[i].outReport = -1;
    }
    strlcpy(fIfaces[kIfaceComm].name, "comm", sizeof(fIfaces[kIfaceComm].name));
    fIfaces[kIfaceComm].present = true;

    LOG("starting");
    if (kernel_thread_start(&PDAppleMTP::threadMain, this, &thread) != KERN_SUCCESS) {
        return false;
    }
    thread_deallocate(thread);
    registerService();
    return true;
}
