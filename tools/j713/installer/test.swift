// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// The app against a stand-in for pdm4.py, without root and without disks: test.sh [PICTURE_FOLDER]

import AppKit
import SwiftUI

let fake = #"""
import json, os, sys, time
from pathlib import Path
me, args = Path(__file__).parent, sys.argv[1:]
with open(me / "calls", "a") as f:
    f.write(json.dumps([args, os.environ.get("SUDO_USER", ""), os.environ.get("PDM4_PROGRESS")]) + "\n")
if args[0] == "status":
    print((me / "status.json").read_text())
elif args[0] == "download":
    print("@progress 0.400 Downloading PureDarwin v27")
    if (me / "offline").exists():
        sys.exit("pdm4: the download stopped (no route); try again, it goes on where it was")
    new = Path(args[1]) / "PureDarwin j713 v27"
    new.mkdir(parents=True, exist_ok=True)
    (new / "release.json").write_text('{"format": 1, "board": "j713", "version": "v27", "files": {}}')
    print(f"@folder {new}")
elif args[0] == "remove":
    print("@found E3F5511C-0000-41B5-AFC3-57EF62EB407F")
elif args[0] == "package":
    Path(args[-1]).mkdir()
    (Path(args[-1]) / "made").write_text(str(time.time()))
elif (me / "fail").exists():
    print("some detail")
    sys.exit("pdm4: the battery is on fire: run away\nsecond line")
elif (me / "die").exists():
    print("@progress 0.100 Writing")
    os.kill(os.getppid(), 9)
else:
    print("@progress 0.500 Half way there")
    print("wrote ' $HOME `x` \" ok")
    time.sleep(0.4)
    print("@progress 1.000 Nearly")
"""#

// the engine: answers like the real one, keeps what it was asked, and can fail
let fakeEngine = #"""
#!/usr/bin/python3 -B
import json, sys
from pathlib import Path
me = Path(__file__).parent
def say(**frame): print(json.dumps(frame), flush=True)
say(type="hello", version=1)
for line in sys.stdin:
    ask = json.loads(line)
    method = ask["method"]
    with open(me / "engine-calls", "a") as f:
        f.write(json.dumps([method, ask, sys.argv[1:]]) + "\n")
    if method == "listSoftware":
        result = [{"id": "x", "name": "Other", "mode": "uefi"}, {"id": "pd", "name": "PureDarwin M4", "mode": "uefi"}]
    elif method == "inspect":
        result = json.loads((me / "inspect.json").read_text())
    elif method in ("plan", "planMaintenance"):
        result = {"id": "plan-1", "changes": ["Shrink macOS"]}
    else:
        result = {"status": "restartRequired"}
    if method in ("install", "maintain"):
        say(type="event", step="ipsw", title="Opening Apple restore firmware", help="", fraction=0.25, detail="1 of 4")
        if (me / "engine-dies").exists():
            sys.exit(1)
        if ask["password"] != "made up":
            say(type="error", id=ask["id"], message="The password is not right", didBeginMutation=False)
            continue
    say(type="result", id="0", result={})      # someone else's answer
    say(type="result", id=ask["id"], result=result, version=1)
