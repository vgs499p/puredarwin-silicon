// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleAGX's firmware start against a model of the GPU's processor:
 *
 *   c++ -std=c++14 -g -Wall -fsanitize=address,undefined -Isrc/Kernel/Extensions/PDAppleAGX \
 *     -o /tmp/test_agxfw tools/j713/test_agxfw.cpp src/Kernel/Extensions/PDAppleAGX/PDAGXFirmware.cpp
 */
#include "PDAGXFirmware.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const uint64_t kTTB = 0x10100000000, kPT = 0x10100004000, kL2T = 0x10100024000, kHand = 0x10100028000, kFW = 0x10101000000;

struct Model : AGXBus, AGXMemory {
    AGXHandoff h = {};
    std::map<uint64_t, uint64_t> ram;
    std::deque<std::pair<uint8_t, uint64_t>> out;
    uint32_t control = 0, power0 = 0, power1 = 0, gate = 0, version = 12, applications = 3;
    uint64_t pending = 0;
    bool published = false, mute = false, noAck = false, badBuffer = false, crash = false, connect = false, badTable = false, stuck = false, power = false;
    int hello = 0, started = 0, app = 0, echoes = 0, writes = 0;
    std::string text;

    Model()
    {
        uint64_t r[5][2] = { { kTTB, 0x4000 }, { kPT, 0x20000 }, { kL2T, 0x4000 }, { kHand, 0x4000 }, { kFW, 0x400000 } };
        for (int i = 0; i < 5; i++) { h.regions[i].base = r[i][0]; h.regions[i].size = r[i][1]; }
        h.compat[0] = 26; h.compat[1] = 6; h.compat[2] = 2;
        ram[kPT] = (kPT + 0x4000) | 3;              /* level 0 -> 1 -> 2 -> pages */
        ram[kPT + 16] = kL2T | 3;                   /* the shared level 1 */
        ram[kPT + 0x4000] = (kPT + 0x8000) | 3;
        ram[kPT + 0x4008] = 0x10180000000 | 3;      /* a table elsewhere: left alone */
        for (int i = 0; i < 5; i++) ram[kPT + 0x8000 + i * 8] = (kFW + i * 0x4000) | 0x443;
        for (int i = 0; i < 128; i++) ram[kTTB + i * 8] = 0xdead;
        ram[kHand + 0x18] = 0x1122334455667788;
        put(kFW + 0x2000 + 8, "agx"); put(kFW + 0x2000 + 32, "hello from the model\n");
    }
    void tables(uint64_t type)
    {
        ram[kPT] = (kPT + 0x4000) | 3; ram[kPT + 16] = kL2T | 3; ram[kPT + 0x4000] = (kPT + 0x8000) | type;
        for (int i = 0; i < 5; i++) ram[kPT + 0x8000 + i * 8] = (kFW + i * 0x4000) | 0x443;
    }
    void empty(void) { for (auto &r : ram) if (r.first >= kPT && r.first < kHand) r.second = 0; }
    void put(uint64_t at, const char *s) { for (size_t i = 0; i <= strlen(s); i++) ram[(at + i) & ~7ull] |= (uint64_t)(uint8_t)s[i] << (((at + i) & 7) * 8); }

    /* memory */
    uint64_t read64(uint64_t a) override
    {
        CHECK((a & 7) == 0);
        bool ok = false;
        for (auto &r : h.regions) ok |= a >= r.base && a - r.base < r.size;
        CHECK(ok);          /* the kernel would panic here */
        return ram[a];
    }
    void write64(uint64_t a, uint64_t v) override { read64(a); CHECK(a < kPT || (a >= kHand && a < kHand + 0x4000)); writes++; ram[a] = v; published = false; }
    void publish(void) override { published = true; }
    void barrier(void) override {}
    void freePage(uint64_t) override { CHECK(!"the start frees nothing"); }
    bool newPage(uint64_t *) override { CHECK(!"the start allocates nothing"); }
    bool reaches(uint64_t) override { return false; }

