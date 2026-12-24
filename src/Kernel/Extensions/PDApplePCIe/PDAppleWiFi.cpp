// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAppleWiFi.h"
#include "IO80211Interface.h"

#include <IOKit/IOLib.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/network/IOOutputQueue.h>
#include <sys/errno.h>

#define LOG(fmt, ...) IOLog("PDAppleWiFi: " fmt "\n", ##__VA_ARGS__)

#define super IO80211Controller
OSDefineMetaClassAndStructors(PDAppleWiFi, IO80211Controller)

bool
PDAppleWiFi::initWithChip(PDAPCIeBus *bus, PDBCMChip *chip, PDBCMRings *rings, PDAPCIeDART *dart, UInt8 *memory)
{
    if (!super::init(NULL)) {
        return false;
    }
    fBus = bus;
    fChip = chip;
    fRings = rings;
    fDART = dart;
    fMemory = memory;
    fFirst = fLast = NULL;
    fReceived = 0;
    fLock = IOLockAlloc();
    return fLock != NULL;
}

void
PDAppleWiFi::free()
{
    if (fLock != NULL) {
        IOLockFree(fLock);
        fLock = NULL;
    }
    super::free();
}

/* before start(): the interface wants to know its address */
bool
PDAppleWiFi::startRadio(const PDWLANFirmware &firmware)
{
    fWiFi.init(fBus, fRings);
    if (!fRings->start(fBus, fChip, fMemory, &fWiFi) || !fWiFi.start(firmware)) {
        return false;
    }
    fWiFi.input = &PDAppleWiFi::input;
    fWiFi.owner = this;
    LOG("the radio is on, firmware %s", fWiFi.version);
    return true;
}

bool
PDAppleWiFi::start(IOService *provider)
{
    OSDictionary *media;
    IONetworkMedium *automatic;

    if (!super::start(provider)) {
        return false;
    }
    media = OSDictionary::withCapacity(1);
    automatic = IONetworkMedium::medium(kIOMediumIEEE80211Auto, 0);
    if (media == NULL || automatic == NULL || !IONetworkMedium::addMedium(media, automatic) ||
        !publishMediumDictionary(media)) {
        LOG("no medium published");
    }
    OSSafeReleaseNULL(automatic);
    OSSafeReleaseNULL(media);
    if (!attachInterface((IONetworkInterface **)&fInterface, true)) {
        super::stop(provider);
        return false;
    }
    setLinkStatus(kIONetworkLinkValid, NULL);
    registerService();
    return true;
}

/* with the lock held: only sets it aside, the stack may want to send at once */
void
PDAppleWiFi::input(void *owner, const uint8_t *frame, uint32_t length)
{
    PDAppleWiFi *self = (PDAppleWiFi *)owner;
    mbuf_t m;

    if (!self->fEnabled || (m = self->allocatePacket(length)) == NULL) {
        return;
    }
    if (mbuf_copyback(m, 0, length, frame, MBUF_DONTWAIT) != 0) {
        self->freePacket(m);
        return;
    }
    mbuf_setnextpkt(m, NULL);
    if (self->fLast != NULL) {
        mbuf_setnextpkt(self->fLast, m);
    } else {
        self->fFirst = m;
    }
    self->fLast = m;
    self->fReceived++;
}

void
PDAppleWiFi::run(void)
{
    bool wasUp = false;
    UInt32 wait = 10, sinceFault = 0, counted = 0;

    for (;;) {
        UInt32 error = 0;
        UInt64 address = 0;
        bool fault = false;

        IOLockLock(fLock);
        fWiFi.poll(wait);
        bool up = fWiFi.state() == PDBCMWiFi::kRunning, busy = fWiFi.scanning() || fWiFi.state() != PDBCMWiFi::kIdle;
        mbuf_t m = fFirst;
        fFirst = fLast = NULL;
        sinceFault += wait;
        if (sinceFault >= 1000) {
            sinceFault = 0;
            fault = fDART->fault(&error, &address);
        }
        IOLockUnlock(fLock);

        if (fault) {
            LOG("the chip reached for memory it was not given: 0x%llx (0x%08x)", address, error);
        }
        if (up != wasUp) {
            LOG("link %s", up ? "up" : "down");
            setLinkStatus(up ? kIONetworkLinkValid | kIONetworkLinkActive : kIONetworkLinkValid, NULL);
            wasUp = up;
            counted = 0;
        }
        /* twice after each join, whether an address could be had at all */
        if (up && counted < 30000) {
            UInt32 before = counted;

            counted += wait;
            if ((before < 5000 && counted >= 5000) || counted >= 30000) {
                LOG("packets: %u sent, %u dropped, %u received", fRings->sentCount, fRings->droppedCount, fReceived);
            }
        }
        if (m != NULL) {
            while (m != NULL) {
                mbuf_t next = mbuf_nextpkt(m);

                mbuf_setnextpkt(m, NULL);
                fInterface->inputPacket(m, (UInt32)mbuf_pkthdr_len(m), IONetworkInterface::kInputOptionQueuePacket);
                m = next;
            }
            fInterface->flushInputQueue();
        }
        wait = up ? 2 : busy ? 5 : 20;
        IOSleep(wait);
    }
}

