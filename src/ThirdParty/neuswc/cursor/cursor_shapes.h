// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// the system's mouse pointers, drawn from their outlines at any scale: sharp on dense displays, and no theme
// files needed. The compositor draws its own arrow with it, and WindowServer (which gets a copy when it is
// built) the shapes that apps ask for
#ifndef PD_CURSOR_SHAPES_H
#define PD_CURSOR_SHAPES_H

#include <math.h>
#include <stdint.h>
#include <string.h>

enum pd_cursor_shape {
	PD_CURSOR_ARROW,
	PD_CURSOR_IBEAM,
	PD_CURSOR_IBEAM_SIDEWAYS,
	PD_CURSOR_POINTING_HAND,
	PD_CURSOR_OPEN_HAND,
	PD_CURSOR_CLOSED_HAND,
	PD_CURSOR_CROSSHAIR,
	PD_CURSOR_RESIZE_H,
	PD_CURSOR_RESIZE_V,
	PD_CURSOR_RESIZE_NWSE,
	PD_CURSOR_RESIZE_NESW,
	PD_CURSOR_NOT_ALLOWED,
	PD_CURSOR_SHAPES
};

// every image is this many points square
#define PD_CURSOR_POINTS 32

// the shape for an xcursor name, or -1
static inline int
pd_cursor_named(const char *name)
{
	static const struct {
		const char *name;
		int shape;
	} names[] = {
		{ "left_ptr", PD_CURSOR_ARROW }, { "default", PD_CURSOR_ARROW },
		{ "xterm", PD_CURSOR_IBEAM }, { "text", PD_CURSOR_IBEAM },
		{ "vertical-text", PD_CURSOR_IBEAM_SIDEWAYS },
		{ "hand2", PD_CURSOR_POINTING_HAND }, { "hand1", PD_CURSOR_POINTING_HAND },
		{ "pointer", PD_CURSOR_POINTING_HAND },
		{ "openhand", PD_CURSOR_OPEN_HAND }, { "grab", PD_CURSOR_OPEN_HAND },
		{ "closedhand", PD_CURSOR_CLOSED_HAND }, { "grabbing", PD_CURSOR_CLOSED_HAND },
		{ "crosshair", PD_CURSOR_CROSSHAIR }, { "cross", PD_CURSOR_CROSSHAIR },
		{ "sb_h_double_arrow", PD_CURSOR_RESIZE_H }, { "ew-resize", PD_CURSOR_RESIZE_H },
		{ "left_side", PD_CURSOR_RESIZE_H }, { "right_side", PD_CURSOR_RESIZE_H },
		{ "w-resize", PD_CURSOR_RESIZE_H }, { "e-resize", PD_CURSOR_RESIZE_H },
		{ "col-resize", PD_CURSOR_RESIZE_H },
		{ "sb_v_double_arrow", PD_CURSOR_RESIZE_V }, { "ns-resize", PD_CURSOR_RESIZE_V },
		{ "top_side", PD_CURSOR_RESIZE_V }, { "bottom_side", PD_CURSOR_RESIZE_V },
		{ "n-resize", PD_CURSOR_RESIZE_V }, { "s-resize", PD_CURSOR_RESIZE_V },
		{ "row-resize", PD_CURSOR_RESIZE_V },
		{ "top_left_corner", PD_CURSOR_RESIZE_NWSE }, { "bottom_right_corner", PD_CURSOR_RESIZE_NWSE },
		{ "nw-resize", PD_CURSOR_RESIZE_NWSE }, { "se-resize", PD_CURSOR_RESIZE_NWSE },
		{ "nwse-resize", PD_CURSOR_RESIZE_NWSE },
		{ "top_right_corner", PD_CURSOR_RESIZE_NESW }, { "bottom_left_corner", PD_CURSOR_RESIZE_NESW },
		{ "ne-resize", PD_CURSOR_RESIZE_NESW }, { "sw-resize", PD_CURSOR_RESIZE_NESW },
		{ "nesw-resize", PD_CURSOR_RESIZE_NESW },
		{ "not-allowed", PD_CURSOR_NOT_ALLOWED }, { "crossed_circle", PD_CURSOR_NOT_ALLOWED },
	};

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strcmp(names[i].name, name) == 0)
			return names[i].shape;
	}
	return -1;
}

// distances in points from (x, y) to an outline, below zero inside it

static inline double
pd_cursor_line(double x, double y, double ax, double ay, double bx, double by, double radius)
{
	double dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy;
	double t = l > 0 ? ((x - ax) * dx + (y - ay) * dy) / l : 0;

	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return hypot(x - ax - t * dx, y - ay - t * dy) - radius;
}

