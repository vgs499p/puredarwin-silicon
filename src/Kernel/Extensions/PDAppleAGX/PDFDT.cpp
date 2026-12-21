// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDFDT.h"

enum { kBeginNode = 1, kEndNode = 2, kProp = 3, kNop = 4, kEnd = 9 };

static uint32_t
be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool
same(const char *a, const char *b)
{
    while (*a != 0 && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

bool
PDFDT::word(uint32_t at, uint32_t *value) const
{
    if ((at & 3) != 0 || at > fStructSize || fStructSize - at < 4) {
        return false;
    }
    *value = be32(fStruct + at);
    return true;
}

/* the token at `at` and where the one after it starts */
bool
PDFDT::next(uint32_t at, uint32_t *token, uint32_t *after) const
{
    uint32_t length, nameOffset, end = at + 4;

    if (!word(at, token)) {
        return false;
    }
    switch (*token) {
    case kBeginNode:
        while (end < fStructSize && fStruct[end] != 0) {
            end++;
        }
        if (end >= fStructSize) {
            return false;
        }
        end++;
        break;
    case kProp:
        if (!word(at + 4, &length) || !word(at + 8, &nameOffset) || length > fStructSize - (at + 12)) {
            return false;
        }
        /* open() checked that the strings end in a zero */
        if (nameOffset >= fStringsSize) {
            return false;
        }
        end = at + 12 + length;
        break;
    case kEndNode:
    case kNop:
    case kEnd:
        break;
    default:
        return false;
    }
    *after = (end + 3) & ~3u;
    return true;
}

bool
PDFDT::open(const void *blob, uint32_t length)
{
    const uint8_t *b = (const uint8_t *)blob;
    uint32_t at = 0, token, after, depth = 0;

    fStruct = fStrings = 0;
    fStructSize = fStringsSize = 0;
    if (b == 0 || length < 40 || be32(b) != 0xd00dfeed || be32(b + 4) > length || be32(b + 20) < 17) {
        return false;
    }
    uint32_t total = be32(b + 4), structAt = be32(b + 8), stringsAt = be32(b + 12);
    uint32_t stringsSize = be32(b + 32), structSize = be32(b + 36);

    if ((structAt & 3) != 0 || structAt > total || structSize > total - structAt || stringsAt > total ||
        stringsSize == 0 || stringsSize > total - stringsAt || b[stringsAt + stringsSize - 1] != 0) {
        return false;
    }
    fStruct = b + structAt;
    fStructSize = structSize;
    fStrings = b + stringsAt;
    fStringsSize = stringsSize;

    /* walk it once: nodes must nest, with one root, up to an end token */
    bool closed = false;
    while (next(at, &token, &after)) {
        if (token == kBeginNode) {
            if (closed) {
                break;
            }
            depth++;
        } else if (token == kEndNode) {
            if (depth == 0) {
                break;
            }
            closed = --depth == 0;
        } else if (token == kProp && depth == 0) {
            break;
        } else if (token == kEnd) {
            if (closed) {
                return true;
            }
            break;
        }
        at = after;
    }
    fStructSize = 0;
    return false;
}

uint32_t
PDFDT::firstToken(uint32_t node) const
{
    uint32_t token, after;

    return next(node, &token, &after) && token == kBeginNode ? after : kNone;
}

uint32_t
PDFDT::skipNode(uint32_t node) const
{
    uint32_t at = node, token, after, depth = 0;

    while (next(at, &token, &after)) {
        if (token == kBeginNode) {
            depth++;
        } else if (token == kEndNode && --depth == 0) {
            return after;
        }
        at = after;
    }
    return kNone;
}

uint32_t
PDFDT::nextChild(uint32_t parent, uint32_t previous) const
{
    uint32_t at = previous == kNone ? firstToken(parent) : skipNode(previous), token, after;

    while (at != kNone && next(at, &token, &after)) {
        if (token == kBeginNode) {
            return at;
        }
        if (token == kEndNode) {
            break;
        }
        at = after;
    }
    return kNone;
}

const char *
PDFDT::name(uint32_t node) const
{
    return firstToken(node) == kNone ? "" : (const char *)fStruct + node + 4;
}

uint32_t
PDFDT::node(const char *path) const
{
    uint32_t at = 0, token, after;

    while (next(at, &token, &after) && token == kNop) {
        at = after;
    }
    while (at != kNone && *path != 0) {
        uint32_t length = 0, child = kNone;

        if (*path == '/') {
            path++;
            continue;
        }
        while (path[length] != 0 && path[length] != '/') {
            length++;
        }
        while ((child = nextChild(at, child)) != kNone) {
            const char *n = name(child);
            uint32_t i = 0;

            while (i < length && n[i] == path[i]) {
                i++;
            }
            if (i == length && (n[i] == 0 || n[i] == '@')) {
                break;
            }
        }
        at = child;
        path += length;
    }
    return at;
}

uint32_t
PDFDT::nodeByPhandle(uint32_t phandle) const
{
    uint32_t at = 0, token, after, value;

    while (next(at, &token, &after) && token != kEnd) {
        if (token == kBeginNode && readU32(at, "phandle", 0, &value) && value == phandle) {
            return at;
        }
        at = after;
    }
    return kNone;
}

const uint8_t *
PDFDT::property(uint32_t node, const char *name, uint32_t *length) const
{
    uint32_t at = node == kNone ? kNone : firstToken(node), token, after;

    while (at != kNone && next(at, &token, &after) && (token == kProp || token == kNop)) {
        if (token == kProp && same((const char *)fStrings + be32(fStruct + at + 8), name)) {
            *length = be32(fStruct + at + 4);
            return fStruct + at + 12;
        }
        at = after;
    }
    return 0;
}

bool
PDFDT::readU32(uint32_t node, const char *name, uint32_t index, uint32_t *value) const
{
    uint32_t length;
    const uint8_t *p = property(node, name, &length);

    if (p == 0 || index >= length / 4) {
        return false;
    }
    *value = be32(p + index * 4);
    return true;
}

bool
PDFDT::readU64(uint32_t node, const char *name, uint32_t index, uint64_t *value) const
{
    uint32_t length;
    const uint8_t *p = property(node, name, &length);

    if (p == 0 || index >= length / 8) {
        return false;
    }
    *value = (uint64_t)be32(p + index * 8) << 32 | be32(p + index * 8 + 4);
    return true;
}

bool
PDFDT::findString(uint32_t node, const char *name, const char *text, uint32_t *index) const
{
    uint32_t length, at = 0;
    const uint8_t *p = property(node, name, &length);

    if (p == 0 || length == 0 || p[length - 1] != 0) {
        return false;
    }
    for (uint32_t i = 0; at < length; i++) {
        if (same((const char *)p + at, text)) {
            *index = i;
            return true;
        }
        while (p[at] != 0) {
            at++;
        }
        at++;
    }
    return false;
}

bool
PDFDT::okay(uint32_t node) const
{
    uint32_t length, index;

    return property(node, "status", &length) == 0 || findString(node, "status", "okay", &index);
}
