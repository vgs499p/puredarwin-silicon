// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAGXClient.h"

#define kStart          ((uint64_t)PDAGXSpace::kPage)
#define kEnd            ((1ULL << 42) - 2 * PDAGXSpace::kPage)
#define kKernelAlign    0x400000ULL
#define kSpace(p)       ((PDAGXSpace::Space)(p))

static bool
apart(uint64_t a, uint64_t aEnd, uint64_t b, uint64_t bEnd)
{
    return aEnd <= b || bEnd <= a;
}

/* whole pages in what programs may use */
static bool
usable(uint64_t address, uint64_t size)
{
    return size != 0 && ((address | size) & (PDAGXSpace::kPage - 1)) == 0 && address >= kStart && address < kEnd &&
        size <= kEnd - address && apart(address, address + size, kPDAGXReservedStart, kPDAGXReservedEnd) &&
        apart(address, address + size, kPDAGXDrawStart, kPDAGXDrawEnd);
}

bool
PDAGXClient::open(PDAGXRunner *runner, const PDAGXAddOn *addOn, const PDAGXServices *services)
{
    /* one at a time: all of it at once would not fit on a kernel stack */
    for (uint32_t i = 0; i < PDAGXSpace::kSpaces; i++) {
        fPrograms[i] = Program();
    }
    for (uint32_t i = 0; i < kPDAGXQueues; i++) {
        fQueues[i] = Queue();
    }
    fLost = false;
    fRunner = runner;
    fAddOn = addOn;
    fServices = services;
    return PDAGXRunner::fits(addOn) && addOn->queueBytes <= sizeof(fQueues[0].memory);
}

void
PDAGXClient::describe(PDAGXDescription *d) const
{
    uint64_t hz = 0;

    for (uint32_t i = 0; i < fRunner->handoff->stateCount; i++) {
        hz = fRunner->handoff->states[i].hz > hz ? fRunner->handoff->states[i].hz : hz;
    }
    *d = PDAGXDescription();
    d->chip = 0x8132;
    d->generation = 16;
    d->variant = 'G';
    d->revision = fRunner->identity->version >> 8 & 0xff;
    d->coreMask = fRunner->identity->coreMask;
    d->coresPerCluster = 10;
    d->maxKHz = (uint32_t)(hz / 1000);
    d->pageSize = PDAGXSpace::kPage;
    d->start = kStart;
    d->end = kEnd;
    d->kernelSize = kPDAGXKernelSize;
    d->kernelAlign = kKernelAlign;
    d->reservedStart = kPDAGXReservedStart;
    d->reservedEnd = kPDAGXReservedEnd;
    d->drawBase = kPDAGXDrawBase;
    d->drawStart = kPDAGXDrawStart;
    d->drawEnd = kPDAGXDrawEnd;
    d->programBase = kPDAGXProgramBase;
    d->queueJobs = kPDAGXQueueJobs;
    d->attachments = kPDAGXAttachments;
    d->softFaults = 1;      /* fault_control is 3 in the settings that the add-on gives the firmware */
}

bool
PDAGXClient::allowed(uint32_t program, uint64_t address, uint64_t size) const
{
    return isProgram(program) && usable(address, size) &&
        apart(address, address + size, fPrograms[program].kernel, fPrograms[program].kernel + kPDAGXKernelSize);
}

int
PDAGXClient::openProgram(uint64_t kernel, uint32_t *program)
{
    uint32_t p = PDAGXSpace::kProgram0;

    if (fLost) {
        return kPDAGXLost;
    }
    if (!usable(kernel, kPDAGXKernelSize) || (kernel & (kKernelAlign - 1)) != 0) {
        return kPDAGXInvalid;
    }
    while (p < PDAGXSpace::kSpaces && fPrograms[p].open) {
        p++;
    }
    if (p == PDAGXSpace::kSpaces) {
        return kPDAGXNoMemory;
    }
    if (fAddOn->openProgram(fServices, p, kernel) != 0) {
        if (!fRunner->firmware->running()) {
            return gone();
        }
        fRunner->space->release(kSpace(p));
        return kPDAGXNoMemory;
    }
    fPrograms[p].open = true;
    fPrograms[p].queues = 0;
    fPrograms[p].kernel = kernel;
    *program = p;
    return kPDAGXDone;
}

int
PDAGXClient::closeProgram(uint32_t p)
{
    if (!isProgram(p) || fPrograms[p].queues != 0) {
        return kPDAGXInvalid;
    }
    /* once the GPU is lost nobody knows what it still uses, so its memory and the number stay taken */
    if (fLost) {
        return kPDAGXLost;
    }
    if (fAddOn->closeProgram(fServices, p, fPrograms[p].kernel) != 0) {
        return gone();
    }
    fPrograms[p].open = false;
    return kPDAGXDone;
}

