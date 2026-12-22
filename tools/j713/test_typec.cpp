// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Runs PDTypeC against a model of the USB-C power controller and its SPMI bus. Anything but
 * waking it, reading it and the one system-on command stops the test.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_typec tools/j713/test_typec.cpp \
 *       src/Kernel/Extensions/PDAppleUSB/PDTypeC.cpp && /tmp/test_typec
 */
#include "../../src/Kernel/Extensions/PDAppleUSB/PDTypeC.h"

#include <deque>
#include <functional>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Model : PDTypeCBus {
    std::deque<uint32_t> fifo;
    std::vector<uint8_t> body;
    std::string last;
    uint32_t cmd = 0, need = 0, cmd1 = 0, status = 0x00100021, busyLeft = 0, waited = 0;
    uint8_t selected = 0x7f, power = 7, data = 0x55;
    int selectBusy = 0, commands = 0;
    /* faults */
    uint32_t selectDelay = 2, commandDelay = 3, vendor = 0x5ac;
    bool dead = false, nack = false, parity = false, shortReply = false, wrongAddress = false, stuckFifo = false;
    bool reject = false, refuse = false, wrongSelect = false, ignored = false, awake = false;

    void delayMS(uint32_t ms) override { waited += ms; CHECK(waited < 100000); }
    void log(const char *what, uint64_t) override { last = what; }
    uint32_t read32(uint32_t o) override
    {
        if (o == 0) return fifo.empty() && !stuckFifo ? 1u << 24 : 0;
        CHECK(o == 8);
        if (stuckFifo) return 0;
        CHECK(!fifo.empty());
        uint32_t v = fifo.front();
        fifo.pop_front();
        return v;
    }
    void answer(const std::vector<uint8_t> &out)
    {
        if (dead) return;
        uint32_t frames = out.empty() ? 0 : (1u << out.size()) - 1;
        uint32_t reply = (cmd & 0x7fff) | (nack ? 0 : 1u << 15) | ((parity ? frames >> 1 : frames) << 16);
        if (wrongAddress) reply ^= 0x600;
        fifo.push_back(reply);
        if (shortReply) return;
        for (size_t i = 0; i < out.size(); i += 4) {
            uint32_t w = 0;
            for (size_t b = 0; b < 4 && i + b < out.size(); b++) w |= (uint32_t)out[i + b] << (8 * b);
            fifo.push_back(w);
        }
    }
    void write32(uint32_t o, uint32_t v) override
    {
        CHECK(o == 4);
        if (need) {
            for (int b = 0; b < 4 && need; b++, need--) body.push_back((uint8_t)(v >> (8 * b)));
            if (!need) written();
            return;
        }
        CHECK(fifo.empty() && (v & 0x8000));
        CHECK(((v >> 8) & 0x7f) == 0xc);
        cmd = v;
        uint8_t op = v & 0xff;
        uint16_t extra = v >> 16;
        if (op == 0x13) { CHECK(extra == 0); awake = true; answer({}); return; }
        CHECK(awake);
        if (op & 0x80) {
            CHECK(extra == (op & 0x7f) << 8);
            selected = op & 0x7f;
            selectBusy = selectDelay;
            answer({});
        } else if ((op & 0xf0) == 0x20) {
            uint32_t n = (op & 15) + 1;
            if (extra == 0) {
                CHECK(n == 1);
                uint8_t r = wrongSelect ? selected ^ 1 : selected;
                if (selectBusy) { selectBusy--; r = selected | 0x80; }
                answer({ r });
                return;
            }
            CHECK(extra == 0x20 && !selectBusy);
            uint32_t value;
            switch (selected) {
            case 0x00: value = vendor; break;
            case 0x08:
                if (cmd1 && cmd1 != 0x444d4321 && busyLeft && --busyLeft == 0) finish();
                value = cmd1;
                break;
            case 0x09: value = data; CHECK(n == 1); break;
            case 0x1a: value = status; break;
            case 0x20: value = power; CHECK(n == 1); break;
            default: CHECK(!"a register the driver has no use for"); return;
            }
            std::vector<uint8_t> out;
            CHECK(n <= 4);
            for (uint32_t b = 0; b < n; b++) out.push_back((uint8_t)(value >> (8 * b)));
            answer(out);
        } else {
            CHECK(op < 0x10 && extra == 0xa0 && !selectBusy);
            need = op + 1;
            body.clear();
        }
    }
    void written()
    {
        if (selected == 0x09) { CHECK(body.size() == 1 && body[0] == 0); data = 0; }
        else {
            CHECK(selected == 0x08 && body.size() == 4 && !memcmp(body.data(), "SSPS", 4) && data == 0 && !cmd1);
            commands++;
            cmd1 = reject ? 0x444d4321 : 0x53505353;
            busyLeft = commandDelay;
        }
        answer({});
    }
    void finish() { cmd1 = 0; if (refuse) data = 3; else if (!ignored) power = 0; }
};

static void
fails(const char *name, std::function<void(Model &)> breakIt)
{
    Model m;
    PDTypeC c;
    breakIt(m);
    if (c.open(&m, 0xc)) { printf("FAILED: %s was accepted\n", name); exit(1); }
    CHECK(!m.last.empty() && m.commands <= 1);
}

int
main(void)
{
    {
        Model m; PDTypeC c; uint32_t s;
        CHECK(c.open(&m, 0xc) && m.power == 0 && m.commands == 1);
        CHECK(c.status(&s) && s == 0x00100021);
        m.status = 0;
        CHECK(c.status(&s) && s == 0);
        m.fifo.push_back(0x1234);       /* a stray reply must not be taken for ours */
        CHECK(c.status(&s) && s == 0);
        m.dead = true;
        CHECK(!c.status(&s));
        m.dead = false;
        CHECK(c.status(&s));
        Model on; on.power = 0;
        CHECK(c.open(&on, 0xc) && on.commands == 0);
    }
    puts("off to on, already on, status, stray reply, lost and found: ok");
    fails("dead bus", [](Model &m) { m.dead = true; });
    fails("not acknowledged", [](Model &m) { m.nack = true; });
    fails("bad parity", [](Model &m) { m.parity = true; });
    fails("short reply", [](Model &m) { m.shortReply = true; });
    fails("reply for another address", [](Model &m) { m.wrongAddress = true; });
    fails("replies that never drain", [](Model &m) { m.stuckFifo = true; });
    fails("no vendor", [](Model &m) { m.vendor = 0; });
    fails("floating bus", [](Model &m) { m.vendor = 0xffffffff; });
    fails("selection never done", [](Model &m) { m.selectDelay = 1000000; });
    fails("wrong selection", [](Model &m) { m.wrongSelect = true; });
    fails("unknown command", [](Model &m) { m.reject = true; });
    fails("refused command", [](Model &m) { m.refuse = true; });
    fails("ignored command", [](Model &m) { m.ignored = true; });
    fails("command never done", [](Model &m) { m.commandDelay = 1000000; });
    fails("busy with another command", [](Model &m) { m.cmd1 = 0x41414141; });
    puts("15 failures all refused: ok");
    return 0;
}
