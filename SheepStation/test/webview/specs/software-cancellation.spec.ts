import { expect } from "@wdio/globals";

async function holdOperation(operationId: string): Promise<void> {
  await browser.execute((id) => {
    window.dispatchEvent(new CustomEvent("ns-ui-test-hold-software-operation", { detail: id }));
  }, operationId);
  await $("#storage-busy [data-action='cancel-software']").waitForDisplayed();
}

async function releaseOperation(): Promise<void> {
  await browser.execute(() => {
    window.dispatchEvent(new Event("ns-ui-test-release-software-operation"));
  });
  await $("#storage-busy").waitForExist({ reverse: true });
}

describe("packaged software cancellation outcomes", () => {
  beforeEach(async () => browser.tauri.switchWindow("main"));
  afterEach(async () => {
    if (await $("#storage-busy").isExisting()) await releaseOperation();
  });

  it("re-enables Cancel when the backend returns not accepted", async () => {
    await holdOperation("ui-false");

    await $("#storage-busy [data-action='cancel-software']").click();
    await browser.waitUntil(async () => {
      const current = $("#storage-busy [data-action='cancel-software']");
      return await current.getText() === "Cancel" && await current.getAttribute("disabled") === null;
    }, {
      timeoutMsg: "Cancel did not become actionable after a false response",
    });
    const button = await $("#storage-busy [data-action='cancel-software']");
    await expect(button).toHaveText("Cancel");
    await expect($("#storage-busy")).toHaveText(expect.stringContaining("try Cancel again"));
    await releaseOperation();
  });

  it("re-enables Cancel and reports a rejected command", async () => {
    await holdOperation("ui-error");

    await $("#storage-busy [data-action='cancel-software']").click();
    await browser.waitUntil(async () => {
      const current = $("#storage-busy [data-action='cancel-software']");
      return await current.getText() === "Cancel" && await current.getAttribute("disabled") === null;
    }, {
      timeoutMsg: "Cancel did not become actionable after a command rejection",
    });
    const button = await $("#storage-busy [data-action='cancel-software']");
    await expect(button).toHaveText("Cancel");
    await expect($("#storage-busy")).toHaveText(
      expect.stringContaining("injected cancellation refusal"),
    );
    await releaseOperation();
  });

  it("cannot click Cancel after a link-out enters its terminal window", async () => {
    await holdOperation("ui-linkout");
    const clicked = await browser.executeAsync((done) => {
      const button = document.querySelector<HTMLButtonElement>(
        "#storage-busy [data-action='cancel-software']",
      );
      window.addEventListener("ns-ui-test-linkout-noncancellable", () => {
        button?.click();
        done({
          clicked: button !== null,
          cancelling: document.body.textContent?.includes("Cancelling software operation") ?? false,
          cancelVisible: document.querySelector("#storage-busy [data-action='cancel-software']") !== null,
        });
      }, { once: true });
      window.dispatchEvent(new CustomEvent("ns-ui-test-close-linkout", { detail: "ui-linkout" }));
    });
    expect(clicked).toEqual({ clicked: true, cancelling: false, cancelVisible: false });
    await releaseOperation();
  });

  it("does not let a retained Cancel from operation A cancel operation B", async () => {
    await holdOperation("ui-operation-a");
    const staleButton = await $("#storage-busy [data-action='cancel-software']");
    await browser.execute(() => {
      window.dispatchEvent(new Event("ns-ui-test-release-software-operation"));
    });
    await $("#storage-busy").waitForExist({ reverse: true });

    await holdOperation("ui-operation-b");
    await browser.execute((button) => button.click(), staleButton);
    await browser.waitUntil(async () => {
      const current = $("#storage-busy [data-action='cancel-software']");
      return await current.getText() === "Cancel" && await current.getAttribute("disabled") === null;
    }, {
      timeoutMsg: "operation B was affected by operation A's retained Cancel click",
    });
    await expect($("#storage-busy")).not.toHaveText(expect.stringContaining("Cancelling software operation"));
    await releaseOperation();
  });
});
