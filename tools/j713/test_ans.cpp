// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDAppleANS against a small model of the M4's SSD controller. Any register the driver has
 * no business writing, any command that could change the disk, and any DMA outside the memory the
 * driver was given stops the test.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_ans tools/j713/test_ans.cpp \
 *       src/Kernel/Extensions/PDAppleNVMe/PDAppleANS.cpp && /tmp/test_ans
 */
#include "../../src/Kernel/Extensions/PDAppleNVMe/PDAppleANS.h"

#include <deque>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <utility>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Model : ANSBus {
    struct Memory { uint64_t phys; uint32_t size; uint8_t *va; };
    std::vector<Memory> memory;
    std::map<uint32_t, uint32_t> pmgr { { 0x538, 0x100003ff }, { 0x540, 0x300 }, { 0x548, 0x300 } };
    std::map<uint32_t, uint32_t> sart, nvme;
    std::map<uint32_t, uint64_t> nvme64;
    std::deque<std::pair<uint8_t, uint64_t>> mail;
    uint32_t cpu = 0, idle = 1, resets = 0, reads = 0, longReads = 0;
    uint64_t next = 0x10000000000ULL, out0 = 0, blocks = 1000000;
    uint32_t head[2] = { 0, 0 }, phase[2] = { 1, 1 }, inFlight = 0;
    bool cqMade = false, sqMade = false, quiet = false;
    /* faults */
    bool noHello = false, neverReady = false, crashOnRead = false, loseRead = false, badStatus = false;
    bool neverStops = false;
    int stopIn = 3;
    uint8_t mdts = 0;
    /* blocks that hold real data; the rest read as a pattern */
    std::map<uint64_t, std::vector<uint8_t>> disk;
    uint64_t rootFirst = 1, rootLast = 0;       /* the only blocks a write may touch */
    uint32_t writes = 0, flushes = 0;
    std::string last;

    ~Model() { for (auto &m : memory) free(m.va); }

    uint8_t *dma(uint64_t phys, uint32_t size)
    {
        for (auto &m : memory) {
            if (phys >= m.phys && phys + size <= m.phys + m.size) return m.va + (phys - m.phys);
        }
        printf("FAILED: DMA to 0x%llx+0x%x, which the driver does not own\n", (unsigned long long)phys, size);
        exit(1);
    }
    bool on(void) { return ((pmgr[0x538] >> 4) & 15) == 15 && ((pmgr[0x548] >> 4) & 15) == 15; }

    void hello(void) { mail.push_back({ 0, (1ULL << 52) | 11 | (12 << 16) }); }

    uint32_t read32(Region r, uint32_t o) override
    {
        if (r == kPMGR) { CHECK(pmgr.count(o)); return pmgr[o]; }
        if (r == kIdle) { CHECK(o == 0); return idle; }
        CHECK(on());
        if (r == kSART) { CHECK(o < 0xc0); return sart[o]; }
        if (r == kCoproc) {
            if (o == 0x44) return cpu;
            if (o == 0x8110) return 1 << 17;
            if (o == 0x8114) return mail.empty() ? 1 << 17 : 0;
        }
        if (r == kNVMe) {
            if (o == 0x1300) return (cpu & 16) && mailDone ? 0xde71ce55 : 0;
            if (o == 0x1c) return ((nvme[0x14] & 1) && !neverReady ? 1 : 0) | (nvme[0x14] & (1 << 14) ? (neverStops || stopIn-- > 0 ? 1 << 2 : 2 << 2) : 0);
            if (o == 0x28120) return 0;
        }
        printf("FAILED: read of region %d offset 0x%x\n", r, o);
        exit(1);
    }
    bool mailDone = false;

    void write32(Region r, uint32_t o, uint32_t v) override
    {
        if (r == kPMGR) {
            CHECK(o == 0x538 || o == 0x540 || o == 0x548);
            CHECK((v & 0x300) == 0);
            if (o == 0x538 && (v & (1u << 31))) { CHECK(!(cpu & 16)); CHECK(!(idle & 1)); resets++; }
            pmgr[o] = (v & ~0xf0u) | ((v & 15) << 4);
            return;
        }
        if (r == kIdle) {
            CHECK(o == 0);
            idle = v;
            if (!(v & 1) && (pmgr[0x538] & 15) == 15) pmgr[0x538] |= 0xf0;
            return;
        }
        CHECK(on());
        if (r == kSART) {
            CHECK(o < 0xc0);
            CHECK((o & 0x3f) >= 8);     /* entries 0 and 1 belong to the firmware */
            sart[o] = v;
            return;
        }
        if (r == kCoproc) {
            CHECK(o == 0x44 && v == 16 && !(idle & 1) && !(pmgr[0x538] & 0x80000400));
            cpu = v;
            if (!noHello) hello();
            return;
        }
        switch (o) {
        case 0x24908: CHECK(v == 1); break;
        case 0x28100: CHECK(v == 63); break;
        case 0x24: CHECK(v == 0x10001); break;
        case 0x14: if (v & 1) CHECK(nvme64[0x28] && nvme64[0x30] && nvme64[0x28108] && nvme64[0x28110]); break;
        case 0x1210: CHECK(sqMade && v == (63 | (63 << 16))); break;
        case 0x2490c: CHECK(v == 0); command(0, v); break;
        case 0x24910: CHECK(v >= 2 && v < 64); command(1, v); break;
        case 0x28118: CHECK(inFlight == 1); inFlight = 0; break;
        case 0x1004: CHECK(v == head[0]); break;
        case 0x100c: CHECK(v == head[1]); break;
        default: printf("FAILED: write of NVMe register 0x%x\n", o); exit(1);
        }
        nvme[o] = v;
    }
    uint64_t read64(Region r, uint32_t o) override
    {
        if (r == kNVMe) { CHECK(o == 0); return 63 | (10ULL << 24); }
        CHECK(r == kCoproc && !mail.empty());
        if (o == 0x8830) return mail.front().second;
        CHECK(o == 0x8838);
        uint64_t ep = mail.front().first;
        mail.pop_front();
        return ep;
    }
    void write64(Region r, uint32_t o, uint64_t v) override
    {
        if (r == kNVMe) {
            CHECK(o == 0x28 || o == 0x30 || o == 0x28108 || o == 0x28110 || o == 0x1200 || o == 0x1208);
            if (o == 0x1200 || o == 0x1208) CHECK(sqMade && cqMade);
            nvme64[o] = v;
            return;
        }
        CHECK(r == kCoproc);
        if (o == 0x8800) { out0 = v; return; }
        CHECK(o == 0x8808);
        firmware((uint8_t)v, out0);
    }
    bool sartAllows(uint64_t phys, uint32_t size)
    {
        for (int i = 2; i < 16; i++) {
            if (sart[4 * i] == 0xff && ((uint64_t)sart[0x40 + 4 * i] << 12) == phys && (sart[0x80 + 4 * i] << 12) >= size) return true;
        }
        return false;
    }
    void firmware(uint8_t ep, uint64_t m)
    {
        uint32_t type = (m >> 52) & 0xff;
        if (ep == 0 && type == 2) {
            CHECK((m & 0xffffffff) == (12 | (12 << 16)));
            mail.push_back({ 0, (8ULL << 52) | 0x19f });
            mail.push_back({ 0, (8ULL << 52) | (1ULL << 51) | (1ULL << 32) | 1 });
        } else if (ep == 0 && type == 5) {
            uint8_t which = (m >> 32) & 0xff;
            CHECK((m & 0xff) == 2);
            if (which == 8) mail.push_back({ 8, (1ULL << 56) | (0x10000ULL << 36) });
            else if (which != 3) mail.push_back({ which, (1ULL << 52) | (8ULL << 44) });
            if (which == 8) mail.push_back({ 0, (7ULL << 52) | 0x20 });
        } else if (ep == 0 && type == 6) {
            CHECK((m & 0xffff) == 0x220);
            hello();
        } else if (ep == 0 && type == 0xb) {
            CHECK((m & 0xff) == 0x20);
            mail.push_back({ 0, (0xbULL << 52) | 0x20 });
            mailDone = true;
        } else if (ep == 8 && (m >> 56) == 1) {
            CHECK(sartAllows((m & 0xfffffffffULL) << 12, 0x10000) && ((m >> 36) & 0xfffff) == 0x10000);
        } else if (ep == 7) {
            CHECK(type == 5 && sartAllows(m & 0xfffffffffffULL, 0x8000));
        } else if (ep == 1 || (ep == 2 && type == 1) || (ep == 4 && type == 1)) {
            CHECK(type == 1 && sartAllows(m & 0xfffffffffffULL, 0x8000));
        }
    }
    void command(int queue, uint32_t tag)
    {
        uint8_t *sq = dma(nvme64[queue ? 0x1200 : 0x28] + tag * 64, 64);
        uint8_t *tcb = dma(nvme64[queue ? 0x28110 : 0x28108] + tag * 128, 128);
        uint8_t *cq = dma(nvme64[queue ? 0x1208 : 0x30] + head[queue] * 16, 16);
        uint32_t dw[16];
        uint64_t prp1, prp2, t1, t2;

        memcpy(dw, sq, 64); memcpy(&prp1, sq + 24, 8); memcpy(&prp2, sq + 32, 8);
        memcpy(&t1, tcb + 24, 8); memcpy(&t2, tcb + 32, 8);
        CHECK(inFlight == 0);
        inFlight = 1;
        CHECK((dw[0] >> 16) == tag && tcb[0] == 0 && tcb[2] == tag && t1 == prp1 && t2 == prp2);
        uint32_t op = dw[0] & 0xff, status = 0;
        if (queue == 0) {
            CHECK(op == 1 || op == 5 || op == 6 || op == 9);
            CHECK(tcb[1] == (op == 6 ? 1 : (op == 5 ? 2 : op == 1 ? 2 : 0)));
            if (op == 6) {
                uint8_t *p = dma(prp1, 4096);
                memset(p, 0, 4096);
                if (dw[10] == 1) {
                    memcpy(p + 24, "APPLE SSD AP0512Z                       ", 40);
                    memcpy(p + 64, "1234.56 ", 8);
                    p[77] = mdts;
                } else {
                    CHECK(dw[10] == 0 && dw[1] == 1);
                    memcpy(p, &blocks, 8);
                    p[128 + 2] = 12;
                }
            } else if (op == 5) { CHECK(dw[10] == (1 | (63 << 16)) && dw[11] == 3); cqMade = true; }
            else if (op == 1) { CHECK(cqMade && dw[10] == (1 | (63 << 16)) && dw[11] == 0x10001); sqMade = true; }
            else CHECK(dw[10] == 7 && dw[11] == 0);
        } else {
            CHECK((op == 2 || op == 1 || op == 0) && dw[1] == 1 && nvme[0x1210]);
            CHECK(tcb[1] == (op == 2 ? 1 : op == 1 ? 2 : 0));
            uint64_t lba = dw[10] | ((uint64_t)dw[11] << 32);
            uint32_t n = (dw[12] & 0xffff) + 1;
            uint16_t length; memcpy(&length, tcb + 4, 2);
            CHECK(length == n - 1 && lba + n <= blocks);
            if (op == 0) { CHECK(prp1 == 0 && prp2 == 0 && rootFirst <= rootLast); flushes++; n = 0; }
            if (op == 1) { CHECK(lba >= rootFirst && lba + n - 1 <= rootLast); writes++; }
            for (uint32_t i = 0; i < n; i++) {
                uint64_t page = i == 0 ? prp1 : prp2;
                if (n > 2 && i > 0) memcpy(&page, dma(prp2 + 8 * (i - 1), 8), 8);
                CHECK((page & 4095) == 0);
                uint8_t *p = dma(page, 4096);
                if (op == 1) { disk[lba + i].assign(p, p + 4096); continue; }
                if (disk.count(lba + i)) { memcpy(p, disk[lba + i].data(), 4096); continue; }
                for (int j = 0; j < 4096; j += 8) { uint64_t w = ((lba + i) << 16) | j; memcpy(p + j, &w, 8); }
            }
            if (op == 2) reads++;
            if (n > 2) longReads++;
            if (crashOnRead) { mail.push_back({ 1, (1ULL << 52) | 0xdead }); return; }
            if (loseRead) return;
            if (badStatus) status = 0x281;
        }
        memset(cq, 0, 16);
        cq[12] = (uint8_t)tag;
        uint16_t word = (uint16_t)((status << 1) | phase[queue]);
        memcpy(cq + 14, &word, 2);
        if (++head[queue] == (queue ? 64u : 2u)) { head[queue] = 0; phase[queue] ^= 1; }
    }
    bool allocate(ANSMemory *m, uint32_t size) override
    {
        uint32_t rounded = (size + 0x3fff) & ~0x3fffu;
        uint8_t *va = (uint8_t *)aligned_alloc(0x4000, rounded);
        memset(va, 0, rounded);
        m->va = va; m->phys = next; m->size = rounded;
        memory.push_back({ next, rounded, va });
        next += rounded + 0x4000;
        return true;
    }
    void barrier(void) override {}
    void delayUS(uint32_t) override {}
    void log(const char *text) override { last = text; if (!quiet) printf("  %s\n", text); }
};

