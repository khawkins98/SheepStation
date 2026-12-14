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
    <p>Apple’s Classic let you run Mac OS 9 apps in Mac OS X. UnClassic flips that idea around. Run Linux apps like Firefox and AbiWord in Mac OS 9 windows.</p>
    <details class="assistant-unclassic-guide">
      <summary>Learn more about UnClassic</summary>
      <p>SheepStation runs your Linux apps together in one offline virtual machine. Open them from Finder. In Mousepad, use Command-O to open a file and Command-S to save.</p>
      <p><strong>Keeping your files</strong> — Before quitting an app, save to the shared Mac startup disk. Linux Home resets when you quit the app. Gallery resets when you restart the Mac.</p>
      <p>Use Software Center to add or remove apps. Turning off UnClassic keeps your installed apps and Mac documents.</p>
    </details>`;
  if (state.kit !== "ready") {
    return `${introduction}
      <label class="assistant-unclassic"><input type="checkbox" disabled>Install UnClassic on this Mac</label>
      <p class="setup-callout" role="status">SheepStation couldn’t verify the offline kit or find the required tools. Continue to create this Mac without Linux apps, or cancel and check your installation files.</p>`;
  }
  return `${introduction}
    <label class="assistant-unclassic">
      <input type="checkbox" id="wizard-unclassic" aria-describedby="unclassic-install-note"
        ${wantsUnclassic(state) ? "checked" : ""}>
      <span><strong>Install UnClassic on this Mac</strong><br>
        Linux uses 4 GiB of memory and runs offline. Startup may take an extra minute.</span>
    </label>
    <div id="unclassic-install-note">
      <h3 class="assistant-question">Open apps from Finder</h3>
      <p>After Mac OS setup, start this Mac again and open <strong>Gallery → Linux Applications → Software Center</strong>.</p>
      <h3 class="assistant-question">Choose what to share</h3>
      <p>Sharing starts off. If you share a Mac volume, all Linux apps can read and change the entire volume for that session.</p>
      <p class="ss-text-muted">Clear the checkbox to skip installation. You can turn UnClassic off later in Mac Settings → General.</p>
    </div>`;
}
