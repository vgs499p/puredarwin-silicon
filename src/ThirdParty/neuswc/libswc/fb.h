#ifndef SWC_FB_H
#define SWC_FB_H

#include "backend.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wl_list;
struct wld_buffer;
struct pixman_region32;

struct swc_fb {
	struct swc_backend backend;
	uint32_t width;
	uint32_t height;
	uint32_t *pixels;
	size_t pitch;
	// rows the last fb_present changed, every row when damage_y1 >= damage_y2
	uint32_t damage_y1, damage_y2;
};

extern struct swc_fb swc_fb;

bool fb_initialize(void);
void fb_finalize(void);
bool fb_create_screens(struct wl_list *screens);
bool fb_present(struct wld_buffer *buffer, int32_t x, int32_t y);
bool fb_set_mode(uint32_t mode_id);
// the framebuffer switched to another mode by itself (displaymode, Settings), the screen follows it
void fb_display_mode_changed(uint32_t mode_id);
#if defined(PD_VIRTIO_CURSOR) || defined(ENABLE_DARWIN_FB)
bool fb_hardware_cursor_active(void);
bool fb_set_hardware_cursor(struct wld_buffer *buffer, int32_t hotspot_x,
                            int32_t hotspot_y);
void fb_move_hardware_cursor(int32_t x, int32_t y, int32_t hotspot_x,
                             int32_t hotspot_y);
#endif
// what changed on screen in the frame about to be presented, NULL for everything
void fb_set_damage(const struct pixman_region32 *damage);
// marks where a frame's work starts, for ARGON_GFX_STATS
void fb_frame_begin(void);

#ifdef __PUREDARWIN__
// a window's content, which a GPU renderer keeps. key is the window, region is in buffer pixels; no-ops on the CPU
void fb_source_begin(const void *key);
void fb_source_end(void);
void fb_source_changed(const void *key, const struct pixman_region32 *region);
void fb_source_gone(const void *key);
// how long the next frame should wait, in ms: the display shows 60 a second, and says nothing about when
int fb_frame_delay(void);
#endif

// a framebuffer mode: its id for the driver and its size
struct fb_mode {
	uint32_t id;
	uint32_t width, height;
	bool current;
};

bool framebuffer_initialize(struct swc_fb *fb);
void framebuffer_finalize(struct swc_fb *fb);
bool framebuffer_present(struct swc_fb *fb);
const char *framebuffer_name(void);
// the display's wl_output subpixel order, 0 (unknown) unless its driver says
int framebuffer_subpixel(void);
// direct scanout of a GPU resource, only where the framebuffer driver offers it
bool framebuffer_gpu_scanout_available(void);
bool framebuffer_gpu_pci_id(char *out, size_t size);
bool framebuffer_set_scanout_resource(uint32_t resource, uint32_t width, uint32_t height);
bool framebuffer_present_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
// a flip pair the GPU can render into: dma-buf fds of both buffers, then flips by index
int framebuffer_scanout_dmabufs(int *fds, uint32_t *width, uint32_t *height, uint32_t *pitch);
int framebuffer_back_index(void);
#ifdef __PUREDARWIN__
int framebuffer_acquire_back(int index);
void framebuffer_cancel_back(int index);
#endif
bool framebuffer_flip(int index);
#ifdef __PUREDARWIN__
// the display's own memory from the GPU's driver, as a dma-buf and (until unmapped) for the CPU to look at; -1 if not
int framebuffer_screen_dmabuf(const char *node, uint32_t *width, uint32_t *height, uint32_t *pitch, uint32_t *fourcc,
                              const uint32_t **pixels);
void framebuffer_screen_unmap(const uint32_t *pixels, uint32_t pitch, uint32_t height);
#endif
bool framebuffer_reattach(struct swc_fb *fb);
// the displays past the first, each its own framebuffer, frames copied in on the cpu
int framebuffer_extra_count(void);
// the presenter's hardware cursor on the first display (fb_darwin.c)
bool framebuffer_cursor_image(const uint32_t *pixels, uint32_t width, uint32_t height);
bool framebuffer_cursor_move(int32_t x, int32_t y);
bool framebuffer_extra_size(int i, uint32_t *width, uint32_t *height);
bool framebuffer_extra_present(int i, const uint32_t *pixels, size_t pitch, uint32_t width, uint32_t height);
// display i's own flip pair, for a GL compositor that draws straight into it
int framebuffer_extra_scanout_dmabufs(int i, int *fds, uint32_t *width, uint32_t *height, uint32_t *pitch);
int framebuffer_extra_back_index(int i);
bool framebuffer_extra_acquire_back(int i, int index);
bool framebuffer_extra_flip(int i, int index);
int framebuffer_modes(struct fb_mode *modes, int max);
bool framebuffer_set_mode(struct swc_fb *fb, uint32_t mode_id);
// SWC_SCALE=2 says the display is dense: a mode that is also there at half its size is drawn at 2x
uint32_t fb_mode_scale(uint32_t width, uint32_t height);

#endif
