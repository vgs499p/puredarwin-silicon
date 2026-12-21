// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDFDT - reads a flattened device tree in place. Every access is checked against the blob, so a
 * damaged tree gives "not found". No allocation, no kernel headers: tools/j713/test_agx.cpp runs it
 * on the build machine.
 */
#ifndef PDFDT_H
#define PDFDT_H

#include <stdint.h>

class PDFDT
{
public:
    static const uint32_t kNone = ~0u;

    /* false when the header or the block structure is not sound */
    bool open(const void *blob, uint32_t length);
    /* the node at a path such as "/soc/gpu@302600000"; a component without '@' also matches "name@unit" */
    uint32_t node(const char *path) const;
    uint32_t nodeByPhandle(uint32_t phandle) const;
    /* children, in order: pass kNone first, then the last result */
    uint32_t nextChild(uint32_t parent, uint32_t previous) const;
    const char *name(uint32_t node) const;
    const uint8_t *property(uint32_t node, const char *name, uint32_t *length) const;

    bool readU32(uint32_t node, const char *name, uint32_t index, uint32_t *value) const;
    bool readU64(uint32_t node, const char *name, uint32_t index, uint64_t *value) const;
    /* does the property (a list of strings) hold this one, and at which index */
    bool findString(uint32_t node, const char *name, const char *text, uint32_t *index) const;
    /* no status property means okay */
    bool okay(uint32_t node) const;

private:
    const uint8_t *fStruct, *fStrings;
    uint32_t fStructSize, fStringsSize;

    bool word(uint32_t at, uint32_t *value) const;
    bool next(uint32_t at, uint32_t *token, uint32_t *after) const;
    uint32_t firstToken(uint32_t node) const;
    uint32_t skipNode(uint32_t node) const;
};

#endif