int
PDAGXClient::map(uint32_t program, uint64_t address, uint64_t physical, uint64_t size, bool writable)
{
    uint64_t taken;

    if (fLost) {
        return kPDAGXLost;
    }
    if (!allowed(program, address, size)) {
        return kPDAGXInvalid;
    }
    for (uint64_t done = 0; done < size; done += PDAGXSpace::kPage) {
        if (fRunner->space->translate(kSpace(program), address + done, &taken)) {
            return kPDAGXInvalid;
        }
    }
    return fRunner->space->map(kSpace(program), address, physical, size,
        writable ? PDAGXSpace::kGPU : PDAGXSpace::kGPUReadOnly) ? kPDAGXDone : kPDAGXNoMemory;
}

int
PDAGXClient::unmap(uint32_t program, uint64_t address, uint64_t size)
{
    if (!allowed(program, address, size)) {
        return kPDAGXInvalid;
    }
    /* also when the GPU is lost: the caller is about to give this memory to someone else */
    return fRunner->space->unmap(kSpace(program), address, size, false) ? kPDAGXDone : kPDAGXInvalid;
}

int
PDAGXClient::openQueue(uint32_t program, uint32_t *queue)
{
    uint32_t q = 0;

    if (fLost) {
        return kPDAGXLost;
    }
    if (!isProgram(program)) {
        return kPDAGXInvalid;
    }
    while (q < kPDAGXQueues && fQueues[q].open) {
        q++;
    }
    if (q == kPDAGXQueues) {
        return kPDAGXNoMemory;
    }
    fQueues[q] = Queue();
    if (fAddOn->openQueue(fServices, fQueues[q].memory, q, program, fPrograms[program].kernel) != 0) {
        return kPDAGXNoMemory;
    }
    fQueues[q].open = true;
    fQueues[q].program = program;
    fPrograms[program].queues++;
    *queue = q;
    return kPDAGXDone;
}

int
PDAGXClient::closeQueue(uint32_t q)
{
    if (!isQueue(q)) {
        return kPDAGXInvalid;
    }
    if (fLost) {
        return kPDAGXLost;
    }
    int result = fAddOn->closeQueue(fServices, fQueues[q].memory);

    if (result == kPDAGXBusy) {
        return kPDAGXNotYet;
    }
    if (result != 0) {
        return gone();
    }
    fQueues[q].open = false;
    fPrograms[fQueues[q].program].queues--;
    return kPDAGXDone;
}

int
PDAGXClient::compute(uint32_t q, const void *command, const void *attachments, uint32_t count, const uint64_t after[2],
    uint64_t *job)
{
    if (fLost) {
        return kPDAGXLost;
    }
    if (!isQueue(q) || count > kPDAGXAttachments) {
        return kPDAGXInvalid;
    }
    return sent(q, fAddOn->compute(fServices, fQueues[q].memory, command, attachments, count, after), job);
}

int
PDAGXClient::render(uint32_t q, const void *command, const uint64_t after[2], uint64_t *job)
{
    if (fLost) {
        return kPDAGXLost;
    }
    if (!isQueue(q)) {
        return kPDAGXInvalid;
    }
    return sent(q, fAddOn->render(fServices, fQueues[q].memory, command, after), job);
}

int
PDAGXClient::sent(uint32_t q, int result, uint64_t *job)
{
    switch (result) {
    case 0:
        break;
    case kPDAGXBusy:
        return kPDAGXNotYet;
    case kPDAGXRefused:
        return kPDAGXInvalid;
    case kPDAGXNoRoom:
        return kPDAGXNoMemory;
    default:
        return gone();
    }
    *job = ++fQueues[q].jobs;
    return kPDAGXDone;
}

int
PDAGXClient::finished(uint32_t q, uint64_t job)
{
    if (!isQueue(q) || job > fQueues[q].jobs) {
        return kPDAGXInvalid;
    }
    if (job <= fQueues[q].finished) {
        return kPDAGXDone;
    }
    if (fLost || !fRunner->firmware->running() ||
        fAddOn->progress(fServices, fQueues[q].memory, &fQueues[q].finished) != 0) {
        return gone();
    }
    return job <= fQueues[q].finished ? kPDAGXDone : kPDAGXNotYet;
}

int
PDAGXClient::times(uint32_t q, uint64_t job, uint64_t times[4])
{
    if (fLost) {
        return kPDAGXLost;
    }
    if (!isQueue(q) || job == 0 || job != fQueues[q].jobs || job > fQueues[q].finished) {
        return kPDAGXInvalid;
    }
    return fAddOn->times(fServices, fQueues[q].memory, job, times) == 0 ? kPDAGXDone : gone();
}
