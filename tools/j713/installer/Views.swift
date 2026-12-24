// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
import SwiftUI

struct InstallerView: View {
    @ObservedObject var installer: Installer

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 20) {
                Header(installer: installer)
                Banner(installer: installer)
                ReleaseRow(installer: installer)
                Needs(needs: installer.needs.filter { !$0.met })
                if installer.status?.state == .installed && !installer.needsRecovery && !installer.canShutDown {
                    Manage(installer: installer)
                } else if let status = installer.status {
                    Steps(installer: installer, status: status)
                }
                if !installer.log.isEmpty { LogView(installer: installer) }
            }
            .padding(28)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .frame(minWidth: 560, idealWidth: 620, minHeight: 520, idealHeight: 620)
        .background(.background)
        .sheet(item: Binding(get: { installer.asking.flatMap { $0.asksForPassword ? $0 : nil } }, set: { installer.asking = $0 })) { action in
            PasswordSheet(installer: installer, action: action)
        }
        .confirmationDialog(question.title, isPresented: Binding(get: { installer.asking?.asksForPassword == false }, set: { if !$0 { installer.asking = nil } }),
                            presenting: installer.asking) { action in
            Button(question.button, role: action == .reinstall || action == .remove ? .destructive : nil) {
                Task { await installer.perform(action) }
            }
            Button("Cancel", role: .cancel) {}
        } message: { _ in
            Text(question.message)
        }
    }

    private var question: (title: String, button: String, message: String) { Self.question(installer.asking) }

    static func question(_ action: Installer.Action?) -> (title: String, button: String, message: String) {
        switch action {
        case .install: ("Install PureDarwin?", "Install",
                        "This shrinks macOS and adds three partitions for PureDarwin. macOS and your files stay, but have a backup: this is an experiment.")
        case .finish: ("Install PureDarwin?", "Install",
                       "This adds one partition in the free space after PureDarwin's startup partition, and fills it. No existing partition is changed.")
        case .update: ("Update PureDarwin?", "Update",
                       "This replaces the kernel and the other boot files. Your files in PureDarwin stay. The replaced files are kept in PureDarwin-M4-backups.")
        case .reinstall: ("Erase and reinstall PureDarwin?", "Erase and Reinstall",
                          "Everything saved inside PureDarwin is erased. This cannot be undone. macOS is not touched.")
        case .restore: ("Repair PureDarwin's boot files?", "Repair",
                        "Use this if PureDarwin no longer starts because its startup partition was emptied. Your files in PureDarwin stay.")
        case .remove: ("Remove PureDarwin?", "Erase and Remove",
                       "Everything saved inside PureDarwin is erased, its startup entry goes away, and macOS gets the space back. This cannot be undone.")
        case nil: ("", "", "")
        }
    }
}

/// What is being typed. (SwiftUI's @State needs Xcode; this builds with the command line tools alone.)
@MainActor
final class Typed: ObservableObject { @Published var password = "" }

/// For the two actions where Apple's tools need the password themselves.
struct PasswordSheet: View {
    @ObservedObject var installer: Installer
    var action: Installer.Action
    @StateObject private var typed = Typed()

    var body: some View {
        let question = InstallerView.question(action)
        VStack(alignment: .leading, spacing: 16) {
            Text(question.title).font(.title2.bold())
            Text(question.message).fixedSize(horizontal: false, vertical: true)
            if action == .install {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Space for PureDarwin: \(Int(installer.size)) GB").font(.headline)
                    if installer.room > Installer.smallest {
                        Slider(value: $installer.size, in: Installer.smallest...installer.room, step: 1) { Text("Space for PureDarwin") }
                            .labelsHidden()
                    }
                }
            }
            VStack(alignment: .leading, spacing: 4) {
                Text("Your Mac password").font(.headline)
                SecureField("Password for \(NSUserName())", text: $typed.password).textFieldStyle(.roundedBorder).onSubmit(go)
                Text("Apple's startup tools ask for it. It is handed to them and not saved.").font(.callout).foregroundStyle(.secondary)
            }
            HStack {
                Spacer()
                Button("Cancel", role: .cancel) { installer.asking = nil }.keyboardShortcut(.cancelAction)
                Button(question.button, role: action == .remove ? .destructive : nil, action: go)
                    .buttonStyle(.borderedProminent)
                    .tint(action == .remove ? .red : nil)
                    .disabled(typed.password.isEmpty)
            }
        }
        .padding(24)
        .frame(width: 440)
    }

    private func go() {
        guard !typed.password.isEmpty else { return }
        let given = typed.password
        typed.password = ""
        installer.asking = nil
        Task { await installer.perform(action, password: given) }
    }
}

