// PDGOPPixels.h - how a compositor's 8-bit rows become firmware framebuffer rows, no kernel headers so
// tools/j713/test_gop.cpp can run it
// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#ifndef _PD_GOP_PIXELS_H
#define _PD_GOP_PIXELS_H

#include <stdint.h>

// the 13-inch MacBook Air's panel, and the rows of it beside the camera housing
#define kPDGOPNotchPanelWidth  2560
#define kPDGOPNotchPanelHeight 1664
#define kPDGOPNotchRows        64

// true when the console's screen is that panel with m1n1's 64 rows taken off the top: 1600 rows, or the 1536 a
// u-boot size rounded to 1 MB leaves. 1664 is a boot chain that hides nothing, which must not be moved up
static inline bool
PDGOPNotchGeometry(uint32_t width, uint32_t height, uint32_t pitch)
{
	return width == kPDGOPNotchPanelWidth && pitch == kPDGOPNotchPanelWidth * 4 && (height == 1600 || height == 1536);
}

// x8r8g8b8 to x2r10g10b10, the top two bits of each channel repeated below it so 0xff is full scale
static inline uint32_t
PDGOPDeepPixel(uint32_t p)
{
	uint32_t r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;

	return ((r << 2 | r >> 6) << 20) | ((g << 2 | g >> 6) << 10) | (b << 2 | b >> 6);
}

// pixels first to end of one source row into vram: as they are or doubled into two rows, 8 or 10 bits a channel
static inline void
PDGOPWriteRow(uint8_t *vram, uint32_t pitch, uint32_t y, const uint32_t *from, uint32_t first, uint32_t end,
    bool doubled, bool deep)
{
	if (!doubled) {
		uint32_t *row = (uint32_t *)(vram + (uint64_t)y * pitch);

		for (uint32_t x = first; x < end; x++)
			row[x] = deep ? PDGOPDeepPixel(from[x]) : from[x];
		return;
	}
	uint64_t *top = (uint64_t *)(vram + (uint64_t)(2 * y) * pitch);
	uint64_t *bottom = (uint64_t *)(vram + (uint64_t)(2 * y + 1) * pitch);

	for (uint32_t x = first; x < end; x++) {
		uint32_t p = deep ? PDGOPDeepPixel(from[x]) : from[x];
		uint64_t pair = p | (uint64_t)p << 32;

		top[x] = pair;
		bottom[x] = pair;
	}
}

/*
 * Clears whole pixels of the panel with plain stores. Where the panel lies outside the memory the kernel manages,
 * a write-combined mapping is Device memory: the DC ZVA in the kernel's bzero faults there. volatile keeps the
 * compiler from turning this loop back into a bzero.
 */
static inline void
PDGOPClear(uint8_t *vram, uint64_t length)
{
	volatile uint32_t *pixel = (volatile uint32_t *)vram;

	for (uint64_t i = 0; i < length / 4; i++)
		pixel[i] = 0;
}

#endif
