// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDAppleSMC, and what reads the battery through it, against a model of the SMC. Any key write
 * except the one GPIO and the one that turns the Mac off stops the test.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_smc tools/j713/test_smc.cpp \
 *       src/Kernel/Extensions/PDAppleMTP/PDAppleSMC.cpp && /tmp/test_smc
 */
#include "../../src/Kernel/Extensions/PDAppleSMCBattery/PDSMCBattery.h"

#include <deque>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <utility>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Model : PDSMCBus {
    std::deque<std::pair<uint8_t, uint64_t>> in;
    std::map<uint32_t, uint32_t> sram;
    std::vector<int> levels;
    std::vector<uint32_t> power;
    std::string last;
    std::map<std::string, std::pair<uint32_t, uint32_t>> keys;      /* name: size, value */
    uint64_t out0 = 0;
    uint32_t iop = 0x10, ap = 0x10, started = 0, level = 1, noise = 0;
    bool smcEP = false, dead = false, refuse = false, silent = false, badMemory = false, crash = false;

    uint32_t mbox32(uint32_t o) override
    {
        if (o == 0x110) return 1 << 17;
        CHECK(o == 0x114);
        return in.empty() ? 1 << 17 : 0;
    }
    uint64_t mbox64(uint32_t o) override
    {
        CHECK(!in.empty());
        if (o == 0x830) return in.front().second;
        CHECK(o == 0x838);
        uint64_t ep = in.front().first;
        in.pop_front();
        return ep;
    }
    void sramWrite32(uint32_t o, uint32_t v) override { CHECK(o == 0x4000); sram[o] = v; }
    void delayUS(uint32_t) override {}
    void log(const char *what, uint64_t) override { last = what; }
    void mboxWrite64(uint32_t o, uint64_t v) override
    {
        if (o == 0x800) { out0 = v; return; }
        CHECK(o == 0x808);
        if (dead) return;
        uint32_t type = (out0 >> 52) & 0xff;
        if (v == 0 && type == 6) {
            uint32_t want = out0 & 0xffff;
            if (want == 0x220) { in.push_back({ 0, (1ULL << 52) | 11 | (12 << 16) }); }
            else { CHECK(want == 0x10 && ap == 0x10); iop = 0x10; in.push_back({ 0, (7ULL << 52) | 0x10 }); }
        } else if (v == 0 && type == 2) {
            CHECK((out0 & 0xffffffff) == (12 | (12 << 16)));
            in.push_back({ 0, (8ULL << 52) | 0x117 });
            in.push_back({ 0, (8ULL << 52) | (1ULL << 51) | (1ULL << 32) | 1 });
        } else if (v == 0 && type == 8) {
            CHECK((out0 & 0xffffffffffffULL) == 1 || (out0 & 0xfffffffffffffULL) == ((1ULL << 51) | (1ULL << 32)));
        } else if (v == 0 && type == 5) {
            uint32_t ep = (out0 >> 32) & 0xff;
            CHECK((out0 & 0xff) == 2);
            if (ep == 0x20) { CHECK(ap == 0x20); smcEP = true; return; }
            started |= 1u << ep;
            in.push_back({ (uint8_t)ep, ep == 8 ? (1ULL << 56) | (4ULL << 36) | (0x38de10000ULL >> 12)
                : (1ULL << 52) | (4ULL << 44) | 0x38de08000ULL });
            if (started == 0x116) { iop = 0x20; in.push_back({ 0, (7ULL << 52) | 0x20 }); }
        } else if (v == 0 && type == 0xb) {
            ap = out0 & 0xffff;
            in.push_back({ 0, (0xbULL << 52) | ap });
        } else if (v == 0x20) {
            CHECK(smcEP);
            uint32_t cmd = out0 & 0xff, id = (out0 >> 12) & 15, size = (out0 >> 16) & 0xff, wsize = (out0 >> 24) & 0xff;
            uint32_t key = (uint32_t)(out0 >> 32);
            if (cmd == 0x17) { in.push_back({ 0x20, badMemory ? 0x10000000000ULL : 0x38de04000ULL }); return; }
            if (cmd == 0x10) {
                std::string name = { (char)(key >> 24), (char)(key >> 16), (char)(key >> 8), (char)key };
                CHECK(wsize == 0);
                if (silent) return;
                in.push_back({ 0x20, 0x18 | (7ULL << 32) });
                if (!keys.count(name)) { in.push_back({ 0x20, 0x84 | (id << 12) }); return; }
                CHECK(size == keys[name].first);
                /* what lies above a short key in the answer is not part of it */
                uint32_t v = keys[name].second | (size < 4 ? 0xa5000000u : 0) | (size < 2 ? 0x5a5a00u : 0);
                in.push_back({ 0x20, (id << 12) | (size << 16) | ((uint64_t)v << 32) });
                return;
            }
            if (key == 0x4d425345) {        /* "MBSE" */
                CHECK(cmd == 0x11 && size == 4 && wsize == 0);
                if (silent) return;
                if (!refuse) power.push_back(sram[0x4000]);
                in.push_back({ 0x20, (refuse ? 0x84u : 0u) | (id << 12) | (4 << 16) });
                return;
            }
            CHECK(key == 0x67503163);       /* "gP1c" */
            CHECK(size == 4);
            in.push_back({ 0x20, 0x18 | (7ULL << 32) });    /* a notification in between */
            in.push_back({ 2, (5ULL << 52) | noise++ });
            if (crash) { in.push_back({ 1, (1ULL << 52) | 1 }); return; }
            if (silent) return;
            if (refuse) { in.push_back({ 0x20, 0x84 | (id << 12) }); return; }
            uint32_t data = 0;
            if (cmd == 0x11) {
                CHECK(wsize == 0 && (sram[0x4000] >> 1) == 0x800000);
                level = sram[0x4000] & 1;
                levels.push_back(level);
            } else {
                CHECK(cmd == 0x20 && wsize == 4 && sram[0x4000] == 0x1000000);
                data = level;
            }
            in.push_back({ 0x20, (id << 12) | (4 << 16) | ((uint64_t)data << 32) });
        } else {
            CHECK(v == 2 || v == 4 || v == 7 || v == 8);
            CHECK(v == 2 && type == 5);     /* the only message we acknowledge in this model */
        }
    }
};

