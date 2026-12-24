// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
import SwiftUI

@main
struct PureDarwinInstallerApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    @StateObject private var installer = Installer()

    var body: some Scene {
        Window("PureDarwin Installer", id: "main") {
            InstallerView(installer: installer)
                .onAppear { delegate.installer = installer }
                .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
                    Task { await installer.refresh() }
                }
                .task { await installer.refresh() }
        }
        .windowResizability(.contentMinSize)
    }
}

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    weak var installer: Installer?

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { installer?.working != true || installer?.downloading == true }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard let installer, installer.working, !installer.downloading else { return .terminateNow }
        let alert = NSAlert()
        alert.messageText = "PureDarwin Installer is still working."
        alert.informativeText = "Wait until it is done, so that PureDarwin is not left half written."
        alert.runModal()
        return .terminateCancel
    }
}
