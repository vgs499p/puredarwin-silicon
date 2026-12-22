// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/* PDAGXRunner - runs an add-on (PDAGXAddOn.h) over the pieces of this driver */
#ifndef PDAGXRUNNER_H
#define PDAGXRUNNER_H

#include "PDAGXAddOn.h"
#include "PDAGXSpace.h"

struct PDAGXRunner {
    AGXBus *bus;
    AGXMemory *memory;
    PDAGXFirmware *firmware;
    PDAGXSpace *space;
    const AGXHandoff *handoff;
    const AGXIdentity *identity;

    /* what the add-on's functions get. `states` must stay for as long as `services` is used */
    void offer(PDAGXServices *services, PDAGXState states[AGXHandoff::kMaxStates], uint32_t random);
    /* nonzero only when it is one this driver can call */
    static bool fits(const PDAGXAddOn *addOn) { return addOn != 0 && addOn->version == kPDAGXAddOnVersion && addOn->queueBytes <= 0x4000; }
};

#endif