static inline double
pd_cursor_polygon(double x, double y, const double (*p)[2], int count)
{
	double nearest = 1e9;
	int inside = 0;

	for (int i = 0, j = count - 1; i < count; j = i++) {
		nearest = fmin(nearest, pd_cursor_line(x, y, p[j][0], p[j][1], p[i][0], p[i][1], 0));
		if ((p[i][1] > y) != (p[j][1] > y) &&
		    x < (p[j][0] - p[i][0]) * (y - p[i][1]) / (p[j][1] - p[i][1]) + p[i][0])
			inside = !inside;
	}
	return inside ? -nearest : nearest;
}

// the shape around its hot spot at (0, 0), y down. *marks: lines in the rim's colour on top of it
static inline double
pd_cursor_distance(int shape, double x, double y, double *marks)
{
	static const double arrow[][2] = {
		{ 0, 0 }, { 0, 16.2 }, { 3.7, 12.7 }, { 6.2, 18.5 }, { 8.7, 17.4 }, { 6.2, 11.7 }, { 11.4, 11.7 }
	};
	static const double both[][2] = {
		{ -9.5, 0 }, { -4.6, -4.4 }, { -4.6, -1 }, { 4.6, -1 }, { 4.6, -4.4 },
		{ 9.5, 0 }, { 4.6, 4.4 }, { 4.6, 1 }, { -4.6, 1 }, { -4.6, 4.4 }
	};
	const double diagonal = 0.70710678118654752;
	double d, t;

	*marks = 1e9;
	switch (shape) {
	case PD_CURSOR_IBEAM_SIDEWAYS:
		t = x, x = y, y = t;
		// fall through
	case PD_CURSOR_IBEAM:
		x = fabs(x), y = fabs(y);
		d = pd_cursor_line(x, y, 0, 0, 0, 6.6, 0.55);
		return fmin(d, pd_cursor_line(x, y, 0, 6.6, 2.6, 8, 0.55));
	case PD_CURSOR_CROSSHAIR:
		x = fabs(x), y = fabs(y);
		return fmin(pd_cursor_line(x, y, 0, 0, 0, 8.5, 0.5), pd_cursor_line(x, y, 0, 0, 8.5, 0, 0.5));
	case PD_CURSOR_RESIZE_V:
		return pd_cursor_polygon(y, x, both, 10);
	case PD_CURSOR_RESIZE_NWSE:
		return pd_cursor_polygon((x + y) * diagonal, (y - x) * diagonal, both, 10);
	case PD_CURSOR_RESIZE_NESW:
		return pd_cursor_polygon((x - y) * diagonal, (x + y) * diagonal, both, 10);
	case PD_CURSOR_RESIZE_H:
		return pd_cursor_polygon(x, y, both, 10);
	case PD_CURSOR_NOT_ALLOWED:
		d = fabs(hypot(x, y) - 7) - 1.1;
		return fmin(d, pd_cursor_line(x, y, -4.9, -4.9, 4.9, 4.9, 1.1));
	case PD_CURSOR_POINTING_HAND:
		d = pd_cursor_line(x, y, 0, 1.6, 0, 11, 1.6);                      // the finger that points
		d = fmin(d, pd_cursor_line(x, y, 3.3, 7.4, 3.3, 11, 1.6));
		d = fmin(d, pd_cursor_line(x, y, 6.4, 8.1, 6.4, 11, 1.6));
		d = fmin(d, pd_cursor_line(x, y, 9.3, 9.2, 9.2, 12.4, 1.5));
		d = fmin(d, pd_cursor_line(x, y, -4, 9.8, -0.6, 14, 1.55));        // the thumb
		d = fmin(d, pd_cursor_line(x, y, 2.5, 13.4, 6.7, 13.4, 4));        // the palm
		*marks = fmin(pd_cursor_line(x, y, 1.65, 7.6, 1.65, 10.6, 0.35),
		              fmin(pd_cursor_line(x, y, 4.85, 8.2, 4.85, 10.6, 0.35),
		                   pd_cursor_line(x, y, 7.9, 9.2, 7.9, 10.8, 0.35)));
		return d;
	case PD_CURSOR_OPEN_HAND:
		d = pd_cursor_line(x, y, -4.3, -4.6, -2.9, 1, 1.5);
		d = fmin(d, pd_cursor_line(x, y, -1.1, -6.6, -0.6, 1, 1.5));
		d = fmin(d, pd_cursor_line(x, y, 2.2, -6.1, 2, 1, 1.5));
		d = fmin(d, pd_cursor_line(x, y, 5.4, -3.9, 4.7, 2, 1.45));
		d = fmin(d, pd_cursor_line(x, y, -7, 0.6, -3.2, 5, 1.5));
		d = fmin(d, pd_cursor_line(x, y, -0.9, 3.6, 2.2, 3.6, 4));
		*marks = fmin(pd_cursor_line(x, y, -2.55, -4, -1.95, 0, 0.35),
		              fmin(pd_cursor_line(x, y, 0.6, -5, 0.65, 0, 0.35),
		                   pd_cursor_line(x, y, 3.75, -3.4, 3.4, 0.2, 0.35)));
		return d;
	case PD_CURSOR_CLOSED_HAND:
		d = pd_cursor_line(x, y, -3.6, -1.8, -3, 1, 1.5);
		d = fmin(d, pd_cursor_line(x, y, -0.7, -2.7, -0.6, 1, 1.5));
		d = fmin(d, pd_cursor_line(x, y, 2.2, -2.5, 2, 1, 1.5));
		d = fmin(d, pd_cursor_line(x, y, 4.9, -1.5, 4.6, 2, 1.45));
		d = fmin(d, pd_cursor_line(x, y, -5.2, 2, -3, 4.6, 1.5));
		d = fmin(d, pd_cursor_line(x, y, -0.9, 3.4, 2.2, 3.4, 4));
		*marks = fmin(pd_cursor_line(x, y, -2.15, -1.6, -1.95, 0.4, 0.35),
		              fmin(pd_cursor_line(x, y, 0.75, -2, 0.7, 0.4, 0.35),
		                   pd_cursor_line(x, y, 3.5, -1.5, 3.35, 0.4, 0.35)));
		return d;
	default:
		return pd_cursor_polygon(x, y, arrow, 7);
	}
}

