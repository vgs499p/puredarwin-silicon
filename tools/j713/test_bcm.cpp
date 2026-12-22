// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDBCMChip against a model of the BCM4388. The model stops the test on a write to memory while
 * its CPU runs, on any bus access outside its cores and on DMA being enabled; when the CPU is let go
 * it walks the records under the settings, as the real chip has to, and starts only if they add up.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_bcm tools/j713/test_bcm.cpp \
 *       src/Kernel/Extensions/PDApplePCIe/PDBCMChip.cpp && /tmp/test_bcm [wififw.bin]
 */
#include "../../src/Kernel/Extensions/PDApplePCIe/PDBCMChip.h"

#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef std::vector<uint8_t> Bytes;

enum : uint32_t { CC = 0x18000000, GCI = 0x18010000, PCIE = 0x18003000, CPU = 0x18002000, MEM = 0x18004000,
    RADIO = 0x18001000, WRAP = 0x100000, EROM = 0x18109000, BASE = 0x200000 };

struct Model : PDAPCIeBus {
    std::vector<uint32_t> erom, mem;
    std::map<uint32_t, uint32_t> regs, cfg;
    PDWLANFirmware *fw = nullptr;
    const uint8_t *seed = nullptr;
    uint32_t window = 0, bank = 0, size = 0;
    bool cr4, started = false, wasReset = false;
    bool silent = false, badAddress = false, deadRAM = false, lost = false, stuckMemory = false, stuck = false;
    int resetting = 0;
    std::string last;

    void core(uint32_t id, uint32_t rev, uint32_t base, bool master, bool wide)
    {
        erom.push_back(0x4bf00001 | id << 8);
        erom.push_back(rev << 24 | (id == 0x840 ? 0 : master ? 1 << 14 : 1 << 19) | 1);
        if (master) erom.push_back(0x3);
        erom.push_back(base | (wide ? 0xd : 5));
        if (wide) erom.push_back(0);
        erom.push_back((base + 0x40000) | 0x35);        /* 256K, by a size word: to be ignored */
        erom.push_back(0x40000);
        if (id != 0x840) erom.push_back((base + WRAP) | (master ? 0xc5 : 0x85));
    }
    explicit Model(bool useCR4 = false) : cr4(useCR4)
    {
        core(0x800, 72, CC, false, false);
        core(0x812, 88, RADIO, true, false);
        core(cr4 ? 0x83e : 0x847, 6, CPU, true, true);
        core(0x83c, 73, PCIE, true, false);
        if (!cr4) core(0x849, 15, MEM, false, false);
        core(0x840, 20, GCI, false, false);
        erom.push_back(0xf);
        cfg[0] = 0x443414e4; cfg[4] = 0x00100002; cfg[0x10] = 0x82000004; cfg[0x18] = 0x81000004; cfg[0xbc] = 0x10120003;
        for (uint32_t c : { RADIO, CPU, MEM }) regs[c + WRAP + 0x408] = 1;
        size = 0x200000 + 0x10000;
        mem.assign(size / 4, 0x5a5a5a5a);
    }
    /* the chip's reset leaves the memory core in its own reset, where nothing answers for it */
    bool memoryOff() { return !cr4 && ((regs[MEM + WRAP + 0x800] & 1) || (regs[MEM + WRAP + 0x408] & 3) != 1); }
    bool halted() { return regs[CPU + WRAP + 0x408] & 0x20 || regs[CPU + WRAP + 0x800] & 1; }
    uint32_t get(uint32_t a) { CHECK(!(a & 3) && a >= BASE && a - BASE < size); return mem[(a - BASE) / 4]; }
    void put(uint32_t a, uint32_t v) { CHECK(!(a & 3) && a >= BASE && a - BASE < size); mem[(a - BASE) / 4] = v; }
    bool same(uint32_t a, const uint8_t *p, uint32_t n) { return !memcmp((uint8_t *)mem.data() + (a - BASE), p, n); }

