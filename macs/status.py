#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""Writes docs/STATUS.md and the lists on the front page from macs/*.json.

    python3 macs/status.py              write them
    python3 macs/status.py --check      only say what is wrong or out of date (GitHub runs this)
    python3 macs/status.py --new BOARD  start macs/BOARD.json from macs/reports/BOARD.json

Python standard library only.
"""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
STATES = {      # state: (picture, title on the front page)
    "works": (":white_check_mark:", "Works"),
    "partly": (":warning:", "Partly"),
    "no": (":x:", "Not yet"),
    "untested": (":grey_question:", "Nobody has tried"),
    "none": (":heavy_minus_sign:", "This Mac does not have it"),
}
PRIVATE = [     # what must not be in a public file
    (re.compile(r"\b(?:[0-9a-f]{2}:){5}[0-9a-f]{2}\b", re.I), "a network address"),
    (re.compile(r"/Users/|/home/"), "a home folder"),
    (re.compile(r"[\w.+-]+@[\w-]+\.\w+"), "an email address"),
    (re.compile(r"\b[0-9A-F]{8}-(?:[0-9A-F]{4}-){3}[0-9A-F]{12}\b", re.I), "a UUID"),
]


def load():
    files = [p for p in sorted((ROOT / "macs").glob("*.json")) if p.name != "features.json"]
    try:
        return json.loads((ROOT / "macs/features.json").read_text()), [json.loads(p.read_text()) | {"file": p.name} for p in files]
    except ValueError as error:
        sys.exit(f"status: a file in macs/ is not valid JSON: {error}")


def problems(groups, macs):
    known = [key for _, features in groups for key, _ in features]
    for mac in macs:
        say = lambda text: f"macs/{mac['file']}: {text}"  # noqa: B023,E731
        lacking = [k for k in ("board", "model", "name", "chip", "features") if not mac.get(k)]
        if lacking:
            yield say("needs " + ", ".join(lacking))
            continue
        if mac["file"] != mac["board"] + ".json":
            yield say(f"should be named {mac['board']}.json")
        if not (ROOT / "macs/reports" / mac["file"]).is_file():
            yield say("has no report; run python3 macs/report.py --save on that Mac")
        for key, feature in mac["features"].items():
            if key not in known:
                yield say(f"{key} is not in features.json")
            elif feature.get("state") not in STATES:
                yield say(f"{key}: the state is one of {', '.join(STATES)}")
            elif feature["state"] == "works" and not feature.get("seen"):
                yield say(f"{key}: works needs \"seen\", the day and version it was seen on the Mac")
    for path in sorted((ROOT / "macs").rglob("*.json")):
        text = path.read_text()
        for pattern, what in PRIVATE:
            if pattern.search(text):
                yield f"{path.relative_to(ROOT)}: looks like it holds {what}"
        if not text.isascii():
            yield f"{path.relative_to(ROOT)}: plain ASCII only"


def state(mac, key):
    return mac["features"].get(key, {"state": "untested"})


def front(groups, macs):
    """The front page: which Macs, and what works on the one that is furthest."""
    best = max(macs, key=lambda m: sum(f["state"] == "works" for f in m["features"].values()))
    lines = ["| Mac | Chip | Works | Last tried |", "|---|---|---|---|"]
    total = sum(len(features) for _, features in groups)
    for mac in macs:
        have = total - sum(f["state"] == "none" for f in mac["features"].values())
        works = sum(f["state"] == "works" for f in mac["features"].values())
        lines.append(f"| [{mac['name']}](docs/STATUS.md#{mac['board']}) | {mac['chip']} | {works} of {have} | {mac.get('tested') or 'never'} |")
    lines += ["", f"On the {best['name']}:", "", "| | |", "|---|---|"]
    for name in ("works", "partly", "no", "untested"):
        titles = [title for _, features in groups for key, title in features if state(best, key)["state"] == name]
        if titles:
            lines.append(f"| {STATES[name][0]}&nbsp;**{STATES[name][1].replace(' ', '&nbsp;')}** | {' / '.join(titles)} |")
    return "\n".join(lines).rstrip()


def page(groups, macs):
    lines = ["# What works on which Mac", "",
             "<!-- Written by macs/status.py from macs/*.json. Change those files, not this one. -->", "",
             "Only what somebody saw on the Mac itself counts as working. A driver that compiles, or passes its tests on a",
             "computer, does not. To change a line or add your Mac, see [Add your Mac](ADD-A-MAC.md).", "",
             "| | Meaning |", "|---|---|", *(f"| {picture} | {title} |" for picture, title in STATES.values()), ""]
    for mac in macs:
        lines += [f"<a id=\"{mac['board']}\"></a>", "", f"## {mac['name']}", "",
                  f"{mac['model']}, board {mac['board'].upper()}, chip {mac['chip']}. Last tried: {mac.get('tested') or 'never'}."]
        if mac.get("testers"):
            lines += ["Tested by " + ", ".join(f"[{t}](https://github.com/{t})" for t in mac["testers"]) + "."]
        for group, features in groups:
            lines += ["", f"### {group}", "", "| | Feature | First seen working | Notes |", "|---|---|---|---|"]
            for key, title in features:
                f = state(mac, key)
                lines.append(f"| {STATES[f['state']][0]} | {title} | {f.get('seen', '') if f['state'] == 'works' else ''} | {f.get('note', '')} |")
        lines.append("")
    return "\n".join(lines)


def between(text, new):
    start, end = "<!-- status: written by macs/status.py -->\n", "\n<!-- end of status -->"
    if text.count(start) != 1 or end not in text.split(start)[1]:
        sys.exit("status: README.md lost the comments around its status lists")
    before, rest = text.split(start)
    return before + start + new + end + rest.split(end, 1)[1]


def new_mac(board):
    target, report = ROOT / f"macs/{board}.json", ROOT / f"macs/reports/{board}.json"
    if target.exists():
        sys.exit(f"status: {target.relative_to(ROOT)} exists already")
    if not re.fullmatch(r"[a-z]+\d+[a-z]*", board) or not report.is_file():
        sys.exit(f"status: no macs/reports/{board}.json; run python3 macs/report.py --save on that Mac first")
    seen = json.loads(report.read_text())
    features = {key: {"state": "untested"} for _, group in load()[0] for key, _ in group}
    body = json.dumps({"board": board, "model": seen["model"], "name": seen["name"],
                       "chip": f"{seen['chip_name'].removeprefix('Apple ')} ({seen['chip'].upper()})", "tested": "", "testers": []}, indent=1)
    rows = ",\n".join(f"  {json.dumps(k)}: {json.dumps(v)}" for k, v in features.items())
    target.write_text(body[:-2] + ',\n "features": {\n' + rows + "\n }\n}\n")
    print(f"wrote {target.relative_to(ROOT)}")


def main():
    if sys.argv[1:2] == ["--new"] and len(sys.argv) == 3:
        new_mac(sys.argv[2])
    elif sys.argv[1:] not in ([], ["--check"]):
        sys.exit(__doc__)
    groups, macs = load()
    wrong = list(problems(groups, macs))
    if not wrong:
        readme = ROOT / "README.md"
        pages = {ROOT / "docs/STATUS.md": page(groups, macs), readme: between(readme.read_text(), front(groups, macs))}
        for path, text in pages.items():
            if "--check" not in sys.argv:
                path.write_text(text)
            elif not path.is_file() or path.read_text() != text:
                wrong.append(f"{path.relative_to(ROOT)} is out of date; run python3 macs/status.py")
    sys.exit("\n".join(wrong) if wrong else None)


if __name__ == "__main__":
    main()
