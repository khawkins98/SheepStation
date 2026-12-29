import { $, browser } from "@wdio/globals";

// Fresh-element helpers for the packaged WebView specs (#2559).
//
// WHY: SheepStation's render() replaces #app (and the Console's shell) wholesale on every state
// change, so an element WebDriver found a moment ago can be detached by the time the next command
// reaches it. The embedded macOS driver (tauri-plugin-wdio-webdriver 1.2.0) then fails the command
// with WKWebView's generic "A JavaScript exception occurred" instead of the W3C
// "stale element reference": its click/text/attribute scripts do `throw new Error('stale element
// reference')`, but evaluateJavaScript's error only carries localizedDescription, so neither the
// driver's own stale mapping nor WebdriverIO's automatic re-fetch ever fires. A stale handle
// therefore stays stale, and the spec fails on a render race rather than on product behaviour.
// That cost golden runs in #2525, #2540, #2545 and #2559, each fixed one site at a time.
//
// What these helpers do: re-query the selector on every try (inside one bounded waitUntil) and
// treat the stale / not-found class as "not yet". Anything else is rethrown at once, so a real
// error is never turned into a timeout.
//
// What they do NOT establish: that the element is the one the caller meant if the page moved on
// (they re-resolve the SAME selector, so a selector that matches a different screen's element will
// be acted on), or anything about visibility, enablement or which wizard step is showing. Callers
// that need those still wait for them explicitly.
//
// Convention (grep-able): specs never call WDIO `.click()` directly; they call freshClick().
// `test/check-webview-specs.py` enforces that for smoke, confirms and tour. DOM-side clicks
// inside browser.execute() are not WebDriver commands and are outside this rule.

/** The subset of a WDIO element these helpers use. */
export interface FreshElement {
  isExisting(): Promise<boolean>;
  click(): Promise<unknown>;
  getText(): Promise<string>;
  getAttribute(name: string): Promise<string | null>;
  isEnabled(): Promise<boolean>;
  isSelected(): Promise<boolean>;
  isDisplayed(): Promise<boolean>;
  getValue(): Promise<string>;
  setValue(value: string): Promise<unknown>;
}

export interface FreshDeps {
  query(selector: string): Promise<FreshElement>;
  poll(condition: () => Promise<boolean>,
       options: { timeout: number; interval: number; timeoutMsg: string }): Promise<unknown>;
}

export interface FreshOptions {
  /** Human name for the timeout message, e.g. "Library Start button". Defaults to the selector. */
  what?: string;
  /** Overall bound in ms. Default 10 s, the runner's waitforTimeout a plain `$().click()` used. */
  timeout?: number;
  /** Replaces the generated timeout message; the last stale error is still appended. */
  timeoutMsg?: string;
  deps?: FreshDeps;
}

const wdioDeps: FreshDeps = {
  query: async (selector) => (await $(selector)) as unknown as FreshElement,
  poll: (condition, options) => browser.waitUntil(condition, options),
};

const message = (err: unknown) => (err instanceof Error ? err.message : String(err));

// The element was replaced or is not there yet. Covers the embedded driver's masked
// JavaScript exception on an element command, the W3C stale-element error, and WDIO's
// not-found errors.
const STALE_OR_ABSENT = [
  /A JavaScript exception occurred when running "element\/[^"]+"/,
  /stale element reference/i,
  /no such element/i,
  /wasn't found/,
];

/** True for errors that mean "the element was replaced or is missing", for idempotent reads. */
export function isStaleOrAbsent(err: unknown): boolean {
  const text = message(err);
  return STALE_OR_ABSENT.some((pattern) => pattern.test(text));
}

/**
 * True only for click errors raised BEFORE the click was dispatched, so a retry cannot act twice.
 *
 * Basis: the driver's click script (tauri-plugin-wdio-webdriver 1.2.0, executor.rs
 * `click_element`) throws only from its `!el || !el.isConnected` check, which runs before
 * `el.click()`; `el.click()` itself does not rethrow listener exceptions. So a JavaScript
 * exception from `element/<id>/click` means nothing was clicked. Script timeouts, closed
 * channels, and any other error may have come after dispatch and are NOT retried.
 */
export function isPreDispatchClickError(err: unknown): boolean {
  const text = message(err);
  return /A JavaScript exception occurred when running "element\/[^"/]+\/click"/.test(text) ||
    /stale element reference/i.test(text) ||
    /no such element/i.test(text) ||
    /wasn't found/.test(text);
}

// Returned by an attempt that ran cleanly but whose condition does not hold yet.
const NOT_YET = Symbol("not yet");

