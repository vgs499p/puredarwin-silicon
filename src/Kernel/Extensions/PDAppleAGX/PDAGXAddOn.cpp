// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAGXRunner.h"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#else
#include <stdio.h>
#endif

#define SELF        ((PDAGXRunner *)context)
#define SPACE(s)    ((PDAGXSpace::Space)(s))
#define KIND(k)     ((PDAGXSpace::Kind)(k))
#define KNOWN(s, k) ((s) < PDAGXSpace::kSpaces && (k) <= PDAGXSpace::kGPUReadOnly)

static int
doMap(void *context, uint32_t space, uint64_t address, uint64_t physical, uint64_t size, uint32_t kind)
{
    return KNOWN(space, kind) && SELF->space->map(SPACE(space), address, physical, size, KIND(kind));
}

static int
doBack(void *context, uint32_t space, uint64_t address, uint64_t size, uint32_t kind)
{
    return KNOWN(space, kind) && SELF->space->back(SPACE(space), address, size, KIND(kind));
}

static int
doAlias(void *context, uint32_t space, uint64_t address, uint64_t firmware, uint64_t size, uint32_t kind)
{
    return KNOWN(space, kind) && SELF->space->alias(SPACE(space), address, firmware, size, KIND(kind));
}

static int
doWrite(void *context, uint32_t space, uint64_t address, const void *data, uint32_t length)
{
    return KNOWN(space, 0) && SELF->space->write(SPACE(space), address, data, length);
}

static int
doRead(void *context, uint32_t space, uint64_t address, void *data, uint32_t length)
{
    return KNOWN(space, 0) && SELF->space->read(SPACE(space), address, data, length);
}

static int
doUnmap(void *context, uint32_t space, uint64_t address, uint64_t size, int freeing)
{
    return KNOWN(space, 0) && SELF->space->unmap(SPACE(space), address, size, freeing != 0);
}

static int
doRelease(void *context, uint32_t space)
{
    return KNOWN(space, 0) && SELF->space->release(SPACE(space));
}

static int
doInstall(void *context, uint32_t space)
{
    return KNOWN(space, 0) && SELF->space->install(SPACE(space));
}

static void
doPublish(void *context)
{
    SELF->memory->publish();
}

static int
doSend(void *context, uint32_t endpoint, uint64_t message)
{
    return SELF->firmware->running() && SELF->firmware->send((uint8_t)endpoint, message);
}

static int
doWait(void *context)
{
    SELF->firmware->poll();
    SELF->bus->delayUS(1000);
    return SELF->firmware->running();
}

static uint32_t
doReadRegister(void *context, uint32_t offset)
{
    return SELF->bus->read32(AGXBus::kSGX, offset);
}

static void
doWriteRegister(void *context, uint32_t offset, uint32_t value)
{
    SELF->bus->write32(AGXBus::kSGX, offset, value);
}

static void
doLog(void *context, const char *text, uint32_t length)
{
    char line[192];

    snprintf(line, sizeof(line), "%.*s", (int)length, text);
    SELF->bus->log(line);
}

void
PDAGXRunner::offer(PDAGXServices *services, PDAGXState states[AGXHandoff::kMaxStates], uint32_t random)
{
    PDAGXServices &s = *services;

    s = PDAGXServices();

    for (uint32_t i = 0; i < handoff->stateCount; i++) {
        const AGXHandoff::State &from = handoff->states[i];

        states[i].hz = from.hz;
        states[i].alternateHz = from.alternateHz;
        states[i].coreUV = from.coreUV;
        states[i].sramUV = from.sramUV;
        states[i].index[0] = from.index[0];
        states[i].index[1] = from.index[1];
    }
    s.version = kPDAGXAddOnVersion;
    s.stateCount = handoff->stateCount;
    s.states = states;
    s.revision = identity->version >> 8 & 0xff;
    s.coreMask = identity->coreMask;
    s.memoryChannels = handoff->memoryChannels;
    s.random = random;
    s.context = this;
    s.map = doMap;
    s.back = doBack;
    s.alias = doAlias;
    s.write = doWrite;
    s.read = doRead;
    s.unmap = doUnmap;
    s.install = doInstall;
    s.release = doRelease;
    s.publish = doPublish;
    s.send = doSend;
    s.wait = doWait;
    s.readRegister = doReadRegister;
    s.writeRegister = doWriteRegister;
    s.log = doLog;
}
