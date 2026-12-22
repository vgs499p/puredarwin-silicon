// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAGXDevice.h"

#include <stdarg.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#else
#include <stdio.h>
#endif

/* power-controller@250 "gfx" of power-management@380700000 */
#define kPSGFX              0x250
#define kPSTarget           0xfu
#define kPSActive           0xfu
#define kPSActual(v)        (((v) >> 4) & 0xf)
#define kPSFlags            0x300u
#define kPSDisable          (1u << 10)
#define kPSAutoEnable       (1u << 28)
#define kPSReset            (1u << 31)

/* the GPU's coprocessor */
#define kASCControl         0x44
#define kASCRun             (1u << 4)
#define kASCStatus          0x48

/* the GPU proper */
#define kIDVersion          0xd04000
#define kIDCounts1          0xd04010
#define kIDCounts2          0xd04014
#define kIDClusters         0xd0401c
#define kCoreMask           0xe01500
#define kG16G               0x0a02u     /* top half of the version */

#define kPage               0x4000u
#define kAddressBits        42

static const char *const kRegionNames[AGXHandoff::kRegions] = { "ttbs", "pagetables", "l2", "handoff", "firmware" };

void
PDAGXDevice::say(const char *format, ...)
{
    char text[192];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fBus->log(text);
}

bool
PDAGXDevice::parseRegions(const PDFDT &tree, uint32_t gpu, AGXHandoff *handoff)
{
    for (uint32_t i = 0; i < AGXHandoff::kRegions; i++) {
        uint32_t index, phandle;
        uint64_t base, size;

        if (!tree.findString(gpu, "memory-region-names", kRegionNames[i], &index) ||
            !tree.readU32(gpu, "memory-region", index, &phandle)) {
            say("the loader names no \"%s\" memory", kRegionNames[i]);
            return false;
        }
        uint32_t node = tree.nodeByPhandle(phandle);

        if (!tree.okay(node) || !tree.readU64(node, "reg", 0, &base) || !tree.readU64(node, "reg", 1, &size)) {
            say("the loader did not place the \"%s\" memory", kRegionNames[i]);
            return false;
        }
        if (base == 0 || size == 0 || ((base | size) & (kPage - 1)) != 0 || base >= 1ULL << kAddressBits ||
            size > (1ULL << kAddressBits) - base) {
            say("\"%s\" memory 0x%llx+0x%llx makes no sense", kRegionNames[i], (unsigned long long)base,
                (unsigned long long)size);
            return false;
        }
        for (uint32_t j = 0; j < i; j++) {
            if (base < handoff->regions[j].base + handoff->regions[j].size &&
                handoff->regions[j].base < base + size) {
                say("\"%s\" and \"%s\" memory overlap", kRegionNames[j], kRegionNames[i]);
                return false;
            }
        }
        handoff->regions[i].base = base;
        handoff->regions[i].size = size;
        say("memory %-10s 0x%llx+0x%llx", kRegionNames[i], (unsigned long long)base, (unsigned long long)size);
    }
    return true;
}

bool
PDAGXDevice::parseStates(const PDFDT &tree, uint32_t gpu, AGXHandoff *handoff)
{
    uint32_t phandle, child = PDFDT::kNone, count = 0;
    uint32_t table = tree.readU32(gpu, "operating-points-v2", 0, &phandle) ? tree.nodeByPhandle(phandle) : PDFDT::kNone;

    while (table != PDFDT::kNone && (child = tree.nextChild(table, child)) != PDFDT::kNone) {
        AGXHandoff::State s = {};

        if (count == AGXHandoff::kMaxStates) {
            say("more than %u performance states", count);
            return false;
        }
        if (!tree.readU64(child, "opp-hz", 0, &s.hz) || !tree.readU32(child, "opp-microvolt", 0, &s.coreUV)) {
            say("performance state \"%s\" is incomplete", tree.name(child));
            return false;
        }
        tree.readU64(child, "apple,alternate-opp-hz", 0, &s.alternateHz);
        if (!tree.readU32(child, "apple,sram-microvolt", 0, &s.sramUV)) {
            s.sramUV = s.coreUV;
        }
        if (!tree.readU32(child, "apple,perf-index", 0, &s.index[0]) ||
            !tree.readU32(child, "apple,perf-index", 1, &s.index[1])) {
            s.index[0] = s.index[1] = ~0u;
        }
        /* m1n1 adds each one in front of the last, so they come fastest first */
        uint32_t at = count++;
        for (; at != 0 && handoff->states[at - 1].hz > s.hz; at--) {
            handoff->states[at] = handoff->states[at - 1];
        }
        handoff->states[at] = s;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t *index = handoff->states[i].index;

        if (index[0] == ~0u) {
            index[0] = index[1] = i;
        } else if (index[0] >= 64 || index[1] >= 64) {
            say("performance state %u has the odd numbers %u and %u", i, index[0], index[1]);
            return false;
        }
    }
    /* a wrong clock or voltage could harm the chip, so nothing odd gets past here */
    for (uint32_t i = 0; i < count; i++) {
        const AGXHandoff::State &s = handoff->states[i];

        if (s.hz > 3000000000ULL || s.coreUV > 1500000 || s.sramUV > 1500000 ||
            (i != 0 && (s.hz == handoff->states[i - 1].hz || s.coreUV < handoff->states[i - 1].coreUV))) {
            say("performance state %u, %llu Hz at %u uV, makes no sense", i, (unsigned long long)s.hz, s.coreUV);
            return false;
        }
    }
    handoff->stateCount = count;
    if (count < 2) {
        say("the loader gives no performance states");
        return false;
    }
    say("%u performance states, up to %llu MHz at %u mV", count,
        (unsigned long long)(handoff->states[count - 1].hz / 1000000), handoff->states[count - 1].coreUV / 1000);
    return true;
}

