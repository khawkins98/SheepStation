import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { open as openExternal } from "@tauri-apps/plugin-shell";
import { renderSheepAppsEntry, type DiskService } from "../settings/guest-services.ts";
import { catalogResolutionOutcome, parseSafeExternalUrl, type CatalogResolution } from "../shared/catalog-outcome.ts";
import {
  CLASSIC_SOFTWARE_ADDONS_NOTE,
  CLASSIC_SOFTWARE_INSERTED_TOAST,
  CLASSIC_SOFTWARE_LINKS_NOTE,
  CLASSIC_SOFTWARE_MODAL_NOTE,
  CLASSIC_SOFTWARE_MOUNTED_TOAST,
  CLASSIC_SOFTWARE_THEMES_NOTE,
  CLASSIC_SOFTWARE_VOLUME_NAME,
  SOFTWARE_LIBRARY_TABS,
  classicSoftwareItemBadges,
  classicSoftwareLinkOutBadge,
  classicSoftwareOccupiedNotice,
  classicSoftwarePrepareButtonLabel,
  classicSoftwareSelectionMatchesDefaults,
  classicSoftwareTabSelectionSummary,
  defaultClassicSoftwareSelection,
  groupClassicSoftwareEntries,
  identifyFailedClassicSoftwareItem,
  isOpticalDriveOccupiedError,
  isSelectableSoftwareTab,
  resolveInitialClassicSoftwareSelection,
  resolveInitialSoftwareLibraryTab,
  selectedClassicSoftwareIds,
  type ClassicSoftwareGroups,
  type FailedClassicSoftwareItem,
  type SoftwareLibraryTab,
} from "../shared/classic-software.ts";
import { errorCode, errorMessage } from "../shared/command-error.ts";
import { renderDisclosure } from "../shared/disclosure.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import type { NameChange } from "../shared/hfs-names.ts";
import type { ClassicSoftwareEntry } from "../shared/ipc-types.ts";
import { attemptModalClose, isModalCloseBlocked, type ModalCloseOrigin } from "../shared/modal-busy-guard.ts";
import { openModal } from "../shared/modal-shell.ts";
import { humanizeStageError } from "../shared/stage-error.ts";
import { showToast } from "../shared/toast.ts";
import { libraryWritableAvailability, type VolumeActionResult } from "../shared/writable-volumes.ts";
import { store } from "../state/app-store.ts";
import {
  closeSoftwareCancellation,
  discLabelFor,
  saveDiscTitle,
  setStorageBusyLabel,
  withSoftwareProgress,
  withStorageBusy,
} from "../state/ui-helpers.ts";
import {
  changeSoftwareDisc,
  notifyIfUnclassicOpticalBlocked,
  refreshWritableVolumes,
  reportStagedRenames,
  stageAndInsert,
} from "./media-modals.ts";

export interface CatalogEntry {
  id: string;
  title: string;
  source: string;
  url: string;
  notes: string;
}

export function catalogSourceLabel(source: string): string {
  switch (source) {
    case "internet-archive":
      return "Internet Archive · fetches automatically";
    case "macintosh-garden":
      return "Macintosh Garden · opens in your browser";
    default:
      return source;
  }
}

export function catalogActionLabel(source: string): string {
  return source === "macintosh-garden" ? "Open Page" : "Get";
}

export interface ShowCatalogModalOptions {
  initialTab?: SoftwareLibraryTab;
  initialSelection?: string[];
  failure?: { title: string; headline: string; detail?: string };
}

