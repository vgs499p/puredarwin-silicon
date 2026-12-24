# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""Release folders and `finish` on a disk image, never on a real disk: python3 tools/j713/test_pdm4_release.py"""
import argparse
import contextlib
import io
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zipfile
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pdm4  # noqa: E402

work = pathlib.Path(tempfile.mkdtemp(prefix="pdm4rel-"))
os.environ["HOME"] = str(work)          # backups and the root image go here
os.environ["PDM4_PROGRESS"] = "1"
for name in ("SUDO_USER", "SUDO_UID", "SUDO_GID"):
    os.environ.pop(name, None)


def ns(**more):
    base = dict(release=None, payload=None, loader=None, kernel=None, ramdisk=None, boot_args=None, label="",
                stage1=None, stage2=None, trackpad=False, wifi=False, repair=False, backup=None, yes=True,
                replace=False, icon=None, test_esp=None)
    return argparse.Namespace(**{**base, **more})


def quiet(command, args):
    with contextlib.redirect_stdout(io.StringIO()) as out:
        command(args)
    return out.getvalue()


def refuses(command, args, text):
    try:
        quiet(command, args)
    except SystemExit as e:
        assert text in str(e), e
        return
    raise AssertionError("not refused: " + text)


def gpt_with_esp(path, start, sectors):
    """A partition table with one EFI partition and the rest free."""
    total = path.stat().st_size // 512
    entry = struct.pack("<16s16sQQQ72s", uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B").bytes_le, uuid.uuid4().bytes_le,
                        start, start + sectors - 1, 0, "EFI".encode("utf-16-le"))
    table, ident = entry.ljust(128 * 128, b"\0"), uuid.uuid4().bytes_le

    def header(mine, other, at):
        h = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, mine, other, 34, total - 34, ident, at, 128, 128,
                        zlib.crc32(table))
        return (h[:16] + struct.pack("<I", zlib.crc32(h)) + h[20:]).ljust(512, b"\0")
    with open(path, "r+b") as f:
        f.write(bytes(446) + struct.pack("<B3sB3sII", 0, b"\0\2\0", 0xEE, b"\xff" * 3, 1, total - 1) + bytes(48) + b"\x55\xaa")
        f.write(header(1, total - 1, 2) + table)
        f.seek((total - 33) * 512)
        f.write(table + header(total - 1, 1, total - 33))


def esp_files(esp):
    raw = pdm4.RawDevice("/dev/r" + esp)
    fs = pdm4.Fat32(raw)
    files = {p.upper(): fs.read_chain(c, n) for p, c, n in fs.walk() if not p.startswith(".")}
    raw.close()
    return files


