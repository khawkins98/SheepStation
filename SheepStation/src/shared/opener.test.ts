import { describe, expect, it } from "vitest";
import { chooseOpener, openerSelector, setPopupExpanded, type AttributeTarget } from "./opener.ts";
import { dialogAriaAttributes } from "./modal-shell.ts";

// The browser's CSS.escape is not available here; this is enough for the ids used below.
const escapeIdent = (value: string) => value.replace(/[^a-zA-Z0-9_-]/g, (c) => `\\${c}`);

describe("chooseOpener (#2573)", () => {
  const body = { name: "body" };
  const button = { name: "button" };
  const other = { name: "other" };

  it("prefers the control the caller names, which is the event target for a click", () => {
    // In this WebKit, activeElement during a click handler is still <body>.
    expect(chooseOpener(button, body, body)).toBe(button);
    expect(chooseOpener(button, other, body)).toBe(button);
  });

  it("falls back to the focused control when none is named", () => {
    expect(chooseOpener(null, other, body)).toBe(other);
    expect(chooseOpener(undefined, other, body)).toBe(other);
  });

  it("never treats <body> as an opener", () => {
    expect(chooseOpener(null, body, body)).toBeNull();
    expect(chooseOpener(null, null, body)).toBeNull();
  });
});

describe("openerSelector", () => {
  it("uses the element id when there is one", () => {
    expect(openerSelector({ id: "launch-recovery", action: "launch" }, escapeIdent)).toBe("#launch-recovery");
  });

  it("narrows data-action by the row and device keys render() keeps stable", () => {
    expect(openerSelector({ action: "vm-actions", dataId: "abc" }, escapeIdent))
      .toBe('[data-action="vm-actions"][data-id="abc"]');
    expect(openerSelector({ action: "toggle-volume", dataId: "abc", volume: "work" }, escapeIdent))
      .toBe('[data-action="toggle-volume"][data-id="abc"][data-volume="work"]');
  });

  // The four status-bar device buttons share data-action and data-id. Without data-device,
  // closing the Optical Drive menu would hand focus to the System Disk button.
  it("tells the status-bar device buttons apart", () => {
    const optical = openerSelector({ action: "device-menu", dataId: "abc", device: "optical" }, escapeIdent);
    const system = openerSelector({ action: "device-menu", dataId: "abc", device: "system" }, escapeIdent);
    expect(optical).toBe('[data-action="device-menu"][data-id="abc"][data-device="optical"]');
    expect(optical).not.toBe(system);
  });

  it("escapes quotes and backslashes in attribute values", () => {
    expect(openerSelector({ action: "x", dataId: 'a"b\\c' }, escapeIdent))
      .toBe('[data-action="x"][data-id="a\\"b\\\\c"]');
  });

  it("returns null for a control with no stable identity, rather than guessing", () => {
    expect(openerSelector({}, escapeIdent)).toBeNull();
    expect(openerSelector({ dataId: "abc" }, escapeIdent)).toBeNull();
  });
});

function fakeTrigger(attributes: Record<string, string>): AttributeTarget & { attributes: Record<string, string> } {
  return {
    attributes,
    getAttribute: (name) => attributes[name] ?? null,
    setAttribute: (name, value) => { attributes[name] = value; },
  };
}

describe("setPopupExpanded (#2573)", () => {
  it("reports a menu button's open and closed state", () => {
    const trigger = fakeTrigger({ "aria-haspopup": "menu", "aria-expanded": "false" });
    expect(setPopupExpanded(trigger, true)).toBe(true);
    expect(trigger.attributes["aria-expanded"]).toBe("true");
    setPopupExpanded(trigger, false);
    expect(trigger.attributes["aria-expanded"]).toBe("false");
  });

  // A right-clicked Library row opens the same Actions menu, but a row is not a menu button.
  it("leaves a control that is not a menu button alone", () => {
    const row = fakeTrigger({});
    expect(setPopupExpanded(row, true)).toBe(false);
    expect(row.attributes["aria-expanded"]).toBeUndefined();
    expect(setPopupExpanded(null, true)).toBe(false);
  });
});

describe("dialogAriaAttributes (#2573)", () => {
  it("is a modal dialog named by its title by default, with no dangling description", () => {
    expect(dialogAriaAttributes({ titleId: "t" })).toEqual([
      ["role", "dialog"],
      ["aria-modal", "true"],
      ["aria-labelledby", "t"],
    ]);
  });

  it("adds the description and alertdialog role the error dialog asks for", () => {
    expect(dialogAriaAttributes({ titleId: "t", role: "alertdialog", describedBy: "m n" })).toEqual([
      ["role", "alertdialog"],
      ["aria-modal", "true"],
      ["aria-labelledby", "t"],
      ["aria-describedby", "m n"],
    ]);
  });
});
