// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleAGX's device tree reading and identification, against real trees and a model of the GPU:
 *
 *   c++ -std=c++14 -g -Wall -fsanitize=address,undefined -Isrc/Kernel/Extensions/PDAppleAGX \
 *     -o /tmp/test_agx tools/j713/test_agx.cpp src/Kernel/Extensions/PDAppleAGX/{PDFDT,PDAGXDevice}.cpp
 *   /tmp/test_agx good.dtb [name=bad.dtb ...]
 *
 * good.dtb comes from test_agx.dts and has the GPU filled in the way m1n1 does it; each bad one must be refused.
 */
#include "PDAGXDevice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Model : AGXBus {
    uint32_t ps = 0x100, id = 0x0a021100;
    bool dead = false, quiet = false;
    int gpuReads = 0, writes = 0;
    std::string last;

    bool on(void) { return ((ps >> 4) & 0xf) == 0xf && !(ps & (1u << 31)); }
    uint32_t read32(Region region, uint32_t offset) override
    {
        CHECK(AGXWindowHas(region, offset, 4));
        if (region == kPMGR) { CHECK(offset == 0x250); return ps; }
        CHECK(on());        /* on the Mac this would be a crash */
        gpuReads++;
        if (region == kASC) { CHECK(offset == 0x44 || offset == 0x48); return offset == 0x44 ? 0 : 2; }
        switch (offset) {
        case 0xd04000: return id;
        case 0xd04010: return 0x1010a;
        case 0xd04014: return 0x123;
        case 0xd0401c: return 0x1000;
        case 0xe01500: return 0xfffffeff;
        }
        CHECK(!"unexpected GPU register");
    }
    void write32(Region region, uint32_t offset, uint32_t value) override
    {
        CHECK(AGXWindowHas(region, offset, 4));
        CHECK(region == kPMGR && offset == 0x250);      /* the only register it may write */
        CHECK((value & 0xf) == 0xf && !(value & (1u << 31 | 1u << 28 | 1u << 10)));
        writes++;
        ps = (value & ~0xf0u) | (dead ? 0 : 0xf0);
    }
    uint64_t read64(Region, uint32_t) override { CHECK(!"unexpected 64-bit read"); }
    void write64(Region, uint32_t, uint64_t) override { CHECK(!"unexpected 64-bit write"); }
    void delayUS(uint32_t) override {}
    void log(const char *text) override { last = text; if (!quiet) printf("  %s\n", text); }
};

static std::vector<uint8_t> load(const char *path)
{
    std::vector<uint8_t> b;
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    for (int c; (c = fgetc(f)) != EOF;) b.push_back((uint8_t)c);
    fclose(f);
    return b;
}

static bool parse(const std::vector<uint8_t> &blob, AGXHandoff *h, std::string *why)
{
    /* an exact-size copy, so the sanitizer sees any read past the end */
    std::vector<uint8_t> copy(blob);
    Model m; PDFDT t; PDAGXDevice d;
    m.quiet = true;
    d.init(&m);
    bool ok = t.open(copy.data(), (uint32_t)copy.size());
    if (!ok) { *why = "damaged tree"; return false; }
    ok = d.parse(t, h);
    *why = m.last;
    return ok;
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2);
    std::vector<uint8_t> good = load(argv[1]);
    AGXHandoff h; std::string why;
    {
        Model m; PDFDT t; PDAGXDevice d;
        d.init(&m);
        CHECK(t.open(good.data(), (uint32_t)good.size()));
        CHECK(!strcmp(t.name(t.node("/soc/gpu")), "gpu@302600000") && t.node("/soc/gpu@302600000") == t.node("/soc/gpu"));
        CHECK(t.node("/soc/nothing") == PDFDT::kNone && t.node("/") == 0);
        CHECK(d.parse(t, &h));
        CHECK(h.regions[AGXHandoff::kTTBs].base == 0x10100000000 && h.regions[AGXHandoff::kFirmware].size == 0x400000);
        CHECK(h.stateCount == 4 && h.states[0].hz == 0 && h.states[3].hz == 1470000000 && h.states[3].alternateHz == 1400000000);
        CHECK(h.memoryChannels == 3 && h.states[3].index[0] == 3 && h.states[3].index[1] == 4);
        CHECK(h.states[1].hz == 338000000 && h.states[1].sramUV == 700000 && h.compat[0] == 26 && !strcmp(h.build, "mBoot-18000.161.10"));

        AGXIdentity i;
        CHECK(d.identify(&i) && i.version == 0x0a021100 && i.coreMask == 0x2ff && m.writes == 1);
        CHECK(d.identify(&i) && m.writes == 1);         /* already on: no write */
        m.ps = 0x100002ff | 0xf0;                       /* on, but free to switch itself off */
        CHECK(d.identify(&i) && m.writes == 2);
        Model off; off.dead = true; off.quiet = true; d.init(&off);
        CHECK(!d.identify(&i) && off.gpuReads == 0);
        Model other; other.id = 0x0a031100; other.quiet = true; d.init(&other);
        CHECK(!d.identify(&i));
    }
    puts("handoff and identification: ok");
    for (int a = 2; a < argc; a++) {
        const char *eq = strchr(argv[a], '=');
        CHECK(eq != NULL);
        if (parse(load(eq + 1), &h, &why)) { printf("FAILED: accepted %s\n", argv[a]); exit(1); }
        printf("  refused %.*s: %s\n", (int)(eq - argv[a]), argv[a], why.c_str());
    }
    srand(3);
    uint32_t accepted = 0;
    for (int n = 0; n < 600; n++) {
        std::vector<uint8_t> b(good);
        for (int k = 0; k <= n % 8; k++) b[(n & 1) ? rand() % 40 : rand() % b.size()] ^= (uint8_t)(1 + rand() % 255);
        accepted += parse(b, &h, &why);
    }
    for (int n = 0; n < 200; n++) {
        std::vector<uint8_t> b(good.begin(), good.begin() + (n < 64 ? n : rand() % good.size()));
        CHECK(!parse(b, &h, &why));
    }
    printf("600 damaged trees (%u still sound where it matters) and 200 cut short, no bad access: ok\n", accepted);
}
