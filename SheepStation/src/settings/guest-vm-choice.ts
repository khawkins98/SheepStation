/**
 * The per-Mac Virtual Memory setting for Mac OS 9.2.2 Macs (#2503, #3451).
 *
 * Owned by the Mac's manifest entry (`guest_virtual_memory` in the library's vms.json), so it
 * is copied by Duplicate and every window reads one answer. It has three meanings (#3451):
 *
 * - absent (or null): **Follow Mac OS**, the default. The launch writes no Virtual Memory
 *   variable, so the emulator's own scoped default applies: guest-controlled on exact v02.28
 *   NewWorld + Coherent Memory at 128, 256 or 512 MB, and hybrid (a request is declined)
 *   everywhere else, including 64 MB and New Classic. Where it is
 *   guest-controlled, Mac OS's own Memory control panel decides.
 * - `true`: **On**. The launch writes `NS_M18_GUEST_VM_OFF=0` (guest-controlled, explicit).
 * - `false`: **Off**. The launch writes `NS_M18_GUEST_VM_OFF=1` (hybrid, explicit opt-out): a
 *   System Folder asking for Virtual Memory is declined and Mac OS starts as if it were off.
 *   Any value other than `0` already meant "off" to the emulator before #3451, so `1` is safe
 *   with emulator builds from before and after the default changed.
 *
 * apply_guest_vm_env in src-tauri/src/main.rs is the launch half; the NewWorld command forwards
 * the variable with `--setenv` and SheepShaver reads it. Until #2210 the launch also wrote
 * `NS_M18_VECTOR_LANE=0`; that lane is deleted, so only the legacy store below knows the key.
 *
 * Migration of existing manifests (#3451). Before #3451 SheepStation stored Off as ABSENCE and
 * never wrote `false` (vm.rs set_guest_virtual_memory wrote `allowed.then_some(true)` from #2510
 * on), so an absent field cannot tell "never set" from "the user picked Off". Both now read as
 * Follow Mac OS: the maintainer's 2026-11-28 decision makes honouring the guest the default, and
 * a Mac whose own Memory control panel has Virtual Memory off still starts with it off. `true`
 * stays On. A `false` can only come from this build or a hand edit, so it is a deliberate Off
 * and stays Off. No manifest is rewritten.
 *
 * Before #2503 the setting lived in the webview's per-Mac launch-variable store (localStorage),
 * which a duplicated Mac did not inherit. planLegacyGuestVmMigration() moves it once.
 */
import { escapeHtml } from "../shared/escape.ts";
import type { VmProfile } from "../shared/ipc-types.ts";
import { guestVmRamUnavailableReason } from "./ram-choice.ts";
import { currentSystemArchitecture } from "./system-architecture.ts";

/**
 * The keys of the OLD webview-stored pair. Deliberately unchanged by #2210: they describe data
 * already sitting in users' stores, which withoutGuestVmPair() scrubs and
 * planLegacyGuestVmMigration() reads. The launch no longer writes NS_M18_VECTOR_LANE.
 */
export const GUEST_VM_ENV_KEYS = ["NS_M18_GUEST_VM_OFF", "NS_M18_VECTOR_LANE"] as const;

/** The three stored meanings, as the Settings select and `update_vm_setting` name them. */
export type GuestVmChoice = "auto" | "on" | "off";

/** Read a manifest entry. Only an explicit boolean is a choice; anything else follows Mac OS. */
export function guestVmChoice(vm: { guest_virtual_memory?: boolean | null }): GuestVmChoice {
  if (vm.guest_virtual_memory === true) return "on";
  if (vm.guest_virtual_memory === false) return "off";
  return "auto";
}

/**
 * Whether a manifest entry has Virtual Memory explicitly On. Follow Mac OS is NOT On here, on
 * purpose: the 64 MB and New Classic restrictions key on an explicit On only, because the
 * emulator resolves Follow Mac OS to hybrid (Virtual Memory declined) at 64 MB and under New
 * Classic, so Follow cannot start Virtual Memory where those restrictions apply. This predicate
 * does not say whether Virtual Memory will actually run; only the run's receipt does.
 */
export function guestVmOn(vm: { guest_virtual_memory?: boolean | null }): boolean {
  return guestVmChoice(vm) === "on";
}

/**
 * Decide what to store when the user picks a value. There is no warning or confirmation any more
 * (#3451: Virtual Memory is a supported Mac OS 9.2.2 feature). Returns the value to send to
 * `update_vm_setting`, or null when nothing changes or the value is not one of the three.
 */
export function resolveGuestVmChange(current: GuestVmChoice, requested: string): GuestVmChoice | null {
  if (requested !== "auto" && requested !== "on" && requested !== "off") return null;
  return requested === current ? null : requested;
}

