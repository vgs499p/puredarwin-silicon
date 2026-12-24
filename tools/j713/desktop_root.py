#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""Makes the M4 Air's desktop root from PureDarwin's released arm64 X13s image.

    desktop_root.py x13s.img desktop.img [--add HOST_FILE:/path/in/root ...]
    desktop_root.py --update root.img new-root.img [--tree BUILT_PACKAGE ...] [--add HOST_FILE:/path/in/root ...]

Building the desktop here would mean building LLVM and Mesa, and the release already has the whole arm64
userland. This takes the root file system out of the unpacked release image, removes what this Mac cannot use
or the partition has no room for, and sets the desktop to draw on the CPU. The result goes to
`pdm4.py root --ramdisk desktop.img`. Files are removed inside the ext4 image, so owners and modes stay as
released. Only the two image files named are opened; no disk is.

--update starts from a root this made earlier: nothing is removed, and the files of the packages named (what
`nix build` left, laid out as in the root) replace the ones there. Headers and static libraries stay out.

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
NEUSWC_ENV = ('NEUSWC_ENV="ARGON_GFX=cpu SWC_SCALE=2"\nNEUSWC_LOG=/var/log/neuswc.log\n'
              # pd-gpu's choice of the GPU for the desktop
              '[ -r /etc/pd-gpu.env ] && . /etc/pd-gpu.env\n')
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


def package_files(package):
    """What a built package puts in the root: ([(host file, path)], [(link text, path)])."""
    files, links = [], []
    # os.walk finds nothing in a folder that is not there, and says nothing either
    if not os.path.isdir(package) or not os.listdir(package):
        sys.exit(f"{package} is missing or empty")
    for folder, below, names in os.walk(package):
        for name in names + [d for d in below if os.path.islink(os.path.join(folder, d))]:
            host = os.path.join(folder, name)
            path = "/" + os.path.relpath(host, package)
            if dropped(path) or path.startswith("/nix-support/") or "/pkgconfig/" in path:
                continue
            if not os.path.islink(host):
                files.append((host, path))
            elif os.readlink(host).startswith("/nix/"):
                files.append((os.path.realpath(host), path))
            else:
                links.append((os.readlink(host), path))
    return files, links


def real_path(path, tree, links):
    """path with the folders that are links in the root followed, as debugfs writes only to real ones"""
    done, todo, hops = "", [x for x in path.split("/") if x], 0
    while todo:
        here = done + "/" + todo.pop(0)
        if todo and tree.get(here, ("",))[0].startswith("12") and hops < 20:
            to = links(here)
            hops += 1
            todo = [x for x in to.split("/") if x] + todo
            done = "" if to.startswith("/") else done
        elif here.endswith("/.."):
            done = done.rsplit("/", 1)[0]
        elif not here.endswith("/."):
            done = here
    return done


def load_paths(data):
    """The libraries and run paths a 64-bit Mach-O file names, or nothing for another kind of file."""
    if data[:4] != b"\xcf\xfa\xed\xfe":
        return []
    found, at = [], 32
    for _ in range(struct.unpack_from("<I", data, 16)[0]):
        cmd, size = struct.unpack_from("<II", data, at)
        # LC_LOAD_DYLIB, LC_ID_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB, LC_RPATH
        if cmd & 0x7fffffff in (0xc, 0xd, 0x18, 0x1f, 0x1c):
            name = data[at + struct.unpack_from("<I", data, at + 8)[0]:at + size].split(b"\0")[0].decode()
            found.append((cmd & 0x7fffffff, name))
        at += size
    return found


def for_the_root(host, path, tmp, have):
    """The file to write for `host`: a library built on a Mac can name others by their /nix/store path, which
    PureDarwin does not have, so those become the root's own /lib or /usr/lib."""
    data = pathlib.Path(host).read_bytes()
    change = []
    for cmd, name in load_paths(data):
        if not name.startswith("/nix/store/"):
            continue
        if cmd == 0x1c:
            change += ["-delete_rpath", name]
            continue
        base = os.path.basename(name)
        to = next((f"{d}/{base}" for d in ("/lib", "/usr/lib") if f"{d}/{base}" in have), None)
        if cmd == 0xd:
            to = path
        if not to:
            sys.exit(f"{path} needs {name}, and the root has no {base}")
        change += ["-id", to] if cmd == 0xd else ["-change", name, to]
    if not change:
        return host
    copy = os.path.join(tmp, "changed-" + path.strip("/").replace("/", "-"))
    pathlib.Path(copy).write_bytes(data)
    os.chmod(copy, 0o755)
    subprocess.run(["install_name_tool", *change, copy], check=True, stderr=subprocess.DEVNULL)
    subprocess.run(["codesign", "-f", "-s", "-", "--preserve-metadata=entitlements,identifier", copy], check=True,
                   stderr=subprocess.DEVNULL)
    if any(name.startswith("/nix/store/") for _, name in load_paths(pathlib.Path(copy).read_bytes())):
        sys.exit(f"{path} still names a file in /nix/store")
    os.chmod(copy, 0o755 if os.access(host, os.X_OK) else 0o644)
    return copy


