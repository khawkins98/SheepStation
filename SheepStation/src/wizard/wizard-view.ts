import { wantsOs93, os93Installer, os93Steps, os93SetupConflict } from "../shared/os93-setup.ts";
import { renderDisclosure } from "../shared/disclosure.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { renderOsIcon } from "../shared/os-icons.ts";
import { displayResolution, fileName, formatGiB } from "../shared/format.ts";
import { NEW_MAC_DEFAULT_GRAPHICS_ADAPTER, wizardDisplaySummary, wizardTargetSummary } from "../shared/graphics-start-choice.ts";
import { INITIALIZE_REVIEW_LINE, freshDiskReviewStatus } from "../shared/initialize-notice.ts";
import { INSTALLER_MEDIA_GUIDE_URL, describeMediaRefusal } from "../shared/media-refusal.ts";
import { NATIVE_NVRAM_LABEL, NATIVE_NVRAM_NOTE, nativeNvramUnavailableReason } from "../shared/native-nvram-choice.ts";
import { nativeSystemTarget } from "../shared/native-system-target.ts";
import { renderDropZone } from "../shared/drop-zone.ts";
import { bootMediaPrompt } from "../shared/boot-media-prompt.ts";
import { normalizeSystemDiskGiB, systemDiskSizeNote, systemDiskSizeOptions } from "../shared/system-disk-size.ts";
import { bindWizardSystemTarget, oldWorldTargetLabel } from "../shared/wizard-system-target.ts";
import { offersUnclassic, unclassicStep, wantsUnclassic } from "../shared/wizard-unclassic.ts";
import { EXPERIENCE_STEP, renderWizardNav, setupStepMove, setupStepOrder } from "../shared/wizard-chrome.ts";
import { workspaceIcon } from "../shared/workspace-icons.ts";
import { store } from "../state/app-store.ts";