static void firmwareEntries(Model &m) { m.sart[0] = 0xff; m.sart[4] = 0x11; }

static bool holds(PDAppleANS &a, uint64_t lba, uint32_t n)
{
    for (uint32_t i = 0; i < n * 4096; i += 8) {
        uint64_t w = *(const volatile uint64_t *)(a.data() + i);
        if (w != (((lba + i / 4096) << 16) | (i & 4095))) return false;
    }
    return true;
}

static const uint8_t kRoot[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
static const uint8_t kLinux[16] = { 0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4 };

static uint32_t crc(const uint8_t *p, size_t n)
{
    uint32_t c = ~0u;
    while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1; }
    return ~c;
}
template <typename T> static void set(std::vector<uint8_t> &b, size_t at, T v) { memcpy(&b[at], &v, sizeof(v)); }

static const uint8_t kEFI[16] = { 0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b };

struct Part {
    uint64_t first, last; bool linux; bool ext4; uint32_t fsBlocks; bool efi;
    Part(uint64_t f, uint64_t l, bool li, bool e, uint32_t n, bool ef = false)
        : first(f), last(l), linux(li), ext4(e), fsBlocks(n), efi(ef) {}
};

/* the user's layout: ISC, macOS, stub, ESP, then PureDarwin's root in the gap before Recovery */
static std::vector<Part> layout(void)
{
    return { { 6, 1000, false, false, 0 }, { 1001, 500000, false, false, 0 }, { 500001, 510000, false, false, 0 },
        { 510001, 520000, false, false, 0, true }, { 900000, 999000, false, false, 0 }, { 520001, 600000, true, true, 80000 } };
}

