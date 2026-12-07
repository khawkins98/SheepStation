import { describe, expect, it } from "vitest";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import ts from "typescript";

// Execute the real spec's directory initialization without launching a guest.
// Testing only the resolver would miss a lifecycle caller bypassing it again.
const source = fs.readFileSync(new URL("./specs/smoke.spec.ts", import.meta.url), "utf8");
const tree = ts.createSourceFile("smoke.spec.ts", source, ts.ScriptTarget.Latest, true, ts.ScriptKind.TS);
const helper = tree.statements.find(n => ts.isFunctionDeclaration(n) && n.name?.text === "phaseArtifactRoot");
if (!helper) throw new Error("missing phase artifact resolver");

function initialize(title: string, env: Record<string, string>): string {
  let callback: ts.ArrowFunction | undefined;
  function visit(node: ts.Node) {
    if (ts.isCallExpression(node) && node.arguments[0] && ts.isStringLiteral(node.arguments[0])
        && node.arguments[0].text === title && node.arguments[1] && ts.isArrowFunction(node.arguments[1])) {
      callback = node.arguments[1];
    }
    ts.forEachChild(node, visit);
  }
  visit(tree);
  if (!callback || !ts.isBlock(callback.body)) throw new Error(`missing phase body: ${title}`);
  const initialization = callback.body.statements.slice(0, 3).map(n => n.getText(tree)).join("\n");
  const code = ts.transpileModule(`${helper!.getText(tree)}\n${initialization}\nreturn artifacts;`, {
    compilerOptions: { target: ts.ScriptTarget.ES2022 },
  }).outputText;
  return new Function("path", "fs", "process", code)(path, fs, { env });
}

const phases = [
  "reopens the installed Mac and exercises its Console lifecycle",
  "opens the real interactive guest display in its VM console",
];

describe.each(phases)("artifact routing: %s", title => {
  it("writes phase evidence only to the explicit override, preserving prior captures", () => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "phase-artifact-test-"));
    try {
      const library = path.join(root, "previous-run", "VMs");
      const previous = path.join(path.dirname(library), "artifacts");
      const override = path.join(root, "new-run", "phase-artifacts");
      fs.mkdirSync(library, { recursive: true });
      fs.mkdirSync(previous);
      const filename = "webview-console-power.png";
      const sentinel = Buffer.from([0x89, 0x50, 0x00, 0xff, 0x13]);
      fs.writeFileSync(path.join(previous, filename), sentinel);
      const artifacts = initialize(title, {
        NS_SILICONSHEEP_UI_TEST_LIBRARY: library,
        NS_PHASE_ARTIFACT_ROOT: override,
      });
      expect(artifacts).toBe(override);
      fs.writeFileSync(path.join(artifacts, filename), "new phase capture");
      expect(fs.readFileSync(path.join(previous, filename))).toEqual(sentinel);
      expect(fs.readdirSync(previous)).toEqual([filename]);
      expect(fs.readFileSync(path.join(override, filename), "utf8")).toBe("new phase capture");
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("keeps evidence beside the private library when no override is supplied", () => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "phase-default-test-"));
    try {
      const library = path.join(root, "private-run", "VMs");
      fs.mkdirSync(library, { recursive: true });
      const artifacts = initialize(title, { NS_SILICONSHEEP_UI_TEST_LIBRARY: library });
      expect(artifacts).toBe(path.join(root, "private-run", "artifacts"));
      expect(fs.statSync(artifacts).isDirectory()).toBe(true);
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });
});
