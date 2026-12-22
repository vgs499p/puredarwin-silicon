// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDAPCIeDART and PDBCMRings against a model of the DART and of the running Wi-Fi firmware. The
 * model reaches the Mac's memory only by walking the DART's tables, and stops the test on anything
 * the real parts would refuse or read wrongly.
 *
 *   E=src/Kernel/Extensions/PDApplePCIe; c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_rings \
 *       tools/j713/test_rings.cpp $E/PDAPCIeDART.cpp $E/PDBCMRings.cpp $E/PDBCMChip.cpp && /tmp/test_rings
 */
#include "../../src/Kernel/Extensions/PDApplePCIe/PDAPCIeDART.h"
#define private public          /* the chip starts out with its firmware running */
#include "../../src/Kernel/Extensions/PDApplePCIe/PDBCMRings.h"
#undef private

#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum : uint32_t { BASE = 0x200000, SHARED = BASE + 0x1000, INFO = BASE + 0x2000, DESC = BASE + 0x3000, IDX = BASE + 0x4000,
    PCIE = 0x18003000, SUBMIT = 40, COMPLETE = 5 };
static const uint64_t PHYS = 0x10023450000ULL & ~0x3fffULL;
static const uint32_t PAGES = 2 + kPDRingsSize / 0x4000;

struct Model : PDAPCIeBus {
    std::vector<uint32_t> ram = std::vector<uint32_t>(0x10000);
    uint8_t *mac;
    std::map<uint32_t, uint32_t> dart, port;
    uint32_t window = 0, flags, root = 0x100002;    /* the root port refuses all without bit 2 */
    bool rootStuck = false;
    uint32_t naps = 0;
    uint32_t taken[2] = {}, given = 0, completes = 0, readyCount = 0;
    std::vector<uint32_t> events, answers, packets;
    bool locked = false, stuck = false, mute = false, stray = false;
    int fail = 0, extraEvents = 0, late = 0, commands = 0;
    std::string last;

    explicit Model(uint32_t f) : flags(f)
    {
        CHECK(!posix_memalign((void **)&mac, 0x4000, PAGES * 0x4000));
        memset(mac, 0, PAGES * 0x4000);
        put(SHARED, f); put(SHARED + 32, 200u << 16); put(SHARED + 48, INFO);
        put(INFO, DESC); put(INFO + 52, 38 | SUBMIT << 16); put(INFO + 56, COMPLETE);
        uint32_t at = IDX;
        for (uint32_t i = 0; i < 4; i++) { put(INFO + 4 + 4 * i, at); at += 4 * (i < 2 ? SUBMIT : COMPLETE); }
        port[0x3000] = 0;
    }
    ~Model() { free(mac); }
    uint32_t get(uint32_t a) { CHECK(!(a & 3) && a >= BASE && (a - BASE) / 4 < ram.size()); return ram[(a - BASE) / 4]; }
    void put(uint32_t a, uint32_t v) { CHECK(!(a & 3) && a >= BASE && (a - BASE) / 4 < ram.size()); ram[(a - BASE) / 4] = v; }