// how much of a pixel an edge at that many pixels from its middle leaves covered
static inline double
pd_cursor_cover(double pixels)
{
	return pixels <= -0.5 ? 1 : pixels >= 0.5 ? 0 : 0.5 - pixels;
}

// a square of PD_CURSOR_POINTS * scale pixels, ARGB8888 with the colours multiplied by alpha. The hot spot is in points
static inline void
pd_cursor_draw(int shape, uint32_t scale, uint32_t *pixels, int32_t *hot_x, int32_t *hot_y)
{
	const uint32_t side = PD_CURSOR_POINTS * scale;
	const int hand = shape == PD_CURSOR_POINTING_HAND || shape == PD_CURSOR_OPEN_HAND || shape == PD_CURSOR_CLOSED_HAND;
	const int thin = shape == PD_CURSOR_IBEAM || shape == PD_CURSOR_IBEAM_SIDEWAYS || shape == PD_CURSOR_CROSSHAIR;
	const double rim = hand ? 0.95 : thin ? 0.8 : 1.15;
	const double fill = hand ? 1 : 0;

	*hot_x = shape == PD_CURSOR_ARROW ? 4 : shape == PD_CURSOR_POINTING_HAND ? 10 : PD_CURSOR_POINTS / 2;
	*hot_y = shape == PD_CURSOR_ARROW || shape == PD_CURSOR_POINTING_HAND ? 4 : PD_CURSOR_POINTS / 2;
	for (uint32_t j = 0; j < side; j++) {
		for (uint32_t i = 0; i < side; i++) {
			// thin lines go through the middle of a pixel, not between two
			const double shift = thin && scale == 1 ? 0.5 : 0;
			const double x = (i + 0.5) / scale - *hot_x - shift, y = (j + 0.5) / scale - *hot_y - shift;
			double marks, unused;
			const double d = pd_cursor_distance(shape, x, y, &marks);
			const double inside = pd_cursor_cover(d * scale);
			const double all = pd_cursor_cover((d - rim) * scale);
			const double marked = inside * pd_cursor_cover(marks * scale);
			// a soft shadow a point below
			const double far = pd_cursor_distance(shape, x, y - 1, &unused) - rim;
			const double shade = (thin ? 0.12 : 0.28) * (far <= 0 ? 1 : far >= 2 ? 0 : (1 - far / 2) * (1 - far / 2));
			const double alpha = all + (1 - all) * shade;
			double light = (inside - marked) * fill + (all - inside + marked) * (1 - fill);

			light = light < 0 ? 0 : light > alpha ? alpha : light;
			const uint32_t a = (uint32_t)(alpha * 255 + 0.5), c = (uint32_t)(light * 255 + 0.5);
			pixels[j * side + i] = a << 24 | c << 16 | c << 8 | c;
		}
	}
}

#endif