int main(void)
{
    bool high = false;
    {
        Model m; PDAppleSMC s;
        CHECK(s.open(&m) && s.getGPIO(0x1c, &high) && high);
        CHECK(s.setGPIO(0x1c, false) && s.getGPIO(0x1c, &high) && !high);
        for (int i = 0; i < 40; i++) CHECK(s.setGPIO(0x1c, i & 1));     /* the message id wraps */
        s.close();
        CHECK(m.iop == 0x10 && m.ap == 0x10 && m.level == 1 && m.levels.size() == 41);
        CHECK(!s.setGPIO(0x1c, false) && m.levels.size() == 41);
        CHECK(s.open(&m) && s.setGPIO(0x1c, false));                    /* it wakes again */
        puts("wake, read, set, rest, wake again: ok");
    }
    { Model m; m.dead = true; PDAppleSMC s; CHECK(!s.open(&m)); s.close(); }
    { Model m; m.badMemory = true; PDAppleSMC s; CHECK(!s.open(&m) && !s.setGPIO(0x1c, true)); s.close(); }
    { Model m; m.refuse = true; PDAppleSMC s; CHECK(s.open(&m) && !s.setGPIO(0x1c, true)); s.close(); CHECK(m.iop == 0x10); }
    { Model m; m.silent = true; PDAppleSMC s; CHECK(s.open(&m) && !s.setGPIO(0x1c, true)); s.close(); CHECK(m.iop == 0x10); }
    { Model m; m.crash = true; PDAppleSMC s; CHECK(s.open(&m) && !s.setGPIO(0x1c, true)); s.close(); }
    {
        Model m; PDAppleSMC s;
        CHECK(s.open(&m) && s.setPower("offw") && s.setPower("off1"));
        CHECK(m.power == std::vector<uint32_t>({ 0x6f666677, 0x6f666631 }));
        m.refuse = true;
        CHECK(!s.setPower("offw") && m.power.size() == 2);
        s.close();
        CHECK(!s.setPower("off1"));
    }
    puts("turning off: ok");
    puts("no wake, bad memory, refusal, silence, crash: ok");

    {
        /* this Mac's own values, 2026-12-23, on battery; macOS showed 36 %, 11291 mV, 55 minutes, 341 cycles */
        Model m; PDAppleSMC s; PDBatteryState b = {};
        m.keys = { { "BUIC", { 1, 36 } }, { "B0AV", { 2, 11291 } }, { "B0AC", { 2, 0xfae9 } }, { "B0RM", { 2, 1182 } },
            { "B0FC", { 2, 3457 } }, { "B0DC", { 2, 4629 } }, { "B0CT", { 2, 341 } }, { "B0TE", { 2, 55 } },
            { "B0TF", { 2, 0xffff } }, { "CHCE", { 1, 0 } }, { "CHIS", { 4, 0 } }, { "BSFC", { 1, 0 } } };
        CHECK(s.open(&m) && PDSMCReadBattery(&s, &b));
        CHECK(b.percent == 36 && b.voltage == 11291 && b.current == -1303 && b.remaining == 1182 && b.capacity == 3457);
        CHECK(b.design == 4629 && b.cycles == 341 && b.toEmpty == 55 && b.toFull == kPDBatteryNoTime);
        CHECK(!b.external && !b.charging && !b.full);
        m.keys["B0RM"].second = 0x9e04;                 /* the older firmware's byte order */
        CHECK(PDSMCReadBattery(&s, &b) && b.remaining == 1182);
        m.keys["B0AC"].second = 2100; m.keys["CHCE"].second = 1; m.keys["B0TF"].second = 80;
        CHECK(PDSMCReadBattery(&s, &b) && b.external && b.charging && !b.full && b.toFull == 80);
        m.keys["B0AC"].second = 0; m.keys["BSFC"].second = 1; m.keys["BUIC"].second = 100;
        CHECK(PDSMCReadBattery(&s, &b) && b.external && !b.charging && b.full && b.toFull == 0);
        m.keys.erase("CHCE"); m.keys.erase("CHIS");     /* a firmware without them */
        CHECK(PDSMCReadBattery(&s, &b) && !b.external && !b.full);
        /* what the SMC says on its own is answered while nobody asks for a key */
        for (int i = 0; i < 200; i++) m.in.push_back({ 2, (5ULL << 52) | (uint64_t)i });
        for (int i = 0; i < 4; i++) CHECK(s.pump());
        CHECK(m.in.empty());
        for (int i = 0; i < 40; i++) CHECK(PDSMCReadBattery(&s, &b));
        m.keys.erase("B0FC");
        b.percent = 77;
        CHECK(!PDSMCReadBattery(&s, &b) && b.percent == 77);
        m.in.push_back({ 1, 1 });
        CHECK(!s.pump());
        s.close();
        CHECK(!s.pump() && !PDSMCReadBattery(&s, &b));
    }
    puts("battery: ok");
    return 0;
}
