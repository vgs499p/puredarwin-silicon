// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The two lights of the M4 MacBook Air's keyboard: what the keys behind the backlight are lit
 * with, an ordinary pulse-width block of the SoC (Linux's pwm-apple.c, its period from the M2
 * Air's device tree), and which reports switch the Caps Lock light. No kernel headers, so
 * tools/j713/test_kbdlight.cpp can run it.
 */
#ifndef PD_KEYBOARD_LIGHT_H
#define PD_KEYBOARD_LIGHT_H

#include <stdint.h>

#define kPDKbdPWMPhys       0x3ad044000ULL      /* fpwm1 */
#define kPDKbdPWMSize       0x4000
#define kPDKbdPMGRPhys      0x380700000ULL
#define kPDKbdPMGRSize      0x4000
#define kPDKbdPWMPower      0x278               /* ps_fpwm1 */

#define kPDKbdPWMControl    0x00
#define kPDKbdPWMOffCycles  0x18
#define kPDKbdPWMOnCycles   0x1c
#define kPDKbdPWMOn         0x4021u             /* enable, output enable, take the new cycles */
#define kPDKbdPWMPeriod     960u                /* 40 us at 24 MHz */
#define kPDKbdLightDefault  40u
#define kPDKbdLightStep     10u

/* the eye sees half the light as much more than half as bright, so a step is a square */
static inline uint32_t
PDKbdLightCycles(uint32_t percent)
{
    uint32_t p = percent > 100 ? 100 : percent;
    uint32_t on = kPDKbdPWMPeriod * p * p / 10000;

    return p != 0 && on == 0 ? 1 : on;
}

/* the keyboard's report 1: modifiers, a constant, six keys, then the eject bit below seven bits of Fn */
#define kPDKbdReportID      1
#define kPDKbdReportLength  10
#define kPDKbdKeyF5         0x3e
#define kPDKbdKeyF6         0x3f

/*
 * Fn with F5 dims and with F6 brightens, as those keys did before the M4's keyboard gave them other
 * pictures. Such a press is taken out of the report, so no app sees it, until the key is let go.
 */
class PDKeyboardLightKeys {
public:
    /* the step to change the light by; report is changed in place */
    int filter(uint8_t *report, uint32_t length)
    {
        int step = 0;
        bool down[2] = { false, false };

        if (length < kPDKbdReportLength || report[0] != kPDKbdReportID) {
            return 0;
        }
        const bool fn = (report[9] >> 1) != 0;

        for (int i = 3; i < 9; i++) {
            int which = report[i] == kPDKbdKeyF5 ? 0 : report[i] == kPDKbdKeyF6 ? 1 : -1;

            if (which < 0) continue;
            down[which] = true;
            if (!fSeen[which]) {
                fSeen[which] = true;
                fTaken[which] = fn;
                if (fn) step = which == 0 ? -(int)kPDKbdLightStep : (int)kPDKbdLightStep;
            }
            if (fTaken[which]) report[i] = 0;
        }
        for (int i = 0; i < 2; i++) {
            if (!down[i]) fSeen[i] = fTaken[i] = false;
        }
        return step;
    }

private:
    bool fSeen[2], fTaken[2];
};

#endif
