/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause */
/*
 * What PDAppleAGX offers to a graphics driver, in C: programs (address spaces), queues and jobs.
 * callPlatformFunction(kPDAGXGPUFunction, false, &gpu, ...) stores a const struct PDAGXGPU * once the
 * GPU takes jobs. Any thread may call these; they may sleep.
 */
#ifndef PDAGXGPU_H
#define PDAGXGPU_H

#include <stdint.h>

#define kPDAGXGPUFunction       "pd-agx-gpu"
#define kPDAGXGPUVersion        3u

enum {
    kPDAGXDone = 0,
    kPDAGXInvalid = 1,          /* the caller's mistake. Nothing changed */
    kPDAGXNoMemory = 2,         /* no memory, or no program or queue left. Nothing changed */
    kPDAGXNotYet = 3,           /* the time was up, or the queue is full until a job finishes */
    kPDAGXLost = 4              /* the GPU stopped, and runs nothing until the next start of the machine */
};

struct PDAGXDescription {
    uint32_t chip;              /* 0x8132 */
    uint32_t generation;        /* 16 */
    uint32_t variant;           /* 'G' */
    uint32_t revision;          /* 0x10 is B0 */
    uint32_t coreMask;
    uint32_t coresPerCluster;
    uint32_t maxKHz;
    uint32_t pageSize;
    uint64_t start, end;        /* addresses a program may use, less the ranges below */
    uint64_t kernelSize;        /* how much of them each program leaves to the driver, at a multiple of kernelAlign */
    uint64_t kernelAlign;
    uint64_t reservedStart, reservedEnd;
    uint64_t drawBase;          /* programs that draw have their kernelSize in the 4 GB from here, all at one place */
    uint64_t drawStart, drawEnd; /* the driver's too */
    uint64_t programBase;       /* shaders are the 4 GB from here on, in every program */
    uint32_t queueJobs;         /* how many jobs a queue holds */
    uint32_t attachments;       /* how many a job may have */
    uint32_t softFaults;        /* 1: shaders read 0 where nothing is mapped, and what they write there is lost */
};

struct PDAGXGPU {
    uint32_t version;
    void *context;
    void (*describe)(void *context, struct PDAGXDescription *description);
    int (*openProgram)(void *context, uint64_t kernel, uint32_t *program);
    /* with its queues closed. What map() added is gone with it */
    void (*closeProgram)(void *context, uint32_t program);
    /* memory of the caller's, in whole pages, where nothing is mapped yet. It stays the caller's */
    int (*map)(void *context, uint32_t program, uint64_t address, uint64_t physical, uint64_t size, int writable);
    /* all of it must be mapped. Once this returns, the GPU cannot reach it any more */
    int (*unmap)(void *context, uint32_t program, uint64_t address, uint64_t size);
    int (*openQueue)(void *context, uint32_t program, uint32_t *queue);
    /* waits for its jobs */
    void (*closeQueue)(void *context, uint32_t queue);
    /*
     * a struct drm_asahi_cmd_compute, and struct drm_asahi_attachments of asahi_drm.h.
     * after: two earlier jobs of this queue that must be done before it starts, or 0. Others may still run.
     * *job is its number in this queue, for wait(): 1, 2, 3...
     */
    int (*compute)(void *context, uint32_t queue, const void *command, const void *attachments, uint32_t count,
        const uint64_t after[2], uint64_t *job);
    /* a struct drm_asahi_cmd_render */
    int (*render)(void *context, uint32_t queue, const void *command, const uint64_t after[2], uint64_t *job);
    /* once a job is done, so are all before it */
    int (*wait)(void *context, uint32_t queue, uint64_t job, uint32_t milliseconds);
    /*
     * when a queue's newest job, which must be done, started and ended by the system's 24 MHz counter. 0 where
     * the GPU did not say. A drawing's vertex half and fragment half; or a compute job, and two zeroes.
     */
    int (*times)(void *context, uint32_t queue, uint64_t job, uint64_t times[4]);
};

#endif
