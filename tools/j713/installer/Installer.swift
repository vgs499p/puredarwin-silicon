// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
import AppKit
import SwiftUI

@MainActor
final class Installer: ObservableObject {
    /// Something that asks before it runs.
    enum Action: String, Identifiable {
        case install, finish, update, reinstall, restore, remove
        var id: String { rawValue }
        /// These two also change the startup entry. Apple's tools for that want the password themselves, so the app asks.
        var asksForPassword: Bool { self == .install || self == .remove }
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

    static let smallest = 5.0       // GB: 3.1 for starting up, the rest for PureDarwin
    private static let biggest = 64.0

    @Published var status: MacStatus?
    @Published var disk: Inspection?
    /// How much of the disk PureDarwin gets, in GB.
    @Published var size = 6.0
    @Published var release: Release?
    @Published var phase = Phase.idle
    @Published var asking: Action?
    @Published var log: [String] = []
    @Published var showLog = false
    /// Nothing is lost if the app quits now: the next download goes on where this one was.
    private(set) var downloading = false

    let tool: Tool
    let program: EngineProgram
    /// Where downloads go.
    let releases: URL
    private let defaults: UserDefaults
    private var engine: Engine?     // stays after an install, so that it can shut the Mac down

    init(tool: Tool = .bundled, program: EngineProgram = .bundled, defaults: UserDefaults = .standard,
         releases: URL = .applicationSupportDirectory.appending(path: "PureDarwin Installer")) {
        self.tool = tool
        self.releases = releases
        self.program = program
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
            Need(id: "e2fsprogs", met: status.e2fsprogs,
                 fix: "Needed to prepare PureDarwin's file system. Install it with Homebrew:", command: "brew install e2fsprogs"),
            Need(id: "Power", met: status.power || status.battery >= 50,
                 fix: "The battery is at \(status.battery)%. Connect the charger, or charge to 50%."),
            Need(id: "Space", met: status.state != .none || leftover != nil || disk == nil || room >= Self.smallest,
                 fix: noRoom),
        ]
    }

    /// The most GB PureDarwin can get. Its files are prepared in macOS first, so about as much has to stay free there,
    /// and a release that is not here yet needs room too.
    var room: Double {
        let most = Double(disk?.room?.maximumBytes ?? 0) / 1e9 - (release == nil ? 3 : 0)
        return min(most, (most + 11) / 2, Self.biggest).rounded(.down)
    }

    private var noRoom: String {
        let why = disk?.room?.unavailableReason ?? "PureDarwin needs 5 GB, and macOS can give up \(Int(max(room, 0))) GB."
        return "\(why) To install, macOS needs about \(release == nil ? 17 : 14) GB free."
    }

    /// A first install that stopped half way. The tool cannot see it, because its boot partition is not there yet.
    var leftover: Inspection.Existing? {
        status?.state == MacStatus.Install.none ? disk?.existing.first { $0.isIncomplete && $0.name == program.volumeName } : nil
    }

    /// Installed, but macOS Recovery has not allowed it to start yet.
    var needsRecovery: Bool {
        status?.state == .installed && disk?.existing.first { $0.id == status?.group }?.needsFinalization == true
    }

    var canShutDown: Bool { engine?.running == true && !working }

    var ready: Bool { status != nil && needs.allSatisfy(\.met) && release != nil && !working }