struct Header: View {
    @ObservedObject var installer: Installer

    var body: some View {
        HStack(spacing: 16) {
            Image(nsImage: NSApplication.shared.applicationIconImage)
                .resizable()
                .frame(width: 64, height: 64)
                .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 4) {
                Text("PureDarwin").font(.largeTitle.bold())
                Text(subtitle).foregroundStyle(.secondary)
            }
        }
    }

    private var subtitle: String {
        switch installer.status?.state {
        case .installed where installer.needsRecovery || installer.canShutDown: "One step left, in Recovery"
        case .installed: "Installed on this MacBook Air"
        case .startup: "One step left to install"
        case .some(.none): "Experimental, for the 13-inch MacBook Air with M4"
        case nil: "Checking this Mac"
        }
    }
}

struct Banner: View {
    @ObservedObject var installer: Installer

    var body: some View {
        switch installer.phase {
        case .idle: EmptyView()
        case .working(let title, let value):
            VStack(alignment: .leading, spacing: 8) {
                Text(title).font(.headline)
                ProgressView(value: value)
                Text(installer.downloading ? "This can take a while. If you quit, it goes on from here next time." : "Keep the lid open until this is done.")
                    .font(.callout).foregroundStyle(.secondary)
            }
            .card()
        case .done(let text):
            Label(text, systemImage: "checkmark.circle.fill").foregroundStyle(.green).card()
        case .failed(let text):
            Label(text, systemImage: "exclamationmark.triangle.fill").foregroundStyle(.red).textSelection(.enabled).card()
        }
    }
}

struct ReleaseRow: View {
    @ObservedObject var installer: Installer

    var body: some View {
        HStack {
            VStack(alignment: .leading, spacing: 2) {
                Text(installer.release.map { "PureDarwin \($0.version)" } ?? "Get PureDarwin first").font(.headline)
                Text(detail).font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            Button("Choose…") { installer.chooseRelease() }.disabled(installer.working)
                .help("Use a release folder that is on this Mac already")
            let download = Button(installer.release == nil ? "Download" : "Get Newest") { Task { await installer.download() } }
                .disabled(installer.working || installer.status?.supported != true)
                .help("Gets the newest release from GitHub")
            if installer.release == nil { download.buttonStyle(.borderedProminent) } else { download }
        }
        .card()
    }

    private var detail: String {
        guard let release = installer.release else { return "Download the newest release from GitHub." }
        return release.gplAddon ? "Has the GPU add-on: for this Mac only, do not share it." : release.folder.lastPathComponent
    }
}

struct Needs: View {
    var needs: [Installer.Need]

    var body: some View {
        if !needs.isEmpty {
            VStack(alignment: .leading, spacing: 12) {
                Text("Before you start").font(.headline)
                ForEach(needs) { need in
                    VStack(alignment: .leading, spacing: 4) {
                        Label(need.id, systemImage: "xmark.circle.fill").foregroundStyle(.orange)
                        Text(need.fix).font(.callout).foregroundStyle(.secondary)
                        if let command = need.command {
                            Text(command).font(.callout.monospaced()).textSelection(.enabled)
                        }
                    }
                }
            }
            .card()
        }
    }
}

struct Steps: View {
    @ObservedObject var installer: Installer
    var status: MacStatus