static void format(Model &m, const std::vector<Part> &parts)
{
    std::vector<uint8_t> table(16384), header(4096);
    for (size_t i = 0; i < parts.size(); i++) {
        if (parts[i].linux) memcpy(&table[i * 128], kLinux, 16); else if (parts[i].efi) memcpy(&table[i * 128], kEFI, 16); else table[i * 128] = 0x77;
        table[i * 128 + 16] = (uint8_t)(i + 1);
        set<uint64_t>(table, i * 128 + 32, parts[i].first);
        set<uint64_t>(table, i * 128 + 40, parts[i].last);
        if (parts[i].ext4) {
            std::vector<uint8_t> sb(4096);
            set<uint32_t>(sb, 1024 + 4, parts[i].fsBlocks);
            set<uint32_t>(sb, 1024 + 0x18, 2);
            set<uint16_t>(sb, 1024 + 0x38, 0xef53);
            memcpy(&sb[1024 + 0x68], kRoot, 16);
            m.disk[parts[i].first] = sb;
        }
    }
    memcpy(&header[0], "EFI PART", 8);
    set<uint32_t>(header, 8, 0x10000); set<uint32_t>(header, 12, 92); set<uint64_t>(header, 24, 1);
    set<uint64_t>(header, 40, 6); set<uint64_t>(header, 48, m.blocks - 6); set<uint64_t>(header, 72, 2);
    set<uint32_t>(header, 80, 128); set<uint32_t>(header, 84, 128);
    set<uint32_t>(header, 88, crc(&table[0], 16384));
    set<uint32_t>(header, 16, crc(&header[0], 92));
    m.disk[1] = header;
    for (int i = 0; i < 4; i++) m.disk[2 + i].assign(table.begin() + i * 4096, table.begin() + (i + 1) * 4096);
}