    void run()
    {
        uint32_t top = BASE + size, at = top - fw->settings.length;
        CHECK(wasReset && (regs[RADIO + WRAP + 0x800] & 1));
        CHECK(same(BASE, fw->code.data, fw->code.length) && same(at, fw->settings.data, fw->settings.length));
        CHECK(get(at - 4) == 0xfeedc0de && get(at - 8) == 256 && same(at - 264, seed, 256));
        at -= 264;
        std::map<uint32_t, uint32_t> start, end;
        for (;;) {
            uint32_t type = get(at - 4), n = get(at - 8);
            CHECK((n >> 16) == ((n & 0xffff) ^ 0xffff));
            end[type] = at; at -= 8 + (n & 0xffff); start[type] = at;
            if (type == 0xfeed0e2d) { CHECK((n & 0xffff) == 0); break; }
        }
        CHECK(start.size() == 4 && same(start[0xfeedfe51], fw->signature.data, fw->signature.length));
        uint32_t map = start[0xfeedfe53], codeEnd = BASE + fw->code.length;
        for (uint32_t i = 0; i < 0x28; i += 4) CHECK(get(start[0xfeedfe54] + i) == 0);
        for (uint32_t i = 0; i < 11; i++) {
            uint32_t a = get(map + 8 * i), b = get(map + 8 * i + 4);
            if (i == 4) CHECK(a == start[0xfeedfe54] && b == end[0xfeedfe54]);
            else if (i == 5) CHECK(a == BASE && b == codeEnd);
            else if (i == 6) CHECK(a == start[0xfeedfe51] && b == end[0xfeedfe51]);
            else if (i == 7) CHECK(a >= codeEnd + 0x1000 && b == a + 0x10000 && b <= at);
            else CHECK(a == 0 && b == 0);
        }
        for (uint32_t a = (codeEnd + 3) & ~3u; a < at; a += 4) CHECK(get(a) == 0);
        started = true;
        if (silent) return;
        put(top - 4, badAddress ? 0x1234 : BASE + 0x1000);
        put(BASE + 0x1000, 0x80010007);
        put(BASE + 0x1000 + 20, BASE + 0x1100);
        put(BASE + 0x1108, BASE + 0x1200); put(BASE + 0x110c, 32); put(BASE + 0x1110, 5);
        memcpy((uint8_t *)mem.data() + 0x1200, "rld\nXsecond line\n\1\1\1\1first hello wo", 32);
    }
    uint32_t read32(Region r, uint32_t o) override
    {
        if (r == kConfig) {
            CHECK(o >> 12 == 0x100); o &= 0xfff;
            if (resetting > 0) { resetting--; return 0xffffffff; }
            if (lost) return 0xffffffff;
            return o == 0x80 ? window : cfg[o];
        }
        CHECK(!resetting && !lost);
        if (r == kChipRAM) return deadRAM || memoryOff() ? 0xffffffff : get(o);
        CHECK(r == kChip && o < 0x1000);
        uint32_t a = window | o;
        if (a == CC + 0xfc) return EROM;
        if (a >= EROM && a < EROM + 0x1000) { CHECK((a - EROM) / 4 < erom.size()); return erom[(a - EROM) / 4]; }
        if ((a & ~0xfffu) == MEM && memoryOff()) return 0xffffffff;
        if (cr4 && a == CPU + 4) return 0x21;                       /* 1 + 2 banks */
        if (cr4 && a == CPU + 0x44) return bank == 2 ? 0x200 | 0x3f : bank ? 0x7f : 0x7f;
        if (!cr4 && a == MEM) return 2u << 24 | 3u << 16;
        if (!cr4 && a == MEM + 0x40) { CHECK(bank >= 2 && bank < 5); return bank == 4 ? 7 : 0x7f; }
        known(a);
        return regs[a];
    }
    void known(uint32_t a)
    {
        uint32_t page = a & ~0xfffu;
        for (uint32_t c : { CC, RADIO, CPU, PCIE, MEM, GCI }) if (page == c || page == c + WRAP) return;
        printf("access to 0x%x\n", a); CHECK(!"known core");
    }
    void write32(Region r, uint32_t o, uint32_t v) override
    {
        if (r == kConfig) {
            CHECK(o >> 12 == 0x100); o &= 0xfff;
            if (o == 4) CHECK(!(v & 4));
            if (o == 0x80) { CHECK(!(v & 0xfff)); window = v; } else cfg[o] = v;
            return;
        }
        CHECK(!resetting && !lost);
        if (r == kChipRAM) { CHECK(halted() && wasReset && !memoryOff()); put(o, v); return; }
        CHECK(r == kChip && o < 0x1000);
        uint32_t a = window | o;
        known(a);
        if (a == (cr4 ? CPU + 0x40 : MEM + 0x10)) bank = v;
        if (a == CC + 0x80 && (v & 0xf) == 4) {
            CHECK((v >> 28) == 1 && halted() && !(cfg[0xbc] & 3));
            wasReset = true; resetting = 5; window = 0;
            regs[CPU + WRAP + 0x408] = 1; regs[CPU + WRAP + 0x800] = 0;
            regs[MEM + WRAP + 0x408] = 0; regs[MEM + WRAP + 0x800] = 1;
            if (stuckMemory) stuck = true;
        }
        bool before = halted();
        if (!(stuck && a == MEM + WRAP + 0x800)) regs[a] = v;
        if (wasReset && before && !halted()) run();
    }
    void delayUS(uint32_t) override {}
    bool chipPower(bool *) override { abort(); }
    void log(const char *what, uint32_t) override { last = what; }
};

