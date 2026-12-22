# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""pdm4 update and restore on a disk image, never on a real disk: python3 tools/j713/test_pdm4_update.py BOOT_BIN"""
import argparse
import contextlib
import io
import os
import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pdm4  # noqa: E402

real_run, real_info, real_sleep = subprocess.run, pdm4.diskutil, pdm4.time.sleep
work = pathlib.Path(tempfile.mkdtemp(prefix="pdm4test-"))


def attach(path):
    out = subprocess.check_output(["hdiutil", "attach", "-nomount", "-imagekey", "diskimage-class=CRawDiskImage", str(path)], text=True)
    return out.split()[0].removeprefix("/dev/")


def make_fat(name, volume_id):
    path = work / name
    with open(path, "wb") as f:
        f.truncate(300 << 20)
    dev = attach(path)
    real_run(["/sbin/newfs_msdos", "-F", "32", "-c", "1", "-I", volume_id, "-v", "EFI - TEST", "/dev/r" + dev], check=True, capture_output=True)
    return dev


def make_root(name, label):
    path = work / name
    block = bytearray(1 << 20)
    block[1024 + 0x38:1024 + 0x3a] = b"\x53\xef"
    block[1024 + 0x78:1024 + 0x78 + len(label)] = label
    path.write_bytes(block)
    return attach(path)


def contents(dev):
    raw = pdm4.RawDevice("/dev/r" + dev)
    fs = pdm4.Fat32(raw)
    files = {p.upper(): fs.read_chain(c, n) for p, c, n in fs.walk() if not p.startswith(".")}    # short names are stored so
    raw.close()
    return files


def refuses(command, args, text):
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            command(args)
    except SystemExit as e:
        assert text in str(e), e
        return
    raise AssertionError("not refused: " + text)


def quiet(command, args):
    with contextlib.redirect_stdout(io.StringIO()) as out:
        command(args)
    return out.getvalue()


devs = []
try:
    esp, other = make_fat("esp.img", "0xdf07dbf9"), make_fat("other.img", "0x12345678")
    root, linux = make_root("root.img", b"puredarwin-root"), make_root("linux.img", b"debian")
    devs = [esp, other, root, linux]
    assert not {"disk0", *(d for d in devs if real_info("info", d).get("BusProtocol") != "Disk Image")} & set(devs)

    # what stands in for the real disk, root and this Mac's firmware
    pdm4.os.geteuid = lambda: 0
    pdm4.find_esp = lambda quiet=False: esp if contents(esp).get("FORMAT.TXT") == pdm4.MARKER else None
    pairs = [(esp, root)]
    assert all(a.startswith("disk0") for a, _ in pdm4.esp_candidates()) and len(pdm4.esp_candidates()) == 1
    pdm4.esp_candidates = lambda: pairs
    pdm4.time.sleep = lambda s: None
    pdm4.tpfw.find_source = lambda: work / "root.img"
    pdm4.tpfw.convert = lambda data: b"trackpad"
    pdm4.wififw.convert = lambda: b"wifi" * 1000

    def args(kernel=b"1", **more):
        (work / "k").write_bytes(b"\xcf\xfa\xed\xfe" + kernel * 3000000)
        (work / "l").write_bytes(b"MZ" + bytes(5000))
        (work / "r").write_bytes(os.urandom(60 << 20) if not (work / "r").exists() else (work / "r").read_bytes())
        have = dict(release=None, payload=None, kernel=work / "k", loader=work / "l", ramdisk=work / "r", boot_args="-v x=1", label="t",
                    stage2=pathlib.Path(sys.argv[1]), repair=True, backup=work / "backup" / os.urandom(4).hex(), wifi=True, trackpad=False)
        return argparse.Namespace(**{**have, **more})

    # restore: only onto our partition, and only whole
    pairs[:] = [(other, root)]
    refuses(pdm4.cmd_restore, args(), "certainly PureDarwin's")
    pairs[:] = [(esp, linux)]
    refuses(pdm4.cmd_restore, args(), "certainly PureDarwin's")
    pairs[:] = [(esp, root), (other, linux)]
    refuses(pdm4.cmd_restore, args(ramdisk=None), "missing: ramdisk.img")
    refuses(pdm4.cmd_restore, args(stage2=work / "l"), "known-good")
    assert contents(esp) == {} and contents(other) == {}

    # as it is on the Mac: left mounted in an update's folder
    left = tempfile.mkdtemp(prefix="pdm4-")
    real_run(["diskutil", "mount", "-mountPoint", left, esp], check=True, capture_output=True)
    print(quiet(pdm4.cmd_restore, args()), end="")
    assert not os.path.exists(left) and contents(other) == {}
    whole = contents(esp)
    assert len(whole) == 7 + len(pdm4.LOGS) + 2 and whole["RAMDISK.IMG"] == (work / "r").read_bytes()
    assert whole["M1N1/BOOT.BIN"] == pathlib.Path(sys.argv[1]).read_bytes() and whole["PANIC.TXT"] == bytes(1 << 20)
    refuses(pdm4.cmd_restore, args(), "use `update`")

    # update: changes its own files and nothing else
    quiet(pdm4.cmd_update, args(b"2", loader=None, ramdisk=None))
    now, same = contents(esp), {"EFI/BOOT/WIFIFW.BIN", "EFI/BOOT/BOOT-ARGS.TXT"}    # written again as they were
    assert set(now) == set(whole) and now["EFI/BOOT/KERNEL"][4:5] == b"2" and {p for p in now if now[p] != whole[p]} == {"EFI/BOOT/KERNEL", pdm4.MANIFEST, "EFI/BOOT/WIFIFW.BIN", "EFI/BOOT/BOOT-ARGS.TXT"} - same

    # the bug: the volume cannot be unmounted, for a while or at all. No file may go
    for never in (False, True):
        fails = [0]

        def run(cmd, *a, **k):
            if cmd[:2] == ["/usr/sbin/diskutil", "unmount"] and (never or fails[0] < 5):
                fails[0] += 1
                return subprocess.CompletedProcess(cmd, 1)
            return real_run(cmd, *a, **k)
        pdm4.subprocess.run = run
        try:
            if never:
                refuses(pdm4.cmd_update, args(b"4", loader=None, ramdisk=None), "could not be unmounted")
            else:
                quiet(pdm4.cmd_update, args(b"3", loader=None, ramdisk=None))
        finally:
            pdm4.subprocess.run = real_run
        if never:
            where = real_info("info", esp)["MountPoint"]
            real_run(["diskutil", "unmount", "force", esp], check=True, capture_output=True)
            os.rmdir(where)
        now = contents(esp)
        assert fails[0] >= 5 and set(now) == set(whole) and now["RAMDISK.IMG"] == whole["RAMDISK.IMG"]
        assert now["EFI/BOOT/KERNEL"][4:5] == (b"4" if never else b"3")
    print("pdm4 update and restore: ok")
finally:
    for d in devs:
        real_run(["hdiutil", "detach", "-force", d], capture_output=True)
    if os.path.dirname(work) == tempfile.gettempdir():
        for p in [work / n for n in ("esp.img", "other.img", "root.img", "linux.img", "k", "l", "r")]:
            p.unlink(missing_ok=True)
