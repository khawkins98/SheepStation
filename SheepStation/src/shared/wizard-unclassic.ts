/** A missing kit is normal in builds without the Linux runtime. A damaged
 * kit still gets an explanation and must never block creating a plain Mac. */
export type Kit = "absent" | "ready" | "unavailable";
interface Setup {
  machineTarget: string;
  targetDiskMode: string;
  osTarget: string;
  romOverride: boolean;
  kit: Kit;
  installUnclassic: boolean;
}

export function offersUnclassic(state: Setup): boolean {
  return state.kit !== "absent" && state.machineTarget === "newworld"
    && state.targetDiskMode === "create" && state.osTarget === "macos922" && !state.romOverride;
}

export function wantsUnclassic(state: Setup): boolean {
  return offersUnclassic(state) && state.kit === "ready" && state.installUnclassic;
}

export function unclassicStep(state: Setup): string {
  const introduction = `<h2 id="wizard-step-title" tabindex="-1">UnClassic</h2>
    <p>Apple’s Classic let you run Mac OS 9 apps in Mac OS X. UnClassic flips that idea around. Run Linux apps like Firefox and Geany in Mac OS 9 windows.</p>
    <details class="assistant-unclassic-guide">
      <summary>Learn more about UnClassic</summary>
      <p>SheepStation runs your Linux apps inside a managed Debian 13 virtual machine. Launch apps anytime from the UnClassic volume in Finder or from shortcuts copied onto your Mac startup disk.</p>
      <p><strong>Keeping your files</strong> — Linux apps keep their own files in Linux Home inside the runtime. To open a Mac file in a Linux app, drag it onto that app’s shortcut in Finder (copied into the Linux inbox, up to 16 MiB); Mac HFS volumes are not mounted inside Linux. UnClassic starts lazily when you open a Linux app and stops automatically when idle.</p>
      <p>Use Software Center to add Flatpak apps from Flathub or remove shortcuts. Turning off UnClassic keeps your installed Linux runtime and Mac documents.</p>
    </details>`;
  if (state.kit !== "ready") {
    return `${introduction}
      <label class="assistant-unclassic"><input type="checkbox" disabled>Install UnClassic on this Mac</label>
      <p class="setup-callout" role="status">SheepStation couldn’t verify the UnClassic Linux Runtime. Continue to create this Mac without Linux apps, or install/repair the runtime in SheepStation Settings.</p>`;
  }
  return `${introduction}
    <label class="assistant-unclassic">
      <input type="checkbox" id="wizard-unclassic" aria-describedby="unclassic-install-note"
        ${wantsUnclassic(state) ? "checked" : ""}>
      <span><strong>Install UnClassic on this Mac</strong><br>
        Starts Debian 13 on demand when you launch a Linux app — zero extra boot delay for Mac OS 9.</span>
    </label>
    <div id="unclassic-install-note">
      <h3 class="assistant-question">Open apps from Finder</h3>
      <p>After Mac OS setup, start this Mac and open <strong>Software Center</strong> on your <strong>UnClassic</strong> disk. Select Firefox or Geany and press Return.</p>
      <h3 class="assistant-question">Isolated by default</h3>
      <p>Sharing starts off: Mac HFS volumes are not shared into Linux. Drag a file onto a Linux app shortcut in Finder when you want to send a copy in (up to 16 MiB).</p>
      <p class="ss-text-muted">Clear the checkbox to skip. You can turn UnClassic on or off later in Mac Settings → UnClassic (requires at least 128 MB of Mac Memory).</p>
    </div>`;
}
