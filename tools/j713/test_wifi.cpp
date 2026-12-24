// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDBCMWiFi and the packet ring of PDBCMRings against a model of the firmware: a radio with
 * a few networks around it that checks each request and plays the access point.
 *
 *   E=src/Kernel/Extensions/PDApplePCIe; c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_wifi \
 *       tools/j713/test_wifi.cpp $E/PDBCMWiFi.cpp $E/PDBCMRings.cpp $E/PDBCMChip.cpp && /tmp/test_wifi
 */
#define private public
#include "../../src/Kernel/Extensions/PDApplePCIe/PDBCMWiFi.h"
#undef private

#include <deque>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef std::vector<uint8_t> Bytes;
enum : uint32_t { BASE = 0x200000, SHARED = BASE + 0x1000, INFO = BASE + 0x2000, DESC = BASE + 0x3000, PCIE = 0x18003000,
    SUBMIT = 40, COMPLETE = 5, FLAGS = 0x78010007 /* the J713's: 4-byte indices */ };
static const uint8_t kStation[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };

static uint32_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }
static void s16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void s32(uint8_t *p, uint32_t v) { s16(p, v); s16(p + 2, v >> 16); }
static void b32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); }

struct Network { std::string name; uint8_t last; uint32_t chanspec; int rssi; int kind; };     /* 0 open 1 wpa2 2 wpa3 3 tkip group 4 wep */

struct Model : PDAPCIeBus {
    std::vector<uint32_t> ram = std::vector<uint32_t>(0x10000);
    std::vector<uint8_t> mem = std::vector<uint8_t>(kPDRingsSize);
    uint8_t *mac = mem.data();
    uint32_t window = 0;
    uint32_t taken[3] = {};
    struct Buffer { uint32_t id, at; };
    std::deque<Buffer> events, answers, packets;
    std::map<std::string, Bytes> vars;
    std::map<uint32_t, uint32_t> commands;
    std::vector<Network> around = { { "home", 1, 0x1006, -40, 1 }, { "home", 2, 0xd024, -60, 1 }, { "cafe", 3, 0x100b, -70, 0 },
        { "new", 4, 0x5005, -50, 2 }, { "old", 5, 0x1001, -80, 3 }, { "", 6, 0x1001, -81, 1 }, { "wep", 7, 0x1001, -82, 4 } };
    std::vector<Bytes> sent;
    std::vector<uint32_t> held;
    Bytes clm;
    uint32_t scanVersion = 4, joinVersion = 1;
    bool up = false, flow = false, wrongKey = false, refuseFlow = false, holdFrames = false, noScan = false, noCLM = false, silentScan = false,
        noNetwork = false, joined = false, isDown = false;
    int flowsMade = 0;
    std::string last;

