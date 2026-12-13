import Foundation

enum Package: String, CaseIterable {
    case firefox
    case galculator

    var title: String { self == .firefox ? "Firefox" : "Calculator" }
}

enum Action: Equatable {
    case list, install(Package), remove(Package), open, shell

    // Only the program that launched Software Center supplies an executable.
    // No application name or argument is constructed from guest or CLI output.
    var arguments: [String] {
        switch self {
        case .list: ["list"]
        case .install(let app): ["install", app.rawValue]
        case .remove(let app): ["remove", app.rawValue]
        case .open: ["open"]
        case .shell: ["shell"]
        }
    }
}

typealias Inventory = [Package: String]
enum LibraryError: Error { case unreadable, failed }

struct Library {
    private let runner: URL

    init(arguments: [String]) throws {
        guard arguments.count == 2, arguments[1].hasPrefix("/"),
              FileManager.default.isExecutableFile(atPath: arguments[1]),
              let type = try? URL(fileURLWithPath: arguments[1]).resourceValues(
                  forKeys: [.isRegularFileKey]), type.isRegularFile == true
        else { throw LibraryError.unreadable }
        runner = URL(fileURLWithPath: arguments[1])
    }

    static func parse(_ data: Data) throws -> Inventory {
        guard data.count <= 512, let text = String(data: data, encoding: .ascii)
        else { throw LibraryError.unreadable }
        var apps = Inventory()
        if text.isEmpty { return apps }
        guard text.last == "\n" else { throw LibraryError.unreadable }
        for line in text.dropLast().split(separator: "\n", omittingEmptySubsequences: false) {
            let pair = line.split(separator: " ", omittingEmptySubsequences: false)
            guard pair.count == 2, let app = Package(rawValue: String(pair[0])), apps[app] == nil,
                  String(pair[1]).range(of: #"\A[0-9][A-Za-z0-9._+-]{0,80}-r[0-9]+\z"#,
                                        options: .regularExpression) != nil
            else { throw LibraryError.unreadable }
            apps[app] = String(pair[1])
        }
        return apps
    }

    // The operation owns the wrapper through exit, including any VM cleanup.
    // Only 'list' has a machine-readable payload. Never retain guest logs.
    @MainActor
    func run(_ action: Action, child: Process) async throws -> Inventory {
        child.executableURL = runner
        child.arguments = action.arguments
        child.standardInput = FileHandle.nullDevice
        child.standardError = FileHandle.nullDevice
        let pipe = action == .list ? Pipe() : nil
        if let pipe { child.standardOutput = pipe }
        else { child.standardOutput = FileHandle.nullDevice }
        try child.run()
        return try await Task.detached {
            var output = Data()
            if let pipe {
                // Drain before waiting, even if a broken wrapper overfills its pipe.
                let handle = pipe.fileHandleForReading
                while true {
                    let chunk = handle.readData(ofLength: 4096)
                    if chunk.isEmpty { break }
                    if output.count <= 512 { output.append(chunk) }
                }
            }
            child.waitUntilExit()
            guard child.terminationReason == .exit, child.terminationStatus == 0
            else { throw LibraryError.failed }
            return try Self.parse(output)
        }.value
    }
}