export async function showCatalogModal(
  vmId: string,
  options?: ShowCatalogModalOptions,
): Promise<void> {
  const existing = document.getElementById("catalog-modal");
  if (existing) return;
  if (notifyIfUnclassicOpticalBlocked(vmId)) return;

  let activeTab: SoftwareLibraryTab = resolveInitialSoftwareLibraryTab({
    initialTab: options?.initialTab,
    hasFailure: Boolean(options?.failure),
  });
  let pendingFailure: {
    tab: SoftwareLibraryTab;
    title: string;
    headline: string;
    detail?: string;
  } | null = options?.failure ? { tab: activeTab, ...options.failure } : null;

  const mountedPath = store.vms.find((item) => item.id === vmId)?.runtime_optical_media ?? null;
  const occupiedNotice = mountedPath
    ? classicSoftwareOccupiedNotice(discLabelFor(mountedPath) || null)
    : null;

  const overlay = document.createElement("div");
  overlay.id = "catalog-modal";
  overlay.className = "modal-overlay";
  overlay.setAttribute("role", "dialog");
  overlay.setAttribute("aria-modal", "true");
  overlay.setAttribute("aria-label", "Software Library");

  const tabsHtml = SOFTWARE_LIBRARY_TABS.map((tab) => {
    const selected = tab.id === activeTab;
    return `
      <button
        type="button"
        class="catalog-tab"
        role="tab"
        id="catalog-tab-${tab.id}"
        data-library-tab="${tab.id}"
        aria-selected="${selected ? "true" : "false"}"
        aria-controls="catalog-tabpanel"
        tabindex="${selected ? "0" : "-1"}"
      >
        <span class="catalog-tab__label">${escapeHtml(tab.label)}</span>
        <span class="catalog-tab__count" data-tab-count="${tab.id}" hidden></span>
      </button>`;
  }).join("");

  overlay.innerHTML = `
    <div class="modal-panel catalog-panel">
      <div class="modal-panel__header">
        <h2>Software Library</h2>
        <button type="button" class="btn-link modal-panel__close" data-action="close-catalog" aria-label="Close">✕</button>
      </div>
      <div class="catalog-tabs" role="tablist" aria-label="Software categories">
        ${tabsHtml}
      </div>
      ${occupiedNotice ? `<p class="classic-software-panel__occupied" data-occupied-notice role="status"${isSelectableSoftwareTab(activeTab) ? "" : " hidden"}>${escapeHtml(occupiedNotice)}</p>` : ""}
      <div
        class="modal-panel__body catalog-panel__body"
        id="catalog-tabpanel"
        role="tabpanel"
        aria-labelledby="catalog-tab-${activeTab}"
        tabindex="0"
      >Loading…</div>
      <div class="catalog-panel__footer" data-footer-selectable${isSelectableSoftwareTab(activeTab) ? "" : " hidden"}>
        <div class="catalog-panel__footer-meta">
          <span class="classic-software-panel__summary" data-classic-software-summary aria-live="polite">Loading…</span>
          <div class="catalog-panel__quick-actions">
            <button type="button" class="btn-link catalog-panel__quick-btn" data-action="classic-select-defaults" disabled>Select Recommended</button>
            <span class="catalog-panel__quick-sep" aria-hidden="true">·</span>
            <button type="button" class="btn-link catalog-panel__quick-btn" data-action="classic-clear-selection" disabled>Clear</button>
          </div>
        </div>
        <div class="classic-software-panel__actions">
          <button type="button" class="btn btn-secondary" data-action="close-catalog">Cancel</button>
          <button type="button" class="btn btn-primary" data-action="prepare-classic-software" disabled>Prepare &amp; Insert Disc</button>
        </div>
      </div>
      <div class="catalog-panel__footer catalog-panel__footer--simple" data-footer-simple${isSelectableSoftwareTab(activeTab) ? " hidden" : ""}>
        <span class="catalog-panel__footer-spacer"></span>
        <button type="button" class="btn btn-secondary" data-action="close-catalog">Close</button>
      </div>
    </div>
  `;
  document.body.appendChild(overlay);

  const opener = document.activeElement as HTMLElement | null;
  const close = (origin: ModalCloseOrigin = "user") => {
    attemptModalClose(origin, store.storageBusy, () => {
      overlay.remove();
      document.removeEventListener("keydown", onKeyDown);
      if (opener?.isConnected) opener.focus();
    });
  };
  const onKeyDown = (e: KeyboardEvent) => {
    if (isModalCloseBlocked("user", store.storageBusy)) return;
    if (e.key === "Escape") {
      e.preventDefault();
      close();
      return;
    }
    if (e.key !== "Tab") return;
    const focusables = [...overlay.querySelectorAll<HTMLElement>(
      'button:not([disabled]):not([tabindex="-1"]), input:not([disabled]):not([tabindex="-1"]), a[href]:not([tabindex="-1"]), [tabindex]:not([tabindex="-1"])',
    )].filter((el) => !el.closest("[hidden]"));
    if (focusables.length === 0) return;
    const current = focusables.indexOf(document.activeElement as HTMLElement);
    const next = e.shiftKey
      ? (current <= 0 ? focusables.length - 1 : current - 1)
      : (current + 1) % focusables.length;
    e.preventDefault();
    focusables[next].focus();
  };
  document.addEventListener("keydown", onKeyDown);
  overlay.addEventListener("click", (e) => {
    if (e.target === overlay) close();
  });
  overlay.querySelectorAll<HTMLButtonElement>('[data-action="close-catalog"]').forEach((btn) => {
    btn.addEventListener("click", () => close());
  });

  const body = overlay.querySelector(".catalog-panel__body") as HTMLElement;
  const occupiedEl = overlay.querySelector<HTMLElement>("[data-occupied-notice]");
  const selectableFooter = overlay.querySelector<HTMLElement>("[data-footer-selectable]");
  const simpleFooter = overlay.querySelector<HTMLElement>("[data-footer-simple]");
  const summaryEl = overlay.querySelector<HTMLElement>("[data-classic-software-summary]");
  const prepareBtn = overlay.querySelector<HTMLButtonElement>('[data-action="prepare-classic-software"]');
  const defaultsBtn = overlay.querySelector<HTMLButtonElement>('[data-action="classic-select-defaults"]');
  const clearBtn = overlay.querySelector<HTMLButtonElement>('[data-action="classic-clear-selection"]');
  const tabButtons = [...overlay.querySelectorAll<HTMLButtonElement>("[data-library-tab]")];

  let loaded = false;
  let writableAvailability = libraryWritableAvailability({ supported: false, reason: null });
  let writableDriverOpen = false;
  let writableChecked = false;
  let classicEntries: ClassicSoftwareEntry[] = [];
  let classicGroups: ClassicSoftwareGroups = { apps: [], themes: [], addons: [], linkOuts: [] };
  let classicError: { headline: string; detail?: string } | null = null;
  let sheepAppsService: DiskService | null = null;
  let catalogEntries: CatalogEntry[] = [];
  let catalogError: { headline: string; detail?: string } | null = null;
  let selectedIds = new Set<string>();

  const wantsWritable = () => writableAvailability.available && writableChecked;
  const canMountClassicDirectly = () =>
    store.runningVmIds.has(vmId) && writableAvailability.available && writableDriverOpen;

  const setTabCount = (tab: SoftwareLibraryTab, count: number | null) => {
    const badge = overlay.querySelector<HTMLElement>(`[data-tab-count="${tab}"]`);
    if (!badge) return;
    if (count === null) {
      badge.textContent = "";
      badge.hidden = true;
    } else {
      badge.textContent = `(${count})`;
      badge.hidden = false;
    }
  };

  const updateFooter = () => {
    const selectable = isSelectableSoftwareTab(activeTab);
    const prepareMode = canMountClassicDirectly() ? "mount" : "disc";
    if (selectableFooter) selectableFooter.hidden = !selectable;
    if (simpleFooter) simpleFooter.hidden = selectable;
    if (occupiedEl) occupiedEl.hidden = !selectable || canMountClassicDirectly();

    if (!summaryEl || !prepareBtn || !defaultsBtn || !clearBtn) return;
    if (!loaded || classicError) {
      summaryEl.textContent = classicError ? "Unavailable" : "Loading…";
      prepareBtn.textContent = classicSoftwarePrepareButtonLabel(0, prepareMode);
      prepareBtn.disabled = true;
      defaultsBtn.disabled = true;
      clearBtn.disabled = true;
      return;
    }
    const chosen = selectedClassicSoftwareIds(classicEntries, selectedIds);
    const hasSelectableItems =
      classicGroups.apps.length + classicGroups.themes.length + classicGroups.addons.length > 0;
    summaryEl.textContent = hasSelectableItems
      ? classicSoftwareTabSelectionSummary(classicEntries, selectedIds)
      : "No items available";
    prepareBtn.textContent = classicSoftwarePrepareButtonLabel(chosen.length, prepareMode);
    prepareBtn.disabled = chosen.length === 0;
    defaultsBtn.disabled =
      !hasSelectableItems || classicSoftwareSelectionMatchesDefaults(classicEntries, selectedIds);
    clearBtn.disabled = chosen.length === 0;
  };

  const renderSelectableRow = (entry: ClassicSoftwareEntry): string => {
    const badges = classicSoftwareItemBadges(entry)
      .map((badge) => `<span class="classic-software-badge">${escapeHtml(badge)}</span>`)
      .join("");
    return `
      <li class="classic-software-item">
        <label class="classic-software-item__label">
          <input type="checkbox" class="classic-software-item__checkbox" data-classic-software-id="${escapeAttr(entry.id)}" ${selectedIds.has(entry.id) ? "checked" : ""}>
          <span class="classic-software-item__info">
            <span class="classic-software-item__headline">
              <strong>${escapeHtml(entry.title)}</strong>
              ${badges}
            </span>
            ${entry.credit ? `<span class="classic-software-item__credit">${escapeHtml(entry.credit)}</span>` : ""}
            ${entry.description ? `<span class="classic-software-item__desc">${escapeHtml(entry.description)}</span>` : ""}
          </span>
        </label>
      </li>`;
  };

  const renderLinkOutRow = (entry: ClassicSoftwareEntry): string => {
    const badge = classicSoftwareLinkOutBadge(entry);
    const showCredit = Boolean(entry.credit) && entry.credit.toLowerCase() !== "macintosh garden";
    return `
      <li class="classic-software-item classic-software-item--linkout">
        <div class="classic-software-item__info">
          <div class="classic-software-item__headline">
            <strong>${escapeHtml(entry.title)}</strong>
            <span class="classic-software-badge classic-software-badge--linkout">${escapeHtml(badge)}</span>
          </div>
          ${showCredit ? `<span class="classic-software-item__credit">${escapeHtml(entry.credit)}</span>` : ""}
          ${entry.description ? `<span class="classic-software-item__desc">${escapeHtml(entry.description)}</span>` : ""}
        </div>
        <button type="button" class="btn btn-secondary btn-sm" data-action="open-classic-software-link" data-entry-id="${escapeAttr(entry.id)}">Open Page</button>
      </li>`;
  };

  const wireSelectableCheckboxes = () => {
    body.querySelectorAll<HTMLInputElement>("[data-classic-software-id]").forEach((checkbox) => {
      checkbox.addEventListener("change", () => {
        const itemId = checkbox.dataset.classicSoftwareId;
        if (!itemId) return;
        if (checkbox.checked) selectedIds.add(itemId);
        else selectedIds.delete(itemId);
        updateFooter();
      });
    });
  };

  const prependFailureBannerIfNeeded = () => {
    if (!pendingFailure || pendingFailure.tab !== activeTab) return;
    const banner = document.createElement("div");
    banner.className = "setup-callout error";
    banner.setAttribute("role", "alert");
    banner.innerHTML = `<strong>${escapeHtml(pendingFailure.title)}</strong>
      <p>${escapeHtml(pendingFailure.headline)}</p>
      ${pendingFailure.detail ? `<p class="ss-text-muted">${escapeHtml(pendingFailure.detail)}</p>` : ""}`;
    body.prepend(banner);
  };

  const renderActiveTab = () => {
    body.setAttribute("aria-labelledby", `catalog-tab-${activeTab}`);
    for (const btn of tabButtons) {
      const selected = btn.dataset.libraryTab === activeTab;
      btn.setAttribute("aria-selected", selected ? "true" : "false");
      btn.tabIndex = selected ? 0 : -1;
    }
    updateFooter();

    if (!loaded) {
      body.innerHTML = `<p class="ss-text-muted">Loading…</p>`;
      return;
    }

    if (activeTab === "games") {
      if (catalogError) {
        body.innerHTML = `
          <p>Could not load Games. ${escapeHtml(catalogError.headline)}</p>
          ${catalogError.detail ? `<p class="ss-text-muted">${escapeHtml(catalogError.detail)}</p>` : ""}`;
        prependFailureBannerIfNeeded();
        return;
      }
      const mountToggleHtml = `
        <div class="catalog-panel__mount">
          <label>
            <input type="checkbox" id="catalog-writable" ${writableAvailability.available ? (writableChecked ? "checked" : "") : "disabled"}>
            Keep what I do with these titles
          </label>
          <p class="ss-text-muted">${escapeHtml(writableAvailability.note)}</p>
        </div>`;
      const creditHtml = `
        <p class="catalog-panel__credit">Inspired by
          <a href="#" data-action="open-infinite-mac">infinite-mac</a> by Mihai Parparita -- no
          infinite-mac code is used here.</p>`;
      const listHtml = catalogEntries.length === 0
        ? `<p>No game entries are available.</p>`
        : `<ul class="catalog-list">${catalogEntries.map((entry) => `
            <li class="catalog-list__item">
              <div class="catalog-list__info">
                <strong>${escapeHtml(entry.title)}</strong>
                <span class="catalog-list__source">${escapeHtml(catalogSourceLabel(entry.source))}</span>
                ${entry.notes ? `<p class="catalog-list__notes">${escapeHtml(entry.notes)}</p>` : ""}
              </div>
              <button type="button" class="btn btn-secondary btn-sm" data-action="fetch-catalog-entry" data-entry-id="${escapeAttr(entry.id)}">${catalogActionLabel(entry.source)}</button>
            </li>`).join("")}</ul>`;
      body.innerHTML = `${mountToggleHtml}${listHtml}${creditHtml}`;
      body.querySelector<HTMLInputElement>("#catalog-writable")?.addEventListener("change", (event) => {
        writableChecked = (event.currentTarget as HTMLInputElement).checked;
      });
      body.querySelector('[data-action="open-infinite-mac"]')?.addEventListener("click", (e) => {
        e.preventDefault();
        void openExternal("https://github.com/mihaip/infinite-mac");
      });
      body.querySelectorAll<HTMLButtonElement>('[data-action="fetch-catalog-entry"]').forEach((btn) => {
        btn.addEventListener("click", () => {
          const entry = catalogEntries.find((candidate) => candidate.id === btn.dataset.entryId);
          if (entry) {
            void resolveCatalogEntry(vmId, entry, body, () => renderActiveTab(), close, wantsWritable());
          }
        });
      });
      prependFailureBannerIfNeeded();
      return;
    }

    const mac = store.vms.find((vm) => vm.id === vmId);
    const sheepAppsEntry = activeTab === "apps"
      ? renderSheepAppsEntry(sheepAppsService, store.runningVmIds.has(vmId), Boolean(mac?.runtime_optical_media || mac?.exchange_disk))
      : "";
    if (classicError) {
      body.innerHTML = `
        ${sheepAppsEntry}
        <p>Could not load Classic Software. ${escapeHtml(classicError.headline)}</p>
        ${classicError.detail ? `<p class="ss-text-muted">${escapeHtml(classicError.detail)}</p>` : ""}`;
      prependFailureBannerIfNeeded();
      return;
    }

    if (activeTab === "apps") {
      const apps = classicGroups.apps.length === 0
        ? `<p>No Classic Applications are available.</p>`
        : `<p class="catalog-tab-note">${escapeHtml(CLASSIC_SOFTWARE_MODAL_NOTE)}</p>
           <ul class="classic-software-list">${classicGroups.apps.map(renderSelectableRow).join("")}</ul>`;
      body.innerHTML = sheepAppsEntry + apps;
      wireSelectableCheckboxes();
      prependFailureBannerIfNeeded();
      return;
    }

    if (activeTab === "themes") {
      body.innerHTML = classicGroups.themes.length === 0
        ? `<p>No Appearance Themes are available.</p>`
        : `<p class="catalog-tab-note">${escapeHtml(CLASSIC_SOFTWARE_THEMES_NOTE)}</p>
           <ul class="classic-software-list">${classicGroups.themes.map(renderSelectableRow).join("")}</ul>`;
      wireSelectableCheckboxes();
      prependFailureBannerIfNeeded();
      return;
    }

    if (activeTab === "addons") {
      body.innerHTML = classicGroups.addons.length === 0
        ? `<p>No System Add-ons are available.</p>`
        : `<p class="catalog-addons-warning" role="note">${escapeHtml(CLASSIC_SOFTWARE_ADDONS_NOTE)}</p>
           <ul class="classic-software-list">${classicGroups.addons.map(renderSelectableRow).join("")}</ul>`;
      wireSelectableCheckboxes();
      prependFailureBannerIfNeeded();
      return;
    }

    body.innerHTML = classicGroups.linkOuts.length === 0
      ? `<p>No manual download links are available.</p>`
      : `<p class="catalog-tab-note">${escapeHtml(CLASSIC_SOFTWARE_LINKS_NOTE)}</p>
         <ul class="classic-software-list">${classicGroups.linkOuts.map(renderLinkOutRow).join("")}</ul>`;
    body.querySelectorAll<HTMLButtonElement>('[data-action="open-classic-software-link"]').forEach((btn) => {
      btn.addEventListener("click", () => {
        const entry = classicGroups.linkOuts.find((candidate) => candidate.id === btn.dataset.entryId);
        if (!entry?.url) return;
        const safeUrl = parseSafeExternalUrl(entry.url);
        if (!safeUrl) {
          showToast("Could not open this page: unsupported link address.", "error");
          return;
        }
        void openExternal(safeUrl)
          .then(() => showToast(`Opened "${entry.title}" in your browser.`, "info"))
          .catch((err) => showToast(`Could not open this page: ${errorMessage(err)}`, "error"));
      });
    });
    prependFailureBannerIfNeeded();
  };

  const selectTab = (tab: SoftwareLibraryTab, moveFocus = false) => {
    if (tab === activeTab && !moveFocus) return;
    activeTab = tab;
    if (pendingFailure && pendingFailure.tab !== tab) {
      pendingFailure = null;
    }
    renderActiveTab();
    body.scrollTop = 0;
    if (moveFocus) {
      overlay.querySelector<HTMLButtonElement>(`[data-library-tab="${tab}"]`)?.focus();
    }
  };

  for (const btn of tabButtons) {
    btn.addEventListener("click", () => {
      const tab = btn.dataset.libraryTab as SoftwareLibraryTab | undefined;
      if (tab) selectTab(tab);
    });
    btn.addEventListener("keydown", (e) => {
      const index = tabButtons.indexOf(btn);
      if (index === -1) return;
      let nextIndex: number | null = null;
      if (e.key === "ArrowRight") nextIndex = (index + 1) % tabButtons.length;
      else if (e.key === "ArrowLeft") nextIndex = (index - 1 + tabButtons.length) % tabButtons.length;
      else if (e.key === "Home") nextIndex = 0;
      else if (e.key === "End") nextIndex = tabButtons.length - 1;
      if (nextIndex === null) return;
      e.preventDefault();
      const targetTab = tabButtons[nextIndex].dataset.libraryTab as SoftwareLibraryTab | undefined;
      if (targetTab) selectTab(targetTab, true);
    });
  }

  defaultsBtn?.addEventListener("click", () => {
    selectedIds = defaultClassicSoftwareSelection(classicEntries);
    renderActiveTab();
  });

  clearBtn?.addEventListener("click", () => {
    selectedIds = new Set();
    renderActiveTab();
  });

  prepareBtn?.addEventListener("click", () => {
    const chosen = selectedClassicSoftwareIds(classicEntries, selectedIds);
    if (chosen.length === 0) return;
    void stageAndInsertClassicSoftware(vmId, chosen, close, activeTab, classicEntries);
  });

  body.addEventListener("click", (event) => {
    const button = (event.target as HTMLElement).closest<HTMLButtonElement>("[data-catalog-sheep-apps]");
    if (!button || store.storageBusy) return;
    if (button.dataset.catalogSheepApps === "settings") {
      close();
      void store.hooks.openMacSettings(vmId, "guest-services")
        .catch((err) => showToast(`Could not open Guest Services: ${errorMessage(err)}`, "error"));
    } else if (button.dataset.catalogSheepApps === "download" && sheepAppsService?.ready) {
      close();
      void changeSoftwareDisc(vmId, "updates", true, sheepAppsService.token, undefined, "download");
    }
  });

  const [writableResult, classicResult, catalogResult, sheepAppsResult] = await Promise.allSettled([
    refreshWritableVolumes(vmId),
    invoke<ClassicSoftwareEntry[]>("list_classic_software"),
    invoke<CatalogEntry[]>("list_catalog"),
    store.runningVmIds.has(vmId) ? invoke<DiskService | null>("guest_services_status", { id: vmId }) : null,
  ]);

  if (!overlay.isConnected) return;
  if (sheepAppsResult.status === "fulfilled") sheepAppsService = sheepAppsResult.value;

  const writableState = writableResult.status === "fulfilled" ? writableResult.value : null;
  writableAvailability = libraryWritableAvailability(
    writableState ?? { supported: false, reason: null },
  );
  writableDriverOpen = Boolean(writableState?.driverOpen);
  writableChecked = writableAvailability.available;

  if (classicResult.status === "fulfilled") {
    classicEntries = classicResult.value;
    classicGroups = groupClassicSoftwareEntries(classicEntries);
    selectedIds = resolveInitialClassicSoftwareSelection(classicEntries, options?.initialSelection);
    setTabCount("apps", classicGroups.apps.length);
    setTabCount("themes", classicGroups.themes.length);
    setTabCount("addons", classicGroups.addons.length);
    setTabCount("links", classicGroups.linkOuts.length);
  } else {
    classicError = humanizeStageError(errorMessage(classicResult.reason));
    setTabCount("apps", null);
    setTabCount("themes", null);
    setTabCount("addons", null);
    setTabCount("links", null);
  }

  if (catalogResult.status === "fulfilled") {
    catalogEntries = catalogResult.value;
    setTabCount("games", catalogEntries.length);
  } else {
    catalogError = humanizeStageError(errorMessage(catalogResult.reason));
    setTabCount("games", null);
  }

  loaded = true;
  renderActiveTab();
  body.focus();
}

