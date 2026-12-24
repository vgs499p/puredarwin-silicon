#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""The logo m1n1 shows while the Mac starts: bootlogo.py IN OUT [PICTURE.ppm]

The boot stages come from gentoo-m4, which took m1n1 from Gravity Linux with Gravity's logo inside. That logo is
theirs, so `pdm4.py release` puts PureDarwin's there: the same drawing as the app's icon (installer/icon.swift), in
exactly the same bytes. code_sha256() leaves those bytes out, which shows that nothing else changed.
"""
import hashlib
import math
import sys

EXTRA = b"m1n1_logo_256128"     # in front of the pair that can follow m1n1
# where the logos are: {size of the file: [(offset, width)]}. Raw pixels, four bytes each, not compressed
SPOTS = {
    1572864: [(573440, 48), (582656, 128), (648192, 256)],                                  # stage 1
    5724579: [(524288, 48), (533504, 128), (599040, 256), (1523728, 256), (1785872, 128)],  # stage 2
}


def spots(data):
    """The stage's logos, or nothing for a file this does not know."""
    found = SPOTS.get(len(data), [])
    if len(found) == 5 and data[1523712:1523728] != EXTRA:
        return []
    return found


def code_sha256(data):
    """The hash of everything but the logos."""
    data = bytearray(data)
    for offset, width in spots(data):
        data[offset:offset + width * width * 4] = bytes(width * width * 4)
    return hashlib.sha256(data).hexdigest()


def draw(width):
    """A P and a D sharing one stem on a rounded plate, on black."""
    def bowl(x, y, right, middle, radius):
        """How far a point is from the round part of a letter and the two lines that lead to it."""
        if x >= right:
            return abs(math.hypot(x - right, y - middle) - radius)
        return math.hypot(min(x - 0.33, 0), abs(abs(y - middle) - radius))

    def cover(distance):
        return min(max(0.5 - distance * width, 0), 1)

    line = 0.0425 if width <= 48 else 0.035
    out = bytearray()
    for row in range(width):
        y = 1 - (row + 0.5) / width
        t = min(max((0.902 - y) / 0.804, 0), 1)
        plate = [a + (b - a) * t for a, b in zip((0x3c, 0x63, 0xd9), (0x10, 0x19, 0x43))]
        for column in range(width):
            x = (column + 0.5) / width
            stem = math.hypot(x - 0.33, max(0.29 - y, y - 0.71, 0))
            a, b = abs(x - 0.5) - 0.222, abs(y - 0.5) - 0.222
            edge = math.hypot(max(a, 0), max(b, 0)) + min(max(a, b), 0) - 0.18
            pixel = [0.0, 0.0, 0.0]
            for ink, much in ((plate, cover(edge)),
                              ((0xff, 0xb3, 0x4d), cover(min(stem, bowl(x, y, 0.46, 0.5, 0.21)) - line)),
                              ((255, 255, 255), cover(min(stem, bowl(x, y, 0.44, 0.61, 0.1)) - line))):
                pixel = [old + (new - old) * much for old, new in zip(pixel, ink)]
            out += bytes([*(round(p) for p in pixel), 255])
    return bytes(out)


def rebrand(data):
    found = spots(data)
    if not found:
        raise ValueError("not a boot stage whose logo is known")
    pictures = {width: draw(width) for _, width in found}
    out = bytearray(data)
    for offset, width in found:
        out[offset:offset + width * width * 4] = pictures[width]
    if len(out) != len(data) or code_sha256(out) != code_sha256(data):
        raise ValueError("the logo did not fit")
    return bytes(out)


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        stage = rebrand(f.read())
    with open(sys.argv[2], "wb") as f:
        f.write(stage)
    if len(sys.argv) == 4:
        rgba = draw(256)
        with open(sys.argv[3], "wb") as f:
            f.write(b"P6 256 256 255\n" + b"".join(rgba[i:i + 3] for i in range(0, len(rgba), 4)))