    Model()
    {
        put(SHARED, FLAGS); put(SHARED + 32, 200u << 16); put(SHARED + 48, INFO);
        put(INFO, DESC); put(INFO + 52, 38 | SUBMIT << 16); put(INFO + 56, COMPLETE);
    }
    uint32_t get(uint32_t a) { CHECK(!(a & 3) && a >= BASE && (a - BASE) / 4 < ram.size()); return ram[(a - BASE) / 4]; }
    void put(uint32_t a, uint32_t v) { CHECK(!(a & 3) && a >= BASE && (a - BASE) / 4 < ram.size()); ram[(a - BASE) / 4] = v; }
    uint8_t *dma(uint32_t a, uint32_t n) { CHECK(a >= kPDRingsAddress && a - kPDRingsAddress + n <= kPDRingsSize); return mac + (a - kPDRingsAddress); }
    uint32_t index(int kind, uint32_t slot, int set = -1)
    {
        uint8_t *p = dma(get(INFO + 20 + 8 * kind) + 4 * slot, 4);
        if (set >= 0) s16(p, (uint32_t)set);
        return u16(p);
    }
    void reply(uint32_t ring, uint8_t type, uint32_t id, const Bytes &rest)     /* 2 control, 3 sent, 4 received */
    {
        uint32_t shape = get(DESC + 16 * ring + 4), n = shape & 0xffff, size = shape >> 16, w = index(2, ring - 2);
        CHECK((w + 1) % n != index(3, ring - 2) && 8 + rest.size() <= size);
        uint8_t *m = dma(get(DESC + 16 * ring + 8) + w * size, size);
        memset(m, 0xee, size); m[0] = type; m[1] = 0; s32(m + 4, id); memcpy(m + 8, rest.data(), rest.size());
        index(2, ring - 2, (int)((w + 1) % n));
    }
    void event(uint32_t type, uint32_t status, uint32_t reason = 0, uint32_t flags = 0, uint8_t last = 0, const Bytes &data = {})
    {
        CHECK(vars["event_msgs"].size() == 27 && vars["event_msgs"][type / 8] >> (type % 8) & 1 && vars["event_msgs"][26] & 1);
        Bytes packet(72);
        uint8_t *p = packet.data();
        p[12] = 0x88; p[13] = 0x6c; p[20] = 0x10; p[21] = 0x18; p[23] = 1; p[27] = (uint8_t)flags;
        b32(p + 28, type); b32(p + 32, status); b32(p + 36, reason); b32(p + 44, (uint32_t)data.size());
        if (last) { memset(p + 48, 0x0a, 6); p[53] = last; }
        packet.insert(packet.end(), data.begin(), data.end());
        waiting.push_back(packet);
        flush();
    }
    std::deque<Bytes> waiting;              /* for a buffer to report them in */
    void flush()
    {
        for (; !waiting.empty() && !events.empty(); waiting.pop_front()) {
            Buffer b = events.front(); events.pop_front();
            const Bytes &packet = waiting.front();
            memcpy(dma(b.at, 8192), packet.data(), packet.size());
            Bytes rest(16); s16(rest.data() + 4, (uint32_t)packet.size());
            reply(2, 0xe, b.id, rest);
        }
    }
    uint32_t entryVersion = 112, entrySize = 172;
    int spoil = 0;                          /* 1: elements past the end, 2: before the fixed part ends, 3: names differ */
    Bytes bss(const Network &n)
    {
        Bytes ie, b(entrySize, 0xee);
        auto add = [&](std::initializer_list<int> v) { for (int x : v) ie.push_back((uint8_t)x); };
        add({ 0, (int)n.name.size() }); for (char c : n.name) ie.push_back((uint8_t)c);
        if (n.kind == 1 || n.kind == 3) add({ 48, 20, 1, 0, 0, 15, 172, n.kind == 3 ? 2 : 4, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 2, 0, 0 });
        if (n.kind == 2) add({ 48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 8, 192, 0 });
        if (n.kind == 3) add({ 221, 22, 0, 80, 242, 1, 1, 0, 0, 80, 242, 2, 1, 0, 0, 80, 242, 2, 1, 0, 0, 80, 242, 2 });
        add({ 7, 200 });                                    /* one that runs past the end */
        s32(&b[0], entryVersion); s32(&b[4], entrySize + (uint32_t)ie.size());
        memset(&b[8], 0x0a, 6); b[13] = n.last;
        s16(&b[14], 100); s16(&b[16], n.kind ? 0x11 : 1); b[18] = (uint8_t)n.name.size(); memcpy(&b[19], n.name.data(), n.name.size());
        s32(&b[52], 2); b[56] = 0x82; b[57] = 12;
        s16(&b[72], n.chanspec); s16(&b[78], (uint32_t)n.rssi); b[88] = (uint8_t)n.chanspec;
        s16(&b[116], entrySize); s32(&b[120], (uint32_t)ie.size());
        if (spoil == 1) s32(&b[120], (uint32_t)ie.size() + 1);
        if (spoil == 2) s16(&b[116], 20);
        if (spoil == 3) b[19] ^= 1;
        b.insert(b.end(), ie.begin(), ie.end());
        Bytes out(12); s32(&out[0], 12 + (uint32_t)b.size()); s32(&out[4], 112); s16(&out[8], 0x1234); s16(&out[10], 1);
        out.insert(out.end(), b.begin(), b.end());
        return out;
    }
    int escan(const uint8_t *d, uint32_t n)
    {
        static const uint32_t fixed[] = { 0, 64, 72, 72, 76 };
        uint32_t f = fixed[scanVersion];
        CHECK(up && n == 8 + f + 36 && u32(d) == scanVersion && u16(d + 4) == 1 && u16(d + 6) == 0x1234);
        const uint8_t *p = d + 8;
        if (scanVersion > 1) CHECK(u16(p) == scanVersion && u16(p + 2) == f + 36);
        uint32_t base = scanVersion == 1 ? 0 : 4;
        CHECK(u32(p + base) == 0 && p[base + 36] == 0xff && p[base + 41] == 0xff && p[base + 42] == 2);
        for (uint32_t i = 0; i < 16; i++) CHECK(p[f - 20 + i] == 0xff);
        CHECK(u32(p + f - 4) == 1u << 16);
        if (scanVersion == 1) CHECK(p[43] == 0); else CHECK(u32(p + 48) == 0);
        if (scanVersion == 4) CHECK(u32(p + 52) == 0);
        if (noScan) return -4;
        if (silentScan) return 0;
        for (const Network &w : around) event(69, 8, 0, 0, 0, bss(w));
        event(69, 8, 0, 0, 0, bss({ around[0].name, around[0].last, around[0].chanspec, -90, around[0].kind }));
        event(69, 0);
        return 0;
    }
    int join(const uint8_t *d, uint32_t n)
    {
        uint32_t v1 = joinVersion, name = v1 ? 4 : 0, count = v1 ? 72 : 64, chans = u32(d + count);
        CHECK(n == count + 4 + 2 * chans && chans <= 1);
        if (v1) CHECK(u16(d) == 1 && u16(d + 60) == 1);
        std::string ssid((const char *)d + name + 4, u32(d + name));
        const uint8_t *bssid = d + (v1 ? 64 : 56), *times = d + (v1 ? 44 : 40);
        bool any = bssid[0] == 0xff;
        CHECK(any ? !chans && u32(times) == ~0u : chans && u32(times) == 16 && u32(times + 4) == 320 && u32(times + 8) == 400);
        CHECK(u32(times + 12) == ~0u);
        const Network *to = nullptr;
        for (const Network &w : around) if (w.name == ssid && (any || w.last == bssid[5]) && !to) to = &w;
        if (!to || noNetwork) { event(0, 3); return 0; }
        if (chans) CHECK(u16(d + count + 4) == ((to->chanspec & 0xc000) | 0x1000 | (to->chanspec & 0xff)));
        bool key = to->kind != 0;
        CHECK(u32(vars["auth"].data()) == 0 && u32(vars["sup_wpa"].data()) == key && u32(vars["wpa_auth"].data()) == (key ? 0x80 : 0));
        CHECK(u32(vars["wsec"].data()) == (key ? to->kind == 3 ? 6 : 4 : 0) && vars["wpaie"].size() == (key ? 22 : 0));
        if (key) CHECK(vars["wpaie"][7] == (to->kind == 3 ? 2 : 4) && vars["key"].size() == 262);
        event(3, 0, 0, 0, to->last); event(7, 0, 0, 0, to->last); event(16, 0, 0, 1, to->last);
        if (key && !wrongKey) event(46, 6, 0, 0, to->last);     /* before SET_SSID, which happens */
        event(0, 0, 0, 0, to->last);
        if (key && wrongKey) { event(46, 8, 15, 0, to->last); event(5, 0, 15, 0, to->last); }
        joined = true;
        return 0;
    }
    int variable(const std::string &name, const uint8_t *d, uint32_t n)
    {
        if (name == "clmload" || name == "txcapload") {
            uint32_t f = u16(d), len = u32(d + 4);
            CHECK((f & 0xf000) == 0x1000 && u16(d + 2) == 2 && n == 12 + len && len <= 1400 && u32(d + 8) == 0 && !up);
            if (f & 2) clm.clear();
            clm.insert(clm.end(), d + 12, d + n);
            if (f & 4) vars[name] = clm;
            return noCLM ? -1 : 0;
        }
        CHECK(vars.count("clmload"));
        if (name == "escan") return escan(d, n);
        if (name == "join") return join(d, n);
        if (name == "mfp") return -23;
        if (name == (newEvents ? "event_msgs" : "event_msgs_ext")) return -23;
        if (name == "event_msgs_ext") { CHECK(n == 31 && d[0] == 1 && d[1] == 3 && d[2] == 27); vars["event_msgs"] = Bytes(d + 4, d + n); return 0; }
        if (name != "wpaie" && name != "event_msgs") CHECK(n == 4);
        vars[name] = Bytes(d, d + n);
        return 0;
    }
    bool newEvents = true;                  /* as on the J713 */
    int query(const std::string &name, Bytes *out, const uint8_t *d, uint32_t n)
    {
        if (name == "event_msgs_ext" && newEvents) { CHECK(n == 31 && d[0] == 1 && d[1] == 0 && d[3] == 27); out->assign(31, 0); (*out)[0] = 1; (*out)[2] = 27; (*out)[30] = 1; return 0; }
        if (name == "cur_etheraddr") out->assign(kStation, kStation + 6);
        else if (name == "ver") { const char *t = "wl0: version 23\nmore"; out->assign(t, t + 20); }
        else if (name == "scan_ver" && scanVersion > 1) { out->assign(6, 0); (*out)[4] = (uint8_t)scanVersion; }
        else if (name == "join_ver" && joinVersion == 1) { out->assign(8, 0); (*out)[4] = 1; }
        else if (name == "wlc_ver") { out->assign(16, 0); (*out)[12] = 13; }
        else if (name == "event_msgs" && !newEvents) { out->assign(27, 0); (*out)[26] = 1; }
        else if (name == "clmload_status") out->assign(4, 1);
        else return -23;
        return 0;
    }
    void command(const uint8_t *m)
    {
        uint32_t cmd = u32(m + 8), len = u16(m + 14);
        CHECK(u32(m + 4) == 0xfffe && len == u16(m + 16) && len <= 1500);
        reply(2, 0xa, 0xfffe, Bytes(16));       /* the real one's receipt */
        const uint8_t *d = dma(u32(m + 24), 1500);
        int status = 0;
        Bytes out;
        if (cmd == 262 || cmd == 263) {
            std::string name((const char *)d);
            uint32_t at = (uint32_t)name.size() + 1;
            CHECK(at <= len);
            status = cmd == 262 ? query(name, &out, d + at, len - at) : variable(name, d + at, len - at);
        } else {
            commands[cmd] = len >= 4 ? u32(d) : 0;
            switch (cmd) {
            case 2: up = true; isDown = false; break;
            case 3: up = false; isDown = true; break;
            case 20: case 86: case 185: case 187: case 258: CHECK(up && len == 4); break;
            case 52: CHECK(len == 12 && u32(d) == 3); if (joined) { joined = false; event(5, 0, 3); event(16, 0, 0, 0); } break;
            case 127: CHECK(len == 12); out.assign(4, 0xff); out[0] = 0xce; break;
            case 268: CHECK(len == 262 && u16(d) == 32 && u16(d + 2) == 0 && d[4] == 0x5a && d[35] == 0x5a && d[36] == 0); vars["key"] = Bytes(d, d + 262); break;
            default: CHECK(!"known command");
            }
        }
        Buffer a = answers.front(); answers.pop_front();
        memcpy(dma(a.at, 8192), out.data(), out.size());
        Bytes rest(12); s16(&rest[0], (uint32_t)status); s16(&rest[4], (uint32_t)out.size()); s16(&rest[6], u16(m + 12)); s32(&rest[8], cmd);
        reply(2, 0xc, a.id, rest);
    }
    void message(uint32_t ring, const uint8_t *m)
    {
        if (ring == 1) { packets.push_back({ u32(m + 4), u32(m + 24) }); return; }
        if (ring == 2) {
            uint32_t n = u16(m + 42), id = u32(m + 4);
            CHECK(flow && m[0] == 0xf && m[22] == 1 && m[23] == 1 && u32(m + 24) == 0 && u32(m + 36) == 0 && id >= 1 && id <= 256);
            for (uint32_t h : held) CHECK(h != id);
            Bytes f(m + 8, m + 22); const uint8_t *body = dma(u32(m + 32), n); f.insert(f.end(), body, body + n);
            sent.push_back(f);
            if (holdFrames) held.push_back(id); else reply(3, 0x10, id, Bytes(8));
            return;
        }
        switch (m[0]) {
        case 0xd: events.push_back({ u32(m + 4), u32(m + 16) }); CHECK(events.size() <= 8); flush(); break;
        case 0xb: answers.push_back({ u32(m + 4), u32(m + 16) }); CHECK(answers.size() <= 8); break;
        case 0x9: command(m); break;
        case 0x3: {
            CHECK(!flow && m[8] == 0x0a && m[13] && !memcmp(m + 14, kStation, 6) && m[20] == 0 && u16(m + 22) == 2);
            CHECK(u16(m + 28) == 512 && u16(m + 30) == 48 && u32(m + 36) == 0 && index(0, 2) == 0 && index(1, 2) == 0);
            dma(u32(m + 32), 512 * 48); flowAt = u32(m + 32);
            Bytes r(8); r[0] = refuseFlow; flow = !refuseFlow; taken[2] = 0; flowsMade++;
            reply(2, 0x4, 0, r); break;
        }
        case 0x5: { CHECK(flow && u16(m + 8) == 2); flow = false; held.clear(); reply(2, 0x6, 0, Bytes(8)); break; }
        default: CHECK(!"known message");
        }
    }
    uint32_t flowAt = 0;
    bool inside = false;
    void service()
    {
        if (inside) return;
        inside = true;
        for (bool more = true; more;) {
            more = false;
            for (uint32_t ring : { 1u, 0u, 2u }) {
                if (ring == 2 && !flow) continue;
                uint32_t n = ring == 0 ? 64 : ring == 1 ? 2048 : 512, size = ring == 0 ? 40 : ring == 1 ? 32 : 48;
                while (taken[ring] != index(0, ring)) {
                    uint8_t copy[48];
                    memcpy(copy, dma((ring == 2 ? flowAt : get(DESC + 16 * ring + 8)) + taken[ring] * size, size), size);
                    taken[ring] = (taken[ring] + 1) % n; index(1, ring, (int)taken[ring]); more = true;
                    if (ring == 0 && copy[0] == 9) { pending.assign(copy, copy + 40); continue; }
                    message(ring, copy);
                    if (ring == 2 && !flow) break;
                }
            }
        }
        inside = false;
    }
    Bytes pending;
    void receive(const Bytes &f, uint32_t skip = 0, uint32_t format = 1)
    {
        CHECK(!packets.empty());
        Buffer b = packets.front(); packets.pop_front();
        memcpy(dma(b.at, 2048) + skip, f.data(), f.size());
        Bytes r(12); s16(&r[6], (uint32_t)f.size()); s16(&r[8], skip); s16(&r[10], format);
        reply(4, 0x12, b.id, r);
    }
    uint32_t read32(Region r, uint32_t o) override
    {
        if (r == kConfig) return o == 0x100080 ? window : 0;
        CHECK(r == kChipRAM); return get(o);
    }
    void write32(Region r, uint32_t o, uint32_t v) override
    {
        if (r == kConfig) { window = v; return; }
        if (r == kChipRAM) { put(o, v); return; }
        CHECK(r == kChip && window == PCIE && v == 1 && (o == 0x140 || o == 0x144));
        service();
    }
    /* commands are answered while the driver waits, so events come in small lots, as they would */
    void delayUS(uint32_t) override { if (!pending.empty()) { Bytes p; p.swap(pending); command(p.data()); service(); } }
    bool chipPower(bool *) override { abort(); }
    void log(const char *what, uint32_t) override { last = what; }
};

