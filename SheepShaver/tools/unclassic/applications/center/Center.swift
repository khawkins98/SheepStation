import AppKit
import SwiftUI

private extension Action {
    var progress: String {
        switch self {
        case .list: "Reading the library…"
        case .install(let app): "Installing \(app.title)… Downloads and verification may take several minutes."
        case .remove(let app): "Removing \(app.title)…"
        case .open: "Mac OS 9 session. To finish, choose Special → Shut Down in Finder."
        case .shell: "Mac OS 9 session with Terminal. Open Gallery → Linux Applications to find it."
        }
    }

    var completion: String {
        switch self {
        case .list: "Library refreshed."
        case .install(let app): "\(app.title) is installed."
        case .remove(let app): "\(app.title) was removed. Cached downloads remain on this Mac."
        case .open, .shell: "Session ended."
        }
    }
}

@MainActor
private final class Store: ObservableObject {
    let library: Library
    @Published var installed: Inventory?
    @Published var active: Action?
    @Published var status = ""
    @Published var failed = false
    @Published var stopping = false
    private var child: Process?

    init(_ library: Library) { self.library = library }

    func start(_ action: Action) {
        guard active == nil else { return }
        active = action
        failed = false
        status = action.progress
        Task {
            if action != .list {
                let process = Process()
                child = process
                do {
                    _ = try await library.run(action, child: process)
                    status = action.completion
                } catch {
                    failed = true
                    status = stopping ? "Stopped. Check the refreshed library." :
                        "Operation failed. Close other sessions and check the launcher setup."
                }
                child = nil
                stopping = false
                active = .list
            }
            // Refresh even after failure. The archive can have been published
            // before a later step failed, or a concurrent writer may have won.
            let reader = Process()
            child = reader
            do {
                let apps = try await library.run(.list, child: reader)
                installed = apps
                if action == .list { status = action.completion }
                if case .install(let app) = action, apps[app] == nil, !failed {
                    failed = true
                    status = "Installation could not be verified. Refresh and retry."
                }
                if case .remove(let app) = action, apps[app] != nil, !failed {
                    failed = true
                    status = "Removal could not be verified. Refresh and retry."
                }
            } catch {
                installed = nil
                failed = true
                status = "Library unavailable. Close other sessions and refresh."
            }
            child = nil
            stopping = false
            active = nil
        }
    }

    func confirmRemoval(_ app: Package) {
        let alert = NSAlert()
        alert.messageText = "Remove \(app.title)?"
        alert.informativeText = "The app will disappear from the next session. Cached downloads remain on this Mac."
        alert.addButton(withTitle: "Cancel")
        alert.addButton(withTitle: "Remove")
        if alert.runModal() == .alertSecondButtonReturn { start(.remove(app)) }
    }

    func confirmStop() {
        guard let process = child, process.isRunning, !stopping else { return }
        let alert = NSAlert()
        alert.messageText = "Stop the current operation?"
        alert.informativeText = "Stopping a session discards unsaved work. Use Special → Shut Down in Finder for a normal shutdown."
        alert.addButton(withTitle: "Keep Running")
        alert.addButton(withTitle: "Stop")
        guard alert.runModal() == .alertSecondButtonReturn, child === process,
              process.isRunning else { return }
        stopping = true
        status = "Waiting for cleanup…"
        // Signal only our direct wrapper. Its lease owner drains the guests.
        process.terminate()
    }
}

private struct Center: View {
    @ObservedObject var store: Store

    private var launchDisabled: Bool {
        store.active != nil || store.installed?.isEmpty != false
    }

    private func badge(_ symbol: String, _ color: Color) -> some View {
        Image(systemName: symbol)
            .font(.system(size: 21, weight: .medium))
            .foregroundStyle(.white)
            .frame(width: 42, height: 42)
            .background(color.gradient, in: RoundedRectangle(cornerRadius: 11))
            .accessibilityHidden(true)
    }

