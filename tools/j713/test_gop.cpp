// test_gop.cpp - host test for IOGOPFramebuffer's pixel conversion (PDGOPPixels.h)
// clang++ -std=c++14 -fsanitize=address,undefined -o /tmp/test_gop tools/j713/test_gop.cpp && /tmp/test_gop
// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "../../src/Kernel/Extensions/IOGOPFramebuffer/PDGOPPixels.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main()
{
	CHECK(PDGOPDeepPixel(0xffffffff) == 0x3fffffff);
	CHECK(PDGOPDeepPixel(0xff000000) == 0);
	CHECK(PDGOPDeepPixel(0x00ff0000) == 0x3ff00000);
	CHECK(PDGOPDeepPixel(0x0000ff00) == 0x000ffc00);
	CHECK(PDGOPDeepPixel(0x000000ff) == 0x000003ff);
	for (uint32_t v = 0, last = 0; v < 256; v++) {
		uint32_t d = PDGOPDeepPixel(v << 16 | v << 8 | v), c = d & 0x3ff;
		CHECK((d >> 20) == c && ((d >> 10) & 0x3ff) == c && (c >> 2) == v);
		CHECK(v == 0 || c > last);
		last = c;
	}

	CHECK(PDGOPNotchGeometry(2560, 1536, 10240) && PDGOPNotchGeometry(2560, 1600, 10240));
	CHECK(!PDGOPNotchGeometry(2560, 1664, 10240) && !PDGOPNotchGeometry(2560, 1440, 10240) &&
	    !PDGOPNotchGeometry(2880, 1600, 11520) && !PDGOPNotchGeometry(2560, 1600, 10496));

	// the M4 Air's screen, and one with padding after each row that must stay untouched
	const uint32_t W = 2560, H = 1664, guard = 0xdeadbeef;
	for (uint32_t pad = 0; pad <= 64; pad += 64) for (int doubled = 0; doubled < 2; doubled++) for (int deep = 0; deep < 2; deep++) {
		uint32_t stride = W + pad, sw = doubled ? W / 2 : W, sh = doubled ? H / 2 : H;
		std::vector<uint32_t> vram((size_t)stride * H, guard), src((size_t)sw * sh);
		for (auto &p : src) p = (uint32_t)rand() * 2654435761u;
		for (uint32_t y = 0; y < sh; y++)
			PDGOPWriteRow((uint8_t *)vram.data(), stride * 4, y, &src[(size_t)y * sw], 0, sw, doubled, deep);
		for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < stride; x++) {
			uint32_t p = x < W ? src[(size_t)(doubled ? y / 2 : y) * sw + (doubled ? x / 2 : x)] : guard;
			CHECK(vram[(size_t)y * stride + x] == (x < W && deep ? PDGOPDeepPixel(p) : p));
		}
		// a partial span changes only its own pixels
		std::vector<uint32_t> before = vram, one(sw, 0x00123456);
		PDGOPWriteRow((uint8_t *)vram.data(), stride * 4, 5, one.data(), 7, 9, doubled, deep);
		uint32_t s = doubled ? 2 : 1;
		for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < stride; x++) {
			bool in = y / s == 5 && x / s >= 7 && x / s < 9;
			CHECK(vram[(size_t)y * stride + x] == (in ? (deep ? PDGOPDeepPixel(0x00123456) : 0x00123456) : before[(size_t)y * stride + x]));
		}
	}
	// clearing above the console leaves the console alone
	std::vector<uint32_t> panel((size_t)W * H, guard);
	PDGOPClear((uint8_t *)panel.data(), (uint64_t)64 * W * 4);
	for (size_t i = 0; i < panel.size(); i++) CHECK(panel[i] == (i < (size_t)64 * W ? 0 : guard));
	PDGOPClear((uint8_t *)panel.data(), 0);
	puts("test_gop: all passed");
	return 0;
}