/* must stay read-only: the model stops the test if any write gets through */
static void refuses(const char *what, void (*damage)(Model &, std::vector<Part> &), void (*after)(Model &))
{
    Model m; firmwareEntries(m); m.quiet = true;
    std::vector<Part> parts = layout();
    PDAppleANS a;
    if (damage) damage(m, parts);
    format(m, parts);
    if (after) after(m);
    CHECK(a.start(&m));
    bool opened = a.allowWrites(kRoot);
    if (opened) { printf("FAILED: writes opened with %s\n", what); exit(1); }
    CHECK(!a.anyWritable() && !a.flush());
    for (uint64_t b = 0; b < m.blocks; b += 997) CHECK(!a.write(b, 1));
    CHECK(!a.write(520001, 1) && m.writes == 0 && !a.dead() && a.read(700000, 1));
}

static void stopping(void)
{
    for (int i = 0; i < 3; i++) {
        Model m; firmwareEntries(m); m.quiet = true; PDAppleANS a;
        format(m, layout());
        m.rootFirst = 520001; m.rootLast = 600000;
        CHECK(a.start(&m) && (i == 1 || a.allowWrites(kRoot)));
        m.neverStops = i == 2;
        CHECK(a.stop() == (i != 2) && m.flushes == (i != 1) && (m.nvme[0x14] & 0xc001) == 0x4001);
        CHECK(a.dead() && !a.read(1, 1) && !a.write(520001, 1) && !a.stop());
    }
    puts("stopping before the power goes: ok");
}