    private var installText: String {
        switch status.state {
        case .none: "Makes room next to macOS, adds a startup entry, and puts PureDarwin on the disk with this Mac's own Wi-Fi and trackpad firmware. It downloads a part of macOS from Apple, so stay online."
        case .startup: "The startup entry is there, PureDarwin itself is not. There is \(status.roomBytes.formatted(.byteCount(style: .file))) free for it."
        case .installed: "PureDarwin is on the disk. macOS and your files are where they were."
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            Step(number: 1, title: "Install", done: status.state == .installed, current: status.state != .installed,
                 text: installText, button: status.state == .startup ? "Continue…" : "Install…", enabled: installer.ready && installer.leftover == nil) {
                installer.asking = status.state == .startup ? .finish : .install
            }
            Step(number: 2, title: "Finish in Recovery", done: false, current: status.state == .installed,
                 text: "Shut down and wait 20 seconds. Hold the power button until \u{201C}Loading startup options\u{201D} appears, and choose PureDarwin. A window opens with one last step, which asks for your password again.",
                 button: installer.canShutDown ? "Shut Down" : nil, enabled: installer.canShutDown) { Task { await installer.shutDown() } }
            Step(number: 3, title: "Use PureDarwin", done: false, current: false,
                 text: "The Mac now starts PureDarwin by itself. To choose macOS, hold the power button when you turn it on.",
                 button: nil, enabled: false) {}
            if status.state != .none || installer.leftover != nil {
                Divider()
                HStack {
                    Text(installer.leftover == nil ? "Not keeping PureDarwin?" : "An earlier install stopped half way. Remove it before you start again.")
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    Spacer()
                    Button("Remove…") { installer.asking = .remove }.disabled(installer.working)
                }
            }
        }
        .card()
    }
}

struct Step: View {
    var number: Int
    var title: String
    var done: Bool
    var current: Bool
    var text: String
    var button: String?
    var enabled: Bool
    var action: () -> Void

    var body: some View {
        HStack(alignment: .top, spacing: 12) {
            Image(systemName: done ? "checkmark.circle.fill" : "\(number).circle\(current ? ".fill" : "")")
                .font(.title2)
                .foregroundStyle(done ? Color.green : current ? Color.accentColor : Color.secondary)
                .accessibilityLabel(done ? "Done" : "Step \(number)")
            VStack(alignment: .leading, spacing: 6) {
                Text(title).font(.headline)
                Text(text).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                if current, let button {
                    Button(button, action: action).buttonStyle(.borderedProminent).disabled(!enabled).padding(.top, 4)
                }
            }
        }
    }
}

struct Manage: View {
    @ObservedObject var installer: Installer

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("To start it, shut down, hold the power button, and choose PureDarwin.")
                .font(.callout).foregroundStyle(.secondary)
            row("Update", "New kernel and boot files. Your files in PureDarwin stay.", "Update…") { installer.asking = .update }
            row("Boot logs", "Copies what the last start wrote, for bug reports.", "Save Logs", needsRelease: false) {
                Task { await installer.saveLogs() }
            }
            row("Repair", "If PureDarwin no longer appears or starts.", "Repair…") { installer.asking = .restore }
            row("Reinstall", "Erases everything saved inside PureDarwin.", "Reinstall…") { installer.asking = .reinstall }
            row("Remove", "Erases PureDarwin and gives its space back to macOS.", "Remove…", needsRelease: false) {
                installer.asking = .remove
            }
        }
        .card()
    }

    private func row(_ title: String, _ text: String, _ button: String, needsRelease: Bool = true,
                     action: @escaping () -> Void) -> some View {
        HStack {
            VStack(alignment: .leading, spacing: 2) {
                Text(title).font(.headline)
                Text(text).font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            Button(button, action: action).disabled(needsRelease ? !installer.ready : installer.working)
        }
    }
}

struct LogView: View {
    @ObservedObject var installer: Installer

    var body: some View {
        DisclosureGroup("Details", isExpanded: $installer.showLog) {
            Text(installer.log.joined(separator: "\n"))
                .font(.caption.monospaced())
                .textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.top, 8)
        }
    }
}

private extension View {
    func card() -> some View {
        padding(16)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 12))
    }
}