    /* registers */
    uint32_t read32(Region r, uint32_t o) override
    {
        CHECK(AGXWindowHas(r, o, 4));
        if (r == kSGX) { CHECK(o == 0x1000104 || o == 0x1000108); return o == 0x1000104 ? power0 : power1; }
        CHECK(r == kASC);
        switch (o) {
        case 0x44: return control;
        case 0x48: return 2;
        case 0x8110: return stuck ? 1u << 16 : 1u << 17;
        case 0x8114: return out.empty() ? 1u << 17 : 0;
        }
        CHECK(!"unexpected register");
    }
    void write32(Region r, uint32_t o, uint32_t v) override
    {
        CHECK(AGXWindowHas(r, o, 4));
        if (r == kSGX) {
            CHECK(!(control & 16));
            if (o == 0x1000104) power0 = v; else if (o == 0x1000108) power1 = v; else { CHECK(o == 0xd06030); gate = v; }
            return;
        }
        CHECK(r == kASC && o == 0x44 && (v & 16));
        /* everything must be in place before it runs */
        CHECK(published && (power0 & 1) && (power1 & 1) && gate == 6 && ram[kHand] == 0x4b1d000000000002);
        CHECK(ram[kHand + 0x18] == 0x11223344ffffffff && ram[kHand + 0x640] == 0);
        for (int i = 0; i < 128; i++) CHECK(ram[kTTB + i * 8] == 0);
        control = v;
        if (mute) return;
        if (connect) tables(badTable ? 1 : 3);
        out.push_back({ 1, 1ull << 52 | 4ull << 44 | (badBuffer ? 0x1000 : kFW + 0x8000) });     /* the early crash log */
        out.push_back({ 0, 1ull << 52 | version << 16 | 11 });
    }
    uint64_t read64(Region r, uint32_t o) override
    {
        CHECK(AGXWindowHas(r, o, 8));
        CHECK(r == kASC && !out.empty());
        if (o == 0x8830) return out.front().second;
        CHECK(o == 0x8838);
        uint64_t e = out.front().first;
        out.pop_front();
        return e | 0xabc00;         /* more than the endpoint is in there */
    }
    void write64(Region r, uint32_t o, uint64_t v) override
    {
        CHECK(AGXWindowHas(r, o, 8));
        CHECK(r == kASC && !stuck);
        if (o == 0x8800) { pending = v; return; }
        CHECK(o == 0x8808);
        receive((uint8_t)v, pending);
    }
    void receive(uint8_t ep, uint64_t m)
    {
        uint32_t type = (m >> 52) & 0xff;
        if (ep != 0) { CHECK(ep == 2 || ep == 4); echoes++; return; }
        switch (type) {
        case 2: CHECK(m == (2ull << 52 | 12 << 16 | 12)); hello++;
            out.push_back({ 0, 8ull << 52 | 0x19f });
            break;
        case 8:
            if (((m >> 32) & 7) == 0) { CHECK((m & 1) && !(m >> 51 & 1)); out.push_back({ 0, 8ull << 52 | 1ull << 51 | 1ull << 32 | applications }); }
            else { CHECK(m >> 51 & 1); if (!noAck) out.push_back({ 0, 7ull << 52 | 0x20 }); }
            break;
        case 5: {
            uint32_t e = (m >> 32) & 0xff; CHECK((m & 0xffffffff) == 2);
            started++;
            if (e == 2) { out.push_back({ 2, 1ull << 52 | 1ull << 44 | (kFW + 0x2000) }); out.push_back({ 2, 8ull << 52 | 0x60ull << 24 | 8 });
                out.push_back({ 2, 5ull << 52 }); out.push_back({ 2, 5ull << 52 | 200 }); }
            if (e == 4) { out.push_back({ 4, 1ull << 52 | 1ull << 44 | (kFW + 0x4000) }); out.push_back({ 4, 8ull << 52 }); }
            if (e == 8) out.push_back({ 8, 1ull << 56 | 0x1000ull << 36 | (kFW + 0x6000) >> 12 });
            if (e >= 0x20) { CHECK(power); app++; if (crash) out.push_back({ 1, 0x12345 }); }
            break;
        }
        case 0xb: CHECK((m & 0xffff) == 0x20); power = true; out.push_back({ 0, m }); break;
        default: CHECK(!"unexpected message");
        }
    }
    void delayUS(uint32_t) override {}
    void log(const char *t) override { text += t; text += "\n"; }
    bool start(void) { PDAGXFirmware f; bool ok = f.start(this, this, &h); CHECK(f.running() == ok); return ok; }
    bool said(const char *t) { return text.find(t) != std::string::npos; }
};

