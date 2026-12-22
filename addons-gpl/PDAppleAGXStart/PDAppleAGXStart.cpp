// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 The PureDarwin Project
/* The kernel side of the add-on: waits for PDAppleAGX to run the GPU's firmware, and hands it start.rs and queue.rs */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>

#include "PDAGXAddOn.h"

extern "C" const struct PDAGXAddOn pd_agx_g16g;

/* what the compiler calls and the kernel does not offer to extensions */
extern "C" __attribute__((visibility("hidden"), used, no_builtin)) void
memset_pattern16(void *to, const void *pattern, size_t length)
{
    volatile uint8_t *at = (volatile uint8_t *)to;

    for (size_t i = 0; i < length; i++) {
        at[i] = ((const uint8_t *)pattern)[i & 15];
    }
}

/* a / b, one bit at a time: Rust's number formatting refers to it, and nothing here is in a hurry */
extern "C" __attribute__((visibility("hidden"), used)) unsigned __int128
__udivti3(unsigned __int128 a, unsigned __int128 b)
{
    unsigned __int128 quotient = 0, rest = 0;

    for (int i = 127; i >= 0; i--) {
        rest = rest << 1 | (a >> i & 1);
        if (rest >= b) {
            rest -= b;
            quotient |= (unsigned __int128)1 << i;
        }
    }
    return quotient;
}

class PDAppleAGXStart : public IOService
{
    OSDeclareDefaultStructors(PDAppleAGXStart);

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

#define super IOService
OSDefineMetaClassAndStructors(PDAppleAGXStart, IOService);

bool
PDAppleAGXStart::start(IOService *provider)
{
    if (!super::start(provider)) {
        return false;
    }
    IOReturn result = provider->callPlatformFunction(kPDAGXAddOnFunction, false, (void *)&pd_agx_g16g, NULL,
        NULL, NULL);

    IOLog("PDAppleAGXStart: GPU settings from Gravity Linux (GPL-2.0-only), %s\n",
        result == kIOReturnSuccess ? "handed over" : "not wanted");
    return result == kIOReturnSuccess;
}