def update(args):
    """A copy of an earlier root with the packages' files in it."""
    if args.output.exists() and args.output.samefile(args.release):
        sys.exit("the new root needs a name of its own")
    subprocess.run(["cp", "-c", str(args.release), str(args.output)], check=True)
    os.chmod(args.output, 0o644)
    root = Root(args.output)
    root.tool("e2fsck", "-f", "-y", root.image, ok=(0, 1))
    before = root.tree()

    known = {}

    def link_text(path):
        if path not in known:
            found = re.search(r'Fast link dest: "(.*)"', root.debugfs([f'stat "{path}"']))
            known[path] = found.group(1) if found else root.debugfs([f'cat "{path}"']).split("\n", 1)[1].strip()
        return known[path]

    files, links = [], []
    for package in args.tree:
        more = package_files(os.path.realpath(package))
        files += more[0]
        links += more[1]
    files += [tuple(a.split(":", 1)) for a in args.add]
    with tempfile.TemporaryDirectory() as tmp:
        env = os.path.join(tmp, "env")
        pathlib.Path(env).write_text(NEUSWC_ENV)
        files.append((env, "/etc/neuswc.env"))
        files = {real_path(path, before, link_text): host for host, path in files}
        links = {real_path(path, before, link_text): to for to, path in links}
        libraries = {f"{d}/{os.path.basename(q)}" for d in ("/lib", "/usr/lib") for q in {*before, *files, *links}
                     if os.path.dirname(q) == os.path.dirname(real_path(d + "/x", before, link_text))}
        fixed = {path: for_the_root(host, path, tmp, libraries) for path, host in files.items()}
        for path in sorted(path for path in files if fixed[path] != files[path]):
            print("  library paths set in", path)
        files = fixed

        commands, have = [], set(before)
        for path in sorted({*files, *links}):
            folder, missing = os.path.dirname(path), []
            while folder != "/" and folder not in have:
                missing.append(folder)
                folder = os.path.dirname(folder)
            for d in reversed(missing):
                have.add(d)
                commands += [f'mkdir "{d}"', f'sif "{d}" mode 040755', f'sif "{d}" uid 0', f'sif "{d}" gid 0']
        same = 0
        for path, to in sorted(links.items()):
            if path in before:
                if before[path][0].startswith("12") and link_text(path) == to:
                    same += 1
                    continue
                if before[path][0].startswith("04"):
                    sys.exit(f"{path} is a folder in the root and a link in the package")
                commands.append(f'rm "{path}"')
            commands.append(f'symlink "{path}" "{to}"')
        for path, host in sorted(files.items()):
            mode = before.get(path, ("",))[0]
            if mode.startswith("04"):
                sys.exit(f"{path} is a folder in the root and a file in the package")
            if mode:
                commands.append(f'rm "{path}"')
            # what was there keeps its mode, set-user-id programs included
            mode = "0" + mode if mode.startswith("10") else "0100755" if os.access(host, os.X_OK) else "0100644"
            commands += [f'write "{host}" "{path}"', f'sif "{path}" mode {mode}', f'sif "{path}" uid 0',
                         f'sif "{path}" gid 0']
        said = root.debugfs(commands, write=True)
        for word in ("No space", "not found", "error"):
            if word in said:
                sys.exit("\n".join(x for x in said.splitlines() if word in x)[:2000])
        root.tool("e2fsck", "-f", "-n", root.image)

        after = root.tree()
        lost = [q for q in before if q not in after]
        if lost:
            sys.exit(f"the update lost {lost[:5]}")
        with tempfile.TemporaryDirectory() as out:
            back = [(path, host, os.path.join(out, str(i))) for i, (path, host) in enumerate(sorted(files.items()))]
            root.debugfs([f'dump "{path}" "{copy}"' for path, _, copy in back])
            for path, host, copy in back:
                if pathlib.Path(copy).read_bytes() != pathlib.Path(host).read_bytes():
                    sys.exit(f"{path} was not written")
    print(f"{args.output}: {sum(p in before for p in files)} files replaced, "
          f"{sum(p not in before for p in files)} new, {len(links) - same} links set, "
          f"{len(before)} entries now {len(after)}")
    for path in sorted(p for p in files if p not in before):
        print("  new", path)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("release", type=pathlib.Path)
    p.add_argument("output", type=pathlib.Path)
    p.add_argument("--add", action="append", default=[], metavar="HOST:ROOT")
    p.add_argument("--update", action="store_true", help="the first image is a root made earlier")
    p.add_argument("--tree", action="append", default=[], metavar="PACKAGE", help="with --update")
    args = p.parse_args()
    if args.update:
        return update(args)
    if args.tree:
        p.error("--tree goes with --update")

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
