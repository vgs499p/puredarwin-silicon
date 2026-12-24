// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// Talks to PureDarwin Recovery.app (addons-gpl/PureDarwinRecovery), a program of its own that makes room, adds the
// startup entry, removes both again, and finishes in macOS Recovery. One JSON object on each line, both ways.

import Foundation

struct EngineError: LocalizedError, Equatable {
    var message: String
    /// Whether the disk may have been changed before it failed.
    var changedDisk: Bool
    var errorDescription: String? { message }
}

/// Space the engine could use, and installations it already knows.
struct Inspection: Decodable, Equatable, Sendable {
    struct Target: Decodable, Equatable, Sendable {
        var id: String
        var kind: String
        var maximumBytes: Int64
        var unavailableReason: String?
    }
    struct Existing: Decodable, Equatable, Sendable {
        var id: String
        var name: String
        var needsFinalization: Bool
        var isIncomplete: Bool
    }
    var targets: [Target]
    var existing: [Existing]

    /// The largest space on offer, and why there is none.
    var room: Target? { targets.max { $0.maximumBytes < $1.maximumBytes } }
}

struct EngineStep: Equatable, Sendable {
    var title: String
    var fraction: Double?
    var detail: String?
}

@MainActor
final class Engine {
    typealias Events = @MainActor (EngineStep) -> Void

    private let process = Process()
    private let input = Pipe()
    private let lines: AsyncStream<String>
    private var next = 0

    /// `program` is the engine's executable; tests use a stand-in.
    init(program: URL, arguments: [String]) throws {
        let output = Pipe()
        process.executableURL = program
        process.arguments = ["--api"] + arguments
        process.standardInput = input
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        _ = fcntl(input.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1)
        let (stream, more) = AsyncStream.makeStream(of: String.self)
        lines = stream
        try process.run()
        let reading = output.fileHandleForReading
        // A thread of its own: FileHandle.bytes reads every pipe in the program one after the other, so while the engine
        // waits for its next request nothing else could be read.
        Thread.detachNewThread {
            var pending = Data()
            while true {
                let data = reading.availableData
                if data.isEmpty { break }
                pending.append(data)
                while let end = pending.firstIndex(of: 10) {
                    more.yield(String(decoding: pending[pending.startIndex..<end], as: UTF8.self))
                    pending = Data(pending[(end + 1)...])
                }
            }
            more.finish()
        }
    }

    /// Closing its input ends the engine, and with it the part that runs as root.
    func close() { try? input.fileHandleForWriting.close() }

    var running: Bool { process.isRunning }

    /// Sends one request and waits for its answer. Passwords go only through this pipe: never into arguments, the
    /// environment, a file or the log.
    @discardableResult
    func ask(_ method: String, _ fields: [String: Any] = [:], events: Events = { _ in }) async throws -> Data {
        next += 1
        let id = String(next)
        var line = try JSONSerialization.data(withJSONObject: fields.merging(["id": id, "method": method]) { $1 })
        line.append(10)
        do { try input.fileHandleForWriting.write(contentsOf: line) } catch { throw Self.ended }
        for await answer in lines {
            guard let frame = try? JSONSerialization.jsonObject(with: Data(answer.utf8)) as? [String: Any] else { continue }
            switch frame["type"] as? String {
            case "event":
                events(EngineStep(title: frame["title"] as? String ?? "Working", fraction: frame["fraction"] as? Double, detail: frame["detail"] as? String))
            case "error" where frame["id"] as? String == id:
                throw EngineError(message: frame["message"] as? String ?? "It gave no reason.", changedDisk: frame["didBeginMutation"] as? Bool ?? true)
            case "result" where frame["id"] as? String == id:
                return try JSONSerialization.data(withJSONObject: frame["result"] ?? [:], options: .fragmentsAllowed)
            default: break
            }
        }
        throw Self.ended
    }

    func inspect() async throws -> Inspection { try JSONDecoder().decode(Inspection.self, from: await ask("inspect")) }

    private static let ended = EngineError(message: "The part of the installer that changes the disk stopped before it was done.", changedDisk: true)
}

/// Where the engine is, and what it is told about PureDarwin.
struct EngineProgram: Sendable {
    var program: URL
    var volumeName = "PureDarwin"

    static let bundled = EngineProgram(program: Bundle.main.resourceURL!.appending(path: "PureDarwin Recovery.app/Contents/MacOS/gravity-installer"))

    var exists: Bool { FileManager.default.isExecutableFile(atPath: program.path) }

    /// Developer mode only because its Linux mode insists on 30 GB. Every check of the disk, the Mac and Apple's files stays on.
    @MainActor
    func start(package: URL? = nil) throws -> Engine {
        let source = package.map { ["--catalog", $0.appending(path: "installer_data.json").path, "--repository", $0.path] } ?? []
        return try Engine(program: program, arguments: ["--developer", "--no-auto-update"] + source)
    }
}