static void put32(Bytes &b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> 8 * i)); }

/* what wififw.py writes, with made-up contents */
static Bytes sample()
{
    struct Part { const char *tag; Bytes data; } parts[] = {
        { "FW  ", Bytes(0x50003) }, { "SIG ", Bytes(203, 0x77) }, { "NVRM", {} }, { "CLM ", Bytes(20, 1) } };
    for (size_t i = 0; i < parts[0].data.size(); i++) parts[0].data[i] = (uint8_t)(i * 7 + (i >> 9));
    const char text[] = "boardrev=0x1100";
    parts[2].data.assign(text, text + sizeof(text)); put32(parts[2].data, 0xfffb0004);
    Bytes table, data, out;
    for (Part &p : parts) {
        uint32_t crc = ~0u;
        for (uint8_t c : p.data) { crc ^= c; for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0); }
        table.insert(table.end(), p.tag, p.tag + 4);
        put32(table, 16 + 64 + (uint32_t)data.size()); put32(table, (uint32_t)p.data.size()); put32(table, ~crc);
        data.insert(data.end(), p.data.begin(), p.data.end());
        while (data.size() % 16) data.push_back(0);
    }
    out.assign({ 'P', 'D', 'W', 'F' }); put32(out, 1); put32(out, 4); put32(out, 80 + (uint32_t)data.size());
    out.insert(out.end(), table.begin(), table.end()); out.insert(out.end(), data.begin(), data.end());
    return out;
}

static void all(Bytes file)
{
    PDWLANFirmware fw;
    uint8_t seed[kPDSeedLength];
    char text[64];
    CHECK(fw.parse(file.data(), (uint32_t)file.size()));
    printf("firmware %u, signature %u, settings %u bytes\n", fw.code.length, fw.signature.length, fw.settings.length);
    for (int i = 0; i < kPDSeedLength; i++) seed[i] = (uint8_t)(i * 31 + 5);
    auto go = [&](Model &m, PDBCMChip &c) { m.fw = &fw; m.seed = seed; return c.attach(&m) && c.boot(fw, seed); };

    for (bool cr4 : { false, true }) {
        Model m(cr4); PDBCMChip c;
        if (!go(m, c)) { printf("%s\n", m.last.c_str()); CHECK(!"boots"); }
        CHECK(m.started && c.ramBase == BASE && c.ramSize == m.size && (c.sharedFlags & 0xff) == 7);
        CHECK(m.cfg[0xbc] == 0x10120003 && m.regs[PCIE + 0xc34] == 0);
        CHECK(c.console(text, sizeof(text)) && strstr(text, "first hello world\n") == nullptr && strlen(text) > 10);
        CHECK(c.console(text, 6) == 5 && !strcmp(text, "rld\nX"));
    }
    { Model m; PDBCMChip c; m.silent = true; CHECK(!go(m, c) && m.started && c.console(text, 64) == 0); }
    { Model m; PDBCMChip c; m.badAddress = true; CHECK(!go(m, c) && c.sharedAddress == 0); }
    { Model m; PDBCMChip c; m.deadRAM = true; CHECK(!go(m, c) && !m.started); }
    { Model m; PDBCMChip c; m.stuckMemory = true; CHECK(!go(m, c) && !m.started && m.last == "a core stays in reset"); }
    { Model m; PDBCMChip c; m.erom.assign(0x400, 1); CHECK(!go(m, c)); }
    { Model m; PDBCMChip c; m.erom.assign(0x400, 0); CHECK(!go(m, c)); }
    { Model m; PDBCMChip c; m.erom.erase(m.erom.begin(), m.erom.begin() + 6); CHECK(!go(m, c)); }
    for (size_t at : { (size_t)4, (size_t)9, (size_t)12, (size_t)20, (size_t)24, (size_t)5000, file.size() - 17 }) {
        Bytes bad = file; bad[at] ^= 0x41;
        if (at == file.size() - 17) continue;       /* may be padding */
        CHECK(!fw.parse(bad.data(), (uint32_t)bad.size()));
    }
    for (uint32_t cut : { 0u, 15u, 40u, 5000u }) { Bytes bad(file.begin(), file.begin() + cut); CHECK(!fw.parse(bad.data(), cut)); }
}

int main(int argc, char **argv)
{
    all(sample());
    if (argc > 1) {
        Bytes file;
        FILE *f = fopen(argv[1], "rb");
        CHECK(f);
        for (int c; (c = fgetc(f)) != EOF;) file.push_back((uint8_t)c);
        fclose(f);
        all(file);
    }
    printf("all Wi-Fi chip tests passed\n");
}