    private func row(_ app: Package) -> some View {
        let version = store.installed?[app]
        let browser = app == .firefox
        return HStack(spacing: 13) {
            badge(browser ? "globe" : "plus.forwardslash.minus", browser ? .orange : .blue)
            VStack(alignment: .leading, spacing: 4) {
                Text(app.title).font(.headline)
                Text(browser ? "Browse offline pages" : "Calculate with Galculator")
                    .foregroundStyle(.secondary)
            }
            Spacer()
            if let version {
                Label(version, systemImage: "checkmark.circle.fill")
                    .foregroundStyle(.secondary).font(.caption.monospacedDigit())
                    .lineLimit(1).truncationMode(.middle)
                    .help("Installed version \(version)")
            }
            Button(store.installed == nil ? "—" : version == nil ? "Install" : "Remove") {
                if version == nil { store.start(.install(app)) }
                else { store.confirmRemoval(app) }
            }
            .disabled(store.active != nil || store.installed == nil)
        }
        .padding(16)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 18) {
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Linux applications").font(.title.bold())
                    Text("UnClassic  ·  Alpine Linux on ARM64").foregroundStyle(.secondary)
                }
                Spacer()
                Button { store.start(.list) } label: {
                    Label("Refresh", systemImage: "arrow.clockwise")
                }
                .keyboardShortcut("r").disabled(store.active != nil)
            }
            VStack(spacing: 0) {
                row(.firefox)
                Divider().padding(.leading, 70)
                row(.galculator)
            }
            .background(.background, in: RoundedRectangle(cornerRadius: 14))
            .overlay(RoundedRectangle(cornerRadius: 14).stroke(.separator))
            VStack(alignment: .leading, spacing: 5) {
                Text("In Mac OS 9, open Gallery → Linux Applications.").font(.headline)
                Text("Install at least one app to start. This Mac downloads signed packages. Linux stays offline. Terminal is single-use. Files are temporary. Keep secrets out.")
                    .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 9) {
                if store.active != nil { ProgressView().controlSize(.small) }
                else { Image(systemName: store.failed ? "exclamationmark.triangle" : "info.circle") }
                Text(store.status).fixedSize(horizontal: false, vertical: true)
                Spacer()
                if store.active != nil {
                    Button("Stop…") { store.confirmStop() }.disabled(store.stopping)
                }
            }
            .font(.callout).frame(height: 40)
            Divider()
            HStack {
                Button { store.start(.shell) } label: {
                    Label("Start with Terminal", systemImage: "terminal")
                }
                Spacer()
                Button("Start Mac OS 9") { store.start(.open) }
                    .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
            }
            .controlSize(.large).disabled(launchDisabled)
        }
        .padding(24).frame(width: 560)
    }
}

@main
@MainActor
final class SoftwareCenter: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private let store: Store
    private var window: NSWindow?

    private init(_ library: Library) { store = Store(library) }

    static func main() {
        guard let library = try? Library(arguments: CommandLine.arguments) else {
            FileHandle.standardError.write(Data("Supply one absolute executable launcher path.\n".utf8))
            exit(2)
        }
        let app = NSApplication.shared
        let delegate = SoftwareCenter(library)
        app.setActivationPolicy(.regular)
        app.delegate = delegate
        withExtendedLifetime(delegate) { app.run() }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        let menu = NSMenu()
        let main = NSMenu()
        main.addItem(withTitle: "Quit Software Center", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        let item = NSMenuItem()
        item.submenu = main
        menu.addItem(item)
        NSApp.mainMenu = menu
        let view = NSHostingView(rootView: Center(store: store))
        let panel = NSWindow(contentRect: NSRect(origin: .zero, size: view.fittingSize),
                             styleMask: [.titled, .closable, .miniaturizable],
                             backing: .buffered, defer: false)
        panel.title = "Software Center"
        panel.isReleasedWhenClosed = false
        panel.delegate = self
        panel.contentView = view
        panel.center()
        panel.makeKeyAndOrderFront(nil)
        window = panel
        NSApp.activate()
        store.start(.list)
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        if store.active != nil { store.confirmStop(); return false }
        return true
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        if store.active != nil { store.confirmStop(); return .terminateCancel }
        return .terminateNow
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}