    /* pages are scattered: the Mac's page n is at PHYS + 3n pages */
    static uint64_t physOf(uint32_t page) { return PHYS + 3ULL * page * 0x4000; }
    uint8_t *page(uint64_t phys)
    {
        CHECK(phys >= PHYS && (phys - PHYS) % 0xc000 == 0 && (phys - PHYS) / 0xc000 < PAGES);
        return mac + (phys - PHYS) / 0xc000 * 0x4000;
    }
    uint8_t *dma(uint64_t address, uint32_t length)
    {
        CHECK(dart[0x1000] == 1 && (dart[0xc00] & 1) && port[0x3000] == 0x80000100 && root == 0x100006);
        CHECK(length != 0 && address >> 32 == 0);
        uint8_t *first = nullptr;
        for (uint64_t a = address & ~0x3fffULL; a < address + length; a += 0x4000) {
            uint32_t table = dart[0x1400];
            CHECK((table & 1) && (address >> 36) == 0);
            uint64_t e = ((uint64_t *)page((uint64_t)(table >> 2) << 14))[a >> 25 & 0x7ff];
            CHECK((e & 1) && !(e & ~0x3ffffffc01ULL));
            e = ((uint64_t *)page((e & 0x3ffffffc00ULL) << 4))[a >> 14 & 0x7ff];
            CHECK((e & 1) && !(e & 0xe) && (e >> 40 & 0xfff) == 0xfff && !(e >> 52));
            uint8_t *p = page((e & 0x3ffffffc00ULL) << 4);
            if (first) CHECK(p == first + (a - (address & ~0x3fffULL)));   /* the host sees one block */
            else first = p;
        }
        CHECK(first >= mac + 0x8000);                   /* never the tables themselves */
        return first + (address & 0x3fff);
    }
    uint64_t get64(uint32_t a) { return get(a) | (uint64_t)get(a + 4) << 32; }
    uint32_t size() { return flags & 0x10000 ? flags & 0x100000 ? 2 : 4 : 0; }
    uint32_t index(int kind, uint32_t slot, int set = -1)
    {
        if (!size()) {
            uint32_t a = get(INFO + 4 + 4 * kind) + 4 * slot;
            if (set >= 0) put(a, (uint32_t)set);
            return get(a);
        }
        uint8_t *p = dma(get64(INFO + 20 + 8 * kind) + slot * size(), size());
        if (set >= 0) memcpy(p, &set, size());
        uint32_t v = 0; memcpy(&v, p, size());
        return v;
    }
    uint8_t *item(uint32_t ring, uint32_t i)
    {
        uint32_t shape = get(DESC + 16 * ring + 4), n = shape & 0xffff, s = shape >> 16;
        static const uint32_t want[5][3] = { { 64, 40, 40 }, { 2048, 32, 32 }, { 64, 24, 24 }, { 1024, 16, 24 }, { 2048, 32, 40 } };
        CHECK(n == want[ring][0] && s == want[ring][(flags & 0xff) >= 7 ? 2 : 1] && i < n);
        dma(get64(DESC + 16 * ring + 8), n * s);
        return dma(get64(DESC + 16 * ring + 8) + i * s, s);
    }
    static uint32_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
    static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }
    void answer(uint8_t type, uint32_t id, uint32_t status, uint32_t length, uint32_t transaction, uint32_t cmd)
    {
        uint32_t w = index(2, 0);
        CHECK((w + 1) % 64 != index(3, 0));
        uint8_t *m = item(2, w);
        memset(m, 0xee, 24);
        m[0] = type; memcpy(m + 4, &id, 4);
        memcpy(m + 8, &status, 2); memcpy(m + 12, &length, 2); memcpy(m + 14, &transaction, 2); memcpy(m + 16, &cmd, 4);
        index(2, 0, (int)((w + 1) % 64));
    }
    std::map<uint32_t, uint64_t> where;
    void message(const uint8_t *m, uint32_t ring)
    {
        uint32_t id = u32(m + 4);
        CHECK(m[1] == (m[0] == 0x23 ? 0xff : 0) && m[2] == 0 && m[3] == 0);
        if (ring == 1) {
            CHECK(m[0] == 0x11 && u16(m + 10) == 2048 && u16(m + 8) == 0 && u32(m + 28) == 0);
            memset(dma(u32(m + 24), 2048), 0xab, 2048);
            packets.push_back(id);
        } else if (m[0] == 0x23) {
            CHECK(id == 0 && u32(m + 8) == 2);
            naps++;
        } else if (m[0] == 0xd || m[0] == 0xb) {
            CHECK(u16(m + 8) == 8192 && u32(m + 20) == 0);
            memset(dma(u32(m + 16), 8192), 0xcd, 8192);
            where[id] = u32(m + 16);
            std::vector<uint32_t> &v = m[0] == 0xd ? events : answers;
            for (uint32_t have : v) CHECK(have != id);
            v.push_back(id);
            CHECK(v.size() <= 8);
        } else {
            CHECK(m[0] == 9 && id == 0xfffe && u32(m + 28) == 0 && readyCount == ((flags >> 28) & 1));
            commands++;
            answer(0xa, id, 0, 0, 0, 0);          /* the real one sends a receipt for each */
            uint32_t cmd = u32(m + 8), tr = u16(m + 12), len = u16(m + 14);
            const char *name = (const char *)dma(u32(m + 24), len);
            CHECK(cmd == 262 && len == u16(m + 16) && len <= 1500 && memchr(name, 0, len));
            for (; extraEvents > 0; extraEvents--) {
                CHECK(!events.empty());
                uint32_t e = events.front(); events.erase(events.begin());
                answer(0xe, e, 0, 100, 0, 0);
            }
            if (mute) return;
            uint32_t a = answers.front(); answers.erase(answers.begin());
            uint8_t *out = dma(where[a], 8192);
            std::string text;
            if (!strcmp(name, "ver")) text = "wl0: 23.10 (test)\n";
            else if (!strcmp(name, "cur_etheraddr")) text = std::string("\x02\x11\x22\x33\x44\x55", 6);
            else fail = -23;
            memcpy(out, text.data(), text.size());
            answer(0xc, a, (uint32_t)fail & 0xffff, (uint32_t)text.size(), tr, cmd);
        }
    }
    void service()
    {
        CHECK(get(SHARED + 52) == 8 && get(SHARED + 64) == 1024 && get(SHARED + 112) == 0);
        dma(get64(SHARED + 56), 8); dma(get64(SHARED + 68), 1024);
        CHECK(get(SHARED + 84) == ((flags & 0xff) | 0x1000 | (flags >> 28 & 1) << 10 | (flags >> 31) << 16));
        for (uint32_t ring : { 1u, 0u }) {
            uint32_t w = index(0, ring), n = ring ? 2048 : 64;
            CHECK(w < n);
            while (taken[ring] != w) {
                uint8_t copy[40];
                memcpy(copy, item(ring, taken[ring]), ring ? 32 : 40);
                taken[ring] = (taken[ring] + 1) % n;
                index(1, ring, (int)taken[ring]);
                message(copy, ring);
            }
        }
    }
    uint32_t read32(Region r, uint32_t o) override
    {
        if (r == kConfig) return o == 0x100080 ? window : o == 4 ? root : 0;
        if (r == kChipRAM) return get(o);
        if (r == kDART) {
            if (o == 0x80) return stuck ? 1u << 31 : 0;
            if (o == 0x200) return locked;
            return dart[o];
        }
        if (r == kPort) { CHECK(o == 0x3000); return port[o]; }
        CHECK(!"read"); return 0;
    }
    void write32(Region r, uint32_t o, uint32_t v) override
    {
        if (r == kConfig && o == 4) {
            CHECK((v >> 16) == 0 && port[0x3000] == 0x80000100 && dart[0x1000] == 1);     /* the way opens last */
            if (!rootStuck) root = 0x100000 | v;
            return;
        }
        if (r == kConfig) { CHECK(o == 0x100080); window = v; return; }
        if (r == kChipRAM) { put(o, v); return; }
        if (r == kDART) {
            CHECK(!locked && (o == 0x80 || o == 0x100 || o == 0xc00 || o == 0x1000 || o == 0x1400));
            if (o == 0x1000 && v) CHECK(v == 1 && dart[0x80] == 0x100 && (dart[0x1400] & 1));
            if (o == 0x100) dart[o] &= ~v; else dart[o] = v;
            return;
        }
        if (r == kPort) { CHECK(o == 0x3000); port[o] = v; return; }
        CHECK(r == kChip && window == PCIE && v == 1);
        uint32_t db = flags >> 31 ? 0xa20 : 0x140;
        CHECK(o == db || o == db + 4);
        if (o == db + 4) { CHECK(flags >> 28 & 1); readyCount++; }
        service();
    }
    void delayUS(uint32_t) override {}
    bool chipPower(bool *) override { abort(); }
    void log(const char *what, uint32_t) override { last = what; }
};

