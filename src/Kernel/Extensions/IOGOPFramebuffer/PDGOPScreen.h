// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDGOPScreen.h - the firmware's framebuffer itself, for a GPU driver to draw into. There is one buffer and it is
 * on screen, so what is drawn shows at once.
 * IOGOPFramebuffer: callPlatformFunction(kPDGOPScreenFunction, false, PDGOPScreen *, ...) fills it in. Each call also
 * tells the framebuffer that what it last wrote there may be drawn over: its next frame is written whole.
 */
#ifndef PDGOPSCREEN_H
#define PDGOPSCREEN_H

#include <stdint.h>

#define kPDGOPScreenFunction    "pd-gop-screen"

struct PDGOPScreen {
    uint64_t physical;
    uint32_t width, height, pitch;
    uint32_t deep;      /* 1: x2r10g10b10, 0: x8r8g8b8 */
};

#endif