IOReturn
PDAppleWiFi::enable(IONetworkInterface *)
{
    fEnabled = true;
    return kIOReturnSuccess;
}

/* the radio and the network stay, wifiutil off is what switches it off */
IOReturn
PDAppleWiFi::disable(IONetworkInterface *)
{
    fEnabled = false;
    return kIOReturnSuccess;
}

UInt32
PDAppleWiFi::outputPacket(mbuf_t m, void *)
{
    size_t length = mbuf_pkthdr_len(m);
    uint8_t *frame;

    if (length > 14 && length <= kPDFrameMax) {
        IOLockLock(fLock);
        frame = fRings->frame();
        if (frame != NULL && mbuf_copydata(m, 0, length, frame) == 0) {
            fRings->sendFrame((uint32_t)length);
        }
        IOLockUnlock(fLock);
    }
    freePacket(m);
    return kIOReturnOutputSuccess;      /* a lost one is lost silently, see IO80211Controller */
}

IOReturn
PDAppleWiFi::getHardwareAddress(IOEthernetAddress *address)
{
    memcpy(address->bytes, fWiFi.address, sizeof(address->bytes));
    return kIOReturnSuccess;
}

uint32_t
PDAppleWiFi::channelFlags(const PDWiFiNetwork *n)
{
    return (n->chanspec & 0xc000) == 0 ? APPLE80211_C_FLAG_2GHZ : APPLE80211_C_FLAG_5GHZ;
}

SInt32
PDAppleWiFi::scanResult(int index, struct apple80211_scan_result *out)
{
    const PDWiFiNetwork *n = index >= 0 ? fWiFi.network((uint32_t)index) : NULL;

    if (n == NULL) {
        return ENOENT;
    }
    bzero(out, sizeof(*out));
    out->version = APPLE80211_VERSION;
    out->asr_channel.version = APPLE80211_VERSION;
    out->asr_channel.channel = n->channel;
    out->asr_channel.flags = channelFlags(n);
    out->asr_rssi = n->rssi;
    out->asr_noise = -95;
    out->asr_beacon_int = n->beacon;
    out->asr_cap = n->capability;
    memcpy(out->asr_bssid, n->bssid, sizeof(out->asr_bssid));
    for (UInt32 i = 0; i < n->rateCount && i < APPLE80211_MAX_RATES; i++) {
        out->asr_rates[out->asr_nrates++] = (n->rates[i] & 0x7f) / 2;
    }
    out->asr_ssid_len = n->ssidLength;
    memcpy(out->asr_ssid, n->ssid, n->ssidLength);
    switch (n->security) {
    case kPDSecurityWPA2: out->asr_auth_types = APPLE80211_AUTHTYPE_WPA2_PSK; break;
    case kPDSecurityWPA: out->asr_auth_types = APPLE80211_AUTHTYPE_WPA_PSK; break;
    case kPDSecurityWEP: out->asr_auth_types = APPLE80211_AUTHTYPE_WEP; break;
    default: break;
    }
    return 0;
}

/* each request checks its buffer is big enough, a get reports the size it filled */
#define NEED(type) do { if (*length < sizeof(type)) return EINVAL; *length = sizeof(type); } while (0)

SInt32
PDAppleWiFi::set(int type, void *data, uint32_t *length)
{
    switch (type) {
    case APPLE80211_IOC_SCAN_REQ: {
        const struct apple80211_scan_data *in = (const struct apple80211_scan_data *)data;

        if (*length < sizeof(*in)) {
            return fWiFi.scan(NULL, 0) ? 0 : EBUSY;
        }
        return in->ssid_len > sizeof(in->ssid) ? EINVAL : fWiFi.scan(in->ssid, in->ssid_len) ? 0 : EBUSY;
    }
    case APPLE80211_IOC_ASSOCIATE: {
        NEED(struct apple80211_assoc_data);
        struct apple80211_assoc_data *in = (struct apple80211_assoc_data *)data;
        bool secured = in->ad_auth_type != APPLE80211_AUTHTYPE_NONE;

        if (in->ad_ssid_len > sizeof(in->ad_ssid) || (secured && in->ad_key_len != 32)) {
            return EINVAL;
        }
        bool joining = fWiFi.join(in->ad_ssid, in->ad_ssid_len, in->ad_bssid, secured ? in->ad_key : NULL);
        memset_s(in->ad_key, sizeof(in->ad_key), 0, sizeof(in->ad_key));
        return joining ? 0 : EIO;
    }
    case APPLE80211_IOC_DISASSOCIATE:
        fWiFi.leave();
        return 0;
    case APPLE80211_IOC_POWER:
        NEED(struct apple80211_power_data);
        return fWiFi.setPower(((struct apple80211_power_data *)data)->power_state != 0) ? 0 : EIO;
    default:
        return EOPNOTSUPP;
    }
}