static void writing(void)
{
    Model m; firmwareEntries(m); m.quiet = true; PDAppleANS a;
    format(m, layout());
    CHECK(a.start(&m) && !a.write(520001, 1) && !a.flush());
    m.rootFirst = 520001; m.rootLast = 600000;
    CHECK(a.allowWrites(kRoot) && a.writeStart() == 520001 && a.writeBlocks() == 80000);
    srand(2);
    uint32_t good = 0;
    std::map<uint64_t, uint64_t> expect;
    for (int i = 0; i < 40000; i++) {
        uint32_t n = 1 + rand() % 32;
        uint64_t b;
        switch (i % 4) {
        case 0: b = (uint64_t)rand() % m.blocks; break;
        case 1: b = 520001 - 32 + rand() % 64; break;
        case 2: b = 600000 - 32 + rand() % 64; break;
        default: b = 520001 + rand() % 79000; break;
        }
        bool inside = b >= 520001 && b + n - 1 <= 600000;
        for (uint32_t k = 0; k < n; k++) {
            uint64_t v = ((uint64_t)i << 32) | k;
            for (int j = 0; j < 4096; j += 512) *(volatile uint64_t *)(a.buffer() + k * 4096 + j) = v + j;
            if (inside) expect[b + k] = v;
        }
        CHECK(a.write(b, n) == inside);
        good += inside;
        if (i % 50 == 0) CHECK(a.flush());
    }
    CHECK(good > 10000 && m.writes == good && m.flushes == 800);
    for (auto &e : expect) {
        CHECK(a.read(e.first, 1));
        for (int j = 0; j < 4096; j += 512) CHECK(*(const volatile uint64_t *)(a.data() + j) == e.second + j);
    }
    CHECK(!a.write(520001, 0) && !a.write(~0ULL, 2) && !a.write(520001, 33) && !a.write(520001, 0x10001));
    printf("40000 writes, %u inside the root partition and read back, the rest refused: ok\n", good);

    static const uint8_t other[16] = { 9 };
    CHECK(!a.allowWrites(other) && !a.anyWritable() && !a.write(520001, 1));

    typedef std::vector<Part> Parts;
    refuses("a damaged header", nullptr, [](Model &m) { m.disk[1][50] ^= 1; });
    refuses("a damaged table", nullptr, [](Model &m) { m.disk[2][5 * 128 + 33] ^= 1; });
    refuses("no partition table", nullptr, [](Model &m) { m.disk.erase(1); });
    refuses("root overlapping the ESP", [](Model &, Parts &p) { p[5].first = 520000; }, nullptr);
    refuses("root overlapping Recovery", [](Model &, Parts &p) { p[5].last = 900000; }, nullptr);
    refuses("root covering macOS", [](Model &, Parts &p) { p[5] = { 900, 600000, true, true, 80000 }; }, nullptr);
    refuses("a partition past the end", [](Model &m, Parts &p) { p[4].last = m.blocks; }, nullptr);
    refuses("two matching partitions", [](Model &, Parts &p) { p.push_back({ 600001, 700000, true, true, 80000 }); }, nullptr);
    refuses("a file system bigger than its partition", [](Model &, Parts &p) { p[5].fsBlocks = 80001; }, nullptr);
    refuses("root on a non-Linux partition", [](Model &, Parts &p) { p[5].linux = false; }, nullptr);
    refuses("no file system", [](Model &, Parts &p) { p[5].ext4 = false; }, nullptr);
    refuses("another file system's UUID", nullptr, [](Model &m) { m.disk[520001][1024 + 0x68] ^= 1; });
    puts("12 bad layouts, all left read-only: ok");
}

