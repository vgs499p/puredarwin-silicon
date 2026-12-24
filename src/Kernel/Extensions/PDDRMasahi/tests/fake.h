/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause */
/* the driver on this Mac, as a test sees it. fake.c has the parts of the kernel it stands on */
#ifndef PD_ASAHI_FAKE_H
#define PD_ASAHI_FAKE_H
#include <stddef.h>
#include <stdint.h>
#include "../../PDAppleAGX/PDAGXGPU.h"
#ifdef __cplusplus
extern "C" {
#endif

int fake_probe(const struct PDAGXGPU *gpu);
void *fake_open(void);
void fake_close(void *file);
/* the number as Mesa sends it, with its direction and size */
int fake_ioctl(void *file, unsigned long command, void *data);
int fake_mmap(void *file, uint64_t offset, size_t size, uint32_t *pages, unsigned *wimg, void (**release)(void *),
    void **arg);
int fake_gem_close(void *file, uint32_t handle);
uint32_t fake_syncobj(void *file, int ready);
/* the last point that was reached, or 1 for one without a timeline */
uint64_t fake_syncobj_value(void *file, uint32_t handle);
/* what is allocated or referenced and must be 0 in the end */
extern long fake_live;
/* > 0: the allocation this many from now fails */
extern long fake_fail;
/* what the display's driver says of its memory: an errno, or 0 and the rest */
extern struct fake_screen { int error; uint64_t phys; uint32_t width, height, pitch, deep; } fake_screen;
/* the test's: memory the GPU can reach */
void *pdos_malloc_contig(size_t size, size_t align, uint64_t max, uint64_t *phys);
void pdos_free_contig(void *va, size_t size);

#ifdef __cplusplus
}
#endif
#endif
