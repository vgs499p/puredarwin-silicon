# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""pdm4 root's planning and its check of what diskutil did: python3 tools/j713/test_pdm4_root.py"""
import copy
import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pdm4  # noqa: E402

GB = 10 ** 9


def part(dev, kind, start, size):
    return {"dev": dev, "type": kind, "start": start, "size": size, "uuid": "U-" + dev, "mounted": ""}


BEFORE = [part("disk0s1", "Apple_APFS_ISC", 0, GB // 2), part("disk0s2", "Apple_APFS", GB // 2, 240 * GB),
          part("disk0s3", "Apple_APFS", 241 * GB, 2 * GB), part("disk0s4", "EFI", 243 * GB, GB),
          part("disk0s5", "Apple_APFS_Recovery", 246 * GB, 5 * GB)]
ROOT = part("disk0s6", "Linux Filesystem", 244 * GB, 18 * GB // 10)
BOOT = part("disk0s7", "Apple_Boot", 244 * GB + 18 * GB // 10, 134217728)


def after(*new, change=None):
    parts = copy.deepcopy(BEFORE) + [copy.deepcopy(p) for p in new]
    if change:
        change(parts)
    return sorted(parts, key=lambda p: p["start"])


ok = lambda parts: pdm4.added_only_root(BEFORE, parts, "disk0s4")  # noqa: E731
assert pdm4.plan_root(BEFORE, "disk0s4", 251 * GB) == (None, 2 * GB)
assert pdm4.plan_root(BEFORE, "disk0s2", 251 * GB)[1] == GB // 2
assert pdm4.plan_root(BEFORE[:4], "disk0s4", 251 * GB) == (None, 7 * GB)
assert pdm4.plan_root(after(ROOT, BOOT), "disk0s4", 0)[0]["dev"] == "disk0s6"
assert ok(after(ROOT)) and ok(after(ROOT, BOOT))
assert not ok(after())
assert not ok(after(BOOT))
assert not ok(after(ROOT, BOOT, part("disk0s8", "Apple_Boot", 245 * GB + 960 * 10 ** 6, 10 ** 6)))
assert not ok(after(ROOT, dict(BOOT, type="Apple_APFS")))
assert not ok(after(dict(ROOT, type="EFI")))
assert not ok(after(dict(ROOT, size=3 * GB)))                                   # runs into Recovery
assert not ok(after(ROOT, change=lambda p: p[1].update(size=200 * GB)))         # macOS resized
assert not ok(after(ROOT, change=lambda p: p.pop(4)))                           # Recovery gone
assert not ok(after(ROOT, change=lambda p: p[2].update(uuid="other")))
assert not ok(after(dict(ROOT, start=240 * GB + GB // 2, size=GB // 4)))        # not after the ESP
gone = lambda parts, was=None: pdm4.removed_only_root(was or after(ROOT, BOOT), parts, "disk0s6")  # noqa: E731
assert gone(after()) and gone(after(), after(ROOT))
assert not gone(after(ROOT)) and not gone(after(BOOT)) and not gone(after(ROOT, BOOT))
assert not gone(after(change=lambda p: p.pop(4)))                               # Recovery gone
assert not gone(after(change=lambda p: p[1].update(size=200 * GB)))             # macOS resized
BIG = dict(BOOT, size=GB)                                                       # too large to be diskutil's
assert gone(after(BIG), after(ROOT, BIG)) and not gone(after(), after(ROOT, BIG))

# the desktop's logs, read out of a small file system that is not mounted
with tempfile.TemporaryDirectory() as folder:
    folder = pathlib.Path(folder)
    logs, image, dest = folder / "tree/private/var/log", folder / "root.img", folder / "out"
    logs.mkdir(parents=True)
    dest.mkdir()
    (logs / "neuswc.log").write_text("ARGON-FB: test\n")
    (logs / "other.log").write_text("not asked for\n")
    mke2fs = pathlib.Path(pdm4.find_e2fsprogs()) / "mke2fs"
    subprocess.run([mke2fs, "-q", "-t", "ext4", "-d", folder / "tree", image, "8M"], check=True, capture_output=True)
    was = pdm4.file_sha256(image)
    assert pdm4.read_desktop_logs(str(image), dest) == ["neuswc.log"]
    assert [p.name for p in dest.iterdir()] == ["neuswc.log"]
    assert (dest / "neuswc.log").read_text() == "ARGON-FB: test\n"
    assert pdm4.file_sha256(image) == was                                       # nothing written
print("pdm4 root planning: ok")