// Run `attempt` against a freshly queried element until it succeeds. `retryable` decides which
// errors mean "not yet"; any other error ends the wait and is rethrown unchanged.
async function withFresh<T>(selector: string, verb: string, options: FreshOptions,
                            retryable: (err: unknown) => boolean,
                            attempt: (el: FreshElement) => Promise<T | typeof NOT_YET>): Promise<T> {
  const deps = options.deps ?? wdioDeps;
  const timeout = options.timeout ?? 10_000;
  const what = options.what ?? selector;
  const failure = () => `${options.timeoutMsg ?? `${what} (${selector}): could not ${verb} within ${timeout} ms`}` +
    `; last error: ${last}`;
  let done = false;
  let value: T | undefined;
  let fatal: unknown;
  let last = "element not found yet";
  try {
    await deps.poll(async () => {
      try {
        const el = await deps.query(selector);
        if (!(await el.isExisting())) return false;
        const result = await attempt(el);
        if (result === NOT_YET) {
          last = "condition not met yet";
          return false;
        }
        value = result;
        done = true;
        return true;
      } catch (err) {
        if (!retryable(err)) {
          fatal = err;
          return true; // stop polling; rethrown below
        }
        last = message(err);
        return false;
      }
    }, {
      timeout,
      interval: 100,
      timeoutMsg: failure(),
    });
  } catch {
    if (fatal !== undefined) throw fatal;
    // timeoutMsg is built before the first try, so name the latest error here instead.
    throw new Error(failure());
  }
  if (fatal !== undefined) throw fatal;
  if (!done) throw new Error(`${what} (${selector}): ${verb} did not complete`);
  return value as T;
}

/**
 * Click the element currently matching `selector`. Retries only when the click provably never
 * dispatched (see isPreDispatchClickError); it never re-sends a click that may have landed, so a
 * state-changing click cannot double-act. It does not wait for the element to be enabled or
 * displayed, exactly like the plain `$(selector).click()` it replaces.
 */
export async function freshClick(selector: string, options: FreshOptions = {}): Promise<void> {
  await withFresh(selector, "click", options, isPreDispatchClickError, async (el) => {
    await el.click();
  });
}

/** Read the text of the element currently matching `selector`, retrying stale reads. */
export function freshText(selector: string, options: FreshOptions = {}): Promise<string> {
  return withFresh(selector, "read text", options, isStaleOrAbsent, (el) => el.getText());
}

/** Read attribute `name` of the element currently matching `selector`, retrying stale reads. */
export function freshAttr(selector: string, name: string, options: FreshOptions = {}): Promise<string | null> {
  return withFresh(selector, `read ${name}`, options, isStaleOrAbsent, (el) => el.getAttribute(name));
}

/** Read the form value of the element currently matching `selector`, retrying stale reads. */
export function freshValue(selector: string, options: FreshOptions = {}): Promise<string> {
  return withFresh(selector, "read value", options, isStaleOrAbsent, (el) => el.getValue());
}

/** Read whether the element currently matching `selector` is enabled, retrying stale reads. */
export function freshEnabled(selector: string, options: FreshOptions = {}): Promise<boolean> {
  return withFresh(selector, "read enabled", options, isStaleOrAbsent, (el) => el.isEnabled());
}

/** Read whether the element currently matching `selector` is selected, retrying stale reads. */
export function freshSelected(selector: string, options: FreshOptions = {}): Promise<boolean> {
  return withFresh(selector, "read selected", options, isStaleOrAbsent, (el) => el.isSelected());
}

/**
 * Set the value of the element currently matching `selector`. WDIO's setValue clears the field
 * before typing, so a retry after a stale error leaves the same final value; retries are still
 * limited to the stale / not-found class.
 */
export async function freshSetValue(selector: string, value: string, options: FreshOptions = {}): Promise<void> {
  await withFresh(selector, "set value", options, isStaleOrAbsent, async (el) => {
    await el.setValue(value);
  });
}

/**
 * Wait until the element currently matching `selector` is displayed, re-querying on every poll.
 * Use instead of `$(selector).waitForDisplayed()` after a re-render boundary: WDIO resolves that
 * handle once, and a detached node reads "not displayed" (no error) until the timeout. A stale
 * error counts as "not yet"; other errors are rethrown.
 */
export async function waitForFreshDisplayed(selector: string, options: FreshOptions = {}): Promise<void> {
  await withFresh(selector, "see it displayed", options, isStaleOrAbsent,
    async (el) => ((await el.isDisplayed()) ? true : NOT_YET));
}

/**
 * Wait until the element currently matching `selector` is enabled, re-querying on every poll.
 * Moved here from smoke.spec.ts (#2525): the wizard repaints after a target or media selection
 * and replaces its buttons, so a handle taken right after the click goes stale and every
 * `enabled` read throws until the timeout. This only waits for enablement; it does not establish
 * which wizard step is showing. Default bound 20 s, as before.
 */
export async function waitForFreshEnabled(selector: string, options: FreshOptions = {}): Promise<void> {
  await withFresh(selector, "see it enabled", { timeout: 20_000, ...options }, isStaleOrAbsent,
    async (el) => ((await el.isEnabled()) ? true : NOT_YET));
}

/**
 * Wait until the element currently matching `selector` is disabled, re-querying on every poll.
 * Mirrors waitForFreshEnabled so negated enablement assertions do not hold a detached handle
 * across wholesale #app re-renders. Default bound 20 s.
 */
export async function waitForFreshDisabled(selector: string, options: FreshOptions = {}): Promise<void> {
  await withFresh(selector, "see it disabled", { timeout: 20_000, ...options }, isStaleOrAbsent,
    async (el) => (!(await el.isEnabled()) ? true : NOT_YET));
}
