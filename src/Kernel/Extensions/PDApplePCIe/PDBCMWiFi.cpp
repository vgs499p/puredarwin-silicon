// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/* Commands, their order and the structures follow brcmfmac's common.c, cfg80211.c, join_param.c,
 * scan_param.c and fwil_types.h (ISC). */
#include "PDBCMWiFi.h"

#include <string.h>

enum { kUp = 2, kDown = 3, kSetInfrastructure = 20, kLeave = 52, kSetPowerSave = 86, kGetSignal = 127,
    kSetScanTime = 185, kSetScanTimeAlone = 187, kSetPassiveTime = 258, kSetKey = 268 };
enum { kEventJoined = 0, kEventAuth = 3, kEventDeauth = 5, kEventDeauthed = 6, kEventAssociated = 7, kEventDisassociated = 12,
    kEventLink = 16, kEventKeys = 46, kEventInterface = 54, kEventScan = 69 };

#define kEventMaskLength    27u             /* 213 events */
#define kEventHeader        72u
#define kEventsSetMask      3u
#define kUnsupported        23u
#define kEventLinkIsUp      1u
#define kStatusPartial      8u
#define kKeysDone           6u
#define kChunk              1400u
#define kScanID             0x1234u
#define kScanLimit          12000u          /* ms */
#define kChanspec20MHz      0x1000u
#define kChanspecBand       0xc000u

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static uint32_t big16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t big32(const uint8_t *p) { return big16(p) << 16 | big16(p + 2); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

void
PDBCMWiFi::init(PDAPCIeBus *bus, PDBCMRings *rings)
{
    fBus = bus;
    fRings = rings;
    input = nullptr;
    owner = nullptr;
    memset(address, 0, sizeof(address));
    memset(version, 0, sizeof(version));
    memset(fNetworks, 0, sizeof(fNetworks));
    memset(&fJoined, 0, sizeof(fJoined));
    fNetworkCount = fScanTime = 0;
    fScanVersion = 1;
    fJoinVersion = 0;
    fPower = fScanning = fWithKey = fAssociated = fKeyed = false;
    fScanShapeShown = fScanRefusalShown = false;
    fState = kIdle;
}

bool
PDBCMWiFi::check(const char *what, int result)
{
    if (result < 0) {
        fBus->log(what, (uint32_t)-result);
    }
    return result >= 0;
}

/* the radio's rules for each country, and its power limits, in pieces */
bool
PDBCMWiFi::load(const char *name, const char *status, const PDBlob &blob)
{
    uint8_t piece[12 + kChunk], answer[4] = {};

    for (uint32_t at = 0; at < blob.length; at += kChunk) {
        uint32_t length = blob.length - at < kChunk ? blob.length - at : kChunk;

        put16(piece, 0x1000 | (at == 0 ? 2 : 0) | (at + length == blob.length ? 4 : 0));
        put16(piece + 2, 2);
        put32(piece + 4, length);
        put32(piece + 8, 0);
        memcpy(piece + 12, blob.data + at, length);
        if (fRings->setVariable(name, piece, 12 + length) < 0) {
            fRings->getVariable(status, answer, sizeof(answer));
            fBus->log(name, get32(answer));
            return false;
        }
    }
    return true;
}

bool
PDBCMWiFi::start(const PDWLANFirmware &firmware)
{
    uint8_t answer[16] = {};
    int got = fRings->getVariable("cur_etheraddr", address, sizeof(address));

    if (got != (int)sizeof(address)) {
        fBus->log("the firmware does not give its address", (uint32_t)-got);
        return false;
    }
    if (firmware.regulatory.length == 0) {
        fBus->log("no radio rules in wififw.bin", 0);
        return false;
    }
    if (!load("clmload", "clmload_status", firmware.regulatory) ||
        !load("txcapload", "txcapload_status", firmware.txCap)) {
        fBus->log("the firmware does not take its radio rules", 0);
        return false;
    }
    fRings->getVariable("ver", version, sizeof(version) - 1);
    if (char *end = strchr(version, '\n')) {
        *end = 0;
    }

    /* which shape scan and join requests have */
    if (fRings->getVariable("scan_ver", answer, 6) >= 6) {
        fScanVersion = get16(answer + 4);
    }
    memset(answer, 0, sizeof(answer));
    if (fRings->getVariable("join_ver", answer, 8) >= 6) {
        fJoinVersion = get16(answer + 4);
    } else {
        memset(answer, 0, sizeof(answer));
        if (fRings->getVariable("wlc_ver", answer, 16) >= 0) {
            uint32_t major = get16(answer + 12), minor = get16(answer + 14);

            fJoinVersion = major >= 17 || (major == 16 && minor >= 1) || (major == 14 && (minor == 2 || minor == 4));
        }
    }
    fBus->log("scan and join request versions", fScanVersion << 16 | fJoinVersion);
    if (fScanVersion < 1 || fScanVersion > 4 || fJoinVersion > 1) {
        return false;
    }
    return configure();
}

/* newer firmware, the M4's among it, only knows the second form: a version, what to do, the mask's
 * length and the most that may come back, then the mask */
bool
PDBCMWiFi::chooseEvents(void)
{
    static const uint8_t wanted[] = { kEventJoined, kEventAuth, kEventDeauth, kEventDeauthed, kEventAssociated,
        kEventDisassociated, kEventLink, kEventKeys, kEventInterface, kEventScan };
    uint8_t request[4 + kEventMaskLength] = { 1, 0, kEventMaskLength, kEventMaskLength }, *mask = request + 4;
    bool extended = fRings->askVariable("event_msgs_ext", request, sizeof(request)) != -(int)kUnsupported;

    if (!extended) {
        memset(request, 0, sizeof(request));
        fRings->getVariable("event_msgs", mask, kEventMaskLength);
    }
    for (uint8_t e : wanted) {
        mask[e / 8] |= 1 << (e % 8);
    }
    if (!extended) {
        return check("radio setup (events) failed", fRings->setVariable("event_msgs", mask, kEventMaskLength));
    }
    request[0] = 1;
    request[1] = kEventsSetMask;
    request[2] = request[3] = kEventMaskLength;
    return check("radio setup (new events) failed", fRings->setVariable("event_msgs_ext", request, sizeof(request)));
}

bool
PDBCMWiFi::configure(void)
{
    /* without events there are no scan results; the rings log what else the firmware refuses */
    fRings->setVariable("mpc", 1);
    if (!chooseEvents()) {
        return false;
    }
    fRings->command(kUp, 0u);
    fRings->command(kSetScanTime, 40);
    fRings->command(kSetScanTimeAlone, 40);
    fRings->command(kSetPassiveTime, 120);
    fRings->command(kSetPowerSave, 0u);
    fRings->command(kSetInfrastructure, 1);
    /* the Mac answers address requests itself, and wants every multicast */
    fRings->setVariable("arpoe", 0u);
    fRings->setVariable("ndoe", 0u);
    fRings->setVariable("allmulti", 1);
    fPower = true;
    return true;
}

bool
PDBCMWiFi::setPower(bool on)
{
    if (on == fPower) {
        return true;
    }
    if (on) {
        return configure();
    }
    leave();
    scanEnded();
    fNetworkCount = 0;
    fPower = false;
    return check("the radio does not switch off", fRings->command(kDown, 0u));
}

bool
PDBCMWiFi::scan(const uint8_t *ssid, uint32_t length)
{
    uint8_t request[8 + 76 + 36] = {};
    uint8_t *p = request + 8;
    uint32_t v = fScanVersion;

    if (!fPower || length > 32 || fState == kSearching || fState == kAuthenticating || fState == kAssociated) {
        return false;
    }
    if (fScanning) {
        return true;
    }
    put32(request, v);
    put16(request + 4, 1);              /* start */
    put16(request + 6, kScanID);
    /* offsets of: the name, access point, scan type, times, channel count */
    uint32_t base = v == 1 ? 0 : 4, type = v == 1 ? 43 : 48, times = v == 1 ? 44 : v == 4 ? 56 : 52;
    uint32_t fixed = times + 20;

    if (v != 1) {
        put16(p, v);
        put16(p + 2, fixed + 36);
    }
    memset(p + base + 36, 0xff, 6);
    p[base + 42] = 2;                   /* any kind of network */
    p[type] = 0;                        /* active, where the radio rules allow it */
    memset(p + times, 0xff, 16);        /* the firmware's own times */
    put32(p + times + 16, 1u << 16);    /* all channels, one name */
    put32(p + fixed, length);
    if (length != 0) {
        memcpy(p + fixed + 4, ssid, length);
    }
    for (uint32_t i = 0; i < fNetworkCount; i++) {
        fNetworks[i].seen = false;
    }
    fScanning = true;                   /* results can come before the answer */
    fScanTime = 0;
    if (!check("the firmware does not scan", fRings->setVariable("escan", request, 8 + fixed + 36))) {
        fScanning = false;
        return false;
    }
    return true;
}

void
PDBCMWiFi::scanEnded(void)
{
    uint32_t kept = 0;

    if (!fScanning) {
        return;
    }
    fScanning = false;
    for (uint32_t i = 0; i < fNetworkCount; i++) {
        if (fNetworks[i].seen) {
            fNetworks[kept++] = fNetworks[i];
        }
    }
    fNetworkCount = kept;
}

/* a WPA2 (RSN) element, or WPA's, which has the same shape behind its label */
static void
readSecurity(PDWiFiNetwork *n, const uint8_t *p, uint32_t length, bool rsn)
{
    if (length < 8) {
        return;
    }
    uint32_t group = p[5], pairs = get16(p + 6), at = 8 + 4 * pairs;

    if (rsn) {
        n->security = kPDSecurityWPA2;
        n->tkipGroup = group == 2;
    } else if (n->security != kPDSecurityWPA2) {
        n->security = kPDSecurityWPA;
    }
    if (!rsn || at + 2 > length) {
        return;
    }
    for (uint32_t i = 0, count = get16(p + at); i < count && at + 2 + 4 * (i + 1) <= length; i++) {
        const uint8_t *suite = p + at + 2 + 4 * i;

        if (suite[0] == 0x00 && suite[1] == 0x0f && suite[2] == 0xac && suite[3] == 2) {
            n->pskOffered = true;
        }
    }
}

void
PDBCMWiFi::scanResult(const uint8_t *data, uint32_t length)
{
    const uint8_t *b = data + 12;
    PDWiFiNetwork n = {}, *slot = nullptr;

    if (length < 12 + 124 || get16(data + 8) != kScanID || get16(data + 10) != 1) {
        return;
    }
    uint32_t v = get32(b), size = get32(b + 4), ieAt = get16(b + 116), ieLength = get32(b + 120);

    /* newer versions add fields at the end, and each entry says where its elements start; the M4's
     * firmware sends 116, which Linux does not list, so the parts have to agree with each other */
    bool readable = v >= 109 && size <= length - 12 && size >= 124 && b[18] <= 32 &&
        ieAt >= 124 && ieAt <= size && ieLength <= size - ieAt;
    if (readable && ieLength >= 2 && b[ieAt] == 0 && b[ieAt + 1] <= ieLength - 2) {
        /* the first element repeats the name; a hidden network's is empty or zeros */
        const uint8_t *name = b + ieAt + 2;
        uint32_t n = b[ieAt + 1];

        readable = n == 0 || b[18] == 0 || name[0] == 0 || b[19] == 0 || (n == b[18] && memcmp(name, b + 19, n) == 0);
    }
    if (!fScanShapeShown || (!readable && !fScanRefusalShown)) {
        fBus->log(readable ? "scan results: entry version" : "a scan result this driver cannot read, version", v);
        fBus->log("  its size << 16 | where its elements start", size << 16 | (ieAt & 0xffff));
        fBus->log("  the elements' size << 16 | the event's size", ieLength << 16 | (length & 0xffff));
        fScanShapeShown = true;
        fScanRefusalShown = fScanRefusalShown || !readable;
    }
    if (!readable) {
        return;
    }
    memcpy(n.bssid, b + 8, 6);
    n.beacon = (uint16_t)get16(b + 14);
    n.capability = (uint16_t)get16(b + 16);
    n.ssidLength = b[18];
    memcpy(n.ssid, b + 19, n.ssidLength);
    n.rateCount = (uint8_t)(get32(b + 52) <= 16 ? get32(b + 52) : 16);
    memcpy(n.rates, b + 56, n.rateCount);
    n.channel = b[88] != 0 ? b[88] : b[72];
    n.chanspec = (uint16_t)((get16(b + 72) & kChanspecBand) | kChanspec20MHz | n.channel);
    n.rssi = (int16_t)get16(b + 78);
    n.security = (n.capability & 0x10) ? kPDSecurityWEP : kPDSecurityOpen;
    n.seen = true;
    for (const uint8_t *p = b + ieAt, *end = p + ieLength; end - p >= 2 && p[1] <= end - p - 2; p += 2 + p[1]) {
        static const uint8_t wpa[4] = { 0x00, 0x50, 0xf2, 0x01 };

        if (p[0] == 48) {
            readSecurity(&n, p + 2, p[1], true);
        } else if (p[0] == 221 && p[1] >= 4 && memcmp(p + 2, wpa, 4) == 0) {
            readSecurity(&n, p + 6, p[1] - 4u, false);
        }
    }

    for (uint32_t i = 0; i < fNetworkCount; i++) {
        if (memcmp(fNetworks[i].bssid, n.bssid, 6) == 0) {
            /* one scan sees it again from the next channel, weaker; keep the name of a hidden one */
            if (fNetworks[i].seen && (fNetworks[i].rssi > n.rssi || (n.ssidLength == 0 && fNetworks[i].ssidLength != 0))) {
                return;
            }
            slot = &fNetworks[i];
            break;
        }
    }
    if (slot == nullptr && fNetworkCount < kMaxNetworks) {
        slot = &fNetworks[fNetworkCount++];
    }
    for (uint32_t i = 0; slot == nullptr && i < fNetworkCount; i++) {
        if (!fNetworks[i].seen) {
            slot = &fNetworks[i];
        }
    }
    if (slot != nullptr) {
        *slot = n;
    }
}

bool
PDBCMWiFi::join(const uint8_t *ssid, uint32_t length, const uint8_t bssid[6], const uint8_t *key)
{
    static const uint8_t any[6] = {}, everyone[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    /* WPA2 with a pre-shared key and AES; the group cipher is the network's */
    uint8_t rsn[22] = { 48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0, 0 };
    uint8_t request[78] = {}, secret[262] = {};
    const PDWiFiNetwork *found = nullptr;
    bool chosen = bssid != nullptr && memcmp(bssid, any, 6) != 0;
    int result;

    if (!fPower || length == 0 || length > 32) {
        return false;
    }
    if (fState != kIdle) {
        leave();
    }
    for (uint32_t i = 0; i < fNetworkCount; i++) {
        const PDWiFiNetwork *n = &fNetworks[i];

        if (n->ssidLength == length && memcmp(n->ssid, ssid, length) == 0 &&
            (!chosen || memcmp(n->bssid, bssid, 6) == 0) && (found == nullptr || n->rssi > found->rssi)) {
            found = n;
        }
    }
    if (found != nullptr && key != nullptr && (found->security != kPDSecurityWPA2 || !found->pskOffered)) {
        fBus->log("this network's security is not supported yet (WPA3 only, WPA or company login)", found->security);
        return false;
    }
    if (found != nullptr && key == nullptr && found->security != kPDSecurityOpen) {
        fBus->log("this network needs a password", found->security);
        return false;
    }
    memset(&fJoined, 0, sizeof(fJoined));
    if (found != nullptr) {
        fJoined = *found;
    }
    memcpy(fJoined.ssid, ssid, length);
    fJoined.ssidLength = (uint8_t)length;

    bool tkip = found != nullptr && found->tkipGroup;

    rsn[7] = tkip ? 2 : 4;
    result = fRings->setVariable("wpaie", rsn, key != nullptr ? sizeof(rsn) : 0);
    if (!check("join: wpa_auth", fRings->setVariable("wpa_auth", key != nullptr ? 0x80 : 0)) ||
        !check("join: auth", fRings->setVariable("auth", 0u)) ||
        !check("join: wsec", fRings->setVariable("wsec", key != nullptr ? (tkip ? 6 : 4) : 0))) {
        return false;
    }
    (void)result;                       /* the firmware builds its own if it did not want this one */
    fRings->setVariable("mfp", 0u);
    if (!check("join: the firmware has no key handshake", fRings->setVariable("sup_wpa", key != nullptr)) && key != nullptr) {
        return false;
    }
    if (key != nullptr) {
        put16(secret, 32);
        memcpy(secret + 4, key, 32);
        result = fRings->command(kSetKey, secret, sizeof(secret), nullptr, 0);
        memset(secret, 0, sizeof(secret));
        if (!check("join: the firmware does not take the key", result)) {
            return false;
        }
    }

    uint32_t v1 = fJoinVersion, name = v1 ? 4 : 0, times = v1 ? 44 : 40, access = v1 ? 64 : 56;
    uint32_t count = v1 ? 72 : 64, size = count + 4;
    bool tuned = chosen && found != nullptr;

    if (v1) {
        put16(request, 1);
        put16(request + 60, 1);
    }
    put32(request + name, length);
    memcpy(request + name + 4, ssid, length);
    put32(request + times, tuned ? 16 : ~0u);           /* probes, then active, passive and home time */
    put32(request + times + 4, tuned ? 320 : ~0u);
    put32(request + times + 8, tuned ? 400 : ~0u);
    put32(request + times + 12, ~0u);
    memcpy(request + access, chosen ? bssid : everyone, 6);
    if (tuned) {
        put32(request + count, 1);
        put16(request + size, found->chanspec);
        size += 2;
    }
    scanEnded();
    fWithKey = key != nullptr;
    fAssociated = fKeyed = false;
    fState = kSearching;                /* events can come before the answer */
    if (!check("the firmware does not join", fRings->setVariable("join", request, size))) {
        fState = kIdle;
        return false;
    }
    return true;
}

bool
PDBCMWiFi::leave(void)
{
    uint8_t request[12] = {};

    if (fState == kIdle) {
        return true;
    }
    put32(request, 3);                  /* the station is leaving */
    memcpy(request + 4, fJoined.bssid, 6);
    fState = kIdle;
    fAssociated = fKeyed = false;
    fRings->closePackets();
    fRings->command(kLeave, request, sizeof(request), nullptr, 0);
    return true;
}

PDBCMWiFi::State
PDBCMWiFi::state(void) const
{
    return fState == kRunning && !fRings->packetsOpen() ? kAssociated : fState;
}

int
PDBCMWiFi::signal(void)
{
    uint8_t answer[12] = {};

    if (fState == kRunning && fRings->command(kGetSignal, answer, sizeof(answer), answer, sizeof(answer)) >= 4) {
        int now = (int)get32(answer);

        if (now < 0 && now > -120) {
            fJoined.rssi = (int16_t)now;
        }
    }
    return fJoined.rssi;
}

void
PDBCMWiFi::linkUp(void)
{
    if (fState == kIdle || fState == kRunning || !fAssociated || (fWithKey && !fKeyed)) {
        return;
    }
    fState = kRunning;
    fRings->openPackets(address, fJoined.bssid);
}

void
PDBCMWiFi::linkDown(void)
{
    fAssociated = fKeyed = false;
    if (fState == kRunning) {
        fState = kIdle;
    } else if (fState != kIdle) {
        fState = kSearching;            /* still trying, until told to stop */
    }
    fRings->closePackets();
}

void
PDBCMWiFi::event(const uint8_t *p, uint32_t length)
{
    static const uint8_t broadcom[3] = { 0x00, 0x10, 0x18 };

    if (length < kEventHeader || big16(p + 12) != 0x886c || memcmp(p + 19, broadcom, 3) != 0 || big16(p + 22) != 1) {
        fBus->log("not an event, length", length);
        return;
    }
    uint32_t flags = big16(p + 26), type = big32(p + 28), status = big32(p + 32), reason = big32(p + 36);
    uint32_t size = big32(p + 44);

    if (size > length - kEventHeader) {
        fBus->log("an event is cut short", type);
        return;
    }
    if (type == kEventScan) {
        if (!fScanning) {
            return;
        }
        if (status == kStatusPartial) {
            scanResult(p + kEventHeader, size);
        } else {
            if (status != 0) {
                fBus->log("the scan ended early, status", status);
            }
            scanEnded();
        }
        return;
    }
    if (fState == kIdle) {
        return;
    }
    switch (type) {
    case kEventAuth:
        if (status == 0 && fState == kSearching) {
            fState = kAuthenticating;
        }
        break;
    case kEventAssociated:
    case kEventJoined:
        if (status != 0) {
            fBus->log("the network does not take the Mac, event << 16 | status", type << 16 | (status & 0xffff));
            if (type == kEventJoined && fState != kRunning) {
                fAssociated = fKeyed = false;
                fState = kSearching;
            }
            break;
        }
        if (fState != kRunning) {
            fState = kAssociated;
        }
        if ((p[48] & 1) == 0 && (p[48] | p[49] | p[50] | p[51] | p[52] | p[53]) != 0) {
            memcpy(fJoined.bssid, p + 48, 6);
        }
        if (type == kEventJoined) {
            fAssociated = true;
            linkUp();
        }
        break;
    case kEventKeys:
        if (status == kKeysDone) {
            fKeyed = true;
            linkUp();
        } else {
            /* a wrong password ends here, mostly with reason 15 */
            fBus->log("key handshake, status << 16 | reason", status << 16 | (reason & 0xffff));
        }
        break;
    case kEventLink:
        if (flags & kEventLinkIsUp) {
            break;
        }
        /* fall through */
    case kEventDeauth:
    case kEventDeauthed:
    case kEventDisassociated:
        fBus->log("the network let go, event << 16 | reason", type << 16 | (reason & 0xffff));
        linkDown();
        break;
    default:
        break;
    }
}

void
PDBCMWiFi::received(const uint8_t *frame, uint32_t length)
{
    if (input != nullptr && fState == kRunning) {
        input(owner, frame, length);
    }
}

void
PDBCMWiFi::poll(uint32_t elapsed)
{
    fRings->poll();
    if (fScanning && (fScanTime += elapsed) > kScanLimit) {
        fBus->log("the scan never ended", fNetworkCount);
        scanEnded();
    }
}
