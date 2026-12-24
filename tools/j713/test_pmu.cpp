// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDApplePMU against a model of the power chip and its bus. Only the boot stage and the shutdown flag may
 * be written.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_pmu tools/j713/test_pmu.cpp && /tmp/test_pmu
 */
#include "../../src/Kernel/Extensions/PDAppleMTP/PDApplePMU.h"

#include <deque>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Model : PDPMUBus {
    std::map<uint16_t, uint8_t> reg;
    std::deque<uint32_t> reply;
    std::vector<uint16_t> written;
    uint64_t counter = 0;
    uint32_t command = 0, expect = 0, waits = 0;
    int slow = 0, late = 0, tear = 0;
    bool dead = false, stuck = false, damaged = false, refuse = false, forget = false;
    uint8_t in[8];
    uint32_t have = 0;

    void put48(uint16_t at, uint64_t v) { for (int i = 0; i < 6; i++) reg[at + i] = (uint8_t)(v >> (8 * i)); }
    uint32_t read32(uint32_t o) override
    {
        if (o == 0) {
            if (late > 0 && !reply.empty()) { late--; return (1u << 24) | (stuck ? 0 : 1u << 8); }
            return (reply.empty() ? 1u << 24 : 0) | (stuck ? 0 : 1u << 8);
        }
        CHECK(o == 8 && !reply.empty());
        uint32_t v = reply.front();
        reply.pop_front();
        return v;
    }
    void write32(uint32_t o, uint32_t v) override
    {
        CHECK(o == 4 && !stuck);
        if (expect > 0) {
            for (int i = 0; i < 4 && have < sizeof(in) && expect > 0; i++, expect--) in[have++] = (uint8_t)(v >> (8 * i));
        } else {
            CHECK(((v >> 8) & 0x7f) == 0xe && (v & 0x8000));
            command = v;
            have = 0;
            if ((v & 0xf8) == 0x30) { expect = (v & 7) + 1; return; }
            CHECK((v & 0xf8) == 0x38);
        }
        if (expect > 0 || dead) return;
        uint32_t size = (command & 7) + 1;
        uint16_t at = (uint16_t)(command >> 16);
        late = slow;
        if ((command & 0xf8) == 0x30) {
            CHECK(size == 1 && (at == 0xf801 || at == 0xf80f));
            written.push_back(at);
            if (!forget) reg[at] = in[0];
            reply.push_back((command & 0x7fff) | (refuse ? 0 : 0x8000));
            return;
        }
        if (at == 0x2002) {
            put48(0x2002, counter << 1);
            if (tear > 0) { tear--; reg[0x2004] ^= 0x40; }
            counter += 30;
        }
        reply.push_back((command & 0x7fff) | (((1u << size) - 1) >> (damaged ? 1 : 0)) << 16);
        for (uint32_t i = 0; i < size; i += 4) {
            uint32_t w = 0xffffffff;        /* above the last byte is not data */
            for (uint32_t b = i; b < size && b < i + 4; b++) w = (w & ~(0xffu << (8 * (b - i)))) | (uint32_t)reg[at + b] << (8 * (b - i));
            reply.push_back(w);
        }
    }
    void delayUS(uint32_t) override { waits++; }
};

int main(void)
{
    const uint64_t now = 1798046596;        /* 2026-12-23 */
    uint64_t t = 0;

    Model m;
    PDApplePMU p(&m);
    m.counter = 0x123456789aULL;
    m.put48(0x2100, (now << 15) - m.counter);
    CHECK(p.readClock(&t) && t == now);
    m.counter = 0x7fffff000000ULL;          /* the offset is a negative number */
    m.put48(0x2100, (now << 15) - m.counter);
    CHECK(p.readClock(&t) && t == now);
    m.slow = 5;
    m.reply = { 1, 2, 3 };                  /* what someone before us left */
    CHECK(p.readClock(&t) && t == now);
    m.tear = 1;                             /* a counter read while it changes */
    CHECK(p.readClock(&t) && t == now);
    /* what this Mac's macOS logged on 2026-12-23 at 16:58:52 -0300, with the offset that belongs to it */
    m.counter = 0x122133b6cccULL;
    m.put48(0x2100, 0x347400c30dd7ULL);
    CHECK(p.readClock(&t) && t >= 1798055930 && t <= 1798055934);
    CHECK(m.reg[0x2003] == 0xd9 && m.reg[0x2004] == 0x76 && m.reg[0x2005] == 0x26 && m.reg[0x2006] == 0x44 && m.reg[0x2007] == 0x02);
    CHECK(m.written.empty());
    puts("clock: ok");

    m.reg[0xf801] = 0x2f; m.reg[0xf80f] = 0x41;
    CHECK(p.stayOff() && m.reg[0xf801] == 0 && m.reg[0xf80f] == 0x49 && m.written.size() == 2);
    CHECK(p.stayOff() && m.reg[0xf80f] == 0x49);
    puts("stay off: ok");

    m.put48(0x2100, 0);
    m.counter = 5000;
    CHECK(!p.readClock(&t));                /* 1970 */
    m.refuse = true;
    CHECK(!p.stayOff());
    m.refuse = false; m.forget = true; m.reg[0xf80f] = 0;
    CHECK(!p.stayOff());
    m.damaged = true;
    CHECK(!p.readClock(&t) && !p.stayOff());
    m.damaged = false; m.dead = true;
    CHECK(!p.readClock(&t) && !p.stayOff());
    m.waits = 0; m.stuck = true;
    CHECK(!p.readClock(&t) && !p.stayOff() && m.waits < 100000);
    puts("no answer, damaged, refused, forgotten: ok");
    return 0;
}