SInt32
PDAppleWiFi::get(int type, int value, void *data, uint32_t *length)
{
    const PDWiFiNetwork *joined = fWiFi.joined();

    switch (type) {
    case APPLE80211_IOC_STATE: {
        NEED(struct apple80211_state_data);
        struct apple80211_state_data *out = (struct apple80211_state_data *)data;
        out->version = APPLE80211_VERSION;
        out->state = fWiFi.state();
        return 0;
    }
    case APPLE80211_IOC_POWER: {
        NEED(struct apple80211_power_data);
        struct apple80211_power_data *out = (struct apple80211_power_data *)data;
        out->version = APPLE80211_VERSION;
        out->power_state = fWiFi.power();
        return 0;
    }
    case APPLE80211_IOC_HW_ADDR: {
        NEED(struct apple80211_hwaddr_data);
        struct apple80211_hwaddr_data *out = (struct apple80211_hwaddr_data *)data;
        out->version = APPLE80211_VERSION;
        memcpy(out->addr, fWiFi.address, sizeof(out->addr));
        return 0;
    }
    case APPLE80211_IOC_CARD_CAPABILITIES: {
        NEED(struct apple80211_capability_data);
        struct apple80211_capability_data *out = (struct apple80211_capability_data *)data;
        out->version = APPLE80211_VERSION;
        out->phy_modes = APPLE80211_MODE_11A | APPLE80211_MODE_11B | APPLE80211_MODE_11G | APPLE80211_MODE_11N |
            APPLE80211_MODE_11AC;
        out->auth_types = APPLE80211_AUTHTYPE_WPA2_PSK;
        return 0;
    }
    case APPLE80211_IOC_SCAN_RESULT:
        NEED(struct apple80211_scan_result);
        return scanResult(value, (struct apple80211_scan_result *)data);
    default:
        break;
    }

    if (joined == NULL) {
        return type == APPLE80211_IOC_SSID || type == APPLE80211_IOC_BSSID || type == APPLE80211_IOC_CHANNEL ||
            type == APPLE80211_IOC_RSSI ? ENXIO : EOPNOTSUPP;
    }
    switch (type) {
    case APPLE80211_IOC_SSID: {
        NEED(struct apple80211_ssid_data);
        struct apple80211_ssid_data *out = (struct apple80211_ssid_data *)data;
        bzero(out, sizeof(*out));
        out->version = APPLE80211_VERSION;
        out->ssid_len = joined->ssidLength;
        memcpy(out->ssid_bytes, joined->ssid, joined->ssidLength);
        return 0;
    }
    case APPLE80211_IOC_BSSID: {
        NEED(struct apple80211_bssid_data);
        struct apple80211_bssid_data *out = (struct apple80211_bssid_data *)data;
        out->version = APPLE80211_VERSION;
        memcpy(out->bssid, joined->bssid, sizeof(out->bssid));
        return 0;
    }
    case APPLE80211_IOC_CHANNEL: {
        NEED(struct apple80211_channel);
        struct apple80211_channel *out = (struct apple80211_channel *)data;
        out->version = APPLE80211_VERSION;
        out->channel = joined->channel;
        out->flags = channelFlags(joined);
        return 0;
    }
    case APPLE80211_IOC_RSSI: {
        NEED(struct apple80211_rssi_data);
        struct apple80211_rssi_data *out = (struct apple80211_rssi_data *)data;
        out->version = APPLE80211_VERSION;
        out->rssi = fWiFi.signal();
        out->noise = -95;
        return 0;
    }
    default:
        return EOPNOTSUPP;
    }
}

SInt32
PDAppleWiFi::apple80211Request(bool isSet, int type, int value, void *data, uint32_t *length)
{
    SInt32 error;

    IOLockLock(fLock);
    error = isSet ? set(type, data, length) : get(type, value, data, length);
    IOLockUnlock(fLock);
    return error;
}