/* parses the table through readVisible() the way the kernel's partition scheme does */
static std::vector<int> seen(PDAppleANS &a)
{
    std::vector<int> out;
    CHECK(a.readVisible(1, 1));
    std::vector<uint8_t> h((const uint8_t *)a.data(), (const uint8_t *)a.data() + 4096);
    uint32_t self, tableCRC;
    memcpy(&self, &h[16], 4); memcpy(&tableCRC, &h[88], 4);
    set<uint32_t>(h, 16, 0);
    CHECK(crc(&h[0], 92) == self);
    CHECK(a.readVisible(2, 4));
    const uint8_t *t = (const uint8_t *)a.data();
    CHECK(crc(t, 16384) == tableCRC);
    for (int i = 0; i < 128; i++) {
        bool any = false;
        for (int b = 0; b < 16; b++) any = any || t[i * 128 + b];
        if (any) { CHECK(t[i * 128 + 16] == i + 1); out.push_back(i + 1); }
        else for (int b = 0; b < 128; b++) CHECK(t[i * 128 + b] == 0);
    }
    return out;
}

static void hiding(void)
{
    Model m; firmwareEntries(m); m.quiet = true; PDAppleANS a;
    std::vector<Part> parts = layout();
    format(m, parts);
    CHECK(a.start(&m));
    CHECK(seen(a) == (std::vector<int>{ 1, 2, 3, 4, 5, 6 }) && a.readVisible(700, 1));
    m.rootFirst = 520001; m.rootLast = 600000;
    CHECK(a.allowWrites(kRoot) && a.hideOthers() && a.hiddenCount() == 4);
    CHECK(seen(a) == (std::vector<int>{ 4, 6 }) && a.writeStart() == 520001 && a.anyWritable());
    /* one read across the whole table must be masked the same way as pieces of it */
    CHECK(a.readVisible(0, 6));
    std::vector<uint8_t> whole((const uint8_t *)a.data(), (const uint8_t *)a.data() + 6 * 4096);
    for (int b = 0; b < 6; b++) { CHECK(a.readVisible(b, 1) && !memcmp(&whole[b * 4096], (const uint8_t *)a.data(), 4096)); }
    srand(3);
    uint32_t shown = 0, before = m.reads;
    for (int i = 0; i < 40000; i++) {
        uint32_t n = 1 + rand() % 32;
        uint64_t edge[] = { 6, 1000, 500000, 510001, 520000, 520001, 600000, 900000, 999000, m.blocks - 1 };
        uint64_t b = i % 3 ? edge[rand() % 10] - 20 + rand() % 40 : (uint64_t)rand() % m.blocks;
        bool want = b < m.blocks && ((b < 6 && b + n <= 6) || (b >= 510001 && b + n - 1 <= 520000) ||
            (b >= 520001 && b + n - 1 <= 600000));
        CHECK(a.readVisible(b, n) == want && a.visible(b, n) == want);
        shown += want;
    }
    CHECK(shown > 5000 && m.reads - before == shown);
    CHECK(!a.visible(0, 0) && !a.visible(~0ULL, 2) && !a.visible(520001, ~0ULL) && !a.visible(0, ~0ULL));
    CHECK(a.write(520001, 1) && !a.write(510001, 1) && !a.write(700, 1));
    printf("%u visible reads, %u of Apple's blocks never read: ok\n", shown, 40000 - shown);

    void (*damage[])(Model &) = { [](Model &d) { d.disk[1][50] ^= 1; }, [](Model &d) { d.disk[3][5] ^= 1; },
        [](Model &d) { d.disk.erase(1); } };
    for (auto hurt : damage) {
        Model d; firmwareEntries(d); d.quiet = true; PDAppleANS c;
        format(d, parts); hurt(d);
        CHECK(c.start(&d) && !c.hideOthers());
        for (uint64_t b = 0; b < d.blocks; b += 991) CHECK(!c.visible(b, 1) && !c.readVisible(b, 1));
        CHECK(!c.visible(1, 1) && !c.visible(515000, 1));
    }
    puts("damaged tables show nothing at all: ok");
}

