import { describe, expect, it } from "vitest";
import { ModalStack, type ModalStackEntry } from "./modal-stack.ts";

function entry(stack: ModalStack, id: string, log: string[], closeOnSettle = true): ModalStackEntry {
  const self: ModalStackEntry = {
    id,
    settle: () => {
      log.push(`settled:${id}`);
      if (closeOnSettle) stack.close(self);
    },
  };
  return self;
}

describe("ModalStack", () => {
  it("settles the dialog already open under an id before a second one takes it", () => {
    // Regression: the first overlay's DOM was removed but its promise never resolved and its
    // document key listener kept swallowing Tab.
    const stack = new ModalStack();
    const log: string[] = [];
    const first = entry(stack, "rename-modal", log);
    const second = entry(stack, "rename-modal", log);
    stack.open(first);
    stack.open(second);
    expect(log).toEqual(["settled:rename-modal"]);
    expect(stack.depth).toBe(1);
    expect(stack.isTop(second)).toBe(true);
    expect(stack.isTop(first)).toBe(false);
  });

  it("drops a replaced dialog even if its settle does not close it", () => {
    const stack = new ModalStack();
    const log: string[] = [];
    const first = entry(stack, "a", log, false);
    const second = entry(stack, "a", log);
    stack.open(first);
    stack.open(second);
    expect(stack.depth).toBe(1);
    expect(stack.isTop(second)).toBe(true);
  });

  it("leaves a dialog with a different id open underneath and gives keys to the top one only", () => {
    // The MCP consent prompt opens over whatever is on screen: Escape must deny the prompt
    // without also cancelling the dialog under it.
    const stack = new ModalStack();
    const log: string[] = [];
    const under = entry(stack, "delete-confirm", log);
    const consent = entry(stack, "mcp-consent-modal", log);
    stack.open(under);
    stack.open(consent);
    expect(log).toEqual([]);
    expect(stack.isTop(consent)).toBe(true);
    expect(stack.isTop(under)).toBe(false);
    stack.close(consent);
    expect(stack.isTop(under)).toBe(true);
  });

  it("tolerates closing twice and reports nothing as top when empty", () => {
    const stack = new ModalStack();
    const log: string[] = [];
    const only = entry(stack, "a", log);
    stack.open(only);
    stack.close(only);
    stack.close(only);
    expect(stack.depth).toBe(0);
    expect(stack.isTop(only)).toBe(false);
  });
});
