// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// Runs pdm4.py, which holds every rule about disks. The app never touches a disk itself.

import Foundation

/// What `pdm4.py status --json` reports.
struct MacStatus: Decodable, Equatable, Sendable {
    enum Install: String, Decodable, Sendable { case none, startup, installed }

    var model: String
    var supported: Bool
    var macos: String
    var e2fsprogs: Bool
    var power: Bool
    var battery: Int
    var state: Install
    var esp: String
    var root: String
    /// The startup volume in front of PureDarwin's boot partition, as the engine names installations.
    var group: String
    var rootBytes: Int64
    var roomBytes: Int64
    var macFreeBytes: Int64

    static func decode(_ text: String) throws -> MacStatus {
        let decoder = JSONDecoder()
        decoder.keyDecodingStrategy = .convertFromSnakeCase
        return try decoder.decode(MacStatus.self, from: Data(text.utf8))
    }
}

/// A folder made by `pdm4.py release`. The tool checks every file in it before using any.
struct Release: Equatable, Sendable {
    var folder: URL
    var version: String
    var gplAddon: Bool

    init?(folder: URL) {
        struct Info: Decodable { var format: Int; var board: String; var version: String; var gpl_addon: Bool? }
        guard let data = try? Data(contentsOf: folder.appending(path: "release.json")),
              let info = try? JSONDecoder().decode(Info.self, from: data),
              info.format == 1, info.board == "j713" else { return nil }
        self.folder = folder
        version = info.version
        gplAddon = info.gpl_addon ?? false
    }
}

struct ToolError: LocalizedError, Equatable {
    var message: String
    var errorDescription: String? { message }
}

/// One line of the tool's output.
enum ToolLine: Equatable, Sendable {
    case progress(Double, String)
    case exit(Int32)
    /// The installation that the tool, as root, is certain is PureDarwin's.
    case found(String)
    /// The release folder it downloaded.
    case folder(String)
    case text(String)

    init(_ line: String) {
        let words = line.split(separator: " ", maxSplits: 2, omittingEmptySubsequences: false)
        if words.count == 3, words[0] == "@progress", let value = Double(words[1]) {
            self = .progress(min(max(value, 0), 1), String(words[2]))
        } else if words.count == 2, words[0] == "@exit", let code = Int32(words[1]) {
            self = .exit(code)
        } else if words.count == 2, words[0] == "@found", UUID(uuidString: String(words[1])) != nil {
            self = .found(String(words[1]))
        } else if line.hasPrefix("@folder /") {
            self = .folder(String(line.dropFirst(8)))
        } else {
            self = .text(line)
        }
    }
}

struct Tool: Sendable {
    typealias Output = @Sendable (ToolLine) async -> Void

    var script: URL
    var python = "/usr/bin/python3"
    var sudo = "/usr/bin/sudo"
    /// Tests run the root command without root.
    var asRoot = true

    static let bundled = Tool(script: Bundle.main.resourceURL!.appending(path: "tool/pdm4.py"))

