import Foundation

@main
struct Tests {
    static func main() async throws {
        if CommandLine.arguments.count > 1 {
            // The test executable doubles as a launcher. A test failure
            // cannot resolve to a real package download or guest boot.
            switch Array(CommandLine.arguments.dropFirst()) {
            case ["list"]: print("firefox 161.0-r0\ngalculator 2.1.4-r5")
            case ["install", "firefox"], ["remove", "galculator"], ["open"], ["shell"]:
                print("ignored")
            default: exit(1)
            }
            return
        }
        let path = CommandLine.arguments[0]
        for argv in [[], ["app"], ["app", "relative"], ["app", "/"], ["app", path, "open"]] {
            precondition((try? Library(arguments: argv)) == nil)
        }
        for bad in ["firefox 1-r0", "\n", "galculator v1.2\n", "firefox 1-r0\nfirefox 1-r0\n",
                    "firefox 1-r0\n\n", "firefox 1-r0\u{1B}\n", "other 2-r0\n",
                    "firefox 1-r0 extra\n", "firefox  1-r0\n", "firefox 1-r0\r\n",
                    "firefox 1-r0\nmessage\n", "firefox 1-r" + String(repeating: "5", count: 600) + "\n"] {
            precondition((try? Library.parse(Data(bad.utf8))) == nil)
        }
        let empty = try Library.parse(Data())
        precondition(empty.isEmpty)
        let runner = try Library(arguments: ["app", path])
        let apps = try await runner.run(.list, child: Process())
        precondition(apps == [.firefox: "161.0-r0", .galculator: "2.1.4-r5"])
        for action in [Action.install(.firefox), .remove(.galculator), .open, .shell] {
            let result = try await runner.run(action, child: Process())
            precondition(result.isEmpty)
        }
        do {
            _ = try await runner.run(.install(.galculator), child: Process())
            preconditionFailure("An unsuccessful child must fail")
        } catch LibraryError.failed {}
        print("Software Center checks passed")
    }
}
