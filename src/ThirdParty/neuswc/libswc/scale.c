// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MIT
#include "scale.h"
#include "util.h"

#include <string.h>

void
region_scale(pixman_region32_t *dst, const pixman_region32_t *src, uint32_t by, uint32_t div)
{
	int count;
	const pixman_box32_t *boxes = pixman_region32_rectangles((pixman_region32_t *)src, &count);
	pixman_box32_t fixed[64], *out = fixed;
	const int32_t m = (int32_t)by, d = (int32_t)div;

	if (m == d) {
		if (dst != src)
			pixman_region32_copy(dst, (pixman_region32_t *)src);
		return;
	}
	if (count > (int)ARRAY_LENGTH(fixed) && !(out = malloc((size_t)count * sizeof(*out)))) {
		// too much is drawn rather than too little
		fixed[0] = *pixman_region32_extents((pixman_region32_t *)src);
		boxes = fixed;
		out = fixed;
		count = 1;
	}
	for (int i = 0; i < count; i++) {
		int64_t x1 = (int64_t)boxes[i].x1 * m, y1 = (int64_t)boxes[i].y1 * m;
		int64_t x2 = (int64_t)boxes[i].x2 * m, y2 = (int64_t)boxes[i].y2 * m;

		// down and up to a whole point, also left of zero
		x1 = x1 >= 0 ? x1 / d : -((-x1 + d - 1) / d);
		y1 = y1 >= 0 ? y1 / d : -((-y1 + d - 1) / d);
		x2 = x2 >= 0 ? (x2 + d - 1) / d : -(-x2 / d);
		y2 = y2 >= 0 ? (y2 + d - 1) / d : -(-y2 / d);
		out[i].x1 = (int32_t)MAX(x1, INT32_MIN);
		out[i].y1 = (int32_t)MAX(y1, INT32_MIN);
		out[i].x2 = (int32_t)MIN(x2, INT32_MAX);
		out[i].y2 = (int32_t)MIN(y2, INT32_MAX);
	}
	// rounding can make boxes meet, init_rects sorts that out
	pixman_region32_fini(dst);
	pixman_region32_init_rects(dst, out, count);
	if (out != fixed)
		free(out);
}

// the average of a square of pixels, premultiplied alpha included
static uint32_t
average(const uint8_t *src, size_t pitch, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t n)
{
	uint32_t sum[4] = { 0 }, count = 0;

	for (uint32_t j = y; j < y + n && j < height; j++) {
		const uint32_t *row = (const uint32_t *)(src + (size_t)j * pitch);

		for (uint32_t i = x; i < x + n && i < width; i++, count++) {
			for (int c = 0; c < 4; c++)
				sum[c] += (row[i] >> (8 * c)) & 0xff;
		}
	}
	if (!count)
		return 0;
	return sum[0] / count | (sum[1] / count) << 8 | (sum[2] / count) << 16 | (sum[3] / count) << 24;
}

void
pixels_rescale(uint32_t *dst, size_t dst_pitch, uint32_t dst_width, uint32_t dst_height, uint32_t dst_scale,
               const uint32_t *src, size_t src_pitch, uint32_t src_width, uint32_t src_height, uint32_t src_scale,
               const pixman_box32_t *points)
{
	const uint32_t up = dst_scale / src_scale, down = src_scale / dst_scale;
	const uint32_t x1 = (uint32_t)MAX(points->x1, 0) * dst_scale, y1 = (uint32_t)MAX(points->y1, 0) * dst_scale;
	uint32_t x2 = (uint32_t)MIN((int64_t)MAX(points->x2, 0) * dst_scale, dst_width);
	uint32_t y2 = (uint32_t)MIN((int64_t)MAX(points->y2, 0) * dst_scale, dst_height);

	if (up >= 1) {
		x2 = (uint32_t)MIN(x2, (uint64_t)src_width * up);
		y2 = (uint32_t)MIN(y2, (uint64_t)src_height * up);
	} else {
		x2 = MIN(x2, buffer_points(src_width, down));
		y2 = MIN(y2, buffer_points(src_height, down));
	}
	if (x1 >= x2)
		return;
	for (uint32_t y = y1; y < y2; y++) {
		uint32_t *to = (uint32_t *)((uint8_t *)dst + (size_t)y * dst_pitch);

		if (up > 1 && y > y1 && y % up != 0) {
			// the same source row again
			memcpy(to + x1, (uint32_t *)((uint8_t *)dst + (size_t)(y - 1) * dst_pitch) + x1, (size_t)(x2 - x1) * 4);
		} else if (up >= 1) {
			const uint32_t *from = (const uint32_t *)((const uint8_t *)src + (size_t)(y / up) * src_pitch);

			for (uint32_t x = x1; x < x2; x++)
				to[x] = from[x / up];
		} else {
			for (uint32_t x = x1; x < x2; x++)
				to[x] = average((const uint8_t *)src, src_pitch, x * down, y * down, src_width, src_height, down);
		}
	}
}

