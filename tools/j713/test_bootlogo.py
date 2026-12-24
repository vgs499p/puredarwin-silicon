# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""The logo in the boot stages: python3 tools/j713/test_bootlogo.py [RELEASE_FOLDER]"""
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bootlogo  # noqa: E402
import pdm4  # noqa: E402

for size, places in bootlogo.SPOTS.items():
    stage = bytearray(os.urandom(size))
    if len(places) == 5:
        assert not bootlogo.spots(stage)                # the size alone is not enough
        stage[1523712:1523728] = bootlogo.EXTRA
    new = bootlogo.rebrand(bytes(stage))
    changed = {i for offset, width in places for i in (offset, offset + width * width * 4 - 1)}
    first = min(offset for offset, _ in places)
    assert new[:first] == stage[:first] and len(new) == size
    for (offset, width), (after, _) in zip(places, [*places[1:], (size, 0)]):
        end = offset + width * width * 4
        assert end <= after and new[offset:end] == bootlogo.draw(width) and new[end:after] == stage[end:after]
    assert bootlogo.code_sha256(new) == bootlogo.code_sha256(stage) and bootlogo.rebrand(new) == new
    for i in (0, first - 1, size - 1):                  # one changed byte of code is noticed
        bad = bytearray(new)
        bad[i] ^= 1
        assert bootlogo.code_sha256(bad) != bootlogo.code_sha256(new)
    assert pdm4.stage_name(new) == ""
try:
    bootlogo.rebrand(b"something else")
    raise SystemExit("rebranded an unknown file")
except ValueError:
    pass
picture = bootlogo.draw(256)
assert picture[:4] == b"\0\0\0\xff" and set(picture[3::4]) == {255}
if len(sys.argv) > 1:
    for name, stage in (("m1n1.bin", "stage 1"), ("boot.bin", "stage 2")):
        data = (pathlib.Path(sys.argv[1]) / name).read_bytes()
        assert pdm4.stage_name(data).endswith(stage) and pdm4.stage_name(bootlogo.rebrand(data)).endswith(stage)
        bad = bytearray(data)
        bad[1000] ^= 1
        assert pdm4.stage_name(bytes(bad)) == ""
print("boot logo: ok")
