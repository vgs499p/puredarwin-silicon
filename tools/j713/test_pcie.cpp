// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDAPCIePort against a model of the port and the Wi-Fi chip. Touching anything unpowered,
 * reaching the chip without a link, breaking a reset delay or enabling DMA stops the test.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_pcie tools/j713/test_pcie.cpp \
 *       src/Kernel/Extensions/PDApplePCIe/PDAPCIePort.cpp && /tmp/test_pcie
 */
#include "../../src/Kernel/Extensions/PDApplePCIe/PDAPCIePort.h"

#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Model : PDAPCIeBus {
    std::map<uint32_t, uint32_t> port, cfg;
    uint32_t pin = 0x76a80, bar0 = 0, window = 0;
    uint64_t now = 0, poweredAt = 0, resetEndedAt = 0, clockAt = 0;
    uint32_t lane = 0x40;
    bool unpowered = false, power = false, up = false, noLink = false, noClock = false, notReady = false, smcFails = false;
    int retries = 0;
    uint32_t ids = 0x443414e4, chip = 0x00044388;
    std::string last;

    Model() { cfg[0] = 0x100c106b; cfg[0x80] = 0x10120000; cfg[0x04] = 0x00100000; port[0x800] = 0x101; }
    bool inReset() { return !(pin & 1); }
    uint32_t read32(Region r, uint32_t o) override
    {
        switch (r) {
        case kPMGR: return unpowered && o == 0x550 ? 0x0f : 0xff;
        case kGPIO: CHECK(o == 163 * 4); return pin;
        case kPHY: CHECK(!unpowered && o == 0); return lane;
        case kPort:
            CHECK(!unpowered);
            if (o == 0x208) return up;
            if (o == 0x804) return !notReady && (port[0x82c] & 1);
            return port[o];
        case kConfig:
            CHECK(!unpowered);
            if (o < 0x100000) return cfg[o];
            CHECK(up && !inReset() && ((cfg[0x18] >> 8) & 0xffff) == 0x0101);
            o -= 0x100000;
            if (o == 0) return retries-- > 0 ? 0xffff0001 : ids;
            if (o == 0x08) return 0x02800004;
            if (o == 0x10) return bar0 | 4;
            if (o == 0x2c) return 0x4388106b;
            if (o == 0x80) return window;
            if (o == 0x1000) return 0x5f7214e4;
            return cfg[0x100000 + o];
        case kChipRAM: break;
        case kChip:
            CHECK(up && bar0 == 0x82000000 && window == 0x18000000 && (cfg[0x100004] & 2) && (cfg[4] & 2));
            CHECK(cfg[0x20] == 0x82008100 && o == 0);
            return chip;
        }
        abort();
    }
    void write32(Region r, uint32_t o, uint32_t v) override
    {
        CHECK(!unpowered);
        if (r == kGPIO) {
            CHECK(o == 163 * 4 && (v & 0x6e) == 2 && (v & ~0x6fu) == (0x76a80 & ~0x6fu));
            if (inReset() && (v & 1)) { CHECK(power && clockAt && now - clockAt >= 100 && (port[0x82c] & 1)); resetEndedAt = now; }
            pin = v;
        } else if (r == kPHY) {
            CHECK(o == 0 && power && (v & 0x43) >= (lane & 0x43));
            if (v & 2) CHECK(lane & 4);
            if (v & 0x600) { CHECK((lane & 0xc) == 0xc); if (!clockAt) clockAt = now; }
            if (v >> 30) CHECK(!inReset());
            lane = v | (noClock ? 0 : (v & 3) << 2);
        } else if (r == kPort) {
            CHECK(o == 0x80 || o == 0x800 || o == 0x82c);
            if (o == 0x80) { CHECK(v == 1 && !inReset() && now - resetEndedAt >= 100000); up = !noLink; }
            port[o] = v;
        } else {
            CHECK(r == kConfig);
            if (o == 4 || o == 0x100004) CHECK(!(v & 4) && !(v >> 16));
            if (o >= 0x100000) CHECK(up);
            if (o == 0x100010) bar0 = v;
            else if (o == 0x100080) window = v;
            else cfg[o] = v;
        }
    }
    void delayUS(uint32_t us) override { now += us; }
    bool chipPower(bool *wasOn) override
    {
        CHECK(inReset());
        *wasOn = power;
        if (!power) poweredAt = now;
        power = true;
        return !smcFails;
    }
    void log(const char *what, uint32_t) override { last = what; }
};

static bool run(Model &m, PDWLANIdentity *id)
{
    PDAPCIePort p;
    p.init(&m);
    return p.linkUp() && p.identify(id);
}

int main()
{
    PDWLANIdentity id = {};
    { Model m; CHECK(run(m, &id)); CHECK(m.last.empty() && !(m.port[0x800] & 0x100) && m.lane == 0xc000064f); }
    CHECK(id.vendor == 0x14e4 && id.device == 0x4434 && id.revision == 4 && id.subsystem == 0x4388);
    CHECK(id.chip == 0x4388 && id.chipRevision == 4 && id.linkSpeed == 2 && id.linkWidth == 1);
    CHECK(id.bluetooth == 0x5f7214e4);
    { Model m; m.power = true; CHECK(run(m, &id)); }
    { Model m; m.pin |= 3; m.up = m.power = true; CHECK(run(m, &id)); }
    { Model m; m.retries = 5; CHECK(run(m, &id)); }
    { Model m; m.unpowered = true; CHECK(!run(m, &id)); }
    { Model m; m.smcFails = true; CHECK(!run(m, &id) && m.inReset()); }
    { Model m; m.noClock = true; CHECK(!run(m, &id) && m.inReset()); }
    { Model m; m.notReady = true; CHECK(!run(m, &id)); }
    { Model m; m.noLink = true; CHECK(!run(m, &id) && m.now < 2000000); }
    { Model m; m.ids = 0xffffffff; CHECK(!run(m, &id)); }
    { Model m; m.chip = 0xffffffff; CHECK(!run(m, &id)); }
    { Model m; m.cfg[0] = 0; CHECK(!run(m, &id)); }
    printf("all PCIe tests passed\n");
}
