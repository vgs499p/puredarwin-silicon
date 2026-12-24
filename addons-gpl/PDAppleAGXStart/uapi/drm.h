/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MIT */
/* what asahi_drm.h needs of drm.h to be read outside the kernel */
#include <stdint.h>
#include <sys/ioctl.h>
typedef uint8_t __u8; typedef uint16_t __u16; typedef uint32_t __u32; typedef uint64_t __u64; typedef int64_t __s64;
#define DRM_COMMAND_BASE 0x40
#define DRM_IOW(nr, type) _IOW('d', nr, type)
#define DRM_IOWR(nr, type) _IOWR('d', nr, type)