static std::vector<Bytes> gInput;
static void input(void *, const uint8_t *f, uint32_t n) { gInput.push_back(Bytes(f, f + n)); }

struct Setup {
    Model m; PDBCMChip chip; PDBCMRings rings; PDBCMWiFi wifi;
    Bytes clm = Bytes(4321, 7), cap = Bytes(100, 9);
    PDWLANFirmware fw;
    uint8_t key[32];

    Setup()
    {
        memset((void *)&chip, 0, sizeof(chip)); memset(&fw, 0, sizeof(fw)); memset(key, 0x5a, 32);
        chip.fBus = &m; chip.fWindow = 1; chip.fCores[chip.fCoreCount++] = { 0x83c, 73, PCIE, 0 };
        chip.ramBase = BASE; chip.ramSize = (uint32_t)m.ram.size() * 4; chip.sharedAddress = SHARED;
        fw.regulatory = { clm.data(), (uint32_t)clm.size() }; fw.txCap = { cap.data(), (uint32_t)cap.size() };
        gInput.clear();
    }
    bool go()
    {
        wifi.init(&m, &rings);
        bool ok = rings.start(&m, &chip, m.mac, &wifi) && wifi.start(fw);
        wifi.input = input;
        return ok;
    }
    void poll(int n = 4) { while (n--) wifi.poll(5); }
    bool join(const char *name, uint8_t last = 0, bool withKey = true)
    {
        uint8_t b[6] = { 10, 10, 10, 10, 10, last };
        bool ok = wifi.join((const uint8_t *)name, (uint32_t)strlen(name), last ? b : nullptr, withKey ? key : nullptr);
        poll(); return ok;
    }
    Bytes frame(uint32_t n, uint8_t seed) { Bytes f(n); for (uint32_t i = 0; i < n; i++) f[i] = (uint8_t)(i * 3 + seed); return f; }
    bool send(const Bytes &f) { uint8_t *p = rings.frame(); if (!p) return false; memcpy(p, f.data(), f.size()); rings.sendFrame((uint32_t)f.size()); return true; }
};

