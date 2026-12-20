/** Contextual hardware help. These buttons open the shared modal seam; help
 * stays separate from controls so it remains available while a Mac is running. */
import { escapeAttr, escapeHtml } from "../shared/escape.ts";

const TOPICS = {
  "display-size": {
    title: "Screen size",
    body: `<p>With ATI Rage 128 Pro graphics, enable Follow Window Size to select the nearest valid driver mode when resizing a window, or choose a size inside Mac OS: <strong>Apple menu → Control Panels → Monitors</strong>. 640×480, 800×600 and 1024×768 are verified.</p><p>The experimental Radeon R100 / Radeon 7200 path starts at a fixed 640×480. Standard Display instead uses the startup resolution, offered resolutions and Follow Window Size controls.</p><p>Custom startup sizes belong to Standard Display. Classic Mac OS applications assume 72 dpi; 1024×768 or 1280×1024 are common choices.</p>`,
  },
  "display-updates": {
    title: "Display updates",
    body: `<p>Refresh rate can be changed while this Mac is running.</p><p>The emulator ticks at 60 Hz internally. frameskip=0 and frameskip=1 both render every tick (60 fps). Higher values skip frames to reduce CPU load. The guest runs at full speed regardless — this only affects display updates.</p>`,
  },
  "graphics-adapters": {
    title: "Graphics adapters",
    body: `<p><strong>SheepStation Display (default):</strong> the default adapter for new Mac OS 9.2.2 Macs. Provides accelerated 2D QuickDraw, desktop and widescreen resolutions, Follow Window Size, and optional Hosted OpenGL Preview via Guest Tools.</p><p><strong>Standard Display (deprecated):</strong> manual compatibility option with no 2D QuickDraw acceleration or hardware 3D. Offers desktop and widescreen sizes, startup sizing, and Follow Window Size.</p><p><strong>ATI Rage 128 Pro (deprecated):</strong> manual compatibility option for software requiring ATI 3D. Uses the stock ATI software installed by Mac OS (no separate driver extraction or configuration is required) and provides the exact <code>1002:5046 / ATY,Rage128Ps</code> 3D path. Rendering remains incomplete. Follow Window Size selects from valid modes supplied by the ATI driver; custom sizes still require Standard Display or SheepStation Display.</p><p><strong>ATI Radeon R100 / Radeon 7200 (experimental, deprecated):</strong> a 2D-only research path with no 3D support. Requires a local <code>ATY,Rage6ag</code> driver, is fixed at 640x480, and may leave incomplete repaints or driver waits. Other Rage 128 identities and all Radeon identities remain outside ATI 3D support.</p>`,
  },
  "host-3d": {
    title: "Host 3D renderer",
    body: `<p>Automatic detects a usable Metal device and combines compatible draws to reduce host submission overhead. Metal handles only graphics states it can reproduce coherently; every other draw uses the complete CPU renderer. Linux and hosts without Metal remain on CPU.</p><p>A controlled Deus Ex viewport test measured 37.5% higher presentation cadence under comparable host contention; this is not a general game-FPS claim.</p>`,
  },
  scaling: {
    title: "Scaling the Mac display",
    body: `<p>Sharp gives crisp retro pixels; smooth blends edges when the window is larger than the guest resolution.</p><p>Integer Scaling scales only to exact multiples (2×, 3×, ...), for perfectly uniform pixels. It may leave unused space if the window is not an exact multiple.</p><p>Fit Window in the Console sizes the host window around the guest display and host controls. The unused display space follows the host window’s theme.</p>`,
  },
  "advanced-runtime": {
    title: "JIT cache size",
    body: `<p>This sets the cache limit for translated PowerPC code at the next start. Keep the current value unless you are diagnosing cache pressure or following support instructions.</p>`,
  },
  "advanced-cpu-clock": {
    title: "Reported CPU speed",
    body: `<p>Sets the PowerPC processor clock speed reported through Open Firmware (<code>clock-frequency</code>) and Mac OS <code>Gestalt('pclk')</code>. The emulator JIT still runs at full host speed, and the 100 MHz system bus and 25 MHz timebase remain fixed so guest timers stay unaffected.</p><p>The default is <strong>900 MHz</strong>, matching late Mac OS 9.2.2 Power Mac G4s and QEMU <code>mac99</code>. Lowering this to 100 MHz can cause apps like QuickTime and iMovie to choose lower-quality video paths meant for early 1995-era PowerPC Macs.</p>`,
  },
  "advanced-disk-transfer-mode": {
    title: "Disk transfer mode (KeyLargo ATA/ATAPI)",
    body: `<p>Selects how New World Macs move data across the emulated KeyLargo IDE/ATA bus:</p><ul><li><strong>Automatic</strong> follows SheepStation’s default for this build.</li><li><strong>DMA (Hard disk &amp; CD-ROM)</strong> enables Multiword DMA (DBDMA) for both fixed hard drives and optical drives, transferring up to 128 KiB per interrupt instead of 2 bytes per trap. Requires Apple’s <code>Apple_Driver_ATA</code> partition driver (installed by Apple Drive Setup).</li><li><strong>Mixed (CD-ROM DMA, Hard disk PIO)</strong> uses DBDMA for optical discs and Programmed I/O for hard drives.</li><li><strong>PIO (Compatibility)</strong> disables DBDMA on both hard drives and CD-ROMs for legacy troubleshooting.</li></ul>`,
  },
  "advanced-startup": {
    title: "Startup configuration",
    body: `<p>A Mac using the Mac OS 9.2.2 ROM starts from its configured startup media. Where a legacy boot driver is listed for a New World Mac, the launch profile manages that value.</p><p>For an Old World Mac, the boot-driver choice is read when the Mac starts. Shut down before changing it.</p>`,
  },
  "system-architecture": {
    title: "System architecture",
    body: `<p>How this Mac runs Mac OS 9.2.2. You normally do not need to change it.</p><p><strong>Coherent Memory</strong> (default) runs the real Mac OS kernel and translates every memory access through Mac OS's own page tables, so Mac OS and the emulator always agree on where memory is. It covers Mac OS 9.2.2 both with Virtual Memory off (64, 128, 256, 512, 768 or 1024 MB) and with Virtual Memory on (128, 256, 512 or 768 MB).</p><p><strong>New Classic</strong> (experimental) replaces the kernel, Open Firmware and emulated devices with a small host-side kernel, the way Apple's Classic environment ran Mac OS 9 inside Mac OS X. It reaches the Finder quickly but lacks many features. It writes to this Mac's real disk, so changes are kept. Before each New Classic session SheepStation takes an instant APFS snapshot of the disk; <strong>Revert to before last New Classic session</strong> puts it back. There is only ever one snapshot: the state just before the <em>last</em> New Classic session.</p><p>The choice takes effect the next time this Mac starts; the startup log's <code>[ARCHITECTURE]</code> line names the one that ran.</p>`,
  },
  "advanced-expert": {
    title: "Expert configuration",
    body: `<p>Expert mode is a SheepStation setting, not a per-Mac one. It applies to every Mac and lives in <strong>SheepStation → Settings</strong>.</p><p>The extra controls below are intended for compatibility work and emulator development. Their existing startup locks still apply; expert mode does not make a running Mac safe to reconfigure.</p>`,
  },
  "removable-disk": {
    title: "Removable disks",
    body: `<p>Imports must be writable ATA/APM HFS images. Mac OS receives either disk through real removable ATA commands on device 1, which cannot also hold an optical disc.</p><p>USB Mass Storage, Zip hardware identity and floppy transport are separate capabilities, not implied by importing a removable disk image.</p>`,
  },
  "startup-media": {
    title: "Startup media and saved changes",
    body: `<p>Accepted sources include bootable HFS or Apple Partition Map (APM) disk images, and ISO CD images.</p><p>Each start validates this source and builds source-preserving runtime media. A disposable copy or wrapper keeps writes away from the original; changes made inside Mac OS do not return to this source. Compatible optical images are also exposed as the install CD.</p><p>To keep work between starts, create a new Mac and install Mac OS onto its own managed disk.</p>`,
  },
  "future-hardware": {
    title: "Other removable hardware",
    body: `<p>USB storage, Zip hardware identity, and external floppy transport are not yet implemented. Importing a disk image does not provide those hardware identities or transports.</p>`,
  },
} as const;

export type SettingsHelpKey = keyof typeof TOPICS;

export function settingsHelpContent(key: string): { readonly title: string; readonly body: string } | undefined {
  return Object.prototype.hasOwnProperty.call(TOPICS, key) ? TOPICS[key as SettingsHelpKey] : undefined;
}

export function settingsHelpButton(key: SettingsHelpKey): string {
  const topic = TOPICS[key];
  return `<button type="button" id="settings-help-${key}" class="settings-context-help" data-action="settings-help" data-help="${key}" aria-label="${escapeAttr(`Help: ${topic.title}`)}" aria-haspopup="dialog" title="${escapeAttr(topic.title)}">?</button>`;
}

/** A named group gives each hardware decision a place without another card. */
export function settingsEditorGroup(title: string, body: string, help?: SettingsHelpKey): string {
  return `<section class="settings-editor-group"><header class="settings-editor-group__heading"><h3>${escapeHtml(title)}</h3>${help ? settingsHelpButton(help) : ""}</header>${body}</section>`;
}
