import fs from "node:fs";
import path from "node:path";
import type { Options } from "@wdio/types";
import { SevereServiceError } from "webdriverio";
import { IDENTITY_HOOK_MODULE_PATH } from "./webdriver-identity.ts";
import { refuseForeignDriver, webdriverPort } from "./webdriver-port.ts";
import { UI_TEST_APP_HOME_MARKER, uiTestAppEnv, uiTestAppHome } from "./app-data.ts";

const binary = process.env.NS_SILICONSHEEP_UI_TEST_BINARY;
const library = process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY;
const iso = process.env.NS_SILICONSHEEP_UI_TEST_ISO;
const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "create";
const shared = process.env.NS_SILICONSHEEP_UI_TEST_SHARED;

const phaseSpecs: Record<string, string> = {
  "ati-resize": "./specs/smoke.spec.ts",
  "standard-resize": "./specs/smoke.spec.ts",
  "ati-settings": "./specs/smoke.spec.ts",
  "console-close": "./specs/smoke.spec.ts",
  "console-exchange": "./specs/smoke.spec.ts",
  "console-interaction": "./specs/smoke.spec.ts",
  "console-lifecycle": "./specs/smoke.spec.ts",
  "console-live": "./specs/smoke.spec.ts",
  "console-optical": "./specs/smoke.spec.ts",
  "console-performance": "./specs/smoke.spec.ts",
  "console-routing": "./specs/smoke.spec.ts",
  "console-settings": "./specs/smoke.spec.ts",
  "confirms": "./specs/confirms.spec.ts",
  "create": "./specs/smoke.spec.ts",
  "dialogs": "./specs/dialogs.spec.ts",
  "host-3d-policy": "./specs/smoke.spec.ts",
  "install-completion": "./specs/smoke.spec.ts",
  "launch-recovery": "./specs/smoke.spec.ts",
  "media-lifecycle": "./specs/media-lifecycle.spec.ts",
  "admission-wait": "./specs/smoke.spec.ts",
  "shutdown-stall": "./specs/smoke.spec.ts",
  "return": "./specs/smoke.spec.ts",
  "software-cancellation": "./specs/software-cancellation.spec.ts",
  "tour": "./specs/tour.spec.ts",
};

if (!binary || !library || !iso) {
  throw new Error(
    "NS_SILICONSHEEP_UI_TEST_BINARY, NS_SILICONSHEEP_UI_TEST_LIBRARY, and " +
      "NS_SILICONSHEEP_UI_TEST_ISO are required",
  );
}
if (!(phase in phaseSpecs)) {
  throw new Error(
    `Unknown NS_SILICONSHEEP_UI_TEST_PHASE: ${phase}. ` +
      `Expected one of: ${Object.keys(phaseSpecs).sort().join(", ")}`,
  );
}
if (phase === "return" && !shared) {
  throw new Error("NS_SILICONSHEEP_UI_TEST_SHARED is required for the return phase");
}

const application = path.resolve(binary);
const isolatedLibrary = path.resolve(library);
const phaseSpec = phaseSpecs[phase];
// #3683/#3698: Python runners and the shell launchers claim a per-run port and export
// TAURI_WEBDRIVER_PORT (sse2e/ports.py); bare wdio invocations fall back to the 4445 default.
const driverPort = webdriverPort(process.env);
// #3712: the app's WebKit store goes to a per-run home beside the isolated library, never the
// real app's ~/Library/WebKit/com.allaboutken.sheepstation (see app-data.ts).
const appHome = uiTestAppHome(process.env, isolatedLibrary);

