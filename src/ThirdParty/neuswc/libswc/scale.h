// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MIT
// the display's scale: how many pixels a point of the desktop is wide. Positions, sizes and damage are
// points everywhere in the compositor; only what is drawn goes through here and becomes pixels
#ifndef SWC_SCALE_H
#define SWC_SCALE_H

#include "internal.h"

#include <pixman.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wld/wld.h>

static inline int32_t
px(int32_t points)
{
	return points * (int32_t)swc.scale;
}

// a buffer dimension in points
static inline uint32_t
buffer_points(uint32_t pixels, uint32_t buffer_scale)
{
	return buffer_scale > 1 ? (pixels + buffer_scale - 1) / buffer_scale : pixels;
}

// dst takes src times by, and then divided by div with partly covered points kept
void region_scale(pixman_region32_t *dst, const pixman_region32_t *src, uint32_t by, uint32_t div);

// src's pixels at another scale in dst, for the region given in points
bool buffer_rescale(struct wld_buffer *dst, uint32_t dst_scale, struct wld_buffer *src, uint32_t src_scale,
                    const pixman_region32_t *points);
void pixels_rescale(uint32_t *dst, size_t dst_pitch, uint32_t dst_width, uint32_t dst_height, uint32_t dst_scale,
                    const uint32_t *src, size_t src_pitch, uint32_t src_width, uint32_t src_height,
                    uint32_t src_scale, const pixman_box32_t *points);

// wld's drawing with everything in points, except the buffers, which already have the display's pixels
void paint_fill_region(struct wld_renderer *renderer, uint32_t color, pixman_region32_t *region);
void paint_fill_rectangle(struct wld_renderer *renderer, uint32_t color, int32_t x, int32_t y, uint32_t width,
                          uint32_t height);
void paint_copy_region(struct wld_renderer *renderer, struct wld_buffer *buffer, int32_t x, int32_t y,
                       pixman_region32_t *region);
void paint_blend_region(struct wld_renderer *renderer, struct wld_buffer *buffer, int32_t x, int32_t y,
                        pixman_region32_t *region);
void paint_blend_region_rounded(struct wld_renderer *renderer, struct wld_buffer *buffer, int32_t x, int32_t y,
                                pixman_region32_t *region, uint32_t radius);
void paint_shadow(struct wld_renderer *renderer, pixman_region32_t *region, int32_t x, int32_t y, uint32_t w,
                  uint32_t h, uint32_t radius, uint32_t blur, int32_t offset_y, uint8_t alpha);
void paint_blur_region(struct wld_renderer *renderer, pixman_region32_t *region, uint32_t radius);

#endif