int main(void)
{
    {
        Model m; PDAGXFirmware f;
        CHECK(f.start(&m, &m, &m.h) && f.running());
        printf("%s", m.text.c_str());
        CHECK(m.hello == 1 && m.app == 2 && m.started == 8 && m.echoes == 3);
        CHECK(m.said("4 tables, 5 pages") && m.said("agx: hello from the model"));
        m.out.push_back({ 2, 5ull << 52 }); f.poll(); CHECK(m.echoes == 4 && f.running());
        m.out.push_back({ 0x20, 0x42ull << 48 }); f.poll(); CHECK(m.said("endpoint 0x20"));
        m.out.push_back({ 1, 0x99 }); f.poll(); CHECK(!f.running() && m.said("crashed"));
        m.out.push_back({ 2, 5ull << 52 }); f.poll(); CHECK(m.echoes == 4);         /* silent once dead */
    }
    puts("start, log, notification, crash: ok");
    { Model m; m.control = 16; CHECK(!m.start() && m.writes == 0); }
    { Model m; m.h.compat[1] = 5; CHECK(!m.start() && m.writes == 0); }
    { Model m; m.ram[kPT + 0x4000] = (kPT + 0x8000) | 1; CHECK(!m.start() && m.writes == 0 && !m.control); }
    /* as on the M4: nothing there until the firmware connects its tables */
    { Model m; m.empty(); m.connect = true; CHECK(m.start() && m.said("before the start: 1 tables, 0 pages") && m.said("now that it runs: 4 tables, 5 pages")); }
    { Model m; m.empty(); CHECK(m.start() && m.said("now that it runs: 1 tables")); }
    { Model m; m.empty(); m.connect = true; m.badTable = true; CHECK(!m.start() && m.control); }
    { Model m; for (int i = 0; i < 64; i++) m.ram[kPT + i * 8] = (kPT + 0x4000) | 3; CHECK(!m.start() && m.said("loop") && !m.control); }
    { Model m; m.mute = true; CHECK(!m.start() && m.said("did not start")); }
    { Model m; m.noAck = true; CHECK(!m.start()); }
    { Model m; m.stuck = true; CHECK(!m.start()); }
    { Model m; m.crash = true; CHECK(!m.start() && m.said("crash log +0x00")); }
    { Model m; m.applications = 1; CHECK(!m.start() && m.app == 0); }
    { Model m; m.version = 10; CHECK(!m.start()); }
    { Model m; m.version = 13; CHECK(m.start()); }
    { Model m; m.badBuffer = true; CHECK(m.start() && m.said("not in the firmware's memory")); }
    puts("refusals and failures: ok");
    srand(5);
    for (int n = 0; n < 300; n++) {         /* nonsense messages must not reach outside the shared memory */
        Model m; PDAGXFirmware f;
        CHECK(f.start(&m, &m, &m.h));
        for (int i = 0; i < 40; i++) {
            uint64_t v = (uint64_t)rand() << 33 ^ (uint64_t)rand() << 12 ^ rand();
            uint8_t e = (rand() & 1) ? 2 : 0x20 + rand() % 8;
            if (e == 2) v = (v & 0xfffffffffffffull) | (uint64_t)(rand() % 3 == 0 ? 8 : rand() % 2 ? 5 : 1) << 52;
            m.out.push_back({ e, v });
        }
        f.poll();
        CHECK(f.running());
    }
    puts("300 rounds of nonsense: ok\nall GPU firmware start tests passed");
}
