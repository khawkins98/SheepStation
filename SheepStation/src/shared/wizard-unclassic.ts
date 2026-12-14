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
  if (state.kit !== "ready") {
    return `<h2 id="wizard-step-title" tabindex="-1">Unclassic</h2>
      <p>Unclassic lets you run Linux apps in Mac OS 9 windows.</p>
      <label class="assistant-unclassic"><input type="checkbox" disabled>Install Unclassic on this Mac</label>
      <p class="setup-callout" role="status">SheepStation couldn’t verify the offline kit or find the required tools. Continue to create this Mac without Linux apps, or cancel and check your installation files.</p>`;
  }
  return `<h2 id="wizard-step-title" tabindex="-1">Unclassic</h2>
    <p>Run Linux apps in Mac OS 9 windows. Open Firefox, edit a document in AbiWord or use Terminal alongside your Mac applications.</p>
    <label class="assistant-unclassic">
      <input type="checkbox" id="wizard-unclassic" aria-describedby="unclassic-install-note"
        ${wantsUnclassic(state) ? "checked" : ""}>
      <span><strong>Install Unclassic on this Mac</strong><br>
        Linux runs offline with 4 GiB of memory. Starting this Mac may take an extra minute.</span>
    </label>
    <div id="unclassic-install-note">
      <h3 class="assistant-question">Open apps from Finder</h3>
      <p>Once Mac OS setup is complete, start this Mac again. In Finder, open <strong>Gallery → Linux Applications → Software Center</strong>.</p>
      <h3 class="assistant-question">Choose what to share</h3>
      <p>Sharing starts off. If you share a Mac volume, all Linux apps can read and change the entire volume for that session.</p>
      <p class="ss-text-muted">Keep the offline kit in place. To skip installation, clear the checkbox. To turn Unclassic off later, use Mac Settings → General.</p>
    </div>`;
}