bool
buffer_rescale(struct wld_buffer *dst, uint32_t dst_scale, struct wld_buffer *src, uint32_t src_scale,
               const pixman_region32_t *points)
{
	int count;
	const pixman_box32_t *boxes = pixman_region32_rectangles((pixman_region32_t *)points, &count);

	if (!wld_map(src))
		return false;
	if (!wld_map(dst)) {
		wld_unmap(src);
		return false;
	}
	for (int i = 0; i < count; i++)
		pixels_rescale(dst->map, dst->pitch, dst->width, dst->height, dst_scale, src->map, src->pitch, src->width,
		               src->height, src_scale, &boxes[i]);
	wld_unmap(dst);
	wld_unmap(src);
	return true;
}

void
paint_fill_region(struct wld_renderer *renderer, uint32_t color, pixman_region32_t *region)
{
	pixman_region32_t pixels;

	pixman_region32_init(&pixels);
	region_scale(&pixels, region, swc.scale, 1);
	wld_fill_region(renderer, color, &pixels);
	pixman_region32_fini(&pixels);
}

void
paint_fill_rectangle(struct wld_renderer *renderer, uint32_t color, int32_t x, int32_t y, uint32_t width,
                     uint32_t height)
{
	wld_fill_rectangle(renderer, color, px(x), px(y), width * swc.scale, height * swc.scale);
}

void
paint_copy_region(struct wld_renderer *renderer, struct wld_buffer *buffer, int32_t x, int32_t y,
                  pixman_region32_t *region)
{
	pixman_region32_t pixels;

	pixman_region32_init(&pixels);
	region_scale(&pixels, region, swc.scale, 1);
	wld_copy_region(renderer, buffer, px(x), px(y), &pixels);
	pixman_region32_fini(&pixels);
}

void
paint_blend_region(struct wld_renderer *renderer, struct wld_buffer *buffer, int32_t x, int32_t y,
                   pixman_region32_t *region)
{
	pixman_region32_t pixels;

	pixman_region32_init(&pixels);
	region_scale(&pixels, region, swc.scale, 1);
	wld_blend_region(renderer, buffer, px(x), px(y), &pixels);
	pixman_region32_fini(&pixels);
}

void
paint_blend_region_rounded(struct wld_renderer *renderer, struct wld_buffer *buffer, int32_t x, int32_t y,
                           pixman_region32_t *region, uint32_t radius)
{
	pixman_region32_t pixels;

	pixman_region32_init(&pixels);
	region_scale(&pixels, region, swc.scale, 1);
	wld_blend_region_rounded(renderer, buffer, px(x), px(y), &pixels, radius * swc.scale);
	pixman_region32_fini(&pixels);
}

void
paint_shadow(struct wld_renderer *renderer, pixman_region32_t *region, int32_t x, int32_t y, uint32_t w, uint32_t h,
             uint32_t radius, uint32_t blur, int32_t offset_y, uint8_t alpha)
{
	const uint32_t s = swc.scale;
	pixman_region32_t pixels;

	pixman_region32_init(&pixels);
	region_scale(&pixels, region, s, 1);
	wld_draw_shadow(renderer, &pixels, px(x), px(y), w * s, h * s, radius * s, blur * s, px(offset_y), alpha);
	pixman_region32_fini(&pixels);
}

void
paint_blur_region(struct wld_renderer *renderer, pixman_region32_t *region, uint32_t radius)
{
	pixman_region32_t pixels;

	pixman_region32_init(&pixels);
	region_scale(&pixels, region, swc.scale, 1);
	wld_blur_region(renderer, &pixels, radius * swc.scale);
	pixman_region32_fini(&pixels);
}