bool
PDAGXDevice::parse(const PDFDT &tree, AGXHandoff *handoff)
{
    uint32_t gpu = tree.node("/soc/gpu"), index, length;

    *handoff = AGXHandoff();
    if (!tree.findString(gpu, "compatible", "apple,agx-t8132", &index)) {
        say("the loader's device tree has no M4 GPU");
        return false;
    }
    if (!tree.okay(gpu)) {
        say("the loader left the GPU disabled: m1n1 could not prepare it");
        return false;
    }
    if (!parseRegions(tree, gpu, handoff) || !parseStates(tree, gpu, handoff)) {
        return false;
    }
    if (!tree.readU32(gpu, "apple,active-mcc-mask", 0, &handoff->memoryChannels)) {
        handoff->memoryChannels = 0;
    }
    const uint8_t *build = tree.property(gpu, "apple,firmware-build", &length);

    for (uint32_t i = 0; build != 0 && i < length && i < sizeof(handoff->build) - 1; i++) {
        handoff->build[i] = (char)build[i];
    }
    for (uint32_t i = 0; i < 3; i++) {
        if (!tree.readU32(gpu, "apple,firmware-compat", i, &handoff->compat[i])) {
            say("the loader does not know GPU firmware \"%s\"", handoff->build);
            return false;
        }
    }
    say("GPU firmware %u.%u.%u \"%s\"%s", handoff->compat[0], handoff->compat[1], handoff->compat[2], handoff->build,
        handoff->compat[0] == 26 && handoff->compat[1] == 6 && handoff->compat[2] == 2 ? "" :
        ", not the 26.6.2 whose interface is known");
    return true;
}

bool
PDAGXDevice::powerOn(void)
{
    uint32_t before = fBus->read32(AGXBus::kPMGR, kPSGFX), after = before;

    if ((before & kPSTarget) != kPSActive || (before & (kPSDisable | kPSReset | kPSAutoEnable)) != 0) {
        fBus->write32(AGXBus::kPMGR, kPSGFX,
            (before & ~(kPSTarget | kPSFlags | kPSDisable | kPSReset | kPSAutoEnable)) | kPSActive);
    }
    for (int i = 0; i < 1000; i++) {
        after = fBus->read32(AGXBus::kPMGR, kPSGFX);
        if (kPSActual(after) == kPSActive) {
            break;
        }
        fBus->delayUS(10);
    }
    say("power 0x%08x -> 0x%08x", before, after);
    return kPSActual(after) == kPSActive && (after & kPSReset) == 0;
}

bool
PDAGXDevice::identify(AGXIdentity *identity)
{
    *identity = AGXIdentity();
    if (!powerOn()) {
        say("the GPU did not power on; leaving it alone");
        return false;
    }
    uint32_t control = fBus->read32(AGXBus::kASC, kASCControl), status = fBus->read32(AGXBus::kASC, kASCStatus);

    say("coprocessor control 0x%x status 0x%x: %s", control, status,
        (control & kASCRun) != 0 ? "already running" : (status & 3) == 2 ? "stopped, ready to start" : "in an unknown state");

    identity->version = fBus->read32(AGXBus::kSGX, kIDVersion);
    if (identity->version >> 16 != kG16G) {
        say("GPU id 0x%08x is not the M4's", identity->version);
        return false;
    }
    identity->counts1 = fBus->read32(AGXBus::kSGX, kIDCounts1);
    identity->counts2 = fBus->read32(AGXBus::kSGX, kIDCounts2);
    identity->clusters = fBus->read32(AGXBus::kSGX, kIDClusters);

    uint32_t perCluster = identity->counts1 & 0xff, cores = 0;
    uint32_t all = perCluster >= 32 ? ~0u : (1u << perCluster) - 1;

    identity->coreMask = fBus->read32(AGXBus::kSGX, kCoreMask) & all;
    for (uint32_t m = identity->coreMask; m != 0; m &= m - 1) {
        cores++;
    }
    uint32_t stepping = (identity->version >> 8) & 0xff;

    say("Apple M4 GPU (G16G) revision %c%u, id 0x%08x, %u of %u cores (mask 0x%x), counts 0x%x/0x%x, clusters 0x%x",
        'A' + (stepping >> 4), stepping & 0xf, identity->version, cores, perCluster, identity->coreMask,
        identity->counts1, identity->counts2, identity->clusters);
    return true;
}
