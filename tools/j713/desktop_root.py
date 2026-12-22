#!/usr/bin/env python3
"""Makes the M4 Air's desktop root from PureDarwin's released arm64 X13s image.

    desktop_root.py x13s.img desktop.img [--add HOST_FILE:/path/in/root ...]

Building the desktop here would mean building LLVM and Mesa, and the release already has the whole arm64
userland. This takes the root file system out of the unpacked release image, removes what this Mac cannot use
or the partition has no room for, and sets the desktop to draw on the CPU. The result goes to
`pdm4.py root --ramdisk desktop.img`. Files are removed inside the ext4 image, so owners and modes stay as
released. Only the two image files named are opened; no disk is.

Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""
import argparse
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

import pdm4

LINUX = "0fc63daf-8483-4772-8e79-3d69d8477de4"
# whole directories and files that go, with everything below them
DROP = """
/usr/lib/wine /usr/share/wine /usr/local/deqp-vk /usr/local/include /usr/include /include
/System/Library/Kernels /System/Library/Extensions /System/Library/Audio/Sounds/Banks
/Library/Firmware /usr/share/cmake-4.1 /usr/bin/cmake /usr/bin/ctest /usr/bin/cpack
/usr/lib/clang /usr/lib/libclang.dylib /usr/lib/libclang-cpp.dylib
/usr/lib/python3.13/config-3.13-darwin /usr/lib/python3.13/test
""".split()
# files that go by name: static libraries, and the commands of what went above
DROP_RE = re.compile(r"\.a$|^/usr/bin/(wine|clang|msiexec|regedit|regsvr32|notepad)[^/]*$|/Headers/.*\.h$|"
                     r"/PrivateHeaders/.*\.h$")
NEUSWC_ENV = 'NEUSWC_ENV="ARGON_GFX=cpu"\nNEUSWC_LOG=/var/log/neuswc.log\n'
ZPROFILE = """# j713 bring-up: show the system on the console at the first login
if [[ $TTY == /dev/console && ! -e /tmp/.pd-fastfetch-shown ]]; then
  : > /tmp/.pd-fastfetch-shown
  command -v fastfetch >/dev/null && fastfetch
