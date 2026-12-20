#!/usr/bin/env python3
"""PureDarwin on the 13-inch MacBook Air M4 (J713, T8132): package, install, read logs, update.

    pdm4.py package --payload DIR --stage2 boot.bin --stage1 m1n1.bin OUT
    pdm4.py install OUT
    sudo pdm4.py logs DEST
    sudo pdm4.py update [--payload DIR] [--kernel F] [--loader F] [--ramdisk F] [--boot-args "..."]

The install goes through Gravity Installer in its UEFI mode, like a 6 GB Gravity Linux
install: a 2.5 GB startup stub, one 1 GiB EFI System Partition holding m1n1's second stage,
xnu-loader, the kernel collection and the RAM disk, and the rest of the chosen size left free
for a PureDarwin root partition once XNU has a storage driver. Gravity's Linux mode would add
partitions, but it insists on 30 GB.

Python standard library only. Nothing here writes to a disk except `update`, which only
replaces files on the one EFI partition that carries the PureDarwin marker.
"""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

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
BAD_STAGES = {   # hangs at the white Arch logo on J713
    "03117dab8b739cd26f1e3efabd6fe62df856824f1055d1a6698a2eb7a5a46b4d": "gravity-arch stage 1",
}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def die(message):
    sys.exit("pdm4: " + message)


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
        print(f"{what}: {GOOD_STAGES.get(digest, 'unverified build ' + digest[:16])}")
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
        "name": "PureDarwin M4 (experimental, RAM disk)",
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
        data = bytearray()
        for c in self.chain(first):
            data += self.dev.read(self.data_off + (c - 2) * self.csize, self.csize)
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


# ---------------------------------------------------------------- update

def cmd_update(args):
    if os.geteuid() != 0:
        die("update needs root: run with sudo")
    files = collect_payload(args)
    if not files:
        die("nothing to update: give --payload, --kernel, --loader, --ramdisk or --boot-args")
    dev = find_esp()
    if not dev:
        die("no PureDarwin ESP found; install first")
    check = subprocess.run(["/sbin/fsck_msdos", "-n", "/dev/r" + dev], capture_output=True, text=True)
    if check.returncode:
        print(check.stdout + check.stderr, file=sys.stderr)
        if not args.repair:
            die(f"{dev} needs repair before it can be written; rerun with --repair to run fsck_msdos -y")
        subprocess.run(["/sbin/fsck_msdos", "-y", "/dev/r" + dev], check=True)
    info = diskutil("info", dev)
    if info.get("MountPoint"):
        die(f"{dev} is mounted at {info['MountPoint']}; unmount it first")
    backup = pathlib.Path(args.backup or pathlib.Path(os.path.expanduser("~" + os.environ.get("SUDO_USER", "")))
                          / "PureDarwin-M4-backups" / datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    with tempfile.TemporaryDirectory(prefix="pdm4-") as mnt:
        subprocess.run(["/usr/sbin/diskutil", "mount", "-mountPoint", mnt, dev], check=True, stdout=subprocess.DEVNULL)
        try:
            root = pathlib.Path(mnt)
            if (root / "FORMAT.TXT").read_bytes() != MARKER:
                die("the mounted volume lost its PureDarwin marker; nothing changed")
            backup.mkdir(parents=True)
            for esp_path in list(files) + [MANIFEST]:
                if (root / esp_path).is_file():
                    shutil.copy2(root / esp_path, backup / esp_path.replace("/", "_"))
            old = {}
            if (root / MANIFEST).is_file():
                old = json.loads((root / MANIFEST).read_text()).get("files", {})
            for esp_path, data in files.items():
                target = root / esp_path
                tmp = target.with_name(target.name + ".new")
                tmp.write_bytes(data)
                os.sync()
                if sha256(tmp.read_bytes()) != sha256(data):
                    die(f"verification of {esp_path} failed; old file left in place")
                os.replace(tmp, target)
                print(f"{esp_path:24} {old.get(esp_path, '?')[:16]} -> {sha256(data)[:16]}")
            old.update({p: sha256(d) for p, d in files.items()})
            (root / MANIFEST).write_bytes(manifest(old, args.label))
            os.sync()
        finally:
            subprocess.run(["/usr/sbin/diskutil", "unmount", dev], check=False, stdout=subprocess.DEVNULL)
    if os.environ.get("SUDO_UID"):
        for p in [backup, *backup.rglob("*")]:
            os.chown(p, int(os.environ["SUDO_UID"]), int(os.environ.get("SUDO_GID", os.environ["SUDO_UID"])))
    print(f"backup of the replaced files: {backup}")
    print("restart, hold the power button, and choose PureDarwin")


# ---------------------------------------------------------------- main

def payload_options(p):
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
    p.add_argument("--stage2", type=pathlib.Path, required=True, help="m1n1 second stage (m1n1 + U-Boot + DTB), m1n1/boot.bin")
    p.add_argument("--stage1", type=pathlib.Path, required=True, help="m1n1 first stage for the startup stub, m1n1.bin")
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
    p.add_argument("--repair", action="store_true", help="run fsck_msdos -y if the ESP is dirty")
    p.add_argument("--backup", type=pathlib.Path, help="where to keep the replaced files")
    p.set_defaults(func=cmd_update)
    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
