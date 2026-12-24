# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""Packing and downloading a release, from a web server on this computer: python3 tools/j713/test_pdfetch.py"""
import http.server
import io
import json
import lzma
import pathlib
import sys
import tarfile
import tempfile
import threading

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pdfetch  # noqa: E402

work = pathlib.Path(tempfile.mkdtemp(prefix="pdfetch-"))
served, asked, broken = {}, [], []
NAMES = ("release.json", "kernel", "root.img")


class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        asked.append((self.path, self.headers.get("Range")))
        data = served.get(self.path)
        if data is None:
            return self.send_error(404)
        start = int((self.headers.get("Range") or "bytes=0-")[6:-1])
        self.send_response(206 if start else 200)
        self.send_header("Content-Length", str(len(data) - start))
        self.end_headers()
        self.wfile.write(data[start:broken.pop() if broken and self.path != "/list" else None])      # a broken one stops early

    def log_message(self, *_):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f"http://127.0.0.1:{server.server_port}"


def get(where="got", check=lambda folder: None):
    return pdfetch.download("j713", work / where, NAMES, check, lambda *_: None, base + "/list", base + "/files/")


def refuses(text, *args, **more):
    try:
        get(*args, **more)
    except pdfetch.Problem as e:
        assert text in str(e), e
        return
    raise AssertionError("not refused: " + text)


def offer(**change):
    served["/list"] = json.dumps({"j713": [{**entry, **change}]}).encode()


# pack: the same bytes twice
source = work / "source"
source.mkdir()
for name, data in (("release.json", b"{}"), ("kernel", bytes(range(256)) * 9000), ("root.img", bytes(5 << 20) + b"end")):
    (source / name).write_bytes(data)
info = {"board": "j713", "version": "v1.2"}
(work / "a").mkdir(), (work / "b").mkdir()
archive, entry = pdfetch.pack(source, info, "read me\n", work / "a", NAMES)
again, entry2 = pdfetch.pack(source, info, "read me\n", work / "b", NAMES)
assert archive.read_bytes() == again.read_bytes() and entry == entry2 and archive.name == "PureDarwin-j713-v1.2.tar.xz"
assert entry["url"] == "https://github.com/vgs499p/puredarwin-silicon/releases/download/v1.2/" + archive.name
data = archive.read_bytes()
served["/files/x"] = data
entry["url"] = base + "/files/x"

refuses("GitHub answered 404")
served["/list"] = b'{"j713": []}'
refuses("no release for this Mac")
served["/list"] = b"<html>"
refuses("could not be read")
for change in ({"url": "https://example.org/files/x"}, {"version": "../../x"}, {"sha256": "no"}, {"size": -1}, {"unpacked": "x"}):
    offer(**change)
    refuses("not what this installer expects")
assert not [a for a in asked if a[0] == "/files/x"] and not (work / "got").exists(), "nothing was downloaded"

# stops half way, goes on from there, and is then whole
offer()
broken.append(len(data) // 2)
refuses("stopped")
assert (work / "got/PureDarwin-j713-v1.2.part").stat().st_size == len(data) // 2
folder, new = get()
assert new and asked[-1] == ("/files/x", f"bytes={len(data) // 2}-")
assert folder == work / "got/PureDarwin-j713-v1.2" and [p.name for p in (work / "got").iterdir()] == [folder.name]
assert all((folder / n).read_bytes() == (source / n).read_bytes() for n in NAMES) and (folder / "README.txt").read_text() == "read me\n"

# a second time nothing is fetched, and a damaged folder is said to be one
asked.clear()
assert get() == (folder, False) and [a[0] for a in asked] == ["/list"]


def damaged(folder):
    raise pdfetch.Problem("damaged")


refuses("damaged", check=damaged)
refuses("damaged", "other", check=damaged)          # checked before it gets its name
assert not (work / "other/PureDarwin-j713-v1.2").exists()

# another file than the list names
offer(sha256="0" * 64)
refuses("thrown away", "wrong")
assert not list((work / "wrong").iterdir())
offer(size=len(data) - 5)
refuses("thrown away", "long")


# archives that want to write elsewhere, or too much
def evil(name, size=3, kind=tarfile.REGTYPE):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w") as tar:
        item = tarfile.TarInfo(name)
        item.size, item.type, item.linkname = size if kind == tarfile.REGTYPE else 0, kind, "/etc/passwd"
        tar.addfile(item, io.BytesIO(bytes(size)))
    return lzma.compress(out.getvalue())


for i, bad in enumerate((evil("x/../../../escaped"), evil("x/kernel", kind=tarfile.SYMTYPE), evil("x/kernel", 50 << 20), b"not xz at all")):
    served["/files/x"] = bad
    offer(size=len(bad), sha256=pdfetch.hashlib.sha256(bad).hexdigest(), version=f"bad{i}")
    refuses("cannot be unpacked" if i == 3 else "unexpected", "evil")
    assert not (work / f"evil/PureDarwin-j713-bad{i}").exists()
assert not list(work.rglob("escaped")) and not list((work / "evil").glob(".unpacking-*"))
print("pdfetch: ok")