pdm4.ROOT_MIN = 100 << 20              # a real root is larger; the steps are the same
disk = None
try:
    # the parts of a release
    (work / "loader").write_bytes(b"MZ" + bytes(5000))
    (work / "kernel").write_bytes(b"\xcf\xfa\xed\xfe" + b"1" * 3000000)
    (work / "ram").write_bytes(os.urandom(40 << 20))
    (work / "s1").write_bytes(b"stage one")
    (work / "s2").write_bytes(b"stage two")
    pdm4.GOOD_STAGES[pdm4.sha256(b"stage one")] = "test stage 1"
    pdm4.GOOD_STAGES[pdm4.sha256(b"stage two")] = "test stage 2"
    with open(work / "rootfs", "wb") as f:
        f.truncate(64 << 20)
    tools = pdm4.find_e2fsprogs()
    mke2fs = shutil.which("mke2fs") or os.path.join(tools, "mke2fs")
    subprocess.run([mke2fs, "-q", "-t", "ext4", str(work / "rootfs")], check=True)

    def make(out, **more):
        have = dict(loader=work / "loader", kernel=work / "kernel", ramdisk=work / "ram", root_image=work / "rootfs",
                    stage1=work / "s1", stage2=work / "s2", boot_args="-v @ROOT@ cpus=10", version="t1", out=work / out)
        return argparse.Namespace(**{**have, **more})

    refuses(pdm4.cmd_release, make("bad", boot_args="-v rd=md0"), "@ROOT@")
    refuses(pdm4.cmd_release, make("bad", boot_args="-v @ROOT@ rd=md0"), "@ROOT@")
    refuses(pdm4.cmd_release, make("bad", stage1=work / "s2"), "known-good stage 1")
    assert not (work / "bad").exists()
    quiet(pdm4.cmd_release, make("one"))
    refuses(pdm4.cmd_release, make("one"), "exists")
    one, two = work / "one", work / "two"
    assert json.loads((one / "release.json").read_text())["gpl_addon"] is False
    (work / "kernel").write_bytes(b"\xcf\xfa\xed\xfe" + b"2" * 3000000 + pdm4.GPL_ADDON)
    assert "do not publish" in quiet(pdm4.cmd_release, make("two", version="t2"))

    # a damaged one is refused before anything else happens
    quiet(pdm4.cmd_release, make("broken"))
    with open(work / "broken" / "root.img", "r+b") as f:
        f.seek(5000)
        f.write(b"x")
    for command in (pdm4.cmd_package, pdm4.cmd_finish):
        pdm4.os.geteuid = lambda: 0
        refuses(command, ns(release=work / "broken", out=work / "never"), "root.img")
    assert not (work / "never").exists()
    refuses(pdm4.cmd_package, ns(release=one, kernel=work / "kernel", out=work / "never"), "already names")

    # package: boots from the RAM disk, and has none of this Mac's firmware
    quiet(pdm4.cmd_package, ns(release=one, out=work / "package"))
    with zipfile.ZipFile(work / "package/os/puredarwin-m4.zip") as z:
        assert z.read("esp/EFI/BOOT/boot-args.txt") == b"-v rd=md0 cpus=10\n"
        assert not [n for n in z.namelist() if "fw.bin" in n]

    # the Mac after Gravity Installer has run: an ESP, then free space
    with open(work / "disk.img", "wb") as f:
        f.truncate(500 << 20)
    gpt_with_esp(work / "disk.img", 2048, (300 << 20) // 512)
    disk = subprocess.check_output(["hdiutil", "attach", "-nomount", "-imagekey", "diskimage-class=CRawDiskImage",
                                    str(work / "disk.img")], text=True).split()[0].removeprefix("/dev/")
    assert pdm4.diskutil("info", disk)["BusProtocol"] == "Disk Image"
    esp = next(p["dev"] for p in pdm4.disk_parts(disk) if p["type"] == "EFI")
    subprocess.run(["/sbin/newfs_msdos", "-F", "32", "-c", "1", "-I", pdm4.ESP_VOLUME_ID, "-v", "EFI - TEST", "/dev/r" + esp],
                   check=True, capture_output=True)
    pdm4.tpfw.find_source = lambda: work / "s1"
    pdm4.tpfw.convert = lambda data: b"trackpad"
    pdm4.wififw.convert = lambda: b"wifi" * 1000
    with contextlib.redirect_stdout(io.StringIO()), pdm4.mounted(esp) as root:
        with zipfile.ZipFile(work / "package/os/puredarwin-m4.zip") as z:
            for n in z.namelist():
                (root / n[4:]).parent.mkdir(parents=True, exist_ok=True)
                (root / n[4:]).write_bytes(z.read(n))
    pdm4.find_esp = lambda quiet=False: esp if esp_files(esp).get("FORMAT.TXT") == pdm4.MARKER else None
    before = pdm4.disk_parts(disk)

    # finish: root partition added, boot files pointed at it
    out = quiet(pdm4.cmd_finish, ns(release=one))
    marks = [float(line.split()[1]) for line in out.splitlines() if line.startswith("@progress")]
    assert 1.0 in marks and all(0 <= m <= 1 for m in marks)
    parts = pdm4.disk_parts(disk)
    assert pdm4.added_only_root(before, parts, esp)
    rootdev = pdm4.plan_root(parts, esp, 0)[0]["dev"]
    label, ident = pdm4.ext4_identity(rootdev)
    now = esp_files(esp)
    assert label == pdm4.ROOT_LABEL
    assert now["EFI/BOOT/BOOT-ARGS.TXT"] == f"-v rd=uuid boot-uuid={ident} cpus=10\n".encode()
    assert now["EFI/BOOT/WIFIFW.BIN"] == b"wifi" * 1000 and json.loads(now["PDM4.JSN"])["label"] == "t1"

    # a second finish needs --replace, and gives a new root with its own identity
    refuses(pdm4.cmd_finish, ns(release=one), "--replace")
    assert pdm4.ext4_identity(rootdev)[1] == ident
    quiet(pdm4.cmd_finish, ns(release=one, replace=True))
    again = pdm4.ext4_identity(rootdev)[1]
    assert again != ident and pdm4.disk_parts(disk) == parts
    assert again.encode() in esp_files(esp)["EFI/BOOT/BOOT-ARGS.TXT"]

    # update: only what changed, same root
    assert "up to date" in quiet(pdm4.cmd_update, ns(release=one))
    out = quiet(pdm4.cmd_update, ns(release=two))
    now = esp_files(esp)
    assert "ramdisk.img" not in out and now["EFI/BOOT/KERNEL"] == (two / "kernel").read_bytes()
    assert again.encode() in now["EFI/BOOT/BOOT-ARGS.TXT"] and pdm4.ext4_identity(rootdev)[1] == again

    # restore: every file gone, all back, same root
    pdm4.esp_candidates = lambda: [(esp, rootdev)]
    refuses(pdm4.cmd_restore, ns(release=two), "use `update`")
    subprocess.run(["/sbin/newfs_msdos", "-F", "32", "-c", "1", "-I", pdm4.ESP_VOLUME_ID, "-v", "EFI - TEST", "/dev/r" + esp],
                   check=True, capture_output=True)
    quiet(pdm4.cmd_restore, ns(release=two))
    back = esp_files(esp)
    assert {p for p in now if p not in back} == set() and back["EFI/BOOT/BOOT-ARGS.TXT"] == now["EFI/BOOT/BOOT-ARGS.TXT"]

    # remove: only what finish added, and only if it is certainly ours
    real_identity = pdm4.ext4_identity
    pdm4.ext4_identity = lambda dev: (b"debian", "x")
    refuses(pdm4.cmd_remove, ns(), "not certainly")
    pdm4.ext4_identity = real_identity
    assert pdm4.disk_parts(disk) == parts
    quiet(pdm4.cmd_remove, ns())
    assert pdm4.disk_parts(disk) == before and esp_files(esp) == back
    quiet(pdm4.cmd_remove, ns())                            # again: nothing left to do, and nothing done
    assert pdm4.disk_parts(disk) == before
    quiet(pdm4.cmd_finish, ns(release=two))                 # and it can be installed again
    assert pdm4.added_only_root(before, pdm4.disk_parts(disk), esp)
    print("pdm4 release, finish, update, restore and remove: ok")
finally:
    if disk:
        subprocess.run(["hdiutil", "detach", "-force", disk], capture_output=True)
    if work.parent == pathlib.Path(tempfile.gettempdir()) and not any(os.path.ismount(p) for p in work.iterdir()):
        shutil.rmtree(work)
