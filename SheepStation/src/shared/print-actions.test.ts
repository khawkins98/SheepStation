import { beforeAll, describe, expect, it, vi } from "vitest";
import {
  buildPrintSavedToastActions,
  renderPrintToHostModalBody,
  selectedCupsPrinterFromSelect,
} from "./print-actions.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) {
          text = value;
        },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

describe("print-saved toast actions and CUPS print dialog", () => {
  it("adds a user-initiated Print… action for PDFs while preserving Open PDF and Show in Finder", () => {
    const onOpen = vi.fn();
    const onReveal = vi.fn();
    const onPrint = vi.fn();

    const actions = buildPrintSavedToastActions({
      format: "pdf",
      filePath: "/Users/test/Documents/SheepStation Prints/Blueprint.pdf",
      canInstallConverter: false,
      onOpen,
      onReveal,
      onPrint,
      onInstallConverter: vi.fn(),
    });

    expect(actions?.map((a) => a.label)).toEqual([
      "Open PDF",
      "Show in Finder",
      "Print…",
    ]);
    expect(actions?.[0]?.primary).toBe(true);
    expect(onPrint).not.toHaveBeenCalled();

    actions?.[2]?.onClick();
    expect(onPrint).toHaveBeenCalledTimes(1);
  });

  it("keeps Show in Finder and omits Print… for PostScript (.ps) jobs", () => {
    const actions = buildPrintSavedToastActions({
      format: "ps",
      filePath: "/Users/test/Documents/SheepStation Prints/Fallback.ps",
      canInstallConverter: true,
      onOpen: vi.fn(),
      onReveal: vi.fn(),
      onPrint: vi.fn(),
      onInstallConverter: vi.fn(),
    });

    expect(actions?.map((a) => a.label)).toEqual([
      "Show in Finder",
      "Install PDF Converter",
    ]);
  });

  it("renders a safe printer picker modal body with no data-action attributes and escaped names", () => {
    const html = renderPrintToHostModalBody({
      filename: 'Plan <D> & "Notes".pdf',
      printers: ["Studio_Plotter", 'Bad<"Name">'],
    });

    expect(html).toContain('value=""');
    expect(html).toContain("System Default Printer");
    expect(html).toContain("Studio_Plotter");
    expect(html).toContain("Plan &lt;D&gt; &amp; &quot;Notes&quot;.pdf");
    expect(html).not.toContain('data-action=');
    expect(html).toContain('data-modal="cancel"');
    expect(html).toContain('data-modal="print"');
    expect(html).not.toMatch(/\bVMs?\b/);
  });

  it("maps empty selection to null (default printer) and non-empty to printer name", () => {
    expect(selectedCupsPrinterFromSelect("")).toBeNull();
    expect(selectedCupsPrinterFromSelect("  ")).toBeNull();
    expect(selectedCupsPrinterFromSelect("Studio_Plotter")).toBe("Studio_Plotter");
  });
});
