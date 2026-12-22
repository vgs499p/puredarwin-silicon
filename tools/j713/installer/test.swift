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

func check(_ ok: Bool, _ what: String, line: Int = #line) {
    guard ok else { print("FAILED line \(line): \(what)"); exit(1) }
}

@main
@MainActor
struct Tests {
    static func main() async throws {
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
            {"model": "\(model)", "supported": \(model == "Mac16,12"), "macos": "27.2.1", "gravity": true, "e2fsprogs": true, "power": false,
             "battery": \(battery), "state": "\(state)", "esp": "disk0s4", "root": "", "root_bytes": 0, "room_bytes": 1890000000, "mac_free_bytes": 1}
            """
        }
        try write("pdm4.py", fake)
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
        let defaults = UserDefaults(suiteName: "pd-installer-test-\(getpid())")!
        defer { defaults.removePersistentDomain(forName: "pd-installer-test-\(getpid())") }
        let installer = Installer(tool: tool, defaults: defaults)
        await installer.refresh()
        check(installer.status?.state == .startup && !installer.ready, "status is read, and nothing runs without a release")
        await installer.perform(.finish)
        check(try calls().count == 1, "nothing ran")
        installer.use(bad)
        check(installer.release == nil, "a release for another Mac")
        installer.use(good)
        check(installer.ready && Installer(tool: tool, defaults: defaults).release == installer.release, "the release is remembered")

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

        // each action asks for what it says
        for (action, words) in [(Installer.Action.update, #"["update", "--repair", "--release""#), (.reinstall, #"["finish", "--yes", "--replace", "--release""#),
                                (.restore, #"["restore", "--release""#)] {
            await installer.perform(action)
            check(try calls().dropLast().last!.contains(words), "\(action)")
        }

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

        // pictures
        guard CommandLine.arguments.count > 1 else { return }
        let pictures = URL(filePath: CommandLine.arguments[1])
        try FileManager.default.createDirectory(at: pictures, withIntermediateDirectories: true)
        let kinds: [(String, String, Installer.Phase, Bool)] = [
            ("1-new", status("none"), .idle, true), ("2-needs", status("none", battery: 20).replacing("\"e2fsprogs\": true", with: "\"e2fsprogs\": false"), .idle, false),
            ("3-startup", status("startup"), .idle, true), ("4-working", status("startup"), .working("Writing PureDarwin", 0.62), true),
            ("5-installed", status("installed"), .done("PureDarwin v26 is installed."), true),
            ("6-failed", status("installed"), .failed("root.img in PureDarwin-v26 is damaged or missing; get the release again"), true),
        ]
        for (name, text, phase, hasRelease) in kinds {
            let shown = Installer(tool: tool, defaults: UserDefaults(suiteName: "pd-installer-empty")!)
            shown.status = try MacStatus.decode(text)
            shown.release = hasRelease ? Release(folder: good) : nil
            shown.phase = phase
            for dark in [false, true] {
                let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 620, height: 700), styleMask: [.titled], backing: .buffered, defer: false)
                window.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
                let view = NSHostingView(rootView: InstallerView(installer: shown))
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