struct Setup {
    Model m;
    PDBCMChip chip;
    PDAPCIeDART dart;
    PDBCMRings rings;

    explicit Setup(uint32_t flags) : m(flags)
    {
        memset((void *)&chip, 0, sizeof(chip));
        chip.fBus = &m; chip.fWindow = 1;
        chip.fCores[chip.fCoreCount++] = { 0x83c, 73, PCIE, 0 };
        chip.ramBase = BASE; chip.ramSize = (uint32_t)m.ram.size() * 4; chip.sharedAddress = SHARED;
        dart.init(&m, (uint64_t *)m.mac, Model::physOf(0), (uint64_t *)(m.mac + 0x4000), Model::physOf(1));
        for (uint32_t i = 2; i < PAGES; i++) CHECK(dart.map(kPDRingsAddress + (i - 2) * 0x4000, Model::physOf(i)));
    }
    bool go() { return dart.enable() && rings.start(&m, &chip, m.mac + 0x8000, nullptr); }
};

int main()
{
    char text[64];
    uint8_t mac[6];
    for (uint32_t flags : { 0x78010007u /* the J713's */, 0x90110007u, 0x10010007u, 0x80000006u, 0x00000007u, 0x10110006u }) {
        Setup s(flags);
        if (!s.go()) { printf("%s\n", s.m.last.c_str()); CHECK(!"starts"); }
        CHECK(s.m.packets.size() == 200 && s.m.events.size() == 8 && s.m.answers.size() == 8);
        CHECK(s.rings.getVariable("cur_etheraddr", mac, 6) == 6 && mac[0] == 2 && mac[5] == 0x55);
        for (int i = 0; i < 300; i++) {         /* round every ring several times */
            s.m.extraEvents = i % 9;
            CHECK(s.rings.getVariable("ver", text, sizeof(text)) == 18 && !memcmp(text, "wl0: 23.10", 10));
        }
        uint32_t sent = 0; for (int i = 0; i < 300; i++) sent += i % 9;
        CHECK(s.rings.eventCount == sent && s.m.last.empty());        /* and nothing to complain about */
        CHECK(s.m.events.size() == 8 && s.m.answers.size() == 8);
        for (uint32_t note : { 2u, 4u, 0x10000000u }) {         /* sleep, awake again, crashed */
            s.m.answer(0x24, 0, 0, note & 0xffff, note >> 16, 0);
            s.rings.poll();
        }
        CHECK(s.m.naps == 1 && s.m.last == "the firmware has stopped, note");
        CHECK(s.rings.getVariable("nonsense", text, sizeof(text)) == -23 && s.m.answers.size() == 8);
        s.m.fail = 0;
        CHECK(s.rings.command(262, text, 1, text, 1501) == -1000);
        /* silence, then the late answer must not be taken for the next one's */
        s.m.mute = true;
        CHECK(s.rings.getVariable("ver", text, sizeof(text)) == -1001);
        s.m.mute = false;
        uint32_t a = s.m.answers.front(); s.m.answers.erase(s.m.answers.begin());
        s.m.answer(0xc, a, 0, 3, s.rings.fTransaction, 262);
        CHECK(s.rings.getVariable("ver", text, sizeof(text)) == 18 && s.m.answers.size() == 8);
    }
    for (uint32_t flags : { 0x90110005u, 0x90110008u }) { Setup s(flags); CHECK(!s.go()); }
    { Setup s(0x90110007); s.m.locked = true; CHECK(!s.go()); }
    { Setup s(0x90110007); s.m.rootStuck = true; CHECK(!s.go()); }
    { Setup s(0x90110007); s.m.stuck = true; CHECK(!s.go() && s.m.dart[0x1000] == 0); }
    { Setup s(0x90110007); s.m.put(SHARED + 48, 0x1234); CHECK(!s.go()); }
    { Setup s(0x90110007); s.m.put(INFO, 0); CHECK(!s.go()); }
    { Setup s(0x00000007); s.m.put(INFO + 8, 0x10); CHECK(!s.go()); }
    { Setup s(0x90110007); CHECK(!s.dart.map(kPDRingsAddress + 0x2000000, Model::physOf(2)) && !s.dart.map(kPDRingsAddress, 0x2000)); }
    { Setup s(0x90110007); uint32_t e; uint64_t a; CHECK(s.go() && !s.dart.fault(&e, &a));
      s.m.dart[0x100] = 0x80000004; s.m.dart[0x170] = 0x5000; s.m.dart[0x174] = 1;
      CHECK(s.dart.fault(&e, &a) && a == 0x100005000ULL && !s.dart.fault(&e, &a)); }
    printf("all Wi-Fi ring tests passed\n");
}