"""#

let fakeSudo = #"""
#!/bin/sh
read -r given
[ "$given" = "made up" ] || { echo "Sorry, try again." >&2; exit 1; }
while [ "$1" != "--" ]; do shift; done
shift
SUDO_USER=root-by-sudo exec "$@"
"""#

func check(_ ok: Bool, _ what: String, line: Int = #line) {
    guard ok else { print("FAILED line \(line): \(what)"); exit(1) }
}

@main
@MainActor
struct Tests {
    static func main() async throws {
        setvbuf(stdout, nil, _IOLBF, 0)
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        let work = FileManager.default.temporaryDirectory.appending(path: "it's a test \(UUID().uuidString)")
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: work) }
        func write(_ name: String, _ text: String) throws { try text.write(to: work.appending(path: name), atomically: true, encoding: .utf8) }
        func remove(_ name: String) throws { try FileManager.default.removeItem(at: work.appending(path: name)) }
        func calls() throws -> [String] {
            try String(contentsOf: work.appending(path: "calls"), encoding: .utf8).split(separator: "\n").map(String.init)
        }
        func status(_ state: String, battery: Int = 80, model: String = "Mac16,12") -> String {
            """
            {"model": "\(model)", "supported": \(model == "Mac16,12"), "macos": "27.2.1", "e2fsprogs": true, "power": false,
             "battery": \(battery), "state": "\(state)", "esp": "disk0s4", "root": "", "group": "E3F5511C-0000-41B5-AFC3-57EF62EB407F", "root_bytes": 0, "room_bytes": 1890000000, "mac_free_bytes": 1}
            """
        }
        func inspection(_ gigabytes: Int64, existing: String = "") -> String {
            #"{"targets": [{"id": "disk", "kind": "resize", "maximumBytes": \#(gigabytes * 1_000_000_000)}], "existing": [\#(existing)]}"#
        }
        func existing(finalization: Bool = false, incomplete: Bool = false) -> String {
            #"{"id": "E3F5511C-0000-41B5-AFC3-57EF62EB407F", "name": "PureDarwin", "needsFinalization": \#(finalization), "isIncomplete": \#(incomplete)}"#
        }
        func asked() throws -> [String] {
            let text = (try? String(contentsOf: work.appending(path: "engine-calls"), encoding: .utf8)) ?? ""
            return text.split(separator: "\n").map(String.init)
        }
        func methods() throws -> [String] { try asked().map { String($0.split(separator: "\"")[1]) } }
        try write("pdm4.py", fake)
        try write("inspect.json", inspection(20, existing: existing()))
        for (name, text) in [("engine", fakeEngine), ("sudo", fakeSudo)] {
            try write(name, text)
            try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: work.appending(path: name).path)
        }
        try write("status.json", status("startup"))
        let good = work.appending(path: "release v26"), bad = work.appending(path: "other")
        for folder in [good, bad] { try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true) }
        try write("release v26/release.json", #"{"format": 1, "board": "j713", "version": "v26", "gpl_addon": false, "files": {}}"#)
        try write("other/release.json", #"{"format": 1, "board": "j614", "version": "v26", "files": {}}"#)

        // lines
        check(ToolLine("@progress 0.250 Writing PureDarwin") == .progress(0.25, "Writing PureDarwin"), "progress")
        check(ToolLine("@exit 3") == .exit(3) && ToolLine("@exit now") == .text("@exit now"), "exit")
        check(Tool.failure(["pdm4: a", "x"]).message == "A\nx" && Tool.failure([]).message != "" && Tool.failure(["pdm4: root.img is bad"]).message == "root.img is bad", "reasons")

        var tool = Tool(script: work.appending(path: "pdm4.py"))
        tool.asRoot = false
        tool.sudo = work.appending(path: "sudo").path
        let program = EngineProgram(program: work.appending(path: "engine"))
        let defaults = UserDefaults(suiteName: "pd-installer-test-\(getpid())")!
        defer { defaults.removePersistentDomain(forName: "pd-installer-test-\(getpid())") }
        let installer = Installer(tool: tool, program: program, defaults: defaults)
        await installer.refresh()
        check(installer.status?.state == .startup && !installer.ready, "status is read, and nothing runs without a release")
        await installer.perform(.finish)
        check(try calls().count == 1, "nothing ran")
        installer.use(bad)
        check(installer.release == nil, "a release for another Mac")
        installer.use(good)
        check(installer.ready && Installer(tool: tool, program: program, defaults: defaults).release == installer.release, "the release is remembered")

        // as root, with a path that needs quoting
        var seen: [Installer.Phase] = []
        let watch = installer.$phase.sink { seen.append($0) }
        await installer.perform(.finish)
        watch.cancel()
        check(installer.phase == .done("PureDarwin v26 is installed."), "\(installer.phase)")
        check(seen.contains(.working("Half way there", 0.5)), "progress shows while it runs")
        check(installer.log == ["wrote ' $HOME `x` \" ok"], "\(installer.log)")
        let call = try calls().dropLast().last!
        check(call.contains(#"["finish", "--yes", "--release", ""#) && call.contains("it's a test") && call.contains(NSUserName()), call)

        // downloading: as the user, into the app's own folder, and the release it brings is used from then on
        let fresh = Installer(tool: tool, program: program, defaults: UserDefaults(suiteName: "pd-installer-fresh-\(getpid())")!, releases: work.appending(path: "kept here"))
        defer { UserDefaults.standard.removePersistentDomain(forName: "pd-installer-fresh-\(getpid())") }
        await fresh.refresh()
        try write("offline", "")
        await fresh.download()
        check(fresh.phase == .failed("The download stopped (no route); try again, it goes on where it was") && fresh.release == nil && !fresh.downloading, "\(fresh.phase)")
        try remove("offline")
        await fresh.download()
        check(fresh.phase == .done("The newest PureDarwin is here.") && fresh.release?.version == "v27" && fresh.ready, "\(fresh.phase)")
        let got = try calls().last { $0.contains("download") }!
        check(got.contains("kept here") && !got.contains(NSUserName() + "\", \"1"), got)
        check(ToolLine("@folder /a b/c") == .folder("/a b/c") && ToolLine("@folder up") == .text("@folder up"), "folder")

        // each action asks for what it says
        for (action, words) in [(Installer.Action.update, #"["update", "--repair", "--release""#), (.reinstall, #"["finish", "--yes", "--replace", "--release""#),
                                (.restore, #"["restore", "--release""#)] {
            await installer.perform(action)
            check(try calls().dropLast().last!.contains(words), "\(action)")
        }

        // the whole install: the engine, then the tool as root, with one password
        try write("status.json", status("none"))
        try write("inspect.json", inspection(20))
        await installer.refresh()
        check(installer.room == 15 && installer.size == 6 && installer.ready, "room \(installer.room)")
        installer.size = 9
        try remove("engine-calls")
        await installer.perform(.install, password: "made up")
        check(installer.phase == .done("PureDarwin v26 is on the disk. One step is left, in Recovery."), "\(installer.phase)")
        check(try methods() == ["inspect", "listSoftware", "plan", "install", "inspect"], "\(try methods())")
        let steps = try asked()
        check(steps[2].contains(#""softwareID": "pd""#) && steps[2].contains(#""bytes": 9000000000"#) && steps[2].contains(#""name": "PureDarwin""#), steps[2])
        check(steps[3].contains(#""planID": "plan-1""#) && steps[3].contains("installer_data.json"), steps[3])
        check(try calls().dropLast().last!.contains(#"["finish", "--yes", "--release""#) && calls().dropLast().last!.contains("root-by-sudo"), "finish, as root")
        check(installer.log.first == "Shrink macOS" && installer.log.contains("Opening Apple restore firmware: 1 of 4"), "\(installer.log)")
        check(try !installer.log.joined().contains("made up") && !calls().joined().contains("made up"), "the password is in no log and no argument")
        check(installer.canShutDown, "it can shut the Mac down")
        await installer.shutDown()
        check(try methods().last == "shutdown", "shutdown")

        // a wrong password, an engine that dies, and no room: the tool's part must not run
        let finished = try calls().filter { $0.contains(#"["finish"#) }.count
        let again = Installer(tool: tool, program: program, defaults: defaults)
        await again.refresh()
        await again.perform(.install, password: "wrong")
        check(again.phase == .failed("The password is not right"), "\(again.phase)")
        try write("engine-dies", "")
        await again.perform(.install, password: "made up")
        if case .failed(let text) = again.phase { check(text.contains("begun to change"), text) } else { check(false, "died") }
        try remove("engine-dies")
        try write("inspect.json", inspection(4))
        await again.perform(.install, password: "made up")
        check(again.phase == .failed("There is no longer enough room. Nothing was changed.") && !again.ready, "\(again.phase)")
        check(try calls().filter { $0.contains(#"["finish"#) }.count == finished, "nothing was written")

        // Recovery is still to come
        try write("status.json", status("installed"))
        try write("inspect.json", inspection(0, existing: existing(finalization: true)))
        await again.refresh()
        check(again.needsRecovery && again.leftover == nil, "one step left")

        // removing needs no release: first the files, then exactly the installation the tool named
        again.release = nil
        try remove("engine-calls")
        await again.perform(.remove, password: "made up")
        check(again.phase == .done("PureDarwin is gone, and macOS has its space back."), "\(again.phase)")
        check(try methods() == ["inspect", "planMaintenance", "maintain", "inspect"], "\(try methods())")
        check(try asked()[1].contains(#""installationID": "E3F5511C-0000-41B5-AFC3-57EF62EB407F""#) && asked()[1].contains("uninstall"), "which one")
        try remove("engine-calls")
        await again.perform(.remove, password: "wrong")
        check(try again.phase == .failed(Tool.wrongPassword.message) && methods() == ["inspect"], "\(again.phase)")
        try write("inspect.json", inspection(20, existing: existing().replacing("E3F5511C", with: "AAAAAAAA")))
        try remove("engine-calls")
        await again.perform(.remove, password: "made up")
        check(!(try methods().contains("maintain")), "someone else's installation stays")

        // a first install that stopped half way: only the engine knows it, and only by its name
        try write("status.json", status("none"))
        try write("inspect.json", inspection(20, existing: existing(incomplete: true)))
        await again.refresh()
        check(again.leftover != nil, "leftover")
        let removes = try calls().count
        await again.perform(.remove, password: "made up")
        check(try methods().contains("maintain") && !calls().dropFirst(removes).contains { $0.contains("remove") }, "removed by the engine alone")
        try write("inspect.json", inspection(20, existing: existing(incomplete: true).replacing("PureDarwin", with: "Gravity Linux")))
        await again.refresh()
        check(again.leftover == nil, "another system's is not ours")
        try write("status.json", status("startup"))
        await installer.refresh()

        // failures
        try write("fail", "")
        await installer.perform(.update)
        check(installer.phase == .failed("The battery is on fire: run away\nsecond line"), "\(installer.phase)")
        try remove("fail")
        try write("die", "")
        await installer.perform(.update)
        if case .failed(let text) = installer.phase { check(text.contains("stopped"), text) } else { check(false, "killed") }
        try remove("die")

        // what holds an action back
        let before = try calls().count
        for text in [status("startup", battery: 49), status("startup", model: "Mac16,1")] {
            try write("status.json", text)
            await installer.refresh()
            check(!installer.ready, text)
            await installer.perform(.reinstall)
        }
        check(try calls().count == before + 2, "nothing but status ran")
        try write("status.json", "nonsense")
        await installer.refresh()
        if case .failed = installer.phase {} else { check(false, "unreadable status") }
        print("installer app: ok")

        // the real engine, on its made-up disk
        if let path = ProcessInfo.processInfo.environment["ENGINE"] {
            let engine = try Engine(program: URL(filePath: path), arguments: ["--demo", "--developer"])
            let found = try await engine.inspect()
            struct Item: Decodable { var id: String; var mode: String }
            let item = try JSONDecoder().decode([Item].self, from: await engine.ask("listSoftware")).first { $0.mode == "uefi" }!
            struct Plan: Decodable { var id: String }
            let selection: [String: Any] = ["targetID": found.room!.id, "softwareID": item.id, "bytes": 6_000_000_000, "name": "PureDarwin"]
            let plan = try JSONDecoder().decode(Plan.self, from: await engine.ask("plan", ["selection": selection]))
            var steps = 0
            let end = try await engine.ask("install", ["planID": plan.id, "username": "demo", "password": "demo"]) { _ in steps += 1 }
            check(String(decoding: end, as: UTF8.self).contains("restartRequired") && steps > 3, "\(steps) steps")
            engine.close()
            print("the real engine's demo, through the app's own client: ok (\(steps) steps)")
        }

        // pictures
        guard CommandLine.arguments.count > 1 else { return }
        if CommandLine.arguments.count > 2 { NSApplication.shared.applicationIconImage = NSImage(contentsOfFile: CommandLine.arguments[2]) }
        let pictures = URL(filePath: CommandLine.arguments[1])
        try FileManager.default.createDirectory(at: pictures, withIntermediateDirectories: true)
        let kinds: [(String, String, Installer.Phase, Bool)] = [
            ("1-new", status("none"), .idle, true), ("2-needs", status("none", battery: 20).replacing("\"e2fsprogs\": true", with: "\"e2fsprogs\": false"), .idle, false),
            ("3-startup", status("startup"), .idle, true), ("4-working", status("none"), .working("Opening Apple restore firmware", 0.62), true),
            ("5-recovery", status("installed"), .done("PureDarwin v26 is on the disk. One step is left, in Recovery."), true),
            ("6-installed", status("installed"), .idle, true),
            ("7-failed", status("installed"), .failed("root.img in PureDarwin-v26 is damaged or missing; get the release again"), true),
            ("8-password", status("none"), .idle, true), ("9-remove", status("installed"), .idle, true),
        ]
        for (name, text, phase, hasRelease) in kinds {
            let shown = Installer(tool: tool, program: program, defaults: UserDefaults(suiteName: "pd-installer-empty")!)
            shown.status = try MacStatus.decode(text)
            shown.release = hasRelease ? Release(folder: good) : nil
            shown.phase = phase
            shown.disk = try JSONDecoder().decode(Inspection.self, from: Data(inspection(name == "2-needs" ? 3 : 40, existing: existing(finalization: name == "5-recovery")).utf8))
            let sheet: Installer.Action? = name == "8-password" ? .install : name == "9-remove" ? .remove : nil
            for dark in [false, true] {
                let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 620, height: 700), styleMask: [.titled], backing: .buffered, defer: false)
                window.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
                let view = NSHostingView(rootView: sheet.map { AnyView(PasswordSheet(installer: shown, action: $0)) } ?? AnyView(InstallerView(installer: shown)))
                window.contentView = view
                view.layoutSubtreeIfNeeded()
                try await Task.sleep(for: .milliseconds(200))
                let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds)!
                view.cacheDisplay(in: view.bounds, to: rep)
                try rep.representation(using: .png, properties: [:])!.write(to: pictures.appending(path: "\(name)\(dark ? "-dark" : "").png"))
            }
        }
    }
}
