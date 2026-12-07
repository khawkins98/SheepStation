import path from "node:path";

// #3712: where a UI-test app keeps the data macOS would otherwise put in the real user's
// ~/Library. The ui-test build shares the product's bundle id, so without this its WebKit store
// (localStorage, caches) WAS the real app's: `~/Library/WebKit/com.allaboutken.sheepstation`.
//
// HOW: `CFFIXED_USER_HOME` is the macOS Foundation override for the home directory. WebKit
// resolves its storage through Foundation, so it follows; `$HOME` is untouched, so the `sheep`
// tools the app runs still find the maintainer's asset configuration. The app gets it through the
// service's per-app `env`; the WebDriver runner and the Python harness never do. The app's own
// children (`sheep`, the emulator) inherit it, which is harmless: `sheep` resolves paths from
// `$HOME`, the emulator and app sources call no Foundation home API (NSHomeDirectory,
// SDL_GetPrefPath, NSSearchPathForDirectoriesInDomains), and anything that did would land in
// this per-run home -- more isolation, not less.
//
// The staged-media cache is handled in the app itself (staged_cache_dir() follows the
// `--library` override); this file only covers what macOS decides. See
// SheepShaver/e2e/sse2e/app_data_isolation.py for the harness check and cleanup.
//
// NOT established here: that nothing else under the real ~/Library changes -- the harness's
// before/after listing is what checks that.
export const UI_TEST_APP_HOME_ENV = "NS_SHEEPSTATION_UI_TEST_APP_HOME";
export const UI_TEST_APP_HOME_DIRNAME = "ui-test-app-home";   // sse2e/app_data_isolation.py
/**
 * Written only into an app home this harness CREATED (never into one that already existed), so
 * the Python cleanup can refuse to delete a directory it does not own (#3715 review).
 */
export const UI_TEST_APP_HOME_MARKER = ".sheepstation-ui-test-app-home";

/** The per-run app home: an explicit override, else a sibling of the isolated library. */
export function uiTestAppHome(env: Record<string, string | undefined>, isolatedLibrary: string): string {
  const explicit = env[UI_TEST_APP_HOME_ENV];
  return path.resolve(explicit && explicit !== "" ? explicit : path.join(path.dirname(isolatedLibrary), UI_TEST_APP_HOME_DIRNAME));
}

/** Environment the app process alone receives. */
export function uiTestAppEnv(
  appHome: string,
  env: Record<string, string | undefined> = process.env,
): Record<string, string> {
  // SheepShaver resolves the SheepSSL CA dir from NS_SHEEPSSL_DIR (else pw_dir/Library, not
  // CFFIXED_USER_HOME), so pin it inside appHome to keep real ~/Library clean (#3757).
  // #3815: run UI acceptance against Native SDL3 Console unless explicitly overridden.
  const requestedTransport = env.NS_CONSOLE_TRANSPORT?.trim();
  return {
    CFFIXED_USER_HOME: appHome,
    NS_SHEEPSSL_DIR: path.join(appHome, "sheepssl"),
    NS_CONSOLE_TRANSPORT: requestedTransport && requestedTransport.length > 0 ? requestedTransport : "sdl3",
  };
}
