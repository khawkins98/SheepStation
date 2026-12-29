import { defineConfig } from "vitest/config";

// Unit tests only: pure application logic and production-extracted WebView
// controls with mocked host boundaries. Keep the WebView glob at *.test.ts;
// its specs use the WDIO runner and cannot execute under Vitest.
//
// Separate from vite.config.ts on purpose -- that file configures the Tauri dev server, none of
// which applies here -- with one consequence to know: vitest does NOT read vite.config.ts, so a
// resolve alias added there will not exist in tests. If aliases ever appear, share them via
// mergeConfig rather than copying them.
export default defineConfig({
  test: {
    include: ["src/**/*.test.ts", "test/webview/*.test.ts"],
    // Vitest replaces CSS imports with "" unless told otherwise, which made `styles.css?raw`
    // empty. The layout tests (console notice stack, the shared disclosure) read the real file.
    css: { include: [/styles\.css/, /workspace\.css/, /settings-editor\.css/] },
  },
});