export function renderBootMediaStatus(): string {
  const wizardState = store.wizardState;
  const creating = wizardState.targetDiskMode === "create";
  if (!wizardState.mediaDetail) return bootMediaPrompt(creating);
  if (wizardState.mediaReady === false) {
    const refusal = describeMediaRefusal(
      wizardState.mediaDetail,
      wizardState.targetDiskMode === "existing" ? "import" : "installer",
    );
    return `<strong>${escapeHtml(refusal.headline)}</strong>
      <p class="media-refusal__guidance">${escapeHtml(refusal.guidance)}${refusal.linkGuide
        ? ` <a href="${INSTALLER_MEDIA_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Which installer works?</a>`
        : ""}</p>
      <pre class="media-refusal__detail">${escapeHtml(refusal.mechanism)}</pre>`;
  }
  if (wizardState.mediaReady === true && creating) {
    return `<strong>✓ Mac OS 9.2.2 installer recognised.</strong>
      <span class="media-status__detail">${escapeHtml(wizardState.mediaDetail)}</span>`;
  }
  return `${wizardState.mediaReady === true ? "✓ " : ""}${escapeHtml(wizardState.mediaDetail)}`;
}

export function renderWizardStep(): string {
  const wizardState = store.wizardState;
  const wizardStep = store.wizardStep;
  const wizardBusy = store.wizardBusy;
  const wizardError = store.wizardError;
  const oldWorldPath = wizardState.machineTarget === "oldworld";
  const existing = oldWorldPath ? wizardState.diskMode === "existing" : wizardState.targetDiskMode === "existing";
  const setup93 = wantsOs93(wizardState);
  const checkingFormat = setup93 && wizardState.preformatReady === null;
  const order = setupStepOrder(oldWorldPath, offersUnclassic(wizardState));
  const nav = (options: Parameters<typeof renderWizardNav>[0]) => renderWizardNav({
    ...options,
    progress: { current: order.indexOf(wizardStep) + 1, total: order.length },
  });

  let content = "";

  switch (wizardStep) {
    case 0:
      content = `<div class="wizard-section">
        <h2 id="wizard-step-title" tabindex="-1">How would you like to create your Mac?</h2>
        <div class="assistant-methods" role="radiogroup" aria-label="Setup method">
          <button class="assistant-method ${!existing ? "selected" : ""}" data-action="target-disk-mode" data-mode="create" role="radio" aria-checked="${!existing}">
            <strong>Install Mac OS on a new Mac</strong><span>Start with a blank hard disk and install Mac OS from a CD image.</span>
          </button>
          <button class="assistant-method ${existing ? "selected" : ""}" data-action="target-disk-mode" data-mode="existing" role="radio" aria-checked="${existing}">
            <strong>Use an existing Mac OS system disk</strong><span>Start with a hard-disk image that already has Mac OS installed.</span>
          </button>
        </div>
        ${nav({ back: false, primary: `<button class="btn btn-primary" data-action="wizard-next">Continue</button>` })}
      </div>`;
      break;

    case EXPERIENCE_STEP: {
      const os93Selected = wizardState.machineTarget === "newworld" && wizardState.machineCapability === "enhanced";
      const faithful922Selected = wizardState.machineTarget === "newworld" && wizardState.machineCapability === "faithful";
      const legacySelected = wizardState.machineTarget === "oldworld";
      content = `<div class="wizard-section">
        <h2 id="wizard-step-title" tabindex="-1">${existing ? "How would you like to use your disk?" : "What would you like to install?"}</h2>
        <div class="assistant-methods" role="radiogroup" aria-label="Mac experience">
          <button class="target-card assistant-method assistant-method--with-icon ${os93Selected ? "selected" : ""}" data-action="experience-tier" data-tier="os93" data-target="newworld" data-capability="enhanced" role="radio" aria-checked="${os93Selected}">
            ${renderOsIcon("os93", { className: "assistant-method__icon", size: 38 })}
            <div class="assistant-method__copy">
              <strong>${existing ? "Upgrade a copy to SheepStation OS 9.3" : "SheepStation OS 9.3 (Recommended)"}</strong>
              <span>${existing ? "Start from your universal Mac OS 9.2.2 CD and run the SheepStation 9.3 companion on a copy of your 9.2.2 disk. Your original stays unchanged." : "Install Mac OS 9.2.2 from your universal CD, then run the included SheepStation 9.3 companion before restarting."}</span>
            </div>
          </button>
          <button class="target-card assistant-method assistant-method--with-icon ${faithful922Selected ? "selected" : ""}" data-action="experience-tier" data-tier="faithful922" data-target="newworld" data-capability="faithful" role="radio" aria-checked="${faithful922Selected}">
            ${renderOsIcon("macos9", { className: "assistant-method__icon", size: 38 })}
            <div class="assistant-method__copy">
              <strong>${existing ? "Keep Mac OS 9.2.2 (Faithful)" : "Classic Mac OS 9.2.2 (Faithful)"}</strong>
              <span>${existing ? "Start directly from a verified copy of your 9.2.2 disk. No CD is needed." : "Install just Mac OS 9.2.2 from your universal CD image."}</span>
            </div>
          </button>
          <button class="target-card assistant-method assistant-method--with-icon ${legacySelected ? "selected" : ""}" data-action="experience-tier" data-tier="legacy" data-target="oldworld" data-capability="faithful" role="radio" aria-checked="${legacySelected}">
            ${renderOsIcon("macos8", { className: "assistant-method__icon", size: 38 })}
            <div class="assistant-method__copy">
              <strong>Older Mac OS versions (Legacy)</strong>
              <span>${existing ? "Use a System 7.5 to Mac OS 9.0.4 disk in place. Back it up first. You’ll also need a separate ROM file." : "Install System 7.5 to Mac OS 9.0.4 using your own ROM file and installation media."}</span>
            </div>
          </button>
        </div>
        ${wizardState.machineTarget === "newworld" ? `
        <p class="ss-text-muted">${wizardTargetSummary(os93Selected ? "SheepStation OS 9.3 (Mac OS 9.2.2 base) · Power Mac G4" : "Mac OS 9.2.2 · Power Mac G4", NEW_MAC_DEFAULT_GRAPHICS_ADAPTER)}</p>` : '<p>Older systems use an Old World Power Macintosh.</p>'}
        ${wizardState.machineTarget === "newworld" && wizardState.targetReady !== true ? `<div class="setup-callout ${wizardState.targetReady === false ? "error" : ""}" role="status">${wizardState.targetReady === false ? escapeHtml(wizardState.targetDetail) : "Checking that this computer is ready for Mac OS 9.2.2…"}</div>` : ""}
        ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${!wizardState.machineTarget || wizardState.targetReady !== true ? "disabled" : ""}>Continue</button>` })}
      </div>`;
      break;
    }

    case 1:
      content = `
        <div class="wizard-section">
          <h2 id="wizard-step-title" tabindex="-1">Macintosh ROM File</h2>
          <p>A ROM is a copy of the firmware from a Power Macintosh — the one piece SheepStation cannot supply, because it is Apple's software. It is normally a 4 MB file.</p>
          ${renderDropZone({ action: "pick-rom", icon: "📁", chooseLabel: wizardState.romPath ? "Choose Another…" : undefined, inner: `
            <div class="drop-text">
              ${wizardState.romPath
                ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.romPath))}</span>`
                : "Click to browse for your ROM file"
              }
            </div>
            ${wizardState.romStatus === "verified" ? `<div class="rom-badge verified">✓ ${escapeHtml(wizardState.romName)} — compatible</div>` : ""}
            ${wizardState.romStatus === "accepted" ? '<div class="rom-badge accepted">⚠ ROM file accepted (unverified)</div>' : ""}
            ${wizardState.romStatus === "error" ? '<div class="rom-badge error">⚠ File doesn\'t look like a Mac ROM (unexpected size). <button class="btn-link" data-action="force-accept-rom">Proceed anyway</button></div>' : ""}` })}
          ${renderDisclosure({ summary: `Where do I find a ROM file?`, body: `
            <p>A ROM is a copy of the firmware from a real Power Macintosh — the part SheepStation
               cannot supply for you, because it is Apple's software. You can read it from a Mac you
               own, or ask in one of these communities:</p>
            <ul>
              <li><a href="https://www.emaculation.com/doku.php/sheepshaver" target="_blank" rel="noopener noreferrer">E-Maculation setup guide</a></li>
              <li><a href="https://www.emaculation.com/forum/" target="_blank" rel="noopener noreferrer">E-Maculation forum</a></li>
              <li><a href="https://68kmla.org" target="_blank" rel="noopener noreferrer">68k Macintosh Liberation Army</a></li>
            </ul>
          ` })}
          ${!wizardState.romPath
            ? `<p class="wizard-hint" id="wizard-step1-hint">Choose a ROM file to continue.</p>`
            : ""}
          ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${!wizardState.romPath ? 'disabled aria-describedby="wizard-step1-hint"' : ""}>${wizardState.romStatus === "error" ? "Continue (proceed anyway)" : "Continue"}</button>` })}
        </div>
      `;
      break;

    case 2:
      content = `
        <div class="wizard-section">
          <h2 id="wizard-step-title" tabindex="-1">${wizardState.machineTarget === "newworld" ? (wizardState.targetDiskMode === "existing" ? "Choose an Existing System Disk" : "Choose Your Mac OS Installer") : "Choose a Disk Image"}</h2>
          ${wizardState.machineTarget === "newworld" ? `

            <p class="assistant-choice">${wizardState.targetDiskMode === "existing" ? "Import Existing System Disk" : "Fresh Install"} <button class="btn-link" data-action="wizard-goto" data-step="0">Change…</button></p>
            ${wizardState.targetDiskMode === "create" ? `
              <p>Choose ${setup93 ? "the universal Mac OS 9.2.2 CD image" : "a universal Mac OS 9.2.2 installer ISO"}. SheepStation reads its ROM automatically, keeps the ISO read-only and creates a separate system disk for the installation.</p>
              ${setup93 ? `<div class="setup-callout" data-os93-installer-note>After Mac OS Install, choose <strong>Quit</strong>. Open <strong>Install SheepStation OS 9.3</strong> on the included read-only companion.</div>` : ""}
              ${renderDropZone({ action: "pick-disk", icon: "💿", chooseLabel: wizardState.diskPath ? "Choose Another…" : undefined, inner: `<div class="drop-text">${wizardState.diskPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.diskPath))}</span>`
                  : "Choose a Mac OS 9.2.2 installer ISO"}</div>` })}
            ` : `
              <p>Choose a hard-disk image with Mac OS 9.2.2 already installed. SheepStation copies it into this Mac and leaves the original unchanged.</p>
              ${setup93 ? `<div class="setup-callout" data-os93-installer-note>The companion upgrades the copy. Start from the universal Mac OS 9.2.2 CD and skip Apple's installer.</div>` : ""}
              ${renderDropZone({ action: "pick-target-disk", icon: "💾", chooseLabel: wizardState.targetDiskPath ? "Choose Another…" : undefined, inner: `<div class="drop-text">${wizardState.targetDiskPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.targetDiskPath))}</span>`
                  : "Choose a Mac OS 9.2.2 hard-disk image"}</div>` })}
            `}
            ${wantsOs93(wizardState) && wizardState.targetDiskMode === "existing" ? `<div class="setup-callout"><strong>Also required: universal Mac OS 9.2.2 CD</strong><p>The CD supplies the running System Folder while the companion updates your imported copy.</p>${renderDropZone({ action: "pick-cd", icon: "💿", chooseLabel: wizardState.cdPath ? "Change CD…" : "Choose 9.2.2 CD…", inner: `<div class="drop-text">${escapeHtml(fileName(wizardState.cdPath) || "No CD selected")}<p>Choose or drop the universal 9.2.2 CD image (.iso, .cdr, .toast or .dmg).</p></div>` })}</div>` : ""}
            <div data-wizard-media-verdict class="setup-callout ${wizardState.mediaReady === true ? "success" : wizardState.mediaReady === false ? "error" : ""}" ${wizardState.mediaReady === false ? 'role="alert"' : 'role="status" aria-live="polite"'} ${wizardState.mediaReady === null && wizardState.diskPath ? 'aria-busy="true"' : ""}>
              ${renderBootMediaStatus()}
            </div>
            ${wizardState.mediaReady === true && wizardState.targetDiskMode === "create" ? `
            <div class="form-group install-target-picker">
              <span class="form-label">Installation target</span>
              <p class="ss-text-muted"><strong>New ${wizardState.systemDiskGiB} GiB standalone disk.</strong> SheepStation checks host free space before creating it. ${checkingFormat ? "Checking disk format…" : wizardState.preformatReady ? "It is prepared from your installer, so it is ready to install onto." : "Before installing, initialize it with Drive Setup (on the Mac OS 9.2.2 CD, in Utilities)."}</p>
              <label class="form-label" for="system-disk-size">Disk size</label>
              <select class="input-inline" id="system-disk-size" aria-describedby="system-disk-size-note${wizardState.systemDiskSizeError ? " system-disk-size-error" : ""}">
                ${systemDiskSizeOptions(store.nativeSystemDiskChoices, wizardState.systemDiskGiB)}
              </select>
              <p class="ss-text-muted" id="system-disk-size-note">${escapeHtml(systemDiskSizeNote(store.nativeSystemDiskChoices))}</p>
              ${wizardState.systemDiskSizeError ? `<p class="setup-callout error" id="system-disk-size-error" role="alert">${escapeHtml(wizardState.systemDiskSizeError)}</p>` : ""}
            </div>
            ` : ""}
            ${wizardState.mediaReady === true && wizardState.importPlan ? `
            <div class="form-group install-target-picker">
              <span class="form-label">Your disk</span>
              <p class="ss-text-muted"><strong>${escapeHtml(wizardState.importPlan.volume)}</strong> · ${formatGiB(wizardState.importPlan.logicalBytes)}</p>
              <p class="ss-text-muted">The copy can need up to ${formatGiB(wizardState.importPlan.worstCaseAdditionalBytes + wizardState.importPlan.safetyHeadroomBytes)}; this computer has ${formatGiB(wizardState.importPlan.availableBytes)} free.</p>
            </div>
            ` : ""}
            ${renderDisclosure({ open: wizardState.romOverride, summary: wizardState.romOverride ? "Advanced: using your own ROM" : "Advanced: use a different ROM (optional)", body: `
              <p>Mac OS 9.2.1 media is available as a less-tested option. Existing system disks must be writable ATA images with an Apple partition map.</p>
              <p>${wizardState.romOverride
                ? `Using ${escapeHtml(fileName(wizardState.romPath))}. <button class="btn-link" data-action="clear-rom-override">Use the boot media's ROM</button>`
                : "Use this only to override the ROM supplied by your boot media. The file must pass SheepStation's identity checks; other OS/ROM pairings are less tested, so your mileage may vary."}</p>
              <button class="btn btn-secondary btn-sm" data-action="pick-rom-override">Choose my own ROM file…</button>
            ` })}
            ${wizardState.targetDiskMode === "create" ? renderDisclosure({ className: "installer-help", attrs: "data-installer-help", open: wizardState.mediaReady === false, summary: `Don't have a Mac OS 9.2.2 installer?`, body: `
              <p>SheepStation needs the <strong>universal Mac OS 9.2.2 install CD</strong> as a disc image. Apple no
                 longer offers it, and SheepStation cannot include it. No separate ROM file is needed.</p>
              <ul>
                <li><strong>Own the CD?</strong> In Disk Utility, choose File → New Image → Image from the CD,
                   with Format set to "DVD/CD master", then choose the resulting <code>.cdr</code> file here.</li>
                <li><strong>Downloading a copy?</strong> Software-preservation archives often carry it as
                   "Mac OS 9.2.2 Universal" (extract any <code>.zip</code> or <code>.7z</code> download first).
                   The universal 9.2.2 CD is the gold standard; other admitted 9.2.2 discs (such as MacOS9Lives
                   Unsupported G4s) can also boot, while unrecognized or machine-specific builds with unsupported
                   ROMs are refused.</li>
                <li>You are responsible for having the right to use the software you supply.</li>
              </ul>
              <p><a href="${INSTALLER_MEDIA_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Installer guide: which image works and how to check it</a></p>
            ` }) : ""}
          ` : `
          <p class="assistant-choice">${existing ? "Existing System Disk" : "New Disk"} <button class="btn-link" data-action="wizard-goto" data-step="0">Change…</button></p>
          ${wizardState.diskMode === "create" ? `
            <div class="form-group">
              <span class="form-label" id="wizard-disk-size-label">Disk Size</span>
              <div class="size-picker" role="group" aria-labelledby="wizard-disk-size-label">
                ${[0.5, 1, 2, 4]
                  .map(
                    (s) => `
                  <button class="size-btn ${wizardState.diskSizeGb === s ? "active" : ""}"
                          data-action="disk-size" data-size="${s}">${s < 1 ? "500 MB" : s + " GB"}</button>
                `,
                  )
                  .join("")}
              </div>
            </div>
          ` : `
            ${renderDropZone({ action: "pick-disk", icon: "💾", chooseLabel: wizardState.diskPath ? "Choose Another…" : undefined, inner: `<div class="drop-text">
                ${wizardState.diskPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.diskPath))}</span>`
                  : "Click to browse for a disk image"
                }
              </div>` })}
            <p class="ss-text-muted file-safety">
              Mac OS writes directly to this disk image. Make a backup before you start.
            </p>
            ${!wizardState.diskPath
              ? `<p class="wizard-hint" id="wizard-needs-disk">Choose a disk image to continue.</p>`
              : ""}
          `}
          <div class="form-group">
            <span class="form-label">Mac OS Install CD ${wizardState.diskMode === "create"
              ? '<span class="required">(needed to install Mac OS)</span>'
              : '<span class="optional">(optional)</span>'}</span>
            ${renderDropZone({ action: "pick-cd", small: true, inner: `<div class="drop-text">
                ${wizardState.cdPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.cdPath))}</span>`
                  : "Click to attach a CD image (.iso, .toast, .cdr, .dmg)"
                }
              </div>` })}
            ${wizardState.diskMode === "create" && !wizardState.cdPath
              ? `<p class="wizard-hint" id="wizard-needs-install-media">A new disk needs an install CD.
                 If you already have a Mac OS disk, click <strong>Change…</strong> above and choose
                 <strong>Use an existing Mac OS system disk</strong>.</p>`
              : ""}
          </div>
          `}
          ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${
              wizardState.machineTarget === "newworld"
                ? ((wantsOs93(wizardState) && !os93Installer(wizardState)) || wizardState.mediaReady !== true || (wizardState.targetDiskMode === "create" && wizardState.systemDiskSizeError) ? "disabled" : "")
                : wizardState.diskMode === "create" && !wizardState.cdPath
                  ? 'disabled aria-describedby="wizard-needs-install-media"'
                  : wizardState.diskMode === "existing" && !wizardState.diskPath
                    ? 'disabled aria-describedby="wizard-needs-disk"'
                    : ""
            }>Continue</button>` })}
        </div>
      `;
      break;

    case 4:
      content = `<div class="wizard-section">
        <h2 id="wizard-step-title" tabindex="-1">Select a Mac Name</h2>
        <p>Give your Mac a name. This is how it appears in the Mac List.</p>
        <div class="assistant-name">${workspaceIcon("display", 40)}<div class="form-group"><label for="vm-name">Mac Name</label><input class="input" id="vm-name" value="${escapeAttr(wizardState.vmName)}" maxlength="120" /></div></div>
        <div class="form-group">${wizardState.machineTarget === "newworld"
          ? '<span class="form-label">Mac Memory</span><p>256 MB (default)</p>'
          : `<label for="ram-select">Mac Memory</label><select class="input" id="ram-select">${[64, 128, 256, 512].map(m => `<option value="${m}" ${wizardState.ramMb === m ? "selected" : ""}>${m} MB</option>`).join("")}</select><p class="ss-text-muted">Memory is reserved for this Mac when it starts.</p>`}</div>
            <div class="form-group">
              ${wizardState.machineTarget === "newworld"
                ? '<span class="form-label">Target Mac OS Version</span>'
                : '<label for="vm-os-target">Target Mac OS Version</label>'}
              ${wizardState.machineTarget === "newworld"
                ? `<p id="wizard-target-version">${nativeSystemTarget(wizardState.osTarget).name}</p>
                   ${renderDisclosure({ attrs: "data-native-target-choice", summary: `Advanced: using Mac OS 9.2.1 media? (less tested)`, body: `
                     <label for="vm-os-target">Version on your selected boot media</label>
                     <select class="input" id="vm-os-target">
                       <option value="macos922" ${wizardState.osTarget !== "macos921" ? "selected" : ""}>Mac OS 9.2.2</option>
                       <option value="macos921" ${wizardState.osTarget === "macos921" ? "selected" : ""}>Mac OS 9.2.1 (less tested)</option>
                     </select>
                     <p>The ROM does not establish the installed OS version. SheepStation checks the actual guest version before accepting this disk.</p>
                   ` })}`
                : `<select class="input" id="vm-os-target">
                     <option value="" ${!wizardState.osTarget ? "selected" : ""}>Auto-detect on boot</option>
                     <option value="system7" ${wizardState.osTarget === "system7" ? "selected" : ""}>System 7 (64 MB RAM, 640×480)</option>
                     <option value="macos8" ${wizardState.osTarget === "macos8" ? "selected" : ""}>Mac OS 8 (128 MB RAM, 800×600)</option>
                     <option value="macos86" ${wizardState.osTarget === "macos86" ? "selected" : ""}>Mac OS 8.6 (256 MB RAM, 1024×768)</option>
                     <option value="macos9" ${wizardState.osTarget === "macos9" ? "selected" : ""}>Mac OS 9.0–9.0.4 (256 MB RAM, 1024×768)</option>
                   </select>`}
              <p class="ss-text-muted">${wizardState.machineTarget === "newworld" ? `${wizardState.targetDiskMode === "existing" ? `SheepStation copies your disk into this Mac, then checks that ${nativeSystemTarget(wizardState.osTarget).name} starts up from the copy before accepting it.` : `SheepStation checks that ${nativeSystemTarget(wizardState.osTarget).name} starts from the new disk before marking it installed.`} You can change graphics later in Mac Settings → Display.` : "Sets recommended RAM and display defaults. You can change these later."}</p>
            </div>
              ${wizardState.machineTarget === "newworld" ? (() => {
                const unavailable = nativeNvramUnavailableReason(wizardState);
                return `
              <div class="form-group" data-native-nvram-row>
                <span class="form-label">PRAM</span>
                <span class="review-value">
                  <label><input type="checkbox" id="native-nvram" aria-describedby="native-nvram-note" ${unavailable ? "disabled" : wizardState.nativeNvram ? "checked" : ""}> ${escapeHtml(NATIVE_NVRAM_LABEL)}</label>
                </span>
                <span class="review-note ss-text-muted" id="native-nvram-note">${escapeHtml(unavailable ? `Unavailable for this Mac. ${unavailable}` : NATIVE_NVRAM_NOTE)}</span>
              </div>`;
              })() : ""}
        ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${wizardState.vmName.trim() ? "" : "disabled"}>Continue</button>` })}
      </div>`;
      break;

    case 5:
      content = `<div class="wizard-section">
        ${unclassicStep(wizardState)}
        ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next">Continue</button>` })}
      </div>`;
      break;

    case 3: {
      const importing = wizardState.targetDiskMode === "existing";
      const startHint = setup93
        ? `${importing ? "copies your disk and starts" : "starts"} from the Apple CD with the 9.3 companion`
        : oldWorldPath ? "starts this Mac right away"
        : importing ? "copies your disk, then starts this Mac" : "starts the Mac OS installer right away";
      content = `
        <div class="wizard-section">
          <h2 id="wizard-step-title" tabindex="-1">Review Your Mac</h2>
          <p class="wizard-hint wizard-hint--lead" id="wizard-create-hint"><strong>Create &amp; Start</strong> ${startHint}. <strong>Create</strong> only adds it to your library, to start later.</p>
          <div class="review-card">
            <div class="review-item"><span class="review-label">Mac Name</span><strong class="review-value">${escapeHtml(wizardState.vmName)}</strong></div>
            <div class="review-grid">
              <div class="review-item">
                <span class="review-label">Target</span>
                <span class="review-value">${wizardState.machineTarget === "newworld" ? wizardTargetSummary(nativeSystemTarget(wizardState.osTarget).name, NEW_MAC_DEFAULT_GRAPHICS_ADAPTER) : oldWorldTargetLabel(wizardState.osTarget)}</span>
              </div>
              ${wizardState.machineTarget === "newworld" ? `
              <div class="review-item">
                <span class="review-label">Experience</span>
                <span class="review-value">${wizardState.machineCapability === "enhanced" && wizardState.osTarget !== "macos921" ? "SheepStation OS 9.3 (Enhanced)" : wizardState.osTarget === "macos921" ? "Classic Mac OS 9.2.1 (Faithful)" : "Classic Mac OS 9.2.2 (Faithful)"}</span>
              </div>
              ` : ""}
              <div class="review-item">
                <span class="review-label">ROM</span>
                <span class="review-value">${wizardState.machineTarget === "newworld" && !wizardState.romOverride ? "Read from your selected boot media" : escapeHtml(fileName(wizardState.romPath) || "—")}</span>
              </div>
              <div class="review-item">
                <span class="review-label">Disk</span>
                <span class="review-value">${
                  wizardState.machineTarget === "newworld"
                    ? wizardState.targetDiskMode === "existing"
                      ? `Import source: ${escapeHtml(fileName(wizardState.targetDiskPath) || "—")}`
                      : `Read-only installer: ${escapeHtml(fileName(wizardState.diskPath) || "—")}`
                    : wizardState.diskMode === "create"
                    ? `New ${wizardState.diskSizeGb < 1 ? "500 MB" : wizardState.diskSizeGb + " GB"} disk (empty)`
                    : `${escapeHtml(fileName(wizardState.diskPath) || "—")} · attached in place, not copied`
                }</span>
              </div>
              ${wizardState.machineTarget !== "newworld" ? `
              <div class="review-item">
                <span class="review-label">Install CD</span>
                <span class="review-value">${wizardState.cdPath
                  ? escapeHtml(fileName(wizardState.cdPath))
                  : wizardState.diskMode === "create"
                    ? "None — this Mac has no operating system"
                    : "None"}</span>
              </div>
              ` : ""}
              ${wizardState.machineTarget === "newworld" ? `
              <div class="review-item">
                <span class="review-label">Install Target</span>
                <span class="review-value">${
                  wizardState.targetDiskMode === "existing"
                    ? `Managed copy of ${escapeHtml(wizardState.importPlan?.volume || fileName(wizardState.targetDiskPath) || "existing disk")}`
                    : `New ${wizardState.systemDiskGiB} GiB standalone disk ${checkingFormat ? "(checking disk format…)" : freshDiskReviewStatus(wizardState.preformatReady)}`
                }</span>
                ${wizardState.targetDiskMode === "existing" || checkingFormat || wizardState.preformatReady ? "" : `<span class="review-note ss-text-muted">${escapeHtml(INITIALIZE_REVIEW_LINE)}</span>`}
              </div>
              ` : ""}
              <div class="review-item">
                <span class="review-label" id="review-memory-label">Memory</span>
                <span class="review-value">${wizardState.ramMb} MB</span>
              </div>
              <div class="review-item">
                <span class="review-label">Display</span>
                <span class="review-value">${wizardDisplaySummary(
                    wizardState.machineTarget,
                    escapeHtml(displayResolution(wizardState.screen)),
                    NEW_MAC_DEFAULT_GRAPHICS_ADAPTER,
                  )}</span>
              </div>
              <div class="review-item">
                <span class="review-label">Network</span>
                <span class="review-value">Internet (NAT)</span>
              </div>
              ${wizardState.machineTarget === "newworld" ? `
              <div class="review-item">
                <span class="review-label">Virtual Memory</span>
                <span class="review-value">Follow Mac OS (default) · change later in Settings → Mac Memory</span>
              </div>
              ` : ""}
              ${offersUnclassic(wizardState) ? `<div class="review-item"><span class="review-label">UnClassic</span><span class="review-value">${wantsUnclassic(wizardState) ? "Install Linux apps" : "Skip installation"}</span></div>` : ""}
              ${wizardState.machineTarget === "newworld" ? `<div class="review-item" data-native-nvram-row><span class="review-label">PRAM</span><span class="review-value">${nativeNvramUnavailableReason(wizardState) ? "Unavailable for this Mac" : wizardState.nativeNvram ? "Remember settings" : "Off"}</span></div>` : ""}
            </div>
          </div>
          ${setup93 ? `<div class="setup-callout" data-os93-review>
            ${os93SetupConflict(wizardState) ? `<p role="alert">${escapeHtml(os93SetupConflict(wizardState)!)}</p>` : ""}
            <strong>Set up OS 9.3</strong>
            ${wizardState.targetDiskMode === "existing" ? `<p>Installer CD: ${escapeHtml(fileName(os93Installer(wizardState) || ""))}</p>` : ""}
            ${os93Steps(wizardState.targetDiskMode)}
            <p>This one-way install has no uninstall option. Keep your own backup to return to 9.2.2. Guest Tools are separate.</p>
          </div>` : ""}
          ${wizardBusy ? `<div class="setup-callout" id="wizard-create-status" role="status" aria-live="polite" aria-busy="true" tabindex="-1">${wizardState.targetDiskMode === "existing" ? "Copying and checking your disk…" : wantsUnclassic(wizardState) ? "Creating this Mac and verifying Linux apps…" : "Creating this Mac…"}</div>` : ""}
          ${wizardError ? `<div class="setup-callout error" id="wizard-error" role="alert" tabindex="-1"><strong>Could not finish creating this Mac.</strong><pre>${escapeHtml(wizardError)}</pre></div>` : ""}
          ${nav({ back: true, busy: wizardBusy, primary: `
            <button class="btn btn-secondary" data-action="wizard-create-only" aria-describedby="wizard-create-hint" title="Add this Mac to the library without starting it" ${wizardBusy ? "disabled" : ""}>${wizardBusy ? "Creating…" : "Create"}</button>
            <button class="btn btn-primary btn-lg" data-action="wizard-create" aria-describedby="wizard-create-hint" title="Add this Mac and start it now" ${wizardBusy ? "disabled" : ""}>${wizardBusy ? "Creating…" : "Create & Start"}</button>
          ` })}
        </div>
      `;
      break;
    }
  }

  return `
    <div class="wizard">
      <div class="wizard-content">${content}</div>
    </div>
  `;
}

export function bindWizardEvents(recheckSystemDiskCapacity: () => Promise<void>): void {
  const wizardState = store.wizardState;
  const vmName = document.getElementById("vm-name") as HTMLInputElement | null;
  if (vmName) {
    vmName.addEventListener("input", () => {
      wizardState.vmName = vmName.value;
      const continueBtn = document.querySelector<HTMLButtonElement>('[data-action="wizard-next"]');
      if (continueBtn) continueBtn.disabled = !wizardState.vmName.trim();
    });
  }
  document.querySelectorAll(".assistant-method[role=radio]").forEach((el) => {
    el.addEventListener("keydown", (event) => {
      const key = (event as KeyboardEvent).key;
      if (!["ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown"].includes(key)) return;
      event.preventDefault();
      const cards = (Array.from(el.closest('[role="radiogroup"]')?.querySelectorAll('.assistant-method[role="radio"]') || []) as HTMLElement[])
        .filter((card) => !card.closest("details:not([open])"));
      if (cards.length < 2) return;
      const index = cards.indexOf(el as HTMLElement);
      const delta = key === "ArrowLeft" || key === "ArrowUp" ? -1 : 1;
      const next = cards[(index + delta + cards.length) % cards.length];
      next.focus();
      next.click();
    });
  });

  document.getElementById("ram-select")?.addEventListener("change", (event) => {
    wizardState.ramMb = Number((event.currentTarget as HTMLSelectElement).value);
  });
  const osTargetSel = document.querySelector<HTMLSelectElement>("#vm-os-target");
  if (osTargetSel) bindWizardSystemTarget(osTargetSel, wizardState, () => store.requestRender());

  document.getElementById("system-disk-size")?.addEventListener("change", async (event) => {
    wizardState.systemDiskGiB = normalizeSystemDiskGiB(
      (event.currentTarget as HTMLSelectElement).value,
      store.nativeSystemDiskChoices,
    );
    store.pendingFocusSelector = "#system-disk-size";
    await recheckSystemDiskCapacity();
  });

  document.getElementById("wizard-unclassic")?.addEventListener("change", (event) => {
    wizardState.installUnclassic = (event.currentTarget as HTMLInputElement).checked;
  });
  document.getElementById("native-nvram")?.addEventListener("change", (event) => {
    wizardState.nativeNvram = (event.currentTarget as HTMLInputElement).checked;
  });
}

export function isSetupWizardStepActive(): boolean {
  return store.currentView === "wizard" && store.wizardStep === 4;
}

export { setupStepMove };
