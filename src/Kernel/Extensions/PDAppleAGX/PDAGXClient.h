// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAGXClient - keeps the programs and queues that graphics drivers open (PDAGXGPU.h), over an add-on.
 * One call at a time. Runs in the kernel and over a model: addons-gpl/PDAppleAGXStart/test.sh.
 */
#ifndef PDAGXCLIENT_H
#define PDAGXCLIENT_H

#include "PDAGXGPU.h"
#include "PDAGXRunner.h"

class PDAGXClient
{
public:
    static const uint32_t kQueueWords = 64;     /* 8 bytes each: what an add-on may ask for */

    /* after the add-on's start() */
    bool open(PDAGXRunner *runner, const PDAGXAddOn *addOn, const PDAGXServices *services);
    bool lost(void) const { return fLost; }

    void describe(PDAGXDescription *description) const;
    int openProgram(uint64_t kernel, uint32_t *program);
    int closeProgram(uint32_t program);
    int map(uint32_t program, uint64_t address, uint64_t physical, uint64_t size, bool writable);
    int unmap(uint32_t program, uint64_t address, uint64_t size);
    int openQueue(uint32_t program, uint32_t *queue);
    int closeQueue(uint32_t queue);             /* kPDAGXNotYet while it has jobs */
    int closeIfDone(uint32_t queue, uint64_t) { return closeQueue(queue); }
    int compute(uint32_t queue, const void *command, const void *attachments, uint32_t count, const uint64_t after[2],
        uint64_t *job);
    int render(uint32_t queue, const void *command, const uint64_t after[2], uint64_t *job);
    int finished(uint32_t queue, uint64_t job); /* kPDAGXNotYet until that one is */
    int times(uint32_t queue, uint64_t job, uint64_t times[4]);

private:
    struct Program { bool open; uint32_t queues; uint64_t kernel; };
    struct Queue { bool open; uint32_t program; uint64_t jobs, finished; uint64_t memory[kQueueWords]; };

    PDAGXRunner *fRunner;
    const PDAGXAddOn *fAddOn;
    const PDAGXServices *fServices;
    bool fLost;
    Program fPrograms[PDAGXSpace::kSpaces];
    Queue fQueues[kPDAGXQueues];

    bool isProgram(uint32_t p) const { return p >= PDAGXSpace::kProgram0 && p < PDAGXSpace::kSpaces && fPrograms[p].open; }
    bool isQueue(uint32_t q) const { return q < kPDAGXQueues && fQueues[q].open; }
    bool allowed(uint32_t program, uint64_t address, uint64_t size) const;
    int sent(uint32_t queue, int result, uint64_t *job);
    int gone(void) { fLost = true; return kPDAGXLost; }
};

#endif