/** The sentence every Virtual Memory help paragraph starts with. Exported so tests pin it. */
export const GUEST_VM_HELP_BASE =
  "Virtual Memory is a supported Mac OS 9.2.2 feature. Follow Mac OS (the default) uses the setting in this Mac's own Memory control panel, and On does the same even outside the default setup. Off starts Mac OS without Virtual Memory even if its Memory control panel asks for it. Virtual Memory uses some extra host CPU (about 11% more host instructions, measured).";

/**
 * Plain-language help under the Virtual Memory select: the base sentence, then at most one note
 * about why this Mac cannot follow Mac OS into Virtual Memory. The notes mirror the emulator's
 * default scope (#3451) so the copy never promises Virtual Memory where Follow resolves to off.
 */
export function guestVmHelp(vm: VmProfile): string {
  const architecture = currentSystemArchitecture(vm);
  const unavailable = guestVmRamUnavailableReason(vm);
  let note = "";
  if (vm.ram_mb === 64) {
    note = "It is not available at 64 MB, so Mac OS starts without it. Choose 128, 256, 512 or 768 MB to use it.";
  } else if (architecture === "newclassic") {
    note = "New Classic does not support Mac OS virtual memory, so it stays off.";
  } else if (unavailable) {
    note = `On is not available for this Mac: ${unavailable}`;
  } else if (vm.rom_override || (vm.media_rom?.family && vm.media_rom.family !== "v02.28")) {
    note = "Follow Mac OS turns it on only with Mac OS 9.2.2's own ROM. With this Mac's ROM, Mac OS starts without it unless you choose On.";
  }
  return note ? `${GUEST_VM_HELP_BASE} ${note}` : GUEST_VM_HELP_BASE;
}

/** The Virtual Memory select's options, disabling On where the RAM or New Classic policy forbids it. */
export function renderGuestVmOptions(vm: VmProfile): string {
  const choice = guestVmChoice(vm);
  const onDisabled = guestVmRamUnavailableReason(vm) ? "disabled" : "";
  return [
    `<option value="auto" ${choice === "auto" ? "selected" : ""}>Follow Mac OS (default)</option>`,
    `<option value="on" ${choice === "on" ? "selected" : ""} ${onDisabled}>On</option>`,
    `<option value="off" ${choice === "off" ? "selected" : ""}>Off</option>`,
  ].join("\n");
}

/** The help paragraph, with the id the select's aria-describedby names. */
export function renderGuestVmHelp(vm: VmProfile): string {
  return `<p class="ss-text-muted" id="guest-vm-help">${escapeHtml(guestVmHelp(vm))}</p>`;
}

/** Remove the Virtual Memory pair from a launch-variable map, keeping everything else. */
export function withoutGuestVmPair(env: Readonly<Record<string, unknown>>): Record<string, unknown> {
  const next = { ...env };
  for (const key of GUEST_VM_ENV_KEYS) delete next[key];
  return next;
}

export type LegacyGuestVmMigration = "none" | "clear" | "set-on-then-clear";

/**
 * One-time move of the old webview-stored pair into the manifest. Idempotent by construction:
 * the store is cleared only after the manifest holds the answer, and a store without the pair
 * plans "none", so a second run (or a second window running it concurrently) does nothing.
 *
 * - No pair stored: "none".
 * - The complete pair ("0"/"0") on a New World Mac whose manifest is still Follow Mac OS
 *   (absent): "set-on-then-clear". The manifest had never held this setting when the pair was
 *   stored, so absence there means "never set", and the stored On is the user's latest choice.
 * - Otherwise ("clear"): the manifest already holds an explicit choice (On, or a deliberate Off
 *   from #3451 on, which the old pair must not override), or the pair is half-set (which never
 *   meant On -- the launch needed both keys), or the Mac is Old World (the pair has no effect).
 *   Drop the stale keys so they cannot be read again.
 *
 * After migration the manifest is authoritative: the launcher scrubs any pair that still
 * arrives from the old store, and getDebugEnvVars() no longer returns it.
 */
export function planLegacyGuestVmMigration(
  stored: Readonly<Record<string, unknown>> | null,
  vm: { machine_target: string; guest_virtual_memory?: boolean | null },
): LegacyGuestVmMigration {
  if (!stored || !GUEST_VM_ENV_KEYS.some((key) => key in stored)) return "none";
  const completePair = stored.NS_M18_GUEST_VM_OFF === "0" && stored.NS_M18_VECTOR_LANE === "0";
  if (completePair && vm.machine_target === "newworld" && guestVmChoice(vm) === "auto") return "set-on-then-clear";
  return "clear";
}
