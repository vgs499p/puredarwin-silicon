// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleAGX's address spaces, walked the way the GPU would:
 *
 *   c++ -std=c++14 -g -Wall -fsanitize=address,undefined -Isrc/Kernel/Extensions/PDAppleAGX \
 *     -o /tmp/test_agxspace tools/j713/test_agxspace.cpp src/Kernel/Extensions/PDAppleAGX/PDAGXSpace.cpp
 */
#include "PDAGXSpace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const uint64_t kTTB = 0x10100000000, kPT = 0x10100004000, kL2T = 0x10100024000, kHand = 0x10100028000, kFW = 0x10101000000;
static const uint64_t kNew = 0x10200000000, kHigh = 0xfffffc2000000000;

struct Model : AGXBus, AGXMemory {
    AGXHandoff h = {};
    std::map<uint64_t, std::vector<uint64_t>> ram;      /* by page */
    std::set<uint64_t> clean;                           /* pages whose content the GPU is sure to see */
    std::map<uint64_t, uint64_t> late;                  /* writes with no barrier yet */
    uint32_t given = 0, limit = 2000;
    int installs = 0;
    std::string text;

    Model()
    {
        uint64_t r[5][2] = { { kTTB, 0x4000 }, { kPT, 0x20000 }, { kL2T, 0x4000 }, { kHand, 0x4000 }, { kFW, 0x400000 } };
        for (int i = 0; i < 5; i++) {
            h.regions[i].base = r[i][0]; h.regions[i].size = r[i][1];
            for (uint64_t p = 0; p < r[i][1]; p += 0x4000) ram[r[i][0] + p].resize(2048);
        }
        ram[kPT][0] = (kPT + 0x4000) | 3;                       /* the firmware itself */
        ram[kPT][2] = kL2T | 3;                                 /* what it shares with us: 0xfffffc20... */
        ram[kPT][5] = 0x10180000000 | 3;                        /* a table that is not ours */
        ram[kPT + 0x4000][0] = (kPT + 0x8000) | 3;
        for (int i = 0; i < 5; i++) ram[kPT + 0x8000][i] = (kFW + i * 0x4000) | 0x443;
        for (auto &p : ram) clean.insert(p.first);
    }
    uint64_t &at(uint64_t a) { CHECK((a & 7) == 0 && ram.count(a & ~0x3fffull)); return ram[a & ~0x3fffull][(a & 0x3fff) / 8]; }
    uint64_t read64(uint64_t a) override { return at(a); }
    void write64(uint64_t a, uint64_t v) override
    {
        /* an entry that points to a page of ours must come after that page's content */
        if ((v & 3) == 3 && ram.count(v & 0x3ffffffc000)) CHECK(clean.count(v & 0x3ffffffc000));
        if (a < kTTB + 0x4000 && a >= kTTB) installs++;
        at(a) = v; late[a] = v;
    }
    void barrier(void) override { late.clear(); for (auto &p : ram) clean.insert(p.first); }
    void publish(void) override { barrier(); }
    std::vector<uint64_t> freed;
    /* a page the GPU can still reach must not be given to anyone else */
    void reachable(uint64_t t, int level, uint64_t p) { CHECK(t != p); if (level < 3) for (uint64_t e : ram[t]) if ((e & 3) == 3 && ram.count(e & 0x3ffffffc000)) reachable(e & 0x3ffffffc000, level + 1, p); }
    void freePage(uint64_t p) override
    {
        CHECK(p >= kNew && ram.count(p) && late.empty());
        for (int c = 4; c < 64; c++) if (uint64_t e = at(kTTB + c * 16)) reachable(e & 0x3ffffffc000, 0, p);
        ram.erase(p); clean.erase(p); freed.push_back(p); given--;
    }
    bool newPage(uint64_t *a) override
    {
        if (given == limit) return false;
        given++;
        if (!freed.empty()) { *a = freed.back(); freed.pop_back(); } else *a = kNew + 0x4000ull * next++;
        ram[*a].assign(2048, 0);
        return true;
    }
    uint32_t next = 0;
    bool reaches(uint64_t p) override { return ram.count(p) != 0; }

    /* the GPU's own walk; 0 when it would fault */
    uint64_t walk(uint64_t root, uint64_t va)
    {
        uint64_t t = root;
        va &= (1ull << 42) - 1;
        uint32_t index[3] = { (uint32_t)(va >> 36), (uint32_t)(va >> 25) & 2047, (uint32_t)(va >> 14) & 2047 };
        for (int l = 0; l < 2; l++) { uint64_t e = at(t + index[l] * 8); if ((e & 3) != 3) return 0; t = e & 0x3ffffffc000; }
        return at(t + index[2] * 8);
    }
    uint64_t context(int n, uint64_t va)
    {
        uint64_t e = at(kTTB + n * 16 + (va >> 63) * 8);
        CHECK((e & 1) && e >> 48 == (uint64_t)n);
        return walk(e & 0x3ffffffc000, va);
    }
    uint32_t read32(Region, uint32_t) override { CHECK(!"register"); }
    void write32(Region, uint32_t, uint32_t) override { CHECK(!"register"); }
    uint64_t read64(Region, uint32_t) override { CHECK(!"register"); }
    void write64(Region, uint32_t, uint64_t) override { CHECK(!"register"); }
    void delayUS(uint32_t) override {}
    void log(const char *t) override { text += t; text += "\n"; }
};

