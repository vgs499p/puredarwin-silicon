// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
import SwiftUI

struct InstallerView: View {
    @ObservedObject var installer: Installer

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 20) {
                Header(status: installer.status)
                Banner(installer: installer)
                ReleaseRow(installer: installer)
                Needs(needs: installer.needs.filter { !$0.met })
                if installer.status?.state == .installed {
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
        .confirmationDialog(question.title, isPresented: Binding(get: { installer.asking != nil }, set: { if !$0 { installer.asking = nil } }),
                            presenting: installer.asking) { action in
            Button(question.button, role: action == .reinstall ? .destructive : nil) {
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
        case .prepare: ("Open Gravity Installer?", "Open Gravity Installer",
                        "Choose about 6 GB, then PureDarwin M4. Gravity Installer shrinks macOS and adds a startup entry. macOS and your files stay.")
        case .finish: ("Install PureDarwin?", "Install",
                       "This adds one partition in the free space after PureDarwin's startup partition, and fills it. No existing partition is changed.")
        case .update: ("Update PureDarwin?", "Update",
                       "This replaces the kernel and the other boot files. Your files in PureDarwin stay. The replaced files are kept in PureDarwin-M4-backups.")
        case .reinstall: ("Erase and reinstall PureDarwin?", "Erase and Reinstall",
                          "Everything saved inside PureDarwin is erased. This cannot be undone. macOS is not touched.")
        case .restore: ("Repair PureDarwin's boot files?", "Repair",
                        "Use this if PureDarwin no longer starts because its startup partition was emptied. Your files in PureDarwin stay.")
        case nil: ("", "", "")
        }
    }
}

struct Header: View {
    var status: MacStatus?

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
        switch status?.state {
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
                Text("Keep the lid open until this is done.").font(.callout).foregroundStyle(.secondary)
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
                Text(installer.release.map { "PureDarwin \($0.version)" } ?? "No release chosen").font(.headline)
                Text(detail).font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            Button("Choose…") { installer.chooseRelease() }.disabled(installer.working)
        }
        .card()
    }

    private var detail: String {
        guard let release = installer.release else { return "Choose the folder with the PureDarwin files." }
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

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            Step(number: 1, title: "Make room and add the startup entry", done: status.state != .none, current: status.state == .none,
                 text: "Gravity Installer does this part. Choose about 6 GB, then PureDarwin M4. When it finishes it tells you to shut down and hold the power button; do that, then come back to macOS.",
                 button: "Open Gravity Installer…", enabled: installer.ready) { installer.asking = .prepare }
            Step(number: 2, title: "Install PureDarwin", done: false, current: status.state == .startup,
                 text: status.state == .startup
                    ? "There is \(status.roomBytes.formatted(.byteCount(style: .file))) free for it. It needs your password."
                    : "Fills the new space with PureDarwin and adds this Mac's own Wi-Fi and trackpad firmware.",
                 button: "Install…", enabled: installer.ready) { installer.asking = .finish }
            Step(number: 3, title: "Start it", done: false, current: false,
                 text: "Shut down, hold the power button until the startup options appear, and choose PureDarwin.",
                 button: nil, enabled: false) {}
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
