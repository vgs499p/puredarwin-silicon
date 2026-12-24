/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MIT */
/* what PDDRMasahi has besides asahi_drm.h */
#ifndef _PD_ASAHI_DRM_H_
#define _PD_ASAHI_DRM_H_

#include "drm.h"

/* far from the numbers asahi_drm.h gives out */
#define DRM_PD_ASAHI_SCREEN	0x3f

/* All out: the memory that the display shows, as a buffer. Root only; ENODEV when the GPU cannot have it */
struct drm_pd_asahi_screen {
	__u32 handle;
	__u32 width, height, pitch;
	__u32 fourcc;	/* DRM_FORMAT_XRGB2101010 or DRM_FORMAT_XRGB8888 */
	__u32 pad;
};

#define DRM_IOCTL_PD_ASAHI_SCREEN	DRM_IOWR(DRM_COMMAND_BASE + DRM_PD_ASAHI_SCREEN, struct drm_pd_asahi_screen)

#endif