    static func quote(_ word: String) -> String {
        "'" + word.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    /// Runs as the user, or as root if there is a password, and returns everything it printed. sudo reads the
    /// password from a pipe: it is never an argument, in the environment or in a file.
    @discardableResult
    func run(_ arguments: [String], password: String? = nil, output: @escaping Output = { _ in }) async throws -> String {
        let process = Process()
        let words = [python, "-I", "-B", "-u", script.path] + arguments
        let input = Pipe()
        if password != nil {
            process.executableURL = URL(filePath: sudo)
            process.arguments = ["-S", "-k", "-p", "", "--", "/usr/bin/env", "PDM4_PROGRESS=1"] + words
            process.standardInput = input
        } else {
            process.executableURL = URL(filePath: python)
            process.arguments = Array(words.dropFirst())
            process.environment = ProcessInfo.processInfo.environment.merging(["PDM4_PROGRESS": "1"]) { $1 }
            process.standardInput = FileHandle.nullDevice
        }
        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = pipe
        // not waitUntilExit: away from the main thread it can miss the end and wait forever
        let (ended, end) = AsyncStream.makeStream(of: Int32.self)
        process.terminationHandler = { end.yield($0.terminationStatus); end.finish() }
        try process.run()
        if let password {
            _ = fcntl(input.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1)
            try? input.fileHandleForWriting.write(contentsOf: Data((password + "\n").utf8))
            try? input.fileHandleForWriting.close()
        }
        var lines: [String] = []
        for try await line in pipe.fileHandleForReading.bytes.lines {
            let parsed = ToolLine(line)
            if case .text = parsed { lines.append(line) }
            await output(parsed)
        }
        let code = await ended.first { _ in true }
        guard code == 0 else {
            if password != nil, lines.contains(where: { $0.hasPrefix("Sorry, try again") }) { throw Self.wrongPassword }
            throw Self.failure(lines)
        }
        return lines.joined(separator: "\n")
    }

    /// Runs as root after macOS has asked for an administrator's password. The app never sees the password.
    /// macOS hands over the output only at the end, so it goes through a file that is followed meanwhile.
    func runAsRoot(_ arguments: [String], prompt: String, output: @escaping Output) async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "puredarwin-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        let log = folder.appending(path: "output.txt")
        FileManager.default.createFile(atPath: log.path, contents: nil)
        defer {
            try? FileManager.default.removeItem(at: log)
            rmdir(folder.path)
        }
        let command = rootCommand(arguments, log: log)
        let process = Process()
        if asRoot {
            process.executableURL = URL(filePath: "/usr/bin/osascript")
            process.arguments = ["-e", "on run argv", "-e",
                                 "do shell script (item 1 of argv) with prompt (item 2 of argv) with administrator privileges",
                                 "-e", "end run", command, prompt]
        } else {
            process.executableURL = URL(filePath: "/bin/sh")
            process.arguments = ["-c", command]
        }
        let errors = Pipe()
        process.standardError = errors
        process.standardOutput = FileHandle.nullDevice
        process.standardInput = FileHandle.nullDevice
        try process.run()

        let reader = try FileHandle(forReadingFrom: log)
        defer { try? reader.close() }
        var pending = Data(), lines: [String] = [], code: Int32?, started = false
        while true {
            let running = process.isRunning      // read once more after it has ended
            pending.append(try reader.readToEnd() ?? Data())
            while let end = pending.firstIndex(of: 10) {
                let line = String(decoding: pending[pending.startIndex..<end], as: UTF8.self)
                pending = Data(pending[(end + 1)...])
                let parsed = ToolLine(line)
                started = true
                if case .text = parsed { lines.append(line) }
                if case .exit(let value) = parsed { code = value } else { await output(parsed) }
            }
            if !running { break }
            try? await Task.sleep(for: .milliseconds(150))
        }
        if code == 0 { return }
        if code == nil {
            let said = String(decoding: errors.fileHandleForReading.availableData, as: UTF8.self)
            if said.contains("-128") { throw CancellationError() }
            throw ToolError(message: started
                ? "The installer's tool was stopped before it was done. Run this again before you start PureDarwin."
                : "macOS did not start the installer's tool. \(said)")
        }
        throw Self.failure(lines)
    }

    static let wrongPassword = ToolError(message: "That is not your Mac's password. Nothing was changed by this step.")

    func rootCommand(_ arguments: [String], log: URL) -> String {
        let user = ["PDM4_PROGRESS=1", "SUDO_USER=\(NSUserName())", "SUDO_UID=\(getuid())", "SUDO_GID=\(getgid())"]
        let words = ["/usr/bin/env"] + user + [python, "-I", "-B", "-u", script.path] + arguments
        let command = words.map(Self.quote).joined(separator: " ")
        return "{ \(command); echo \"@exit $?\"; } > \(Self.quote(log.path)) 2>&1 < /dev/null"
    }

    /// The tool ends with a line "pdm4: reason", or with Python's own error.
    static func failure(_ lines: [String]) -> ToolError {
        let reason = lines.lastIndex { $0.hasPrefix("pdm4: ") || $0.hasPrefix("tpfw: ") || $0.hasPrefix("wififw: ") }
        guard let reason else { return ToolError(message: lines.last { !$0.isEmpty } ?? "The installer's tool failed.") }
        let text = lines[reason...].joined(separator: "\n").split(separator: ": ", maxSplits: 1)[1]
        let isName = text.prefix { $0 != " " }.contains(".")     // root.img stays root.img
        return ToolError(message: isName ? String(text) : text.prefix(1).uppercased() + text.dropFirst())
    }
}
