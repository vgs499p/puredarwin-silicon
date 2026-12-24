#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""PureDarwin on the 13-inch MacBook Air M4 (J713, T8132): package, install, read logs, update.

    pdm4.py package --payload DIR --stage2 boot.bin --stage1 m1n1.bin OUT
    pdm4.py install OUT
    sudo pdm4.py logs DEST
    sudo pdm4.py update [--payload DIR] [--kernel F] [--loader F] [--ramdisk F] [--boot-args "..."]
    sudo pdm4.py root --ramdisk F [--replace]
    sudo pdm4.py restore --loader F --kernel F --ramdisk F --stage2 boot.bin --boot-args "..."

A release folder holds one checked set of all those files; the Mac app (tools/j713/installer) uses it:

    pdm4.py release --loader F --kernel F --ramdisk F --root-image F --stage1 F --stage2 F \\
        --boot-args "-v @ROOT@ cpus=10" --version V OUT
    pdm4.py pack RELEASE_FOLDER OUT         (one file for GitHub, and its entry for releases.json)
    pdm4.py download DEST                   (the newest release from GitHub, as such a folder)
    pdm4.py status [--json]
    pdm4.py package --release DIR OUT
    sudo pdm4.py finish --release DIR [--replace]       (root partition, then the boot files for it)
    sudo pdm4.py update --release DIR
    sudo pdm4.py restore --release DIR
    sudo pdm4.py remove       (erase the root partition; the Mac app, or Gravity Installer's Uninstall, does the rest)

The install goes through Gravity Installer in its UEFI mode, like a 6 GB Gravity Linux
install: a 2.5 GB startup stub, one 1 GiB EFI System Partition holding m1n1's second stage,
xnu-loader, the kernel collection and the RAM disk, and the rest of the chosen size left free
for a PureDarwin root partition once XNU has a storage driver. Gravity's Linux mode would add
partitions, but it insists on 30 GB.

Python standard library only, plus e2fsprogs for `root`. Four commands write to a disk (`finish` is
`root` and then `update`): `update` only replaces files on the one EFI partition that carries the
PureDarwin marker, `restore` puts all of them back on that partition if they were lost, and `root`
only adds a partition in the free space right after it and fills that one. `remove` takes away only what
`root` added.
"""
import argparse
import contextlib
import datetime
import hashlib
import io
import json
import os
import pathlib
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bootlogo  # noqa: E402
import pdfetch  # noqa: E402
import tpfw  # noqa: E402
import wififw  # noqa: E402

MODEL = "Mac16,12"
BOARD = "j713"
FIRMWARE = "26.6.2"            # the restore Gravity Installer qualifies for J713
ESP_BYTES = 1 << 30
ESP_VOLUME_ID = "0xdf07dbf9"   # Gravity's; its U-Boot looks for the ESP by this ID
MARKER = b"PDLOGS J713 v1\n"   # xnu-loader writes LOADER.TXT only on the volume with this FORMAT.TXT
MANIFEST = "PDM4.JSN"          # 8.3 name: U-Boot and the raw reader both see it
LOGS = {                       # fixed-size records, preallocated so a boot never grows a file
    "LOADER.TXT": 64 << 10,
    "STAGE.TXT": 4 << 10,
    "KERNEL.TXT": 8 << 20,
    "PANIC.TXT": 1 << 20,
    "SYSTEM.TXT": 8 << 20,
}
PAYLOAD = {                    # ESP path -> name in a payload directory (xnu-loader's netboot output)
    "EFI/BOOT/BOOTAA64.EFI": "BOOTAA64.EFI",
    "EFI/BOOT/kernel": "kernel",
    "EFI/BOOT/boot-args.txt": "boot-args.txt",
    "ramdisk.img": "ramdisk.img",
}
GRAVITY = pathlib.Path("/Applications/Gravity Installer.app/Contents/Resources/launch.sh")
# Known-good boot stages: gentoo-m4 v20261211.1 (github.com/vgs499p/gentoo-m4). Stage one is the
# release's boot/m1n1.bin, stage two the m1n1/boot.bin inside its zip.
GOOD_STAGES = {
    "47c2964f6e099bb5a2b2b7453f4de2757e71a94e265a47b274125fecdb7b0cef": "gentoo-m4 v20261211.1 stage 1",
    "c30c6f557d31c98f381458db6195c2c066f25f4a39cb8e364de5ce32ce7a3ab4": "gentoo-m4 v20261211.1 stage 2",
}
# The same two with any logo: the hash of everything else, see bootlogo.py
GOOD_CODE = {
    "8a5f89bd1b9fc535cf6052a26035b501c2010995786f946bdc6c215524a9462c": "gentoo-m4 v20261211.1 stage 1",
    "ec456cd903d532437b14d14ec6c8bc0af6f3274d472d8aad0d7f4dcafd91f930": "gentoo-m4 v20261211.1 stage 2",
}
BAD_STAGES = {   # hangs at the white Arch logo on J713
    "03117dab8b739cd26f1e3efabd6fe62df856824f1055d1a6698a2eb7a5a46b4d": "gravity-arch stage 1",
}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def die(message):
    sys.exit("pdm4: " + message)


def progress(fraction, what):
    """A line for the Mac app, which sets PDM4_PROGRESS; nothing in a terminal."""
    if os.environ.get("PDM4_PROGRESS"):
        print(f"@progress {fraction:.3f} {what}", flush=True)


def found(group):
    """The installation the Mac app may now uninstall."""
    if group and os.environ.get("PDM4_PROGRESS"):
        print(f"@found {group}", flush=True)


# ---------------------------------------------------------------- release folders

RELEASE = "release.json"
RELEASE_FILES = ("BOOTAA64.EFI", "kernel", "ramdisk.img", "root.img", "boot.bin", "m1n1.bin", "boot-args.txt")
ROOT_TOKEN = "@ROOT@"          # in a release's boot-args.txt, where the root device goes
GPL_ADDON = b"PDAppleAGXStart"


def file_sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(4 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def check_release_args(line):
    if line.split().count(ROOT_TOKEN) != 1 or re.search(r"(^|\s)(rd|boot-uuid)=", line):
        die(f"a release's boot-args name the root device with one {ROOT_TOKEN}, not with rd= or boot-uuid=")


def stage_name(data):
    """Which known-good boot stage this is, whatever its logo."""
    return GOOD_STAGES.get(sha256(data)) or GOOD_CODE.get(bootlogo.code_sha256(data), "")


def cmd_release(args):
    """Gather one set of files. No Apple firmware: that always comes from the Mac being installed."""
    check_release_args(args.boot_args)
    for path, stage in ((args.stage1, "stage 1"), (args.stage2, "stage 2")):
        if not stage_name(path.read_bytes()).endswith(stage):
            die(f"{path} is not the known-good {stage}")
    if args.out.exists():
        die(f"{args.out} exists; use a new directory")
    args.out.mkdir(parents=True)
    sources = dict(zip(RELEASE_FILES, (args.loader, args.kernel, args.ramdisk, args.root_image, args.stage2, args.stage1)))
    for name, source in sources.items():
        subprocess.run(["/bin/cp", "-c", str(source.resolve()), str(args.out / name)], check=True)    # a clone if it can be
        os.chmod(args.out / name, 0o644)
    for name in ("boot.bin", "m1n1.bin"):      # the logo in them is Gravity Linux's
        data = (args.out / name).read_bytes()
        if bootlogo.spots(data):
            (args.out / name).write_bytes(bootlogo.rebrand(data))
    (args.out / "boot-args.txt").write_text(args.boot_args.strip() + "\n")
    addon = GPL_ADDON in args.kernel.read_bytes()
    (args.out / RELEASE).write_text(json.dumps({
        "format": 1, "board": BOARD, "model": MODEL, "version": args.version, "gpl_addon": addon,
        "files": {n: {"sha256": file_sha256(args.out / n), "size": (args.out / n).stat().st_size} for n in RELEASE_FILES},
    }, indent=1) + "\n")
    print(f"release {args.version}: {args.out}")
    if addon:
        print("the kernel holds the GPL add-on: for your own Mac only, do not publish it (LICENSING.md)")


def load_release(folder):
    """The folder's description, once every file is there and is what it says."""
    try:
        info = json.loads((folder / RELEASE).read_text())
        files = {n: (info["files"][n]["sha256"], info["files"][n]["size"]) for n in RELEASE_FILES}
        version, board = str(info["version"]), info["board"]
    except (OSError, ValueError, KeyError, TypeError):
        die(f"{folder} is not a PureDarwin release folder")
    if info.get("format") != 1 or board != BOARD:
        die(f"release {version} is not for this Mac or this installer")
    for i, (name, (digest, size)) in enumerate(files.items()):
        progress(i / len(files), "Checking the release")
        path = folder / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size != size or file_sha256(path) != digest:
            die(f"{name} in {folder} is damaged or missing; get the release again")
    for name, stage in (("m1n1.bin", "stage 1"), ("boot.bin", "stage 2")):
        if not stage_name((folder / name).read_bytes()).endswith(stage):
            die(f"{name} in the release is not the known-good {stage}")
    check_release_args((folder / "boot-args.txt").read_text())
    return info


def cmd_pack(args):
    """Only what may be given to others: no GPL add-on in the kernel."""
    info = load_release(args.release)
    if info["gpl_addon"] or GPL_ADDON in (args.release / "kernel").read_bytes():
        die("the kernel holds the GPL add-on, so this release is for your own Mac only (LICENSING.md)")
    notice = (pathlib.Path(__file__).resolve().parent / "RELEASE.txt").read_text().replace("@VERSION@", info["version"])
    args.out.mkdir(parents=True, exist_ok=True)
    try:
        archive, entry = pdfetch.pack(args.release, info, notice, args.out, (RELEASE, *RELEASE_FILES))
    except pdfetch.Problem as e:
        die(str(e))
    print(f"{archive}\nfor releases.json, first in \"{BOARD}\":\n{pdfetch.entry_text(entry)}")


def cmd_download(args):
    if os.geteuid() == 0:
        die("download does not need root; run it without sudo")
    try:
        folder, new = pdfetch.download(BOARD, args.dest, (RELEASE, *RELEASE_FILES), load_release, progress)
    except pdfetch.Problem as e:
        die(str(e))
    print(f"{'downloaded' if new else 'already here, and the newest'}: {folder}")
    if os.environ.get("PDM4_PROGRESS"):
        print(f"@folder {folder}", flush=True)


def use_release(args, root):
    """Fill in a command's file options from --release, for a root given as boot-args."""
    folder = args.release
    if not folder:
        return
    if any(getattr(args, n, None) is not None for n in ("payload", "loader", "kernel", "ramdisk", "stage1", "stage2", "boot_args")):
        die("--release already names every file")
    info = load_release(folder)
    args.loader, args.kernel, args.ramdisk = folder / "BOOTAA64.EFI", folder / "kernel", folder / "ramdisk.img"
    args.stage1, args.stage2 = folder / "m1n1.bin", folder / "boot.bin"
    args.boot_args = (folder / "boot-args.txt").read_text().replace(ROOT_TOKEN, root)
    args.label = args.label or info["version"]
    args.trackpad = args.wifi = True


# ---------------------------------------------------------------- package

def collect_payload(args):
    """ESP path -> bytes for the boot files, from --payload and any single-file overrides."""
    files = {}
    if args.payload:
        for esp_path, name in PAYLOAD.items():
            path = args.payload / name
            if path.is_file():
                files[esp_path] = path.read_bytes()
    for esp_path, value in (("EFI/BOOT/BOOTAA64.EFI", args.loader), ("EFI/BOOT/kernel", args.kernel),
                            ("ramdisk.img", args.ramdisk)):
        if value:
            files[esp_path] = value.read_bytes()
    if getattr(args, "trackpad", False):
        files["EFI/BOOT/tpmtfw.bin"] = tpfw.convert(tpfw.find_source().read_bytes())
    if getattr(args, "wifi", False):
        files["EFI/BOOT/wififw.bin"] = wififw.convert()
    if args.boot_args is not None:
        files["EFI/BOOT/boot-args.txt"] = (args.boot_args.strip() + "\n").encode()
    if "EFI/BOOT/boot-args.txt" in files:
        line = files["EFI/BOOT/boot-args.txt"].decode("ascii").strip()
        if len(line) >= 256 or "\n" in line:
            die("boot-args must be one line under 256 characters (XNU's command line limit)")
    if "EFI/BOOT/BOOTAA64.EFI" in files and files["EFI/BOOT/BOOTAA64.EFI"][:2] != b"MZ":
        die("the loader is not a PE/EFI image")
    if "EFI/BOOT/kernel" in files and files["EFI/BOOT/kernel"][:4] != b"\xcf\xfa\xed\xfe":
        die("the kernel is not a 64-bit Mach-O kernel collection")
    return files


def manifest(digests, label):
    """PDM4.JSN: what is on the ESP, so `update` and `logs` can say which build booted."""
    return json.dumps({
        "board": BOARD,
        "label": label,
        "written": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "files": dict(sorted(digests.items())),
    }, indent=1).encode() + b"\n"


def cmd_package(args):
    use_release(args, "rd=md0")
    args.trackpad = args.wifi = False      # `finish` and `update` add this Mac's firmware
    if not args.stage1 or not args.stage2:
        die("give --release, or --stage1 and --stage2 with the payload")
    files = collect_payload(args)
    missing = [p for p in PAYLOAD if p not in files]
    if missing:
        die("missing from the payload: " + ", ".join(missing))
    stage2 = args.stage2.read_bytes()
    stage1 = args.stage1.read_bytes()
    for what, data in (("stage 1", stage1), ("stage 2", stage2)):
        digest = sha256(data)
        if digest in BAD_STAGES:
            die(f"{what} is the {BAD_STAGES[digest]}, which hangs at its logo on J713; use gentoo-m4's")
        print(f"{what}: {stage_name(data) or 'unverified build ' + digest[:16]}")
    out = args.out
    if out.exists() and any(out.iterdir()):
        die(f"{out} is not empty; use a new output directory")
    (out / "os").mkdir(parents=True, exist_ok=True)
    (out / "boot").mkdir(exist_ok=True)

    esp = dict(files)
    esp["m1n1/boot.bin"] = stage2
    esp["FORMAT.TXT"] = MARKER
    for name, size in LOGS.items():
        esp[name] = bytes(size)
    esp[MANIFEST] = manifest({p: sha256(d) for p, d in {**files, "m1n1/boot.bin": stage2}.items()}, args.label)
    total = sum(len(d) for d in esp.values())
    if total > ESP_BYTES - (96 << 20):   # leave room for the firmware and installer data Gravity copies
        die(f"payload is {total >> 20} MiB; it does not fit the {ESP_BYTES >> 20} MiB ESP")

    package = out / "os" / "puredarwin-m4.zip"
    with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        if args.icon:
            archive.write(args.icon, "pd.icns")
        for path in sorted(esp):
            archive.writestr(zipfile.ZipInfo("esp/" + path, (2026, 1, 1, 0, 0, 0)), esp[path],
                             compress_type=zipfile.ZIP_DEFLATED)
    (out / "boot" / "m1n1.bin").write_bytes(stage1)
    (out / "boot" / "m1n1.bin.sha256").write_text(sha256(stage1) + "  m1n1.bin\n")

    entry = {
        "name": "PureDarwin M4",
        "default_os_name": "PureDarwin",
        "boot_object": "m1n1.bin",
        "next_object": "m1n1/boot.bin",
        "package": "puredarwin-m4.zip",      # relative to <repository>/os/
        "supported_fw": [FIRMWARE],
        "supported_boards": [BOARD],
        "extras": [],
        "install_mode": "uefi",
        "partitions": [{
            "name": "EFI", "type": "EFI", "size": f"{ESP_BYTES}B", "format": "fat",
            "volume_id": ESP_VOLUME_ID, "copy_firmware": True, "copy_installer_data": True,
            "source": "esp",
        }],
    }
    if args.icon:
        entry["icon"] = "pd.icns"
    (out / "installer_data.json").write_text(json.dumps({"os_list": [entry]}, indent=1) + "\n")
    sums = [f"{sha256(p.read_bytes())}  {p.relative_to(out)}"
            for p in sorted(out.rglob("*")) if p.is_file() and p.name != "SHA256SUMS"]
    (out / "SHA256SUMS").write_text("\n".join(sums) + "\n")
    print(f"packaged {package} ({package.stat().st_size >> 20} MiB, ESP contents {total >> 20} MiB)")
    for path in sorted(files):
        print(f"  {path:24} {sha256(files[path])[:16]}  {len(files[path])} bytes")
    print(f"install with: {pathlib.Path(sys.argv[0])} install {out}")


# ---------------------------------------------------------------- install

def cmd_install(args):
    out = args.out.resolve()
    if not (out / "installer_data.json").is_file():
        die(f"{out} has no installer_data.json; run `package` first")
    model = subprocess.run(["sysctl", "-n", "hw.model"], capture_output=True, text=True).stdout.strip()
    if model != MODEL and not args.any_model:
        die(f"this build targets {MODEL} (J713); this Mac is {model}")
    if not GRAVITY.is_file():
        die("Gravity Installer is not installed (https://gravitylinux.org)")
    if find_esp(quiet=True):
        print("note: a PureDarwin ESP is already installed; use `update` to change its files", file=sys.stderr)
    print("Choose about 6 GB, then 'PureDarwin M4'. Gravity Installer shrinks macOS and creates the")
    print("startup stub and ESP; the remaining space stays free for the PureDarwin root.")
    # --developer: the size step comes before the image choice and otherwise enforces Gravity's
    # 30 GB Linux minimum; in developer mode the floor is the 2.5 GB stub
    os.execv("/bin/sh", ["/bin/sh", str(GRAVITY), "--developer", "--no-auto-update",
                         "--catalog", str(out / "installer_data.json"), "--repository", str(out), *args.extra])


# ---------------------------------------------------------------- raw FAT reader

class RawDevice:
    """Read-only, sector-aligned access to a block device or an image file."""

    def __init__(self, path, block=4096):
        self.f = open(path, "rb", buffering=0)
        self.block = block

    def read(self, offset, length):
        start = offset - offset % self.block
        end = -(-(offset + length) // self.block) * self.block
        self.f.seek(start)
        data = bytearray()
        while len(data) < end - start:
            chunk = self.f.read(min(end - start - len(data), 8 << 20))
            if not chunk:
                break
            data += chunk
        return bytes(data[offset - start:offset - start + length])

    def close(self):
        self.f.close()


class Fat32:
    """Enough FAT32 to read files by path: 8.3 and long names, any sector size, no writing."""

    def __init__(self, dev):
        self.dev = dev
        bs = dev.read(0, 512)
        self.bps, self.spc, reserved, nfats = struct.unpack_from("<HBHB", bs, 11)
        fat_size, = struct.unpack_from("<I", bs, 36)
        self.root, = struct.unpack_from("<I", bs, 44)
        if bs[510:512] != b"\x55\xaa" or self.bps not in (512, 1024, 2048, 4096) or not self.spc or not fat_size:
            raise ValueError("not a FAT32 volume")
        self.fat_off = reserved * self.bps
        self.data_off = (reserved + nfats * fat_size) * self.bps
        self.csize = self.spc * self.bps
        self.fat_len = fat_size * self.bps
        self._fat = None
        self.dirty = not (struct.unpack_from("<I", self.fat(), 4)[0] & 0x08000000)

    def fat(self):
        if self._fat is None:
            self._fat = self.dev.read(self.fat_off, self.fat_len)
        return self._fat

    def chain(self, first):
        cluster, seen, fat = first & 0x0FFFFFFF, set(), self.fat()
        while 2 <= cluster < 0x0FFFFFF8 and cluster not in seen and cluster * 4 < len(fat):
            seen.add(cluster)
            yield cluster
            cluster = struct.unpack_from("<I", fat, cluster * 4)[0] & 0x0FFFFFFF

    def read_chain(self, first, size=None):
        data, most, runs = bytearray(), max(1, (4 << 20) // self.csize), []
        for c in self.chain(first):          # neighbouring clusters are read together
            if runs and c == sum(runs[-1]) and runs[-1][1] < most:
                runs[-1][1] += 1
            else:
                runs.append([c, 1])
        for start, count in runs:
            data += self.dev.read(self.data_off + (start - 2) * self.csize, count * self.csize)
            if size is not None and len(data) >= size:
                break
        return bytes(data if size is None else data[:size])

    def listdir(self, cluster):
        raw, entries, lfn = self.read_chain(cluster), [], []
        for pos in range(0, len(raw), 32):
            e = raw[pos:pos + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn = []
                continue
            if e[11] & 0x3F == 0x0F:
                lfn.insert(0, (e[1:11] + e[14:26] + e[28:32]).decode("utf-16-le", "replace"))
                continue
            if e[11] & 0x08:          # volume label
                lfn = []
                continue
            short = e[0:8].decode("ascii", "replace").rstrip()
            ext = e[8:11].decode("ascii", "replace").rstrip()
            name = "".join(lfn).split("\0")[0].rstrip("￿") if lfn else short + ("." + ext if ext else "")
            lfn = []
            first = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            entries.append((name, bool(e[11] & 0x10), first, struct.unpack_from("<I", e, 28)[0]))
        return entries

    def lookup(self, path):
        cluster, entry = self.root, None
        for part in [p for p in path.split("/") if p]:
            match = [e for e in self.listdir(cluster) if e[0].upper() == part.upper()]
            if not match:
                return None
            entry = match[0]
            cluster = entry[2]
        return entry

    def read(self, path):
        e = self.lookup(path)
        return None if e is None or e[1] else self.read_chain(e[2], e[3])

    def walk(self, path=""):
        e = self.lookup(path) if path else ("", True, self.root, 0)
        if e is None or not e[1]:
            return
        for name, is_dir, first, size in self.listdir(e[2]):
            if name in (".", "..") or name.startswith("._"):   # macOS AppleDouble files
                continue
            sub = f"{path}/{name}" if path else name
            if is_dir:
                yield from self.walk(sub)
            else:
                yield sub, first, size


def diskutil(verb, *args):
    return plistlib.loads(subprocess.check_output(["/usr/sbin/diskutil", verb, "-plist", *args]))


def find_esp(quiet=False):
    """The internal EFI partition whose FORMAT.TXT is the PureDarwin marker, read without mounting."""
    found = []
    for disk in diskutil("list", "internal").get("AllDisksAndPartitions", []):
        for part in disk.get("Partitions", []):
            if part.get("Content") != "EFI":
                continue
            dev = part["DeviceIdentifier"]
            try:
                raw = RawDevice("/dev/r" + dev)
            except PermissionError:
                if quiet:
                    return None
                die("reading the EFI partitions needs root: run with sudo")
            try:
                if Fat32(raw).read("FORMAT.TXT") == MARKER:
                    found.append(dev)
            except (ValueError, OSError):
                pass
            finally:
                raw.close()
    if len(found) > 1:
        die("more than one PureDarwin ESP: " + ", ".join(found))
    return found[0] if found else None


# ---------------------------------------------------------------- logs

STAGES = [   # (text in LOADER.TXT, what it means), last match wins
    ("xnu-loader", "loader started"),
    ("loaded image", "kernel collection loaded"),
    ("loaded ramdisk", "RAM disk loaded"),
    ("DT: built", "device tree built"),
    ("arm64 boot_args", "boot arguments ready"),
    ("Leaving UEFI boot services", "handed off to XNU"),
]


DESKTOP_LOGS = ("neuswc.log", "argon.log", "dmesg-boot.0.txt")     # in /var/log of PureDarwin's root
DESKTOP_LOG_MAX = 32 << 20


def desktop_logs(esp, dest):
    """What the desktop and the kernel wrote on PureDarwin's own partition, read without mounting it. The boot
    logs matter more, so whatever goes wrong here only leaves these out."""
    try:
        disk = re.fullmatch(r"(disk\d+)s\d+", esp).group(1)
        root = plan_root(disk_parts(disk), esp, diskutil("info", disk)["Size"])[0]
        identity = root and ext4_identity(root["dev"])
        if not identity or identity[0] != ROOT_LABEL:
            return []
        return read_desktop_logs("/dev/" + root["dev"], dest)
    except (Exception, SystemExit) as error:  # noqa: BLE001
        print(f"the desktop's logs could not be read: {error}")
        return []


def read_desktop_logs(device, dest):
    """debugfs opens the file system read-only unless it is told otherwise."""
    debugfs = os.path.join(find_e2fsprogs(), "debugfs")
    saved = []
    for name in DESKTOP_LOGS:
        done = subprocess.run([debugfs, "-R", f"cat /private/var/log/{name}", device], capture_output=True, timeout=60)
        if done.stdout:
            (dest / name).write_bytes(done.stdout[-DESKTOP_LOG_MAX:])
            saved.append(name)
    return saved


def cmd_logs(args):
    if args.image:
        dev_path, dev = str(args.image), args.image.name
    else:
        dev = find_esp()
        if not dev:
            die("no PureDarwin ESP found on the internal disk")
        dev_path = "/dev/r" + dev
    raw = RawDevice(dev_path)
    fs = Fat32(raw)
    dest = args.dest
    dest.mkdir(parents=True, exist_ok=True)
    saved = []
    for name in list(LOGS) + [MANIFEST, "EFI/BOOT/boot-args.txt"]:
        data = fs.read(name)
        if data is not None and data.rstrip(b"\0"):
            (dest / pathlib.Path(name).name).write_bytes(data.rstrip(b"\0"))
            saved.append(name)
    for path, first, size in fs.walk("EFI/PureDarwin/Panics"):
        target = dest / "Panics" / pathlib.Path(path).name
        target.parent.mkdir(exist_ok=True)
        target.write_bytes(fs.read_chain(first, size))
        saved.append(path)
    raw.close()
    if not args.image:
        saved += desktop_logs(dev, dest)
    sudo_uid = os.environ.get("SUDO_UID")
    if sudo_uid:     # hand the copies back to the user who ran sudo
        for p in [dest, *dest.rglob("*")]:
            os.chown(p, int(sudo_uid), int(os.environ.get("SUDO_GID", sudo_uid)))
    print(f"{dev}: FAT32, {fs.bps}-byte sectors{', marked dirty' if fs.dirty else ''}")
    print("saved: " + (", ".join(saved) or "nothing (no boot has written logs yet)"))
    loader = (dest / "LOADER.TXT")
    if loader.is_file():
        text = loader.read_text("ascii", "replace")
        reached = [meaning for needle, meaning in STAGES if needle in text]
        print("furthest loader stage: " + (reached[-1] if reached else "none recorded"))
        if reached and reached[-1] == "handed off to XNU":
            print("after the handoff only the on-screen markers show progress until XNU can write to disk")
        print("--- last lines of LOADER.TXT ---")
        print("\n".join(text.strip().splitlines()[-args.lines:]))


# ---------------------------------------------------------------- writing to the ESP

def unmount(dev):
    """Unmount, however long something else (Spotlight, a virus scanner) keeps the volume busy."""
    os.sync()
    for force in [[]] * 15 + [["force"]] * 3:
        if subprocess.run(["/usr/sbin/diskutil", "unmount", *force, dev], capture_output=True).returncode == 0:
            return
        time.sleep(1)
    die(f"the files are written, but {dev} could not be unmounted; run: diskutil unmount force {dev}")


@contextlib.contextmanager
def mounted(dev):
    """The volume mounted in a folder of its own. That folder is only ever removed with rmdir, which refuses
    a folder that is not empty or still a mount: a recursive cleanup here once emptied the whole ESP."""
    mnt = tempfile.mkdtemp(prefix="pdm4-")
    try:
        subprocess.run(["/usr/sbin/diskutil", "mount", "-mountPoint", mnt, dev], check=True, stdout=subprocess.DEVNULL)
        try:
            yield pathlib.Path(mnt)
        finally:
            unmount(dev)
    finally:
        with contextlib.suppress(OSError):
            os.rmdir(mnt)


def write_files(root, files, old):
    """Each file is written beside the old one, read back, and swapped in."""
    for esp_path, data in files.items():
        target = root / esp_path
        target.parent.mkdir(parents=True, exist_ok=True)
        tmp = target.with_name(target.name + ".new")
        tmp.write_bytes(data)
        os.sync()
        if sha256(tmp.read_bytes()) != sha256(data):
            die(f"verification of {esp_path} failed; old file left in place")
        os.replace(tmp, target)
        print(f"{esp_path:24} {old.get(esp_path, '?')[:16]} -> {sha256(data)[:16]}")


def check_written(dev, files):
    """Read the files back from the disk itself, past macOS's file system."""
    raw = RawDevice("/dev/r" + dev)
    try:
        fs = Fat32(raw)
        for esp_path, data in files.items():
            if fs.read(esp_path) != data:
                die(f"{esp_path} does not read back from {dev}; do not boot PureDarwin")
    finally:
        raw.close()
    print(f"all {len(files)} files read back from {dev} correctly")


# ---------------------------------------------------------------- restore

def is_our_esp(dev, neighbour):
    """An ESP without its marker is still PureDarwin's if it has Gravity's volume ID and our root behind it."""
    raw = RawDevice("/dev/r" + dev)
    try:
        boot = raw.read(0, 512)
    finally:
        raw.close()
    if boot[510:512] != b"\x55\xaa" or struct.unpack_from("<I", boot, 67)[0] != int(ESP_VOLUME_ID, 16):
        return False
    identity = ext4_identity(neighbour)
    return identity is not None and identity[0] == ROOT_LABEL


def root_boot_args(esp):
    """The boot-args for the root behind this ESP, or for the RAM disk if there is none."""
    parts = disk_parts(re.fullmatch(r"(disk\d+)s\d+", esp).group(1))
    after = parts[[p["dev"] for p in parts].index(esp) + 1:][:1]
    identity = ext4_identity(after[0]["dev"]) if after and is_linux(after[0]) else None
    return f"rd=uuid boot-uuid={identity[1]}" if identity and identity[0] == ROOT_LABEL else "rd=md0"


def esp_candidates():
    """(EFI partition, the Linux partition right behind it) on the internal disks."""
    pairs = []
    for disk in diskutil("list", "internal").get("AllDisksAndPartitions", []):
        if any(p.get("Content") == "EFI" for p in disk.get("Partitions", [])):
            parts = disk_parts(disk["DeviceIdentifier"])
            pairs += [(a["dev"], b["dev"]) for a, b in zip(parts, parts[1:]) if a["type"] == "EFI" and is_linux(b)]
    return pairs


def cmd_restore(args):
    if os.geteuid() != 0:
        die("restore needs root: run with sudo")
    if not args.release and not args.stage2:
        die("give --release, or --stage2 with every other file")
    ours = [dev for dev, behind in esp_candidates() if is_our_esp(dev, behind)]
    if args.release and len(ours) == 1:
        use_release(args, root_boot_args(ours[0]))
    elif args.release:
        die("no ESP that is certainly PureDarwin's; nothing changed")
    args.trackpad = args.wifi = True
    files = collect_payload(args)
    missing = [p for p in PAYLOAD if p not in files]
    if missing:
        die("restore writes every boot file; missing: " + ", ".join(missing))
    stage2 = args.stage2.read_bytes()
    if "stage 2" not in stage_name(stage2):
        die("--stage2 is not the known-good m1n1/boot.bin")
    if find_esp():
        die("PureDarwin's boot files are still there; use `update`")
    found = [dev for dev, behind in esp_candidates() if is_our_esp(dev, behind)]
    if len(found) != 1:
        die("no ESP that is certainly PureDarwin's; nothing changed")
    dev = found[0]
    where = diskutil("info", dev).get("MountPoint")
    if where:
        if not pathlib.Path(where).name.startswith("pdm4-"):
            die(f"{dev} is mounted at {where}; unmount it first")
        unmount(dev)     # left behind by an update that could not unmount it
        with contextlib.suppress(OSError):
            os.rmdir(where)
    subprocess.run(["/sbin/fsck_msdos", "-y", "/dev/r" + dev], check=True, stdout=subprocess.DEVNULL)
    files["m1n1/boot.bin"] = stage2
    digests = {p: sha256(d) for p, d in files.items()}
    files.update({name: bytes(size) for name, size in LOGS.items()})
    files[MANIFEST] = manifest(digests, args.label)
    files["FORMAT.TXT"] = MARKER     # last: with it the ESP counts as whole
    with mounted(dev) as root:
        there = root / "EFI/BOOT/BOOTAA64.EFI"
        if there.is_file() and sha256(there.read_bytes()) != digests["EFI/BOOT/BOOTAA64.EFI"]:
            die(f"{dev} holds another boot loader; nothing changed")
        free = shutil.disk_usage(root).free
        if sum(len(d) for d in files.values()) + (8 << 20) > free:     # 8 MiB for part-filled clusters
            die(f"only {free >> 20} MiB free on {dev}; nothing changed")
        print(f"restoring {dev}")
        write_files(root, files, {})
    check_written(dev, files)
    print("restart, hold the power button, and choose PureDarwin")


# ---------------------------------------------------------------- update

def cmd_update(args):
    if os.geteuid() != 0:
        die("update needs root: run with sudo")
    if args.release:
        esp = find_esp()
        if not esp:
            die("no PureDarwin ESP found; install first, or `restore` if its files were lost")
        use_release(args, root_boot_args(esp))
    files = collect_payload(args)
    if not files:
        die("nothing to update: give --release, --payload, --kernel, --loader, --ramdisk, --trackpad, --wifi or --boot-args")
    dev = find_esp()
    if not dev:
        die("no PureDarwin ESP found; install first")
    check = subprocess.run(["/sbin/fsck_msdos", "-n", "/dev/r" + dev], capture_output=True, text=True)
    if check.returncode:
        print(check.stdout + check.stderr, file=sys.stderr)
        if not args.repair:
            die(f"{dev} needs repair before it can be written; rerun with --repair to run fsck_msdos -y")
        subprocess.run(["/sbin/fsck_msdos", "-y", "/dev/r" + dev], check=True)
    if args.release:      # the RAM disk is half the ESP: writing one that is there already would not fit
        raw = RawDevice("/dev/r" + dev)
        try:
            fs = Fat32(raw)
            files = {p: d for p, d in files.items() if fs.read(p) != d}
        finally:
            raw.close()
        if not files:
            print("every boot file is up to date")
            return
    info = diskutil("info", dev)
    if info.get("MountPoint"):
        die(f"{dev} is mounted at {info['MountPoint']}; unmount it first")
    backup = pathlib.Path(args.backup or pathlib.Path(os.path.expanduser("~" + os.environ.get("SUDO_USER", "")))
                          / "PureDarwin-M4-backups" / datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    with mounted(dev) as root:
        if (root / "FORMAT.TXT").read_bytes() != MARKER:
            die("the mounted volume lost its PureDarwin marker; nothing changed")
        # each file is written beside the old one, then swapped in: the largest needs room next
        # to everything still there, and all of them must fit once the old ones are gone
        free = shutil.disk_usage(root).free
        olds = sum((root / p).stat().st_size for p in files if (root / p).is_file())
        news = sum(len(d) for d in files.values())
        biggest = max(len(d) for d in files.values())
        print(f"ESP free {free >> 20} MiB; writing {news >> 20} MiB over {olds >> 20} MiB")
        if biggest + (1 << 20) > free or news + (1 << 20) > free + olds:
            die(f"not enough room on the ESP: {free >> 20} MiB free, need {max(biggest, news - olds) >> 20} MiB; "
                "nothing changed")
        backup.mkdir(parents=True)
        for esp_path in list(files) + [MANIFEST]:
            if (root / esp_path).is_file():
                shutil.copy2(root / esp_path, backup / esp_path.replace("/", "_"))
        old = {}
        if (root / MANIFEST).is_file():
            old = json.loads((root / MANIFEST).read_text()).get("files", {})
        write_files(root, files, old)
        old.update({p: sha256(d) for p, d in files.items()})
        (root / MANIFEST).write_bytes(manifest(old, args.label))
    check_written(dev, files)
    if os.environ.get("SUDO_UID"):
        for p in [backup, *backup.rglob("*")]:
            os.chown(p, int(os.environ["SUDO_UID"]), int(os.environ.get("SUDO_GID", os.environ["SUDO_UID"])))
    print(f"backup of the replaced files: {backup}")
    print("restart, hold the power button, and choose PureDarwin")


# ---------------------------------------------------------------- root

LINUX_TYPE = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"    # what PureDarwin's ext4 boot driver looks for
ROOT_LABEL = b"puredarwin-root"
ROOT_MIN = 1 << 30


def disk_parts(disk):
    """The partitions of a disk in on-disk order."""
    parts = []
    for entry in diskutil("list", disk).get("AllDisksAndPartitions", []):
        for part in entry.get("Partitions", []):
            info = diskutil("info", part["DeviceIdentifier"])
            parts.append({"dev": part["DeviceIdentifier"], "type": part.get("Content", ""),
                          "start": info["PartitionMapPartitionOffset"], "size": info["Size"],
                          "uuid": info.get("DiskUUID", ""), "mounted": info.get("MountPoint", "")})
    return sorted(parts, key=lambda p: p["start"])


def is_linux(part):
    return part["type"].upper() == LINUX_TYPE or part["type"] == "Linux Filesystem"


def plan_root(parts, esp, disk_end):
    """(existing root or None, bytes free after the ESP). The root is always the ESP's neighbour."""
    index = [p["dev"] for p in parts].index(esp)
    end = parts[index]["start"] + parts[index]["size"]
    after = parts[index + 1] if index + 1 < len(parts) else None
    if after and is_linux(after):
        return after, 0
    return None, (after["start"] if after else disk_end) - end


def added_only_root(before, after, esp):
    """True if all that changed is a root after the ESP, and diskutil's own 128 MiB Apple_Boot, which it
    puts behind every Linux partition it makes. Partitions are compared by place, size, type and UUID."""
    key = lambda p: (p["start"], p["size"], p["uuid"], p["type"])  # noqa: E731
    old = {key(p) for p in before}
    new = [p for p in after if key(p) not in old]
    if len(after) != len(before) + len(new) or not 1 <= len(new) <= 2 or not is_linux(new[0]):
        return False
    if len(new) == 2 and (new[1]["type"] != "Apple_Boot" or new[1]["size"] > 1 << 28):
        return False
    index = [p["dev"] for p in after].index(esp)
    if after[index + 1:index + 1 + len(new)] != new:
        return False
    return all(a["start"] + a["size"] <= b["start"] for a, b in zip(after, after[1:]))


def ext4_identity(dev):
    """(label, UUID) of an ext4 file system, or None."""
    with open("/dev/r" + dev, "rb") as f:
        block = f.read(4096)
    if len(block) < 4096 or block[1024 + 0x38:1024 + 0x3a] != b"\x53\xef":
        return None
    return (block[1024 + 0x78:1024 + 0x88].rstrip(b"\0"),
            str(uuid.UUID(bytes=block[1024 + 0x68:1024 + 0x78])).upper())


def find_e2fsprogs():
    places = [os.path.dirname(shutil.which("resize2fs") or "")]
    places += sorted(str(p) for p in pathlib.Path("/nix/store").glob("*-e2fsprogs-*-bin/bin"))
    places += ["/opt/homebrew/opt/e2fsprogs/sbin"]
    for place in places:
        if place and all(os.access(os.path.join(place, t), os.X_OK) for t in ("e2fsck", "tune2fs", "resize2fs")):
            return place
    die("e2fsprogs not found (nix build nixpkgs#e2fsprogs.bin, or brew install e2fsprogs)")


def make_root_image(source, image, size):
    """A copy of the RAM disk grown to `size`, with an identity of its own."""
    tools = find_e2fsprogs()

    def run(tool, *args, ok=(0,)):
        done = subprocess.run([os.path.join(tools, tool), *args], capture_output=True, text=True)
        if done.returncode not in ok:
            die(f"{tool} failed on the image; no disk was touched\n{done.stdout}{done.stderr}")

    shutil.copyfile(source, image)
    os.chmod(image, 0o600)
    if os.path.getsize(image) > size:
        die("the RAM disk image is larger than the partition")
    os.truncate(image, size)
    run("e2fsck", "-f", "-y", str(image), ok=(0, 1))
    run("tune2fs", "-U", "random", "-L", ROOT_LABEL.decode(), str(image))
    run("resize2fs", str(image))
    run("e2fsck", "-f", "-n", str(image))


def copy_verified(image, dev, size):
    """Write the image to the raw partition, then read all of it back."""
    chunk = 4 << 20
    wrote, read = hashlib.sha256(), hashlib.sha256()
    with open(image, "rb") as src, open("/dev/r" + dev, "r+b", buffering=0) as dst:
        left = size
        while left:
            data = src.read(min(chunk, left))
            if len(data) != min(chunk, left) or dst.write(data) != len(data):
                die(f"writing {dev} stopped early; run the command again with --replace")
            wrote.update(data)
            left -= len(data)
            progress(0.5 * (size - left) / size, "Writing PureDarwin")
        os.fsync(dst.fileno())
        dst.seek(0)
        left = size
        while left:
            data = dst.read(min(chunk, left))
            if not data:
                break
            read.update(data)
            left -= len(data)
            progress(1 - 0.5 * left / size, "Checking what was written")
    if wrote.digest() != read.digest():
        die(f"{dev} does not read back what was written; do not boot from it")


def cmd_root(args):
    testing = args.test_esp is not None
    if not testing and os.geteuid() != 0:
        die("root needs root: run with sudo")
    if not args.ramdisk.is_file():
        die(f"no such image: {args.ramdisk}")
    esp = args.test_esp or find_esp()
    if not esp:
        die("no PureDarwin ESP found; install first")
    disk = re.fullmatch(r"(disk\d+)s\d+", esp).group(1)
    if testing and diskutil("info", disk).get("BusProtocol") != "Disk Image":
        die("--test-esp is only for disk images")
    before = disk_parts(disk)
    root, free = plan_root(before, esp, diskutil("info", disk)["Size"])
    if root:
        identity = ext4_identity(root["dev"])
        if identity is None:
            with open("/dev/r" + root["dev"], "rb") as f:
                if any(f.read(1 << 20)):
                    die(f"{root['dev']} after the ESP holds something that is not PureDarwin's; not touching it")
        elif identity[0] != ROOT_LABEL:
            die(f"{root['dev']} after the ESP holds another Linux file system; not touching it")
        if not args.replace:
            die(f"{root['dev']} is already PureDarwin's root"
                f"{' (' + identity[1] + ')' if identity else ', unfinished'}; --replace reinstalls it, erasing its files")
        if root["mounted"]:
            die(f"{root['dev']} is mounted; unmount it first")
        print(f"Will ERASE PureDarwin's root {root['dev']} ({root['size'] / 1e9:.1f} GB) and install it again.")
    else:
        if free < ROOT_MIN:
            die(f"only {free / 1e9:.1f} GB free after {esp}; a root needs {ROOT_MIN / 1e9:.1f} GB")
        print(f"Will add a partition in the {free / 1e9:.1f} GB of free space after {esp}. "
              "No existing partition is changed.")
    if not args.yes and input("Type yes to go on: ").strip() != "yes":
        die("nothing changed")

    find_e2fsprogs()
    home = os.path.expanduser("~" + os.environ.get("SUDO_USER", ""))
    needed = (root["size"] if root else free) + (1 << 30)
    if shutil.disk_usage(home).free < needed:
        die(f"macOS needs {needed / 1e9:.1f} GB free to prepare the root; nothing changed")
    if not root:
        subprocess.run(["/usr/sbin/diskutil", "addPartition", esp, f"%{LINUX_TYPE}%", "%noformat%", "0"], check=True)
        after = disk_parts(disk)

        if not added_only_root(before, after, esp):
            die("the partition table did not change as expected; stopping before writing anything")
        root = plan_root(after, esp, 0)[0]
        print(f"added {root['dev']}, {root['size'] / 1e9:.1f} GB")
    size = root["size"] & ~0xfffff
    with tempfile.TemporaryDirectory(prefix="pdm4-root-", dir=home) as tmp:
        image = pathlib.Path(tmp) / "root.img"
        print("preparing the file system")
        progress(0, "Preparing the file system")
        make_root_image(args.ramdisk, image, size)
        print(f"writing {size / 1e9:.1f} GB to {root['dev']} and reading it back")
        copy_verified(image, root["dev"], size)
    label, ident = ext4_identity(root["dev"])
    print(f"PureDarwin's root is ready on {root['dev']}")
    print(f"boot-args for it: rd=uuid boot-uuid={ident} pdssd=2")


# ---------------------------------------------------------------- finish

def cmd_finish(args):
    """After Gravity Installer: the root partition, then boot files that use it."""
    if os.geteuid() != 0:
        die("finish needs root: run with sudo")
    release = args.release
    load_release(release)
    tpfw.convert(tpfw.find_source().read_bytes())    # anything missing on this Mac stops here, before a disk changes
    wififw.convert()
    args.ramdisk, args.test_esp = release / "root.img", None
    cmd_root(args)
    progress(0, "Updating the boot files")
    cmd_update(argparse.Namespace(release=release, payload=None, loader=None, kernel=None, ramdisk=None, boot_args=None,
                                  label="", trackpad=True, wifi=True, repair=True, backup=None))


# ---------------------------------------------------------------- remove

BOOTER_MAX = 1 << 28


def removed_only_root(before, after, root):
    """True if all that went is the root and the Apple_Boot that diskutil had put behind it."""
    key = lambda p: (p["start"], p["size"], p["uuid"], p["type"])  # noqa: E731
    index = [p["dev"] for p in before].index(root)
    behind = before[index + 1:index + 2]
    booter = behind and behind[0]["type"] == "Apple_Boot" and behind[0]["size"] <= BOOTER_MAX
    kept = [key(p) for p in before[:index] + before[index + (2 if booter else 1):]]
    return [key(p) for p in after] == kept


def startup_group(parts, esp):
    """The volume group of the startup volume right before the ESP: what the installer calls this installation."""
    index = [p["dev"] for p in parts].index(esp)
    if index == 0 or parts[index - 1]["type"] != "Apple_APFS":
        return None
    out = subprocess.check_output(["/usr/sbin/diskutil", "apfs", "list", "-plist"])
    for container in plistlib.loads(out).get("Containers", []):
        if any(store["DeviceIdentifier"] == parts[index - 1]["dev"] for store in container.get("PhysicalStores", [])):
            volumes = [diskutil("info", volume["DeviceIdentifier"]) for volume in container.get("Volumes", [])]
            groups = {volume.get("APFSVolumeGroupID") for volume in volumes} - {None, ""}
            return groups.pop() if len(groups) == 1 else None
    return None


def cmd_remove(args):
    """Undo `root`. The startup entry and boot partition are the installer's, and so is removing them: this tells
    the Mac app which installation is PureDarwin's, since only root can read the marker that shows it."""
    if os.geteuid() != 0:
        die("remove needs root: run with sudo")
    esp = find_esp()
    if not esp:
        ours = [dev for dev, behind in esp_candidates() if is_our_esp(dev, behind)]     # its files may be lost
        if len(ours) != 1:
            die("no PureDarwin found; nothing changed")
        esp = ours[0]
    disk = re.fullmatch(r"(disk\d+)s\d+", esp).group(1)
    before = disk_parts(disk)
    root = plan_root(before, esp, diskutil("info", disk)["Size"])[0]
    group = startup_group(before, esp)
    if not root:
        print("PureDarwin's root is already gone.")
        found(group)
        return
    identity = ext4_identity(root["dev"])
    if identity is None or identity[0] != ROOT_LABEL:
        die(f"{root['dev']} after the ESP is not certainly PureDarwin's; nothing changed")
    if root["mounted"]:
        die(f"{root['dev']} is mounted; unmount it first")
    print(f"Will ERASE PureDarwin's root {root['dev']} ({root['size'] / 1e9:.1f} GB) with every file in it.")
    if not args.yes and input("Type yes to go on: ").strip() != "yes":
        die("nothing changed")
    subprocess.run(["/usr/sbin/diskutil", "eraseVolume", "free", "none", root["dev"]], check=True)
    if not removed_only_root(before, disk_parts(disk), root["dev"]):
        die("the partition table did not change as expected; look at it in Disk Utility before doing anything else")
    print("PureDarwin's root is gone. Its startup entry and boot partition are still there.")
    found(group)


# ---------------------------------------------------------------- status

def cmd_status(args):
    """What can be known without root, for the Mac app. The commands that write check for themselves."""
    def output(*cmd):
        return subprocess.run(cmd, capture_output=True, text=True).stdout.strip()

    esp = root = group = None
    for disk in diskutil("list", "internal").get("AllDisksAndPartitions", []):
        parts = disk_parts(disk["DeviceIdentifier"])
        for part, after in zip(parts, parts[1:] + [None]):
            if part["type"] == "EFI" and not root:
                esp, room = part, (after["start"] if after else disk["Size"]) - part["start"] - part["size"]
                root = after if after and is_linux(after) else None
                group = startup_group(parts, part["dev"])
    battery = output("/usr/bin/pmset", "-g", "batt")
    percent = re.search(r"(\d+)%", battery)
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            tools = bool(find_e2fsprogs())
    except SystemExit:
        tools = False
    model = output("/usr/sbin/sysctl", "-n", "hw.model")
    state = {
        "model": model, "supported": model == MODEL, "macos": output("/usr/bin/sw_vers", "-productVersion"),
        "e2fsprogs": tools,
        "power": "AC Power" in battery, "battery": int(percent.group(1)) if percent else 100,
        "state": "installed" if root else "startup" if esp else "none",
        "esp": esp["dev"] if esp else "", "root": root["dev"] if root else "", "group": group or "",
        "root_bytes": root["size"] if root else 0, "room_bytes": room if esp and not root else 0,
        "mac_free_bytes": shutil.disk_usage(os.path.expanduser("~")).free,
    }
    if args.json:
        print(json.dumps(state))
    else:
        for key, value in state.items():
            print(f"{key:15} {value}")


# ---------------------------------------------------------------- main

def payload_options(p):
    p.add_argument("--release", type=pathlib.Path, help="release folder, in place of the single files")
    p.add_argument("--payload", type=pathlib.Path, help="directory with BOOTAA64.EFI, kernel, ramdisk.img, boot-args.txt")
    p.add_argument("--loader", type=pathlib.Path, help="xnu-loader BOOTAA64.EFI")
    p.add_argument("--kernel", type=pathlib.Path, help="T8132 kernel collection")
    p.add_argument("--ramdisk", type=pathlib.Path, help="root RAM disk image")
    p.add_argument("--boot-args", help="XNU command line (replaces boot-args.txt)")
    p.add_argument("--label", default="", help="free text recorded in the ESP manifest")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("package", help="build the Gravity Installer catalog and package")
    payload_options(p)
    p.add_argument("--stage2", type=pathlib.Path, help="m1n1 second stage (m1n1 + U-Boot + DTB), m1n1/boot.bin")
    p.add_argument("--stage1", type=pathlib.Path, help="m1n1 first stage for the startup stub, m1n1.bin")
    p.add_argument("--icon", type=pathlib.Path, help="volume icon (.icns) for Startup Options")
    p.add_argument("out", type=pathlib.Path)
    p.set_defaults(func=cmd_package)
    p = sub.add_parser("install", help="open Gravity Installer on a package")
    p.add_argument("out", type=pathlib.Path)
    p.add_argument("--any-model", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("extra", nargs="*", help="further Gravity Installer options, after --")
    p.set_defaults(func=cmd_install)
    p = sub.add_parser("logs", help="copy the boot logs off the ESP without mounting it (sudo)")
    p.add_argument("dest", type=pathlib.Path)
    p.add_argument("--image", type=pathlib.Path, help="read a partition image instead of the disk")
    p.add_argument("--lines", type=int, default=25)
    p.set_defaults(func=cmd_logs)
    p = sub.add_parser("update", help="replace boot files on the installed ESP (sudo)")
    payload_options(p)
    p.add_argument("--trackpad", action="store_true", help="add this Mac's own trackpad firmware")
    p.add_argument("--wifi", action="store_true", help="add this Mac's own Wi-Fi firmware")
    p.add_argument("--repair", action="store_true", help="run fsck_msdos -y if the ESP is dirty")
    p.add_argument("--backup", type=pathlib.Path, help="where to keep the replaced files")
    p.set_defaults(func=cmd_update)
    p = sub.add_parser("restore", help="put every boot file back on an ESP that lost them (sudo)")
    payload_options(p)
    p.add_argument("--stage2", type=pathlib.Path, help="m1n1/boot.bin")
    p.set_defaults(func=cmd_restore)
    p = sub.add_parser("root", help="give PureDarwin its own root partition after the ESP (sudo)")
    p.add_argument("--ramdisk", type=pathlib.Path, required=True, help="root RAM disk image to install from")
    p.add_argument("--replace", action="store_true", help="erase PureDarwin's root partition and install it again")
    p.add_argument("--yes", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--test-esp", help=argparse.SUPPRESS)
    p.set_defaults(func=cmd_root)
    p = sub.add_parser("release", help="gather a release folder")
    for name in ("loader", "kernel", "ramdisk", "root-image", "stage1", "stage2"):
        p.add_argument("--" + name, type=pathlib.Path, required=True)
    p.add_argument("--boot-args", required=True, help=f"with {ROOT_TOKEN} where the root device goes")
    p.add_argument("--version", required=True)
    p.add_argument("out", type=pathlib.Path)
    p.set_defaults(func=cmd_release)
    p = sub.add_parser("pack", help="make one file of a release folder, for GitHub")
    p.add_argument("release", type=pathlib.Path)
    p.add_argument("out", type=pathlib.Path)
    p.set_defaults(func=cmd_pack)

    p = sub.add_parser("download", help="get the newest release from GitHub")
    p.add_argument("dest", type=pathlib.Path)
    p.set_defaults(func=cmd_download)

    p = sub.add_parser("finish", help="add the root partition and point the boot files at it (sudo)")
    p.add_argument("--release", type=pathlib.Path, required=True)
    p.add_argument("--replace", action="store_true", help="erase PureDarwin's root partition and install it again")
    p.add_argument("--yes", action="store_true", help=argparse.SUPPRESS)
    p.set_defaults(func=cmd_finish)
    p = sub.add_parser("remove", help="erase PureDarwin's root partition (sudo)")
    p.add_argument("--yes", action="store_true", help=argparse.SUPPRESS)
    p.set_defaults(func=cmd_remove)
    p = sub.add_parser("status", help="what is installed, as far as it shows without root")
    p.add_argument("--json", action="store_true")
    p.set_defaults(func=cmd_status)
    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
