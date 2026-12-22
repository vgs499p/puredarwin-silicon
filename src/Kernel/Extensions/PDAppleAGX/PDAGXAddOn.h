/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause */
/*
 * What PDAppleAGX offers to a separate component that knows the settings and the commands its firmware
 * wants, and what that component offers back. It hands its PDAGXAddOn to
 * callPlatformFunction(kPDAGXAddOnFunction). PDAppleAGX makes one call at a time, with the firmware
 * running and the address spaces open.
 */
#ifndef PDAGXADDON_H
#define PDAGXADDON_H

#include <stdint.h>

#define kPDAGXAddOnFunction     "pd-agx-add-on"
#define kPDAGXAddOnVersion      3u

struct PDAGXState {
    uint64_t hz, alternateHz;
    uint32_t coreUV, sramUV, index[2];
};

struct PDAGXServices {
    uint32_t version;
    uint32_t stateCount;
    const struct PDAGXState *states;    /* slowest first */
    uint32_t revision;                  /* bits 15:8 of the GPU's version register */
    uint32_t coreMask;
    uint32_t memoryChannels;            /* a bit for each one in use, or 0 when the loader does not say */
    uint32_t random;

    void *context;
    /* spaces and kinds are PDAGXSpace's. These return 0 when it failed, with the reason logged */
    int (*map)(void *context, uint32_t space, uint64_t address, uint64_t physical, uint64_t size, uint32_t kind);
    int (*back)(void *context, uint32_t space, uint64_t address, uint64_t size, uint32_t kind);
    int (*alias)(void *context, uint32_t space, uint64_t address, uint64_t firmware, uint64_t size, uint32_t kind);
    int (*write)(void *context, uint32_t space, uint64_t address, const void *data, uint32_t length);
    int (*read)(void *context, uint32_t space, uint64_t address, void *data, uint32_t length);
    /* takes back what map, alias or, with freeing, back did */
    int (*unmap)(void *context, uint32_t space, uint64_t address, uint64_t size, int freeing);
    int (*install)(void *context, uint32_t space);
    int (*release)(void *context, uint32_t space);
    void (*publish)(void *context);
    int (*send)(void *context, uint32_t endpoint, uint64_t message);
    /* answers the firmware and waits a millisecond; 0 once it has crashed */
    int (*wait)(void *context);
    uint32_t (*readRegister)(void *context, uint32_t offset);
    void (*writeRegister)(void *context, uint32_t offset, uint32_t value);
    void (*log)(void *context, const char *text, uint32_t length);
};

#define kPDAGXBusy              (-2)    /* nothing happened; ask again once a job has finished */
#define kPDAGXRefused           (-3)    /* nothing happened; the command makes no sense */
#define kPDAGXNoRoom            (-4)    /* nothing happened; no memory for it */

/*
 * All of these return 0 when it worked, one of the three above, or the number of the step that failed. After a
 * failed progress() the GPU does not run anything any more.
 *
 * A program is an address space (PDAGXSpace's, kProgram0 or later) whose owner keeps three ranges free:
 * kPDAGXKernelSize bytes at a multiple of 4 MB, `kernel`, and everything between kPDAGXReservedStart
 * and kPDAGXReservedEnd, and between kPDAGXDrawStart and kPDAGXDrawEnd. Drawing also needs `kernel` to
 * be in the 4 GB from kPDAGXDrawBase on, and at the same place in all programs.
 */
#define kPDAGXKernelSize        0x50000000ull
#define kPDAGXReservedStart     0x7000000000ull
#define kPDAGXReservedEnd       0x7700000000ull
#define kPDAGXDrawBase          0x1000000000ull
#define kPDAGXDrawStart         0x1000060000ull
#define kPDAGXDrawEnd           0x1004000000ull
#define kPDAGXQueues            32u
#define kPDAGXAttachments       16u
#define kPDAGXProgramBase       0x10000000000ull    /* where every queue finds its shaders */
#define kPDAGXQueueJobs         32u     /* how many one queue takes before the first has to finish */

struct PDAGXAddOn {
    uint32_t version;
    uint32_t queueBytes;                /* how much memory `queue` is: zeroed, and at a multiple of 8 */
    /* gives the firmware its settings; once, before anything else */
    int (*start)(const struct PDAGXServices *services);
    int (*openProgram)(const struct PDAGXServices *services, uint32_t space, uint64_t kernel);
    int (*closeProgram)(const struct PDAGXServices *services, uint32_t space, uint64_t kernel);
    /* number: below kPDAGXQueues, and no two open queues have the same */
    int (*openQueue)(const struct PDAGXServices *services, void *queue, uint32_t number, uint32_t space,
        uint64_t kernel);
    /* with every job finished */
    int (*closeQueue)(const struct PDAGXServices *services, void *queue);
    /* command: a struct drm_asahi_cmd_compute of asahi_drm.h, checked by nobody else for its addresses */
    /* attachments: up to kPDAGXAttachments of its struct drm_asahi_attachment */
    /* after: two jobs of this queue, counted from 1, that it starts after; or 0. Others may still run */
    int (*compute)(const struct PDAGXServices *services, void *queue, const void *command, const void *attachments,
        uint32_t count, const uint64_t after[2]);
    /* command: a struct drm_asahi_cmd_render */
    int (*render)(const struct PDAGXServices *services, void *queue, const void *command, const uint64_t after[2]);
    /* reads what the firmware reported; *finished is how many of this queue's jobs are, since it opened */
    int (*progress)(const struct PDAGXServices *services, void *queue, uint64_t *finished);
    /* once the newest job is done: when it started and ended by the 24 MHz counter, 0 where that is not known.
     * A drawing's vertex half and fragment half; or a compute job, and two zeroes */
    int (*times)(const struct PDAGXServices *services, const void *queue, uint64_t job, uint64_t times[4]);
    /* two small jobs in a program of their own, and with `draw` two drawings of nothing */
    int (*test)(const struct PDAGXServices *services, void *queue, int draw);
};

#endif
