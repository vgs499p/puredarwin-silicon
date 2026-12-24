// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The keyboard backlight's steps, and the two keys that change it.
 *
 *   c++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_kbdlight tools/j713/test_kbdlight.cpp && /tmp/test_kbdlight
 */
#include "../../src/Kernel/Extensions/PDAppleMTP/PDKeyboardLight.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Report {
    uint8_t b[kPDKbdReportLength];
    Report(bool fn, uint8_t k0 = 0, uint8_t k1 = 0) : b { 1, 0, 0, k0, k1, 0, 0, 0, 0, (uint8_t)(fn ? 2 : 0) } {}
};

int
main()
{
    CHECK(PDKbdLightCycles(0) == 0);
    CHECK(PDKbdLightCycles(100) == kPDKbdPWMPeriod);
    CHECK(PDKbdLightCycles(4000000000u) == kPDKbdPWMPeriod);
    for (uint32_t p = 1; p <= 100; p++) {
        CHECK(PDKbdLightCycles(p) > 0 && PDKbdLightCycles(p) >= PDKbdLightCycles(p - 1));
    }

    PDKeyboardLightKeys keys = {};
    Report bright(true, kPDKbdKeyF6), dim(true, 4, kPDKbdKeyF5), plain(false, kPDKbdKeyF5), none(false);

    /* one step for each press, however often the report repeats, and no app sees the key */
    CHECK(keys.filter(bright.b, 10) == 10 && bright.b[3] == 0);
    Report held(true, kPDKbdKeyF6);
    CHECK(keys.filter(held.b, 10) == 0 && held.b[3] == 0);
    /* Fn let go first: the key is still ours until it is up */
    Report late(false, kPDKbdKeyF6);
    CHECK(keys.filter(late.b, 10) == 0 && late.b[3] == 0);
    CHECK(keys.filter(none.b, 10) == 0);
    CHECK(keys.filter(dim.b, 10) == -10 && dim.b[3] == 4 && dim.b[4] == 0);
    CHECK(keys.filter(none.b, 10) == 0);
    /* without Fn it is an ordinary F5, also when Fn comes later */
    CHECK(keys.filter(plain.b, 10) == 0 && plain.b[3] == kPDKbdKeyF5);
    Report fnLate(true, kPDKbdKeyF5);
    CHECK(keys.filter(fnLate.b, 10) == 0 && fnLate.b[3] == kPDKbdKeyF5);
    CHECK(keys.filter(none.b, 10) == 0);
    /* the eject bit is not Fn */
    Report eject(false, kPDKbdKeyF5);
    eject.b[9] = 1;
    CHECK(keys.filter(eject.b, 10) == 0 && eject.b[3] == kPDKbdKeyF5);
    /* other reports and short ones stay as they are */
    Report other(true, kPDKbdKeyF6);
    other.b[0] = 0x52;
    CHECK(keys.filter(other.b, 10) == 0 && other.b[3] == kPDKbdKeyF6);
    other.b[0] = 1;
    CHECK(keys.filter(other.b, 9) == 0 && other.b[3] == kPDKbdKeyF6);
    printf("kbdlight: all passed\n");
}