typedef PDAGXSpace S;

int main(void)
{
    {
        Model m; S s; uint64_t p;
        CHECK(s.open(&m, &m, &m.h));
        std::vector<uint64_t> before = m.ram[kPT + 0x8000];

        CHECK(s.back(S::kFirmware, kHigh + 0x30000, 0xc4000, S::kShared) && s.pages() == 0x31);
        CHECK((m.walk(kPT, kHigh + 0x30000) & ~0x3ffffffc000ull) == 0x00c000000000044b);
        CHECK(s.map(S::kFirmware, kHigh + 0x180200000, 0x380280000, 0x8000, S::kDeviceReadOnly));
        CHECK(m.walk(kPT, kHigh + 0x180204000) == 0x0080000380284447);
        CHECK(s.map(S::kFirmware, kHigh + 0x180210000, 0x300000000, 0x4000, S::kDevice));
        CHECK(m.walk(kPT, kHigh + 0x180210000) == 0x00c0000300000447);
        CHECK(s.back(S::kFirmware, kHigh + 0x1fe0000, 0x40000, S::kPrivate));       /* across a table's end */
        for (int i = 0; i < 16; i++) CHECK((m.walk(kPT, kHigh + 0x1fe0000 + i * 0x4000) & ~0x3ffffffc000ull) == 0x00c0000000000443);
        CHECK(s.back(S::kFirmware, kHigh + 0x100000, 0x4000, S::kSharedReadOnly));
        CHECK((m.walk(kPT, kHigh + 0x100000) & ~0x3ffffffc000ull) == 0x008000000000044b);
        CHECK(s.back(S::kContext0, 0x7000000000, 0x8c000, S::kGPUReadOnly));
        CHECK(s.alias(S::kContext0, 0x7000278000, kHigh + 0x30000, 0x8000, S::kGPU));
        CHECK(s.install(S::kContext0) && s.install(S::kContext1) && m.installs == 8 && !s.install(S::kFirmware));
        CHECK((m.context(0, 0x7000000000) & ~0x3ffffffc000ull) == 0x0080000000000c8b);
        CHECK((m.context(0, 0x7000278000) ^ m.walk(kPT, kHigh + 0x30000)) == (0x00c0000000000c8bull ^ 0x00c000000000044bull));
        CHECK(m.context(0, kHigh + 0x30000) == m.walk(kPT, kHigh + 0x30000));       /* it sees the firmware's */
        CHECK(m.context(1, kHigh + 0x30000) == 0 && m.context(1, 0x7000000000) == 0);
        CHECK(s.translate(S::kFirmware, kHigh + 0x34567, &p) && (p & 0x3fff) == 0x567 && !s.translate(S::kFirmware, kHigh, &p));
        CHECK(m.ram[kPT + 0x8000] == before && m.late.empty());     /* the firmware's own pages: untouched */

        /* refusals */
        CHECK(!s.back(S::kFirmware, kHigh + 0x30000, 0x4000, S::kShared) && !s.map(S::kFirmware, 0xfffffc0000000000, 0x300000000, 0x4000, S::kDevice));
        CHECK(!s.back(S::kFirmware, 0xfffffc5000000000, 0x4000, S::kShared) && m.text.find("not ours to follow") != std::string::npos);
        CHECK(!s.back(S::kFirmware, 0x7000000000, 0x4000, S::kShared) && !s.back(S::kContext0, kHigh, 0x4000, S::kGPU));
        CHECK(!s.back(S::kFirmware, kHigh + 0x800000, 0x4000, S::kGPU) && !s.back(S::kContext0, 0x100000000, 0x4000, S::kPrivate));
        CHECK(!s.back(S::kFirmware, kHigh + 0x801000, 0x4000, S::kShared) && !s.back(S::kFirmware, kHigh + 0x800000, 0x1000, S::kShared));
        CHECK(!s.back(S::kFirmware, kHigh + 0x800000, 0, S::kShared) && !s.back(S::kFirmware, kHigh + 0x800000, 0x4000, S::kDevice));
        CHECK(!s.back(S::kFirmware, 0xffffffffffffc000, 0x8000, S::kShared) && !s.back(S::kContext0, (1ull << 42) - 0x4000, 0x8000, S::kGPU));
        CHECK(!s.map(S::kFirmware, kHigh + 0x800000, (1ull << 42) - 0x4000, 0x8000, S::kDevice));
        CHECK(!s.alias(S::kContext0, 0x7100000000, kHigh + 0x800000, 0x4000, S::kGPU) && !s.alias(S::kFirmware, kHigh, kHigh + 0x30000, 0x4000, S::kShared));
        CHECK(s.back(S::kFirmware, 0xffffffffffffc000, 0x4000, S::kShared) && s.back(S::kContext0, (1ull << 42) - 0x4000, 0x4000, S::kGPU));
        char c;
        CHECK(!s.write(S::kFirmware, kHigh + 0x180210000, "x", 1) && !s.read(S::kFirmware, kHigh + 0x180210000, &c, 1));    /* registers */
    }
    puts("maps, attributes, contexts, refusals: ok");
    {   /* programs: they come, get memory, and go without leaving anything behind */
        Model m; S s;
        const S::Space a = S::kProgram0, b = (S::Space)(S::kSpaces - 1);
        CHECK(s.open(&m, &m, &m.h) && !s.install(a) && !s.release(S::kContext0) && !s.back((S::Space)3, 0x4000, 0x4000, S::kGPU));
        CHECK(!s.back(S::kSpaces, 0x4000, 0x4000, S::kGPU));
        uint32_t given = m.given, tables = s.tables(), pages = s.pages();
        for (int round = 0; round < 3; round++) {
            CHECK(s.back(a, 0x5001e00000, 0x400000, S::kGPU) && s.back(b, 0x5000000000, 0x4000, S::kGPU));
            CHECK(s.map(a, 0x4000, 0x900000000, 0x8000, S::kGPUReadOnly) && s.install(a) && s.install(b));
            CHECK((m.context(4, 0x50021fc000) & ~0x3ffffffc000ull) == 0x00c0000000000c8b && m.context(4, 0x8000) == 0x0080000900004c8b);
            CHECK(m.context(63, 0x5000000000) && !m.context(63, 0x4000) && !m.context(4, kHigh) && m.context(4, 0x5001e00000) != m.context(63, 0x5000000000));
            CHECK(!s.unmap(a, 0x50021fc000, 0x8000, true) && m.context(4, 0x50021fc000));       /* all or nothing */
            CHECK(!s.unmap(a, 0x5001e00000, 0, true) && !s.unmap(a, 0x5001e00000, 0x1000, true));
            CHECK(s.unmap(a, 0x5001e04000, 0x4000, true) && m.context(4, 0x5001e00000) && !m.context(4, 0x5001e04000) && m.context(4, 0x5001e08000));
            CHECK(s.back(a, 0x5001e04000, 0x4000, S::kGPU) && s.unmap(a, 0x5001e00000, 0x400000, true));
            CHECK(s.unmap(a, 0x4000, 0x8000, true) && s.unmap(b, 0x5000000000, 0x4000, true) && s.release(a) && s.release(b));
            CHECK(m.at(kTTB + 64) == 0 && m.at(kTTB + 63 * 16 + 8) == 0);
            CHECK(m.given == given && s.tables() == tables && s.pages() == pages);
        }
    }
    puts("programs' contexts, and giving memory back: ok");
    {
        Model m; S s;
        CHECK(s.open(&m, &m, &m.h) && s.back(S::kFirmware, kHigh, 0x40000, S::kShared));
        std::vector<uint8_t> want(0x40000), got(0x40000);
        srand(9);
        for (int n = 0; n < 400; n++) {
            uint32_t from = rand() % 0x40000, len = rand() % (n & 1 ? 40 : 40000);
            if (len > 0x40000 - from) len = 0x40000 - from;
            std::vector<uint8_t> d(len + 1);
            for (auto &b : d) b = (uint8_t)rand();
            CHECK(s.write(S::kFirmware, kHigh + from, d.data(), len));
            memcpy(want.data() + from, d.data(), len);
        }
        CHECK(s.read(S::kFirmware, kHigh, got.data(), 0x40000) && got == want);
        uint8_t b[16];
        CHECK(!s.write(S::kFirmware, kHigh + 0x3fff8, b, 16) && !s.read(S::kFirmware, kHigh + 0x3fff8, b, 16));
    }
    puts("400 writes of any size and alignment: ok");
    { Model m; S s; CHECK(s.open(&m, &m, &m.h) && s.check()); printf("  %s", m.text.c_str()); CHECK(!s.check()); }
    for (uint32_t limit = 0; limit < 80; limit++) {     /* out of memory anywhere: refused, nothing half built */
        Model m; S s;
        m.limit = limit;
        bool ok = s.open(&m, &m, &m.h) && s.check();
        CHECK(ok == (limit >= 3 + 3 + 64) && (ok || !m.text.empty()));
    }
    puts("self-check, and running out of memory at every step: ok\nall GPU address space tests passed");
}