export async function resolveCatalogEntry(
  vmId: string,
  entry: CatalogEntry,
  body: HTMLElement,
  backToList: () => void,
  closeModal: (origin?: ModalCloseOrigin) => void,
  writable = false,
): Promise<void> {
  const operationId = crypto.randomUUID();
  body.innerHTML = `<p>Fetching "${escapeHtml(entry.title)}"…</p>`;
  const busyLabel = entry.source === "internet-archive"
    ? `Fetching "${entry.title}"…`
    : `Opening "${entry.title}"'s page…`;
  const busyDetail = entry.source === "internet-archive"
    ? "Downloading from the Internet Archive."
    : "This won't take long.";
  try {
    await withStorageBusy(vmId, busyLabel, () => withSoftwareProgress(operationId, async () => {
      const resolution = await invoke<CatalogResolution>("resolve_catalog_entry", { id: entry.id, operationId });
      const outcome = catalogResolutionOutcome(resolution);
      if (outcome.kind === "insert") {
        closeModal("programmatic");
        setStorageBusyLabel(`Preparing "${entry.title}"…`, "Unpacking and building a disc Mac OS can read.");
        await stageAndInsert(vmId, outcome.path, {
          title: entry.title,
          sourceCached: outcome.cached,
          skipBusy: true,
          writable,
          operationId,
          onFailure: (headline, detail) => {
            void showCatalogModal(vmId, {
              initialTab: "games",
              failure: {
                title: `Could not get "${entry.title}"`,
                headline,
                detail,
              },
            });
          },
        });
        return;
      }
      await closeSoftwareCancellation(operationId);
      if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") {
        window.dispatchEvent(new Event("ns-ui-test-linkout-noncancellable"));
      }
      const safeUrl = parseSafeExternalUrl(outcome.url);
      if (!safeUrl) {
        throw new Error("Unsupported link address. Only http and https links can be opened.");
      }
      await openExternal(safeUrl);
      body.innerHTML = `
        <div class="catalog-linkout">
          <p><strong>${escapeHtml(entry.title)}'s page is open in your browser.</strong></p>
          <p>${escapeHtml(outcome.message)}</p>
          ${outcome.reasonDetail ? renderDisclosure({ className: "catalog-linkout__why", summary: "Why does this one work differently?", body: `
            <p>${escapeHtml(outcome.reasonDetail)}</p>
          ` }) : ""}
          <button type="button" class="btn btn-secondary btn-sm" data-action="catalog-back">Back to Library</button>
        </div>`;
      body.querySelector('[data-action="catalog-back"]')?.addEventListener("click", backToList);
    }), busyDetail);
  } catch (err) {
    if (errorCode(err) === "cancelled" || errorMessage(err).includes("__SHEEP_CANCELLED__")) {
      showToast(`Cancelled getting "${entry.title}".`, "info");
      body.innerHTML = `<p>Getting "${escapeHtml(entry.title)}" was cancelled.</p>
        <button type="button" class="btn btn-secondary btn-sm" data-action="catalog-back">Back to Library</button>`;
      body.querySelector('[data-action="catalog-back"]')?.addEventListener("click", backToList);
      return;
    }
    const { headline, detail } = humanizeStageError(errorMessage(err));
    body.innerHTML = `
      <p>Could not get "${escapeHtml(entry.title)}". ${escapeHtml(headline)}</p>
      ${detail ? `<p>${escapeHtml(detail)}</p>` : ""}
      <button type="button" class="btn btn-secondary btn-sm" data-action="catalog-back">Back to Library</button>`;
    body.querySelector('[data-action="catalog-back"]')?.addEventListener("click", backToList);
  }
}