int main()
{
    for (uint32_t sv = 1; sv <= 4; sv++) for (uint32_t jv = 0; jv <= 1; jv++) for (bool newer : { true, false }) {
        Setup s; s.m.scanVersion = sv; s.m.joinVersion = jv; s.m.newEvents = newer;
        if (!s.go()) { printf("%s\n", s.m.last.c_str()); CHECK(!"starts"); }
        CHECK(s.m.vars["clmload"] == s.clm && s.m.vars["txcapload"] == s.cap && !strcmp(s.wifi.version, "wl0: version 23"));
        CHECK(!memcmp(s.wifi.address, kStation, 6) && s.m.vars["event_msgs"][26] == 1 && s.wifi.power());
        CHECK(!s.rings.frame() && s.wifi.state() == PDBCMWiFi::kIdle && !s.wifi.joined());

        for (int round = 0; round < 3; round++) {
            CHECK(s.wifi.scan(nullptr, 0)); s.poll();
            CHECK(!s.wifi.scanning() && s.wifi.networkCount() == 7 && s.m.events.size() == 8);
        }
        const PDWiFiNetwork *n = s.wifi.network(0);
        CHECK(n->rssi == -40 && n->channel == 6 && n->security == kPDSecurityWPA2 && n->pskOffered && n->rateCount == 2);
        CHECK(s.wifi.network(1)->chanspec == 0xd024 && s.wifi.network(2)->security == kPDSecurityOpen && !s.wifi.network(3)->pskOffered);
        CHECK(s.wifi.network(4)->tkipGroup && s.wifi.network(4)->security == kPDSecurityWPA2 && s.wifi.network(6)->security == kPDSecurityWEP);
        s.m.around.erase(s.m.around.begin() + 2);                       /* one goes away */
        CHECK(s.wifi.scan(nullptr, 0)); s.poll(); CHECK(s.wifi.networkCount() == 6);

        CHECK(s.join("home", 1) && s.wifi.state() == PDBCMWiFi::kRunning && s.wifi.joined()->channel == 6 && s.wifi.signal() == -50);
        for (int i = 0; i < 1500; i++) CHECK(s.send(s.frame(15 + i, (uint8_t)i)) && s.m.sent.back() == s.frame(15 + i, (uint8_t)i));
        CHECK(s.send(s.frame(1536, 1)));
        for (int i = 0; i < 3000; i++) { s.m.receive(s.frame(60 + i % 1400, (uint8_t)i), i % 3 * 8); if (i % 7 == 0) s.poll(1); }
        s.poll(); CHECK(gInput.size() == 3000 && gInput[2999] == s.frame(60 + 2999 % 1400, (uint8_t)2999) && s.m.packets.size() == 200);
        s.m.receive(s.frame(60, 1), 0, 2); s.poll(); CHECK(gInput.size() == 3000);
        CHECK(s.wifi.scan(nullptr, 0)); s.poll(); CHECK(s.wifi.networkCount() == 6 && s.wifi.joined());

        s.m.holdFrames = true;                                          /* all buffers under way */
        for (int i = 0; i < 256; i++) CHECK(s.send(s.frame(60, 1)));
        CHECK(!s.send(s.frame(60, 1)));
        s.m.holdFrames = false;
        s.m.event(16, 0, 0, 0); s.poll();                               /* link lost: they all come back */
        CHECK(s.wifi.state() == PDBCMWiFi::kIdle && !s.rings.frame() && !s.m.flow);
        CHECK(s.join("home", 2) && s.wifi.joined()->channel == 36 && s.m.flowsMade == 2 && s.send(s.frame(60, 1)));
        CHECK(s.join("home") && s.wifi.joined() && s.m.flowsMade == 3);  /* any, straight from another */
        CHECK(s.join("old", 5) && s.wifi.joined());
        CHECK(s.wifi.leave()); s.poll(); CHECK(s.wifi.state() == PDBCMWiFi::kIdle && !s.m.flow && !s.m.joined);
        CHECK(!s.join("new", 4) && s.m.last.find("WPA3") != std::string::npos && s.wifi.state() == PDBCMWiFi::kIdle);
        CHECK(!s.join("home", 1, false) && !s.join("wep", 7, false) && !s.join("wep", 7));
        s.m.around.push_back({ "cafe", 3, 0x100b, -70, 0 });
        CHECK(s.wifi.scan(nullptr, 0)); s.poll(); CHECK(s.join("cafe", 3, false) && s.wifi.joined());

        CHECK(s.wifi.setPower(false)); s.poll();
        CHECK(s.m.isDown && !s.wifi.scan(nullptr, 0) && !s.join("home", 1) && s.wifi.networkCount() == 0 && !s.wifi.joined());
        CHECK(s.wifi.setPower(true) && s.wifi.scan(nullptr, 0)); s.poll(); CHECK(s.join("home", 1) && s.wifi.joined());
        CHECK(s.m.events.size() == 8 && s.m.answers.size() == 8 && s.rings.droppedCount == 0);
    }
    { Setup s; CHECK(s.go()); s.m.wrongKey = true; CHECK(s.wifi.scan(nullptr, 0)); s.poll();
      CHECK(s.join("home", 1) && s.wifi.state() == PDBCMWiFi::kSearching && !s.m.flow); s.wifi.leave(); s.poll();
      s.m.wrongKey = false; CHECK(s.join("home", 1) && s.wifi.joined()); }
    { Setup s; CHECK(s.go()); s.m.noNetwork = true; CHECK(s.join("home") && s.wifi.state() == PDBCMWiFi::kSearching); }
    { Setup s; CHECK(s.go()); s.m.refuseFlow = true; CHECK(s.join("home") && s.wifi.state() == PDBCMWiFi::kAssociated && !s.wifi.joined()); }
    { Setup s; CHECK(s.go()); s.m.noScan = true; CHECK(!s.wifi.scan(nullptr, 0) && !s.wifi.scanning()); }
    { Setup s; CHECK(s.go()); s.m.silentScan = true; CHECK(s.wifi.scan(nullptr, 0)); s.poll(2000); CHECK(s.wifi.scanning()); s.poll(500); CHECK(!s.wifi.scanning()); }
    for (uint32_t version : { 109u, 112u, 116u, 130u }) for (uint32_t size : { 152u, 172u, 200u, 260u }) {   /* later ones are longer */
        Setup s; s.m.entryVersion = version; s.m.entrySize = size; CHECK(s.go() && s.wifi.scan(nullptr, 0)); s.poll();
        CHECK(s.wifi.networkCount() == 7 && s.wifi.network(0)->pskOffered && s.wifi.network(0)->channel == 6 && s.join("home", 1) && s.wifi.joined()); }
    for (int spoil = 1; spoil <= 3; spoil++) {
        Setup s; s.m.spoil = spoil; s.m.entryVersion = 116; CHECK(s.go() && s.wifi.scan(nullptr, 0)); s.poll();
        uint32_t hidden = 0;                                            /* they have no name to differ */
        for (const Network &n : s.m.around) hidden += n.name.empty();
        CHECK(!s.wifi.scanning() && s.wifi.networkCount() == (spoil == 3 ? hidden : 0)); }
    { Setup s; s.m.entryVersion = 108; CHECK(s.go() && s.wifi.scan(nullptr, 0)); s.poll(); CHECK(s.wifi.networkCount() == 0); }
    { Setup s; s.m.noCLM = true; CHECK(!s.go()); }
    { Setup s; s.fw.regulatory.length = 0; CHECK(!s.go()); }
    printf("all Wi-Fi network tests passed\n");
}
