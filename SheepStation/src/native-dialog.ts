import { open as openNativeDialog, type OpenDialogOptions } from "@tauri-apps/plugin-dialog";

type DialogResult = string | string[] | null;

export async function openDialog(options: OpenDialogOptions): Promise<DialogResult> {
  if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") {
    const mocks = (window as typeof window & {
      __wdio_mocks__?: Record<string, (args?: unknown) => unknown>;
    }).__wdio_mocks__;
    const picker = mocks?.["plugin:dialog|open"];
    if (!picker) throw new Error("WDIO native-dialog mock is unavailable");
    return await picker({ options }) as DialogResult;
  }
  return await openNativeDialog(options);
}