interface StagedClassicSoftware {
  path: string;
  volume: string;
  cached: boolean;
  kind: string;
  renamed?: NameChange[];
}

async function finishClassicSoftwareInsert(
  vmId: string,
  staged: StagedClassicSoftware,
  beforeAnnounce?: () => void,
): Promise<void> {
  saveDiscTitle(staged.path, CLASSIC_SOFTWARE_VOLUME_NAME);
  store.vms = await store.hooks.loadVms();
  await emit("vm-updated", { id: vmId });
  beforeAnnounce?.();
  showToast(CLASSIC_SOFTWARE_INSERTED_TOAST, "success");
  reportStagedRenames(staged.renamed);
}

async function showClassicSoftwareSwapModal(
  vmId: string,
  staged: StagedClassicSoftware,
): Promise<boolean> {
  store.vms = await store.hooks.loadVms();
  const currentDiscPath = store.vms.find((item) => item.id === vmId)?.runtime_optical_media ?? null;
  const currentDiscName = currentDiscPath ? discLabelFor(currentDiscPath) : null;
  const currentDiscHtml = currentDiscName
    ? `<strong>${escapeHtml(currentDiscName)}</strong>`
    : "the current disc";
  const mountedSubjectHtml = currentDiscName
    ? `<strong>${escapeHtml(currentDiscName)}</strong>`
    : "another disc";

  let inFlight = false;
  let retryQueued = false;
  let inserted = false;
  try {
    inserted = await openModal<boolean>({
      id: "classic-software-swap-modal",
      title: "Swap Disc to Insert Classic Software",
      cancelValue: false,
      describedBy: "classic-software-swap-desc",
      busy: () => store.storageBusy ?? (inFlight ? { vmId, label: "Inserting disc…" } : null),
      body: `
        <p id="classic-software-swap-desc">Your <strong>${escapeHtml(CLASSIC_SOFTWARE_VOLUME_NAME)}</strong> disc is ready, but ${mountedSubjectHtml} is currently in the optical drive.</p>
        <p class="ss-text-muted">Quit any open app from ${currentDiscHtml} (such as <strong>Get Classic Software</strong>), then eject it inside Mac OS 9 (select it on the desktop and press <strong>Command-Y</strong>, or drag it to the Trash). SheepStation will insert Classic Software automatically, or click <strong>Insert Disc</strong>.</p>
        <p class="modal-panel__error classic-software-swap__status" data-modal="status" role="alert" hidden></p>
        <div class="modal-panel__actions">
          <button type="button" class="btn btn-secondary" data-modal="cancel">Cancel</button>
          <button type="button" class="btn btn-primary" data-modal="insert-disc">Insert Disc</button>
        </div>`,
      onSubmit: (shell) => {
        shell.query<HTMLButtonElement>('[data-modal="insert-disc"]')?.click();
      },
      wire: (shell) => {
        const statusEl = shell.query<HTMLElement>('[data-modal="status"]');
        const cancelBtn = shell.query<HTMLButtonElement>('[data-modal="cancel"]');
        const insertBtn = shell.query<HTMLButtonElement>('[data-modal="insert-disc"]');

        const setWorking = (working: boolean) => {
          inFlight = working;
          if (cancelBtn) cancelBtn.disabled = working;
          if (insertBtn) {
            insertBtn.disabled = working;
            insertBtn.textContent = working ? "Inserting…" : "Insert Disc";
          }
        };

        const showStatus = (message: string) => {
          if (!statusEl) return;
          statusEl.textContent = message;
          statusEl.hidden = false;
        };

        const clearStatus = () => {
          if (!statusEl) return;
          statusEl.textContent = "";
          statusEl.hidden = true;
        };

        const attemptInsert = async () => {
          if (inFlight || shell.isBlocked()) return;
          retryQueued = false;
          clearStatus();
          setWorking(true);
          try {
            await invoke("insert_runtime_optical", { id: vmId, path: staged.path });
            await finishClassicSoftwareInsert(vmId, staged, () => {
              inFlight = false;
              shell.resolveWith(true);
            });
          } catch (err) {
            setWorking(false);
            if (isOpticalDriveOccupiedError(err)) {
              if (retryQueued) {
                retryQueued = false;
                void attemptInsert();
                return;
              }
              showStatus(
                "The previous disc is still mounted. Quit any app running from it (such as Get Classic Software), eject it in Mac OS 9 with Command-Y or the Trash, then click Insert Disc again.",
              );
              shell.focus(insertBtn);
            } else {
              const { headline, detail } = humanizeStageError(errorMessage(err));
              showStatus(detail ? `${headline} ${detail}` : headline);
              shell.focus(insertBtn);
            }
          }
        };

        store.pendingOpticalSwapRetryByVm.set(vmId, () => {
          if (inFlight) {
            retryQueued = true;
            return;
          }
          void attemptInsert();
        });
        insertBtn?.addEventListener("click", () => {
          void attemptInsert();
        });
        return insertBtn;
      },
    });
  } finally {
    store.pendingOpticalSwapRetryByVm.delete(vmId);
  }
  if (inserted) {
    store.requestRender();
  }
  return inserted;
}

