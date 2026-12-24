# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""Release folders as one file on GitHub: `pdm4.py pack` makes it, `pdm4.py download` gets it. Never run as root.

Which releases there are is in releases.json beside this file, read from the repository itself. (GitHub's API would
list them too, but it answers only a few requests an hour for everybody behind one address.) The list holds each file's
SHA-256, and the release folder inside is checked again, file by file, by whoever uses it.
"""
import hashlib
import json
import lzma
import os
import pathlib
import re
import shutil
import subprocess
import tarfile
import tempfile
import urllib.error
import urllib.request

REPOSITORY = "vgs499p/puredarwin-silicon"
LIST = f"https://raw.githubusercontent.com/{REPOSITORY}/HEAD/tools/j713/releases.json"
FILES = f"https://github.com/{REPOSITORY}/releases/download/"
NOTICE = "README.txt"


class Problem(Exception):
    pass


def archive_name(board, version):
    return f"PureDarwin-{board}-{version}"


def request(url, start=0):
    headers = {"User-Agent": "PureDarwin-Installer"}
    if start:
        headers["Range"] = f"bytes={start}-"
    return urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=30)


def newest(board, url=LIST, files=FILES):
    """The first entry for this Mac in the list, if it is one this installer can trust the shape of."""
    try:
        with request(url) as answer:
            releases = json.loads(answer.read(1 << 20))[board]
    except urllib.error.HTTPError as e:
        raise Problem(f"GitHub answered {e.code} when asked for the list of releases; try again later")
    except (OSError, ValueError, KeyError, TypeError) as e:
        raise Problem(f"the list of releases could not be read ({e}); check the internet connection")
    if not releases:
        raise Problem("there is no release for this Mac yet")
    found = releases[0]
    try:
        good = (re.fullmatch(r"[\w][\w.-]{0,40}", found["version"]) and re.fullmatch(r"[0-9a-f]{64}", found["sha256"])
                and 0 < int(found["size"]) < 1 << 31 and 0 < int(found["unpacked"]) < 1 << 34
                and found["url"].startswith(files))
    except (KeyError, TypeError, ValueError):
        good = False
    if not good:
        raise Problem("the list of releases is not what this installer expects; get the newest installer")
    return found


def fetch(found, part, progress):
    """Into `part`, going on where an earlier try stopped."""
    size, digest = int(found["size"]), hashlib.sha256()
    have = part.stat().st_size if part.is_file() and not part.is_symlink() else 0
    if have > size:
        have = 0
    try:
        with open(part, "r+b" if have else "wb") as out:
            while have and (data := out.read(4 << 20)):
                digest.update(data)
            if have < size:
                with request(found["url"], have) as answer:
                    if have and answer.status != 206:      # it starts from the beginning after all
                        out.seek(0)
                        have, digest = 0, hashlib.sha256()
                    while data := answer.read(1 << 20):
                        have += len(data)
                        if have > size:
                            break
                        digest.update(data)
                        out.write(data)
                        progress(0.8 * have / size, f"Downloading PureDarwin {found['version']}")
            out.truncate()
    except OSError as e:
        raise Problem(f"the download stopped ({e}); try again, it goes on where it was")
    if have < size:
        raise Problem("the download stopped early; try again, it goes on where it was")
    if have > size or digest.hexdigest() != found["sha256"]:
        part.unlink()
        raise Problem("the download is not the file the release list names, so it was thrown away; try again")


def unpack(archive, folder, names, limit, progress):
    """Only the files a release has, as plain files, whatever else the archive says."""
    left = limit
    try:
        with lzma.open(archive) as stream, tarfile.open(fileobj=stream, mode="r|") as tar:
            for member in tar:
                name = member.name.split("/")[-1]
                if not member.isreg() or name not in names or (folder / name).exists() or member.size > left:
                    raise Problem(f"the release holds something unexpected: {member.name[:80]}")
                source = tar.extractfile(member)
                with open(folder / name, "xb") as out:
                    while data := source.read(4 << 20):
                        out.write(data)
                        left -= len(data)
                        progress(0.8 + 0.2 * (1 - left / limit), "Unpacking PureDarwin")
    except (lzma.LZMAError, tarfile.TarError, EOFError) as e:
        raise Problem(f"the release cannot be unpacked ({e})")


def download(board, destination, names, check, progress, url=LIST, files=FILES):
    """The newest release for `board`, as a folder in `destination`. An existing one is used if it is whole."""
    found = newest(board, url, files)
    name = archive_name(board, found["version"])
    folder, part = destination / name, destination / (name + ".part")
    if folder.is_dir():
        check(folder)
        return folder, False
    destination.mkdir(parents=True, exist_ok=True)
    have = part.stat().st_size if part.is_file() else 0
    needed = int(found["size"]) - have + int(found["unpacked"]) + (1 << 30)
    if shutil.disk_usage(destination).free < needed:
        raise Problem(f"macOS needs {needed / 1e9:.0f} GB free to download PureDarwin")
    fetch(found, part, progress)
    with tempfile.TemporaryDirectory(prefix=".unpacking-", dir=destination) as tmp:
        new = pathlib.Path(tmp) / name
        new.mkdir()
        unpack(part, new, {*names, NOTICE}, int(found["unpacked"]) + (1 << 20), progress)
        check(new)
        new.rename(folder)
    part.unlink()
    return folder, True


def pack(folder, info, notice, out, names):
    """One .tar.xz of a release folder, the same bytes every time, and its entry for releases.json."""
    name = archive_name(info["board"], info["version"])
    archive = out / (name + ".tar.xz")
    if archive.exists():
        raise Problem(f"{archive} exists already")
    xz = shutil.which("xz")
    if not xz:
        raise Problem("xz not found (brew install xz)")
    total = 0
    with tempfile.TemporaryDirectory() as tmp, open(archive, "xb") as file:
        readme = pathlib.Path(tmp) / NOTICE
        readme.write_text(notice)
        packer = subprocess.Popen([xz, "-T0", "-6", "-c"], stdin=subprocess.PIPE, stdout=file)
        with tarfile.open(fileobj=packer.stdin, mode="w|", format=tarfile.USTAR_FORMAT) as tar:
            for path in [readme, *(folder / n for n in names)]:
                entry = tarfile.TarInfo(f"{name}/{path.name}")
                entry.size, entry.mode, entry.mtime = path.stat().st_size, 0o644, 1767225600
                total += entry.size
                with open(path, "rb") as source:
                    tar.addfile(entry, source)
        packer.stdin.close()
        if packer.wait():
            archive.unlink()
            raise Problem("xz failed")
    digest = hashlib.sha256()
    with open(archive, "rb") as file:
        while data := file.read(4 << 20):
            digest.update(data)
    return archive, {"version": info["version"], "url": f"{FILES}{info['version']}/{archive.name}",
                     "size": os.path.getsize(archive), "unpacked": total, "sha256": digest.hexdigest()}


def entry_text(entry):
    return json.dumps(entry, indent=1)