    func refresh() async {
        guard !working else { return }
        do {
            status = try MacStatus.decode(try await tool.run(["status", "--json"]))
        } catch {
            phase = .failed("This Mac could not be checked. The installer needs Apple's command line tools (run: xcode-select --install).\n\n\(error.localizedDescription)")
            return
        }
        guard program.exists, status?.supported == true, let looking = try? program.start() else { return }
        disk = try? await looking.inspect()     // reads only; without an answer the engine checks again before it installs
        looking.close()
        if room >= Self.smallest { size = min(max(size, Self.smallest), room) }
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

    /// The newest release from GitHub. pdm4.py finds it, checks it and unpacks it; one that is here already is used again.
    func download() async {
        guard !working else { return }
        downloading = true
        defer { downloading = false }
        await work("Looking for the newest PureDarwin", done: "The newest PureDarwin is here.") {
            let folder = Found()
            try await self.tool.run(["download", self.releases.path]) { line in
                if case .folder(let path) = line { await folder.set(path) }
                await self.show(line)
            }
            guard let path = await folder.id, let new = Release(folder: URL(filePath: path)) else {
                throw ToolError(message: "The download is not a PureDarwin release for this Mac.")
            }
            self.release = new
            self.defaults.set(path, forKey: "release")
        }
    }

    func perform(_ action: Action, password: String = "") async {
        if action == .remove { return await remove(password) }      // needs no release and none of the tools
        guard ready, let release else { return }
        let from = ["--release", release.folder.path]
        switch action {
        case .install: await install(release, password)
        case .finish:
            await workAsRoot(["finish", "--yes"] + from, "Installing PureDarwin", "PureDarwin \(release.version) is installed.")
        case .reinstall:
            await workAsRoot(["finish", "--yes", "--replace"] + from, "Reinstalling PureDarwin", "PureDarwin \(release.version) is installed again.")
        case .update:
            await workAsRoot(["update", "--repair"] + from, "Updating PureDarwin", "PureDarwin now starts with \(release.version).")
        case .restore:
            await workAsRoot(["restore"] + from, "Repairing the boot files", "The boot files are back, from \(release.version).")
        case .remove: break
        }
    }

    /// Everything macOS can do: room, startup volume and boot partition by the engine, then PureDarwin itself by
    /// pdm4.py, which also adds this Mac's own firmware. Only the last step, in Recovery, is left.
    private func install(_ release: Release, _ password: String) async {
        await work("Preparing the package", done: "PureDarwin \(release.version) is on the disk. One step is left, in Recovery.") {
            let package = try await self.package(for: release)
            let engine = try self.program.start(package: package)
            do {
                guard let target = try await engine.inspect().room, target.maximumBytes >= Int64(self.size * 1e9) else {
                    throw ToolError(message: "There is no longer enough room. Nothing was changed.")
                }
                struct Software: Decodable { var id: String; var name: String; var mode: String }
                let all = try JSONDecoder().decode([Software].self, from: await engine.ask("listSoftware", events: self.show))
                guard let software = all.first(where: { $0.mode == "uefi" && $0.name.hasPrefix("PureDarwin") }) else {
                    throw ToolError(message: "The release was not accepted for this Mac. Nothing was changed.")
                }
                struct Plan: Decodable { var id: String; var changes: [String] }
                let selection: [String: Any] = ["targetID": target.id, "softwareID": software.id, "bytes": Int64(self.size * 1e9), "name": self.program.volumeName]
                let plan = try JSONDecoder().decode(Plan.self, from: await engine.ask("plan", ["selection": selection]))
                self.log += plan.changes
                try await engine.ask("install", ["planID": plan.id, "username": NSUserName(), "password": password], events: self.show)
                try await self.tool.run(["finish", "--yes", "--release", release.folder.path], password: password, output: self.show)
            } catch {
                engine.close()
                throw error
            }
            self.engine = engine
        }
    }

    /// PureDarwin's partition first: only then is it certain, from the marker on the disk, which installation is
    /// PureDarwin's and not another system's. The engine then removes that one and gives its space back.
    private func remove(_ password: String) async {
        guard status != nil, !working else { return }
        let leftover = leftover?.id
        await work("Removing PureDarwin", done: "PureDarwin is gone, and macOS has its space back.") {
            var group = leftover
            if group == nil {
                let found = Found()
                try await self.tool.run(["remove", "--yes"], password: password) { line in
                    if case .found(let id) = line { await found.set(id) }
                    await self.show(line)
                }
                group = await found.id
            }
            guard let group else {
                throw ToolError(message: "PureDarwin's files are gone, but its startup entry could not be told apart for certain, so it was left alone.")
            }
            let engine = try self.program.start()
            defer { engine.close() }
            guard try await engine.inspect().existing.contains(where: { $0.id == group }) else {
                throw ToolError(message: "PureDarwin's files are gone, but its startup entry was not found.")
            }
            struct Plan: Decodable { var id: String }
            let plan = try JSONDecoder().decode(Plan.self, from: await engine.ask("planMaintenance", ["installationID": group, "operation": "uninstall"]))
            try await engine.ask("maintain", ["planID": plan.id, "username": NSUserName(), "password": password], events: self.show)
        }
    }

    private actor Found {
        var id: String?
        func set(_ new: String) { id = new }
    }

    /// The installer ends here on purpose: the next step happens before macOS starts.
    func shutDown() async {
        guard canShutDown, let engine else { return }
        do { try await engine.ask("shutdown") } catch { phase = .failed("Choose Shut Down from the Apple menu. \(error.localizedDescription)") }
    }

    func saveLogs() async {
        let stamp = Date.now.formatted(.verbatim("\(year: .defaultDigits)-\(month: .twoDigits)-\(day: .twoDigits)-\(hour: .twoDigits(clock: .twentyFourHour, hourCycle: .zeroBased))\(minute: .twoDigits)\(second: .twoDigits)", timeZone: .current, calendar: .init(identifier: .gregorian)))
        let folder = FileManager.default.homeDirectoryForCurrentUser.appending(path: "PureDarwin-logs-\(stamp)")
        await workAsRoot(["logs", folder.path], "Reading the boot logs", "The logs are in \(folder.lastPathComponent), in your home folder.")
        if case .done = phase { NSWorkspace.shared.activateFileViewerSelecting([folder]) }
    }

    /// The engine's package for a release. Built beside its place and renamed, so a half-made one is never used.
    private func package(for release: Release) async throws -> URL {
        let caches = try FileManager.default.url(for: .cachesDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
            .appending(path: "org.puredarwin.installer.j713")
        try FileManager.default.createDirectory(at: caches, withIntermediateDirectories: true)
        let part = caches.appending(path: "package-\(UUID().uuidString)")
        // the startup options show this icon
        let icon = Bundle.main.url(forResource: "AppIcon", withExtension: "icns").map { ["--icon", $0.path] } ?? []
        try await tool.run(["package", "--release", release.folder.path] + icon + [part.path], output: show)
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
            let half = (error as? EngineError)?.changedDisk == true
            end = .failed(error.localizedDescription + (half ? "\n\nIt had begun to change the disk. This window shows what is there now, and can finish or remove it." : ""))
        }
        ProcessInfo.processInfo.endActivity(awake)
        phase = end
        await refresh()
    }

    private func show(_ step: EngineStep) {
        phase = .working(step.title, step.fraction)
        let line = [step.title, step.detail].compactMap { $0 }.joined(separator: ": ")
        if log.last != line { log.append(line) }
    }

    private func show(_ line: ToolLine) {
        switch line {
        case .progress(let value, let title): phase = .working(title, value > 0 && value < 1 ? value : nil)
        case .text(let text): log.append(text)
        case .exit, .found, .folder: break
        }
    }
}
