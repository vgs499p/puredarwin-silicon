// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
import AppKit
import SwiftUI

@MainActor
final class Installer: ObservableObject {
    /// Something that asks before it runs.
    enum Action: String, Identifiable {
        case prepare, finish, update, reinstall, restore
        var id: String { rawValue }
    }

    enum Phase: Equatable {
        case idle
        case working(String, Double?)
        case done(String)
        case failed(String)
    }

    struct Need: Identifiable, Equatable {
        var id: String
        var met: Bool
        var fix: String
        var command: String?
    }

    @Published var status: MacStatus?
    @Published var release: Release?
    @Published var phase = Phase.idle
    @Published var asking: Action?
    @Published var log: [String] = []
    @Published var showLog = false

    let tool: Tool
    private let defaults: UserDefaults

    init(tool: Tool = .bundled, defaults: UserDefaults = .standard) {
        self.tool = tool
        self.defaults = defaults
        if let path = defaults.string(forKey: "release") { release = Release(folder: URL(filePath: path)) }
    }

    var working: Bool { if case .working = phase { true } else { false } }

    /// What this Mac still lacks, worst first.
    var needs: [Need] {
        guard let status else { return [] }
        return [
            Need(id: "13-inch MacBook Air with M4", met: status.supported,
                 fix: "This build only works on Mac16,12. This Mac is \(status.model)."),
            Need(id: "Gravity Installer", met: status.gravity || status.state != .none,
                 fix: "It makes room and sets up the startup entry. Get it from gravitylinux.org and put it in Applications."),
            Need(id: "e2fsprogs", met: status.e2fsprogs,
                 fix: "Needed to prepare PureDarwin's file system. Install it with Homebrew:", command: "brew install e2fsprogs"),
            Need(id: "Power", met: status.power || status.battery >= 50,
                 fix: "The battery is at \(status.battery)%. Connect the charger, or charge to 50%."),
        ]
    }

    var ready: Bool { status != nil && needs.allSatisfy(\.met) && release != nil && !working }

    func refresh() async {
        guard !working else { return }
        do {
            status = try MacStatus.decode(try await tool.run(["status", "--json"]))
        } catch {
            phase = .failed("This Mac could not be checked. The installer needs Apple's command line tools (run: xcode-select --install).\n\n\(error.localizedDescription)")
        }
    }

    func chooseRelease() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.message = "Choose a PureDarwin release folder"
        guard panel.runModal() == .OK, let folder = panel.url else { return }
        use(folder)
    }

    func use(_ folder: URL) {
        guard let found = Release(folder: folder) else {
            phase = .failed("\(folder.lastPathComponent) is not a PureDarwin release for this Mac.")
            return
        }
        release = found
        phase = .idle
        defaults.set(folder.path, forKey: "release")
    }

    func perform(_ action: Action) async {
        guard ready, let release else { return }
        let from = ["--release", release.folder.path]
        switch action {
        case .prepare:
            await work("Preparing the package", done: "Gravity Installer has closed. Follow what it told you to do, then come back here.") {
                let package = try await self.package(for: release)
                await self.show(.progress(1, "Continue in Gravity Installer"))
                try await self.tool.run(["install", package.path], output: self.show)
            }
        case .finish:
            await workAsRoot(["finish", "--yes"] + from, "Installing PureDarwin", "PureDarwin \(release.version) is installed.")
        case .reinstall:
            await workAsRoot(["finish", "--yes", "--replace"] + from, "Reinstalling PureDarwin", "PureDarwin \(release.version) is installed again.")
        case .update:
            await workAsRoot(["update", "--repair"] + from, "Updating PureDarwin", "PureDarwin now starts with \(release.version).")
        case .restore:
            await workAsRoot(["restore"] + from, "Repairing the boot files", "The boot files are back, from \(release.version).")
        }
    }

    func saveLogs() async {
        let stamp = Date.now.formatted(.verbatim("\(year: .defaultDigits)-\(month: .twoDigits)-\(day: .twoDigits)-\(hour: .twoDigits(clock: .twentyFourHour, hourCycle: .zeroBased))\(minute: .twoDigits)\(second: .twoDigits)", timeZone: .current, calendar: .init(identifier: .gregorian)))
        let folder = FileManager.default.homeDirectoryForCurrentUser.appending(path: "PureDarwin-logs-\(stamp)")
        await workAsRoot(["logs", folder.path], "Reading the boot logs", "The logs are in \(folder.lastPathComponent), in your home folder.")
        if case .done = phase { NSWorkspace.shared.activateFileViewerSelecting([folder]) }
    }

    /// Gravity Installer's package for a release. Built beside its place and renamed, so a half-made one is never used.
    private func package(for release: Release) async throws -> URL {
        let caches = try FileManager.default.url(for: .cachesDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
            .appending(path: "org.puredarwin.installer.j713")
        try FileManager.default.createDirectory(at: caches, withIntermediateDirectories: true)
        let part = caches.appending(path: "package-\(UUID().uuidString)")
        try await tool.run(["package", "--release", release.folder.path, part.path], output: show)
        let package = caches.appending(path: "package")
        if FileManager.default.fileExists(atPath: package.path) {
            _ = try FileManager.default.replaceItemAt(package, withItemAt: part)
        } else {
            try FileManager.default.moveItem(at: part, to: package)
        }
        return package
    }

    private func workAsRoot(_ arguments: [String], _ title: String, _ done: String) async {
        await work(title, done: done) {
            try await self.tool.runAsRoot(arguments, prompt: "\(title) needs an administrator.", output: self.show)
        }
    }

    private func work(_ title: String, done: String, _ body: @escaping () async throws -> Void) async {
        guard !working else { return }
        phase = .working(title, nil)
        log = []
        let awake = ProcessInfo.processInfo.beginActivity(options: [.userInitiated, .idleSystemSleepDisabled], reason: title)
        var end: Phase
        do {
            try await body()
            end = .done(done)
        } catch is CancellationError {
            end = .idle
        } catch {
            end = .failed(error.localizedDescription)
        }
        ProcessInfo.processInfo.endActivity(awake)
        phase = end
        await refresh()
    }

    private func show(_ line: ToolLine) {
        switch line {
        case .progress(let value, let title): phase = .working(title, value > 0 && value < 1 ? value : nil)
        case .text(let text): log.append(text)
        case .exit: break
        }
    }
}