export const config: Options.Testrunner = {
  runner: "local",
  // A WDIO worker launches the packaged app before Mocha can discover that a
  // spec's tests are phase-skipped. Route the phase here so an unrelated spec
  // cannot create a second app/embedded-driver session against this fixture.
  specs: [phaseSpec],
  maxInstances: 1,
  services: [["@wdio/tauri-service", {
    appBinaryPath: application,
    appArgs: ["--ui-acceptance", "--library", isolatedLibrary],
    driverProvider: "embedded",
    embeddedPort: driverPort,
    env: uiTestAppEnv(appHome),
    captureBackendLogs: true,
    captureFrontendLogs: true,
  }]],
  capabilities: [{
    browserName: "tauri",
    "tauri:options": { application },
  }],
  // #3683: config onPrepare runs before the service's, i.e. before the app is spawned. A port
  // that already answers /status belongs to another app; only SevereServiceError stops WDIO
  // (any other hook error is logged and ignored), so refuse with that.
  onPrepare: async () => {
    await refuseForeignDriver(driverPort, SevereServiceError);
    // Before the service spawns the app: the app home must exist for Foundation to use it.
    // Mark it as ours only if this run created it: cleanup deletes nothing without the marker.
    if (!fs.existsSync(appHome)) {
      fs.mkdirSync(appHome, { recursive: true });
      fs.writeFileSync(path.join(appHome, UI_TEST_APP_HOME_MARKER), `created by wdio.conf.ts pid=${process.pid}\n`);
    }
    console.log(`[ui-test] app home (CFFIXED_USER_HOME): ${appHome}`);
  },
  logLevel: "warn",
  framework: "mocha",
  reporters: ["spec"],
  waitforTimeout: 10_000,
  connectionRetryTimeout: 90_000,
  connectionRetryCount: 1,
  // The interaction phase waits for the guest's authentic ~190s Finder READY.
  // The routing phase qualifies two boots sequentially, leaving the first VM
  // running while the second starts, so it gets a wider wall-clock envelope;
  // the performance phase compares two full boots plus bounded CPU windows;
  // the lifecycle phase requires an initial READY, authentic same-PID Restart,
  // an independent READY, and authentic shutdown. The optical phase requires
  // READY plus a guest-owned mount/use/eject and authentic shutdown. Exchange
  // establishes READY, drives a live guest populated-slave transfer, and then
  // completes authentic shutdown. These need
  // the same envelope without weakening any individual wait;
  // individual transport waits remain independently bounded.
  // Keep ordinary UI phases at 60s so a broken transport still fails quickly.
  mochaOpts: {
    ui: "bdd",
    // #3698: verify the connected WebDriver session's app owns isolatedLibrary BEFORE any spec
    // suite/before/it executes. Must run via Mocha's rootHooks plugin (`mochaOpts.require`) rather
    // than WDIO's `config.before`: WDIO v9's executeHooksWithArgs swallows errors thrown in
    // `config.before` and proceeds to run specs, whereas Mocha's root `beforeAll` runs after
    // `@wdio/tauri-service`'s `before()` setup, skips all suites on error, and exits nonzero.
    require: [IDENTITY_HOOK_MODULE_PATH],
    timeout: phase === "console-routing"
      // Routing additionally proves per-VM window scoping (#793) on the same
      // already-booted pair: independent origins plus two Console recreations
      // after both guests have qualified. Every wait inside stays
      // independently bounded; only the envelope grows.
      ? 900_000
      // admission-wait (#2979) starts the Mac four times, one of them a deliberate 60 s
      // admission timeout; each wait inside it stays independently bounded. shutdown-stall
      // (#3013) boots once and waits past the 60 s stall bound before Force Stop.
      // console-settings also waits up to 420 s for a fresh Finder boot before checking RX.
      : phase === "media-lifecycle"
        ? 900_000
      : ["console-settings", "console-performance", "console-lifecycle", "console-optical", "console-exchange", "admission-wait", "install-completion", "shutdown-stall"].includes(phase)
        ? 540_000
        // The tour opens every Mac Settings section plus the wizard and Help in
        // one pass. It boots no guest, so it stays well inside the interaction
        // envelope, but it navigates far more than an ordinary UI phase.
        //
        // `return` runs the SAME test body as console-close, and does the most of any phase in
        // it: boot to a settled Finder, the fullscreen round trip, then close and recreate. It
        // was added to that test's phase list without being added here, so it inherited the 60s
        // "ordinary UI phase" default and died on the mocha envelope with no assertion to point
        // at. A 9.2.2 boot alone reaches READY at ~50s, so 60s could never have held.
        // `dialogs` boots no guest, but it does real HFS work in one test: a hand-over
        // exports the volume to a host folder and the put-back writes it back through
        // hfsutils and install-hfs-tree.py. That is minutes on a slow disk, and at the
        // 60s "ordinary UI phase" default it would die on the mocha envelope with no
        // assertion to point at. Every wait inside it stays independently bounded.
        : ["ati-resize", "standard-resize", "console-interaction", "console-close", "return", "tour", "launch-recovery", "host-3d-policy", "dialogs"].includes(phase)
          ? 240_000 : 60_000,
  },
};