fi
"""


def root_partition(image):
    """(offset, size) in bytes of the Linux partition of a GPT disk image."""
    with open(image, "rb") as f:
        f.seek(512)
        header = f.read(512)
        if header[:8] != b"EFI PART":
            sys.exit(f"{image} is not a disk image with a GPT")
        lba, count, size = struct.unpack("<QII", header[72:88])
        f.seek(lba * 512)
        for _ in range(count):
            entry = f.read(size)
            d = entry[:16]
            guid = "%08x-%04x-%04x-%s-%s" % (*struct.unpack("<IHH", d[:8]), d[8:10].hex(), d[10:].hex())
            if guid == LINUX:
                first, last = struct.unpack("<QQ", entry[32:48])
                return first * 512, (last - first + 1) * 512
    sys.exit(f"{image} has no Linux partition")


class Root:
    """The ext4 image, through debugfs."""

    def __init__(self, image):
        self.image, self.tools = str(image), pdm4.find_e2fsprogs()

    def tool(self, name, *args, ok=(0,), **more):
        done = subprocess.run([os.path.join(self.tools, name), *args], capture_output=True, text=True,
                              errors="replace", **more)
        if done.returncode not in ok:
            sys.exit(f"{name} failed\n{done.stdout[-2000:]}{done.stderr[-2000:]}")
        return done.stdout

    def debugfs(self, commands, write=False):
        with tempfile.NamedTemporaryFile("w", suffix=".cmd") as script:
            script.write("".join(c + "\n" for c in commands))
            script.flush()
            return self.tool("debugfs", *(["-w"] if write else []), "-f", script.name, self.image)

    def tree(self):
        """path -> (mode string, size)"""
        found, level = {}, ["/"]
        while level:
            below, at = [], -1
            for line in self.debugfs([f'ls -p "{d}"' for d in level]).splitlines():
                if line.startswith("debugfs: "):
                    at += 1
                    continue
                field = line.split("/")
                if len(field) < 8 or field[1] == "0" or field[5] in (".", ".."):
                    continue
                path = level[at].rstrip("/") + "/" + field[5]
                found[path] = (field[2], int(field[6] or 0))
                if field[2].startswith("04"):
                    below.append(path)
            level = below
        return found


def dropped(path):
    return any(path == d or path.startswith(d + "/") for d in DROP) or bool(DROP_RE.search(path))


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("release", type=pathlib.Path)
    p.add_argument("output", type=pathlib.Path)
    p.add_argument("--add", action="append", default=[], metavar="HOST:ROOT")
    args = p.parse_args()

    offset, size = root_partition(args.release)
    with open(args.release, "rb") as src, open(args.output, "wb") as dst:
        src.seek(offset)
        left = size
        while left:
            data = src.read(min(4 << 20, left))
            if not data:
                sys.exit("the release image ends early")
            if data.count(0) == len(data):
                dst.seek(len(data), 1)
            else:
                dst.write(data)
            left -= len(data)
        dst.truncate(size)
    root = Root(args.output)
    root.tool("e2fsck", "-f", "-y", root.image, ok=(0, 1))

    before = root.tree()
    gone = [q for q in before if dropped(q)]
    dirs = sorted((q for q in gone if before[q][0].startswith("04")), key=lambda q: -q.count("/"))
    # the folders stay where the system expects them, only what is in them goes
    keep = {"/System/Library/Kernels", "/System/Library/Extensions", "/Library/Firmware"}
    root.debugfs([f'rm "{q}"' for q in gone if not before[q][0].startswith("04")]
                 + [f'rmdir "{q}"' for q in dirs if q not in keep], write=True)

    add = [a.split(":", 1) for a in args.add]
    with tempfile.TemporaryDirectory() as tmp:
        env, zprofile = os.path.join(tmp, "env"), os.path.join(tmp, "zprofile")
        pathlib.Path(env).write_text(NEUSWC_ENV)
        old = root.debugfs(['cat /etc/zprofile']).split("\n", 1)[1]
        pathlib.Path(zprofile).write_text(old.rstrip("\n") + "\n" + ZPROFILE)
        real = "/private/etc" if "/private/etc/zprofile" in before else "/etc"
        put = [(env, real + "/neuswc.env", "0100644"), (zprofile, real + "/zprofile", "0100644")]
        put += [(h, r, "0100755" if os.access(h, os.X_OK) else "0100644") for h, r in add]
        commands = []
        for host, path, mode in put:
            if path in before:
                commands.append(f'rm "{path}"')
            commands += [f'write "{host}" "{path}"', f'sif "{path}" mode {mode}',
                         f'sif "{path}" uid 0', f'sif "{path}" gid 0']
        root.debugfs(commands, write=True)

    root.tool("e2fsck", "-f", "-y", root.image, ok=(0, 1))
    root.tool("resize2fs", "-M", root.image)
    root.tool("e2fsck", "-f", "-n", root.image)

    after = root.tree()
    wrong = [q for q in before if not dropped(q) and q not in after] + [q for q in after if q not in keep and dropped(q)]
    if wrong:
        sys.exit(f"the root is not what was asked for: {wrong[:5]}")
    for host, path, _ in put[2:]:
        if after.get(path, ("", -1))[1] != os.path.getsize(host):
            sys.exit(f"{path} was not written")
    info = root.tool("dumpe2fs", "-h", root.image) if os.path.exists(os.path.join(root.tools, "dumpe2fs")) \
        else root.debugfs(["stats -h"])
    blocks = int(re.search(r"Block count:\s+(\d+)", info).group(1))
    os.truncate(args.output, blocks * 4096)
    print(f"{args.output}: {len(before)} entries down to {len(after)}, "
          f"{sum(s for m, s in after.values() if m.startswith('10')) / 1e6:.0f} MB of files, "
          f"image {blocks * 4096 / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