type PartialFailureDecision = "continue" | "back" | "cancel";

async function showClassicSoftwarePartialFailureModal(
  failed: FailedClassicSoftwareItem,
  remainingCount: number,
  humanized: { headline: string; detail?: string },
): Promise<PartialFailureDecision> {
  const remainingLabel = remainingCount === 1
    ? "the other selected item"
    : `the other ${remainingCount} selected items`;
  return openModal<PartialFailureDecision>({
    id: "classic-software-partial-failure-modal",
    title: `Could not prepare “${failed.entry.title}”`,
    cancelValue: "cancel",
    describedBy: "classic-software-partial-failure-desc",
    busy: () => store.storageBusy,
    body: `
      <p id="classic-software-partial-failure-desc">${escapeHtml(humanized.headline)}</p>
      ${humanized.detail ? `<p class="ss-text-muted">${escapeHtml(humanized.detail)}</p>` : ""}
      <p class="ss-text-muted">You can continue preparing ${escapeHtml(remainingLabel)} without <strong>${escapeHtml(failed.entry.title)}</strong>, or go back to change your selection.</p>
      <div class="modal-panel__actions">
        <button type="button" class="btn btn-secondary" data-modal="back">Back to Library</button>
        <button type="button" class="btn btn-primary" data-modal="continue">Continue Without ${escapeHtml(failed.entry.title)}</button>
      </div>`,
    onSubmit: (shell) => {
      shell.query<HTMLButtonElement>('[data-modal="continue"]')?.click();
    },
    wire: (shell) => {
      const continueBtn = shell.query<HTMLButtonElement>('[data-modal="continue"]');
      shell.query<HTMLButtonElement>('[data-modal="back"]')?.addEventListener("click", () => {
        if (!shell.isBlocked()) shell.resolveWith("back");
      });
      continueBtn?.addEventListener("click", () => {
        if (!shell.isBlocked()) shell.resolveWith("continue");
      });
      return continueBtn;
    },
  });
}