/* the user's real disk, from diskutil, with the root in the gap */
static void realDisk(void)
{
    Model m; firmwareEntries(m); m.quiet = true; m.blocks = 61279344; PDAppleANS a;
    auto part = [](uint64_t start, uint64_t size, bool l, bool e) {
        return Part(start / 4096, (start + size) / 4096 - 1, l, l, l ? (uint32_t)(size / 4096) : 0, e); };
    format(m, { part(24576, 524288000, false, false), part(524312576, 239643656192, false, false),
        part(240167968768, 2499805184, false, false), part(242667773952, 1073741824, false, true),
        part(245631508480, 5368664064, false, false), part(243741515776, 1755774976, true, false) });
    CHECK(a.start(&m) && a.blockCount() == 61279344 && a.allowWrites(kRoot) && a.hideOthers());
    CHECK(a.hiddenCount() == 4 && seen(a) == (std::vector<int>{ 4, 6 }));
    CHECK(!a.visible(24576 / 4096, 1) && !a.visible(524312576 / 4096, 1) && !a.visible(245631508480 / 4096, 1));
    puts("the real disk's layout: only the boot partition and the root are left: ok");
}

int main(void)
{
    writing();
    stopping();
    hiding();
    realDisk();
    {
        Model m; firmwareEntries(m); PDAppleANS a;
        CHECK(a.start(&m) && m.resets == 1 && !(m.idle & 1));
        CHECK(!strcmp(a.model(), "APPLE SSD AP0512Z") && !strcmp(a.firmware(), "1234.56"));
        CHECK(a.blockSize() == 4096 && a.blockCount() == 1000000 && a.maxTransfer() == 131072);
        m.quiet = true;
        srand(1);
        for (int i = 0; i < 20000; i++) {
            uint32_t n = 1 + rand() % 32;
            uint64_t lba = i % 100 == 0 ? m.blocks - n : (uint64_t)rand() % (m.blocks - 32);
            if (i % 7 == 0) m.mail.push_back({ 2, (5ULL << 52) | i });
            CHECK(a.read(lba, n) && holds(a, lba, n));
        }
        CHECK(m.reads == 20000 && m.longReads > 10000);
        CHECK(!a.read(0, 0) && !a.read(m.blocks, 1) && !a.read(m.blocks - 1, 2) && !a.read(~0ULL, 2) && !a.read(0, 33));
        CHECK(!a.read(0, 0x100001) && m.reads == 20000 && !a.dead());
        m.badStatus = true; CHECK(!a.read(5, 1) && !a.dead());
        m.badStatus = false; CHECK(a.read(5, 1) && holds(a, 5, 1));
        m.crashOnRead = true; CHECK(!a.read(5, 1) && a.dead());
        m.crashOnRead = false; uint32_t before = m.reads; CHECK(!a.read(5, 1) && m.reads == before);
        puts("cold start, 20000 reads, limits, errors, crash: ok");
    }
    {
        Model m; firmwareEntries(m); m.quiet = true; m.cpu = 16; PDAppleANS a;
        CHECK(a.start(&m) && m.resets == 0 && a.read(1, 2) && holds(a, 1, 2));
        m.loseRead = true; CHECK(!a.read(1, 1) && a.dead());
        Model g; firmwareEntries(g); g.quiet = true; g.cpu = 16; g.pmgr[0x538] = 0x1000230f; PDAppleANS c;
        CHECK(c.start(&g) && c.read(1, 2) && holds(c, 1, 2));
        puts("warm start, self-gated start, lost completion: ok");
    }
    {
        Model m; firmwareEntries(m); m.quiet = true; m.mdts = 3; PDAppleANS a;
        CHECK(a.start(&m) && a.maxTransfer() == 32768 && a.read(9, 8) && holds(a, 9, 8) && !a.read(9, 9));
        puts("small transfer limit: ok");
    }
    {
        Model m; firmwareEntries(m); m.quiet = true; m.noHello = true; PDAppleANS a;
        CHECK(!a.start(&m) && a.dead() && m.reads == 0);
        Model n; firmwareEntries(n); n.quiet = true; n.neverReady = true; PDAppleANS b;
        CHECK(!b.start(&n) && b.dead() && !b.read(1, 1));
        puts("silent firmware, controller never ready: ok");
    }
    return 0;
}
