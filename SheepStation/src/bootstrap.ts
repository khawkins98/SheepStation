async function start(): Promise<void> {
  if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") {
    await import("@wdio/tauri-plugin");
  }
  await import("./main");
}

void start();