export async function stageAndInsertClassicSoftware(
  vmId: string,
  ids: string[],
  closeModal: (origin?: ModalCloseOrigin) => void,
  returnTab: SoftwareLibraryTab = "apps",
  entries: readonly ClassicSoftwareEntry[] = [],
): Promise<void> {
  const operationId = crypto.randomUUID();
  let pendingSwap: StagedClassicSoftware | null = null;
  let mountedDirect = false;
  try {
    await withStorageBusy(
      vmId,
      "Preparing Classic Software…",
      () => withSoftwareProgress(operationId, async () => {
        closeModal("programmatic");
        const staged = await invoke<StagedClassicSoftware>("stage_classic_software", { operationId, ids });
        await closeSoftwareCancellation(operationId);
        saveDiscTitle(staged.path, CLASSIC_SOFTWARE_VOLUME_NAME);

        let useDirectMount = false;
        if (store.runningVmIds.has(vmId)) {
          const wv = await refreshWritableVolumes(vmId);
          useDirectMount = Boolean(wv?.supported && wv.driverOpen);
        }

        if (useDirectMount) {
          setStorageBusyLabel(
            `Mounting "${CLASSIC_SOFTWARE_VOLUME_NAME}"…`,
            "Attaching the volume to your Mac.",
          );
          try {
            const result = await invoke<VolumeActionResult>("attach_classic_software_volume", {
              id: vmId,
              sourcePath: staged.path,
              label: CLASSIC_SOFTWARE_VOLUME_NAME,
            });
            if (result.ok) {
              store.vms = await store.hooks.loadVms();
              await refreshWritableVolumes(vmId);
              await emit("vm-updated", { id: vmId });
              mountedDirect = true;
              showToast(CLASSIC_SOFTWARE_MOUNTED_TOAST, "success", 8000);
              reportStagedRenames(staged.renamed);
              return;
            }
          } catch {
            // Fall through to the optical drive path below.
          }
        }

        setStorageBusyLabel(`Inserting "${CLASSIC_SOFTWARE_VOLUME_NAME}"…`, "Inserting the disc.");
        try {
          await invoke("insert_runtime_optical", { id: vmId, path: staged.path });
        } catch (insertErr) {
          if (isOpticalDriveOccupiedError(insertErr)) {
            pendingSwap = staged;
            return;
          }
          throw insertErr;
        }
        await finishClassicSoftwareInsert(vmId, staged);
      }),
      "Downloading, verifying, and building a Classic Software volume.",
    );
  } catch (err) {
    if (errorCode(err) === "cancelled" || errorMessage(err).includes("__SHEEP_CANCELLED__")) {
      showToast("Classic Software preparation was cancelled. Incomplete work was removed.", "info");
      return;
    }
    const humanized = humanizeStageError(errorMessage(err));
    const failedItem = identifyFailedClassicSoftwareItem(err, entries, ids);
    const remainingIds = failedItem ? ids.filter((id) => id !== failedItem.entry.id) : [];
    if (failedItem && remainingIds.length > 0) {
      const decision = await showClassicSoftwarePartialFailureModal(
        failedItem,
        remainingIds.length,
        humanized,
      );
      if (decision === "continue") {
        await stageAndInsertClassicSoftware(vmId, remainingIds, () => {}, returnTab, entries);
      } else if (decision === "back") {
        void showCatalogModal(vmId, {
          initialTab: isSelectableSoftwareTab(returnTab) ? returnTab : "apps",
          initialSelection: remainingIds,
          failure: {
            title: `Skipped ${failedItem.entry.title}`,
            headline: humanized.headline,
            detail: humanized.detail,
          },
        });
      }
      return;
    }
    void showCatalogModal(vmId, {
      initialTab: isSelectableSoftwareTab(returnTab) ? returnTab : "apps",
      initialSelection: ids,
      failure: {
        title: "Could not prepare Classic Software",
        headline: humanized.headline,
        detail: humanized.detail,
      },
    });
    return;
  }
  if (mountedDirect) {
    void invoke("show_vm_window", { id: vmId }).catch(() => {});
  }
  if (pendingSwap) {
    await showClassicSoftwareSwapModal(vmId, pendingSwap);
  }
}
