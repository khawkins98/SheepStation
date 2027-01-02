/*
 *  vm_snapshot_runtime.cpp - Engine runtime capture & CoW restore wiring
 *                            for whole-machine VM snapshots.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "xpram.h"
#include "video.h"
#include "audio.h"
#include "ether.h"
#include "disk.h"
#include "cdrom.h"
#include "extfs.h"
#include "sys.h"
#include "timer.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "thunks.h"
#include "emul_op.h"
#include "host_service.h"

#include "machine_profile.h"
#include "newworld_machine.h"
#include "dev_gmac.h"
#include "dev_pci_config.h"
#include "dev_ati_rage128_probe.h"
#include "virt_clock.h"
#include "guest_clock.h"
#include "event_sched.h"
#include "trampoline_loader.h"

#include "vm_snapshot.h"
#include "device_state_codec.h"
#include "cpu_mmu_snapshot.h"
#include "vm_sleep.h"
#include "vm_snapshot_runtime.h"
#include "nvram_native_wire.h"
#include "../guest_agent_bridge.h"

extern uint32 PVR;

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace vm_snapshot;

struct RuntimeDiskEntry {
	std::string role;
	std::string kind;
	std::string host_path;
	bool read_only;
	bool mounted;
};

struct RuntimeSnapshotConfig {
	bool restoring = false;
	std::string restore_dir;
	std::string park_and_resave_dir;
	bool ram_mmap_requested = true;
	int rtc_resync_override = -1; // -1 = unset (use manifest), 0 = frozen, 1 = resync_rtc
	bool has_mac_override = false;
	std::array<uint8_t, 6> mac_override{{0, 0, 0, 0, 0, 0}};
	std::string mac_override_raw;
};

struct LoadedRestoreBundle {
	bool loaded = false;
	SnapshotManifest manifest;
	std::vector<TlvSection> sections;
	bool used_ram_mmap = false;
	std::chrono::steady_clock::time_point restore_start;
	// #169: manifest role of the classic .Disk volume that was pre-attached for
	// this restore and still has to be bound to the restored guest's driver.
	// Empty when the snapshot holds no such volume.
	std::string hle_disk_bind_role;
};

SsSnapshotRuntimeHost g_host = {};
bool g_host_registered = false;
RuntimeSnapshotConfig g_cfg;
LoadedRestoreBundle g_restore;
std::string g_raw_rom_sha256;

static std::string JoinPath(const std::string &dir, const std::string &name)
{
	if (dir.empty())
		return name;
	if (dir.back() == '/')
		return dir + name;
	return dir + "/" + name;
}

static std::string JsonEscape(const std::string &in)
{
	std::string out;
	out.reserve(in.size() + 8);
	for (unsigned char c : in) {
		switch (c) {
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20u) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
				out += buf;
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}

static void WriteSaveErrorJson(char *json_out, size_t json_cap, const std::string &err)
{
	if (!json_out || json_cap == 0)
		return;
	snprintf(json_out, json_cap, "{\"ok\":false,\"error\":\"%s\"}",
	         JsonEscape(err).c_str());
}

static void WriteSaveOkJson(char *json_out, size_t json_cap,
                            const std::string &path,
                            const std::string &uuid,
                            const std::string &digest)
{
	if (!json_out || json_cap == 0)
		return;
	snprintf(json_out, json_cap,
	         "{\"ok\":true,\"path\":\"%s\",\"snapshot_uuid\":\"%s\",\"snapshot_digest\":\"%s\"}",
	         JsonEscape(path).c_str(),
	         JsonEscape(uuid).c_str(),
	         JsonEscape(digest).c_str());
}

static uint32_t ReadBE32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24)
	     | ((uint32_t)p[1] << 16)
	     | ((uint32_t)p[2] << 8)
	     | (uint32_t)p[3];
}

static void WriteBE32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffu);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static bool PreadExactAt(int fd, void *dst, size_t count, off_t offset, std::string *err)
{
	uint8_t *out = static_cast<uint8_t *>(dst);
	size_t done = 0;
	while (done < count) {
		ssize_t n = pread(fd, out + done, count - done, offset + (off_t)done);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (err)
				*err = std::string("pread failed: ") + strerror(errno);
			return false;
		}
		if (n == 0) {
			if (err)
				*err = "unexpected EOF during pread";
			return false;
		}
		done += (size_t)n;
	}
	return true;
}

static bool ReadWholeFile(const std::string &path, std::vector<uint8_t> *out, std::string *err)
{
	if (!out)
		return false;
	out->clear();
	int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		if (err)
			*err = "cannot open " + path + ": " + strerror(errno);
		return false;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
		if (err)
			*err = "cannot stat regular file " + path;
		close(fd);
		return false;
	}
	out->resize((size_t)st.st_size);
	bool ok = true;
	if (st.st_size > 0)
		ok = PreadExactAt(fd, out->data(), out->size(), 0, err);
	close(fd);
	return ok;
}

static std::string ActiveRomVersionString()
{
	if (RomCompatIsV0228() || TrampolineLoaderActiveRomIsExactV0228())
		return "v02.28";
	if (RomCompatIsV0227() || TrampolineLoaderActiveRomIsExactV0227())
		return "v02.27";
	if (RomCompatIsV0224() || TrampolineLoaderActiveRomIsExactV0224())
		return "v02.24";
	if (RomCompatIsV0213())
		return "v02.13";
	uint16_t raw_ver = 0;
	if (ROMBaseHost)
		raw_ver = (uint16_t)(((uint16_t)ROMBaseHost[8] << 8) | (uint16_t)ROMBaseHost[9]);
	char buf[32];
	snprintf(buf, sizeof(buf), "0x%04x", (unsigned)raw_ver);
	return buf;
}

static std::string ActiveMachineFormFactor()
{
	if (g_host_registered && g_host.newworld_machine)
		return g_host.newworld_machine->use_pmu() ? "laptop" : "desktop";
	return "desktop";
}

static std::string ActiveRuntimeGraphicsAdapter()
{
	if (MachineAtiR100IdentityEnabled())
		return "r100";
	if (MachineAtiRage128PsIdentityEnabled() || MachineAtiDisplayProbeEnabled())
		return "rage128";
	if (MachineSheepStationDisplayEnabled())
		return "sheepstation";
	return "default";
}

static uint32_t ActiveRuntimeGraphicsCapabilityVersion(const std::string &adapter)
{
	if (adapter == "sheepstation")
		return kSheepStationDisplayCapabilityVersion;
	return 0u;
}

static uint32_t AppleModeToDepthBits(uint32 apple_mode)
{
	switch (apple_mode) {
	case APPLE_1_BIT:  return 1u;
	case APPLE_2_BIT:  return 2u;
	case APPLE_4_BIT:  return 4u;
	case APPLE_8_BIT:  return 8u;
	case APPLE_16_BIT: return 16u;
	case APPLE_32_BIT: return 32u;
	default:           return 32u;
	}
}

static bool ResolveActiveVramBuffer(uint8_t **ptr_out, size_t *size_out, VramDescriptor *desc_out)
{
	if (ptr_out) *ptr_out = nullptr;
	if (size_out) *size_out = 0;

	VramDescriptor vd;
	if (cur_mode >= 0 && cur_mode < NS_VMODES_CAPACITY &&
	    VModes[cur_mode].viType != DIS_INVALID) {
		vd.width = VModes[cur_mode].viXsize;
		vd.height = VModes[cur_mode].viYsize;
		vd.depth = AppleModeToDepthBits(VModes[cur_mode].viAppleMode);
		vd.bytes_per_row = VModes[cur_mode].viRowBytes;
	}

	uint8_t *vram_ptr = nullptr;
	size_t vram_size = 0;

	if (g_host_registered && g_host.fb_aperture_mapped && *g_host.fb_aperture_mapped &&
	    g_host.fb_aperture_base && g_host.fb_aperture_size && *g_host.fb_aperture_size > 0 &&
	    g_host.mac_raw_host) {
		vram_ptr = static_cast<uint8_t *>(g_host.mac_raw_host(*g_host.fb_aperture_base));
		const bool aliased = g_host.fb_aperture_alias_views && *g_host.fb_aperture_alias_views;
		if (aliased) {
			vram_size = MachineAtiR100IdentityEnabled()
				? (size_t)PCI_ATI_R100_VRAM_SIZE
				: (size_t)(*g_host.fb_aperture_size / 2u);
		} else {
			vram_size = (size_t)*g_host.fb_aperture_size;
		}
	} else if (screen_base != 0 && vd.bytes_per_row > 0 && vd.height > 0) {
		vram_ptr = Mac2HostAddr(screen_base);
		vram_size = (size_t)vd.bytes_per_row * (size_t)vd.height;
	}

	if (desc_out) {
		vd.size_bytes = vram_size;
		*desc_out = vd;
	}
	if (ptr_out) *ptr_out = vram_ptr;
	if (size_out) *size_out = vram_size;
	return vram_ptr != nullptr && vram_size > 0;
}

// A false disk_in_place can mean the guest status byte was unreadable.
// Saving that state would omit the writable clone, while restore prebind
// would see the medium and reject the manifest. Never guess "mounted".
static bool CheckClassicDiskForSave(const DiskVolumeState &st, const char *role, std::string *error)
{
	// Restore has one launch image and always assigns it slot zero. A second
	// slot cannot be recovered, even if an earlier detach left slot zero empty.
	if (strcmp(role, "hle_disk_0") != 0) {
		*error = std::string("Cannot save disk '") + role +
		    "'. Detach extra disks and restart with only the Work Disk attached.";
		return false;
	}
	if (st.read_only) {
		*error = std::string("Cannot save or suspend while a temporary read-only disc ('") + role +
		    "') is attached via the .Disk driver. Eject/detach it first.";
		return false;
	}
	if (st.host_media_present && !st.disk_in_place) {
		*error = std::string("cannot confirm guest media for disk '") + role + "' (Work Disk)";
		return false;
	}
	return true;
}

// `restore_prebind` (#169) is set only by the restore-time inventory check,
// which runs before the guest's driver is bound to a pre-attached volume.  That
// volume has no DrvSts yet, so "mounted" cannot be read from the guest; the
// host's own view of its medium stands in.  Never set while saving: a volume
// with no DrvSts at save time really is not presented to the guest.
static std::vector<RuntimeDiskEntry> CollectRuntimeDisks(std::string *save_error)
{
	const bool restore_prebind = save_error == nullptr;
	std::vector<RuntimeDiskEntry> out;

	if (g_host_registered && g_host.newworld_machine) {
		const NewWorldMachine &nw = *g_host.newworld_machine;

		const NewWorldBackendInfo ata0 = nw.AtaBackendInfo();
		if (ata0.open && nw.AtaBackendPath() && nw.AtaBackendPath()[0]) {
			out.push_back({"ata0", "nw_ata", nw.AtaBackendPath(), ata0.read_only, true});
		}
		const NewWorldBackendInfo ata1 = nw.AtaSlaveBackendInfo();
		if (ata1.open && nw.AtaSlaveBackendPath() && nw.AtaSlaveBackendPath()[0]) {
			out.push_back({"ata1", "nw_ata_slave", nw.AtaSlaveBackendPath(), ata1.read_only, true});
		}
		const NewWorldBackendInfo atapi0 = nw.SharedAtapiBackendInfo();
		if (atapi0.open && nw.SharedAtapiBackendPath() && nw.SharedAtapiBackendPath()[0]) {
			const bool present = g_host.newworld_machine->ata().atapi.present != 0;
			out.push_back({"atapi0", "nw_atapi", nw.SharedAtapiBackendPath(), atapi0.read_only, present});
		}
		const NewWorldBackendInfo atapi1 = nw.StandaloneAtapiBackendInfo();
		if (atapi1.open && nw.StandaloneAtapiBackendPath() && nw.StandaloneAtapiBackendPath()[0]) {
			const bool present = g_host.newworld_machine->atapi().present != 0;
			out.push_back({"atapi1", "nw_atapi_standalone", nw.StandaloneAtapiBackendPath(), atapi1.read_only, present});
		}
		const NewWorldBackendInfo usb0 = nw.UsbMassStorageBackendInfo();
		if (usb0.open && nw.UsbMassStorageBackendPath() && nw.UsbMassStorageBackendPath()[0]) {
			out.push_back({"usb_msd0", "nw_usb_msd", nw.UsbMassStorageBackendPath(), usb0.read_only, true});
		}
	}

	const int hle_disks = DiskVolumeCount();
	for (int i = 0; i < hle_disks; ++i) {
		DiskVolumeState st = {};
		if (!DiskVolumeStateAt(i, &st) || st.path[0] == '\0')
			continue;
		char role[32];
		snprintf(role, sizeof(role), "hle_disk_%d", i);
		if (save_error && !CheckClassicDiskForSave(st, role, save_error))
			return {};
		const bool mounted = (restore_prebind && !st.installed)
		    ? st.host_media_present : st.disk_in_place;
		out.push_back({role, "hle_disk", st.path, st.read_only, mounted});
	}

	const int hle_cdroms = CDROMVolumeCount();
	for (int i = 0; i < hle_cdroms; ++i) {
		char path[1024] = {};
		bool mounted = false;
		if (!CDROMVolumePathAt(i, path, sizeof(path), &mounted) || path[0] == '\0')
			continue;
		char role[32];
		snprintf(role, sizeof(role), "cdrom_%d", i);
		out.push_back({role, "hle_cdrom", path, true, mounted});
	}

	return out;
}

static std::string NormalizedNetworkMode()
{
	const char *b = EtherBackendName();
	if (!b || !b[0])
		return "none";
	if (strcmp(b, "slirp") == 0 || strcmp(b, "vde") == 0 || strcmp(b, "none") == 0)
		return b;
	return b;
}

static bool SerializeClocksSection(uint32_t ticks_16a, uint32_t mac_time_20c,
                                   uint64_t saved_guest_now_ns,
                                   std::vector<uint8_t> *out, std::string *err)
{
	DeviceStateWriter w;
	int rtc_mode = TimerGetRtcMode();
	uint32_t rtc_mac_now = mac_time_20c;
	int snap_mode = 0;
	uint32_t snap_mac = 0, snap_host_ref = 0;
	if (TimerRtcSnapshot(&snap_mode, &snap_mac, &snap_host_ref)) {
		rtc_mode = snap_mode;
		rtc_mac_now = snap_mac;
	}

	const bool vclk_ready = g_host.virt_clock && VirtClockReady(g_host.virt_clock);
	const bool gclk_armed = g_host.guest_clock && g_host.guest_clock_armed && g_host.guest_clock_armed();
	const bool desktop_ready = EmulOpGuestDesktopReady();

	if (!w.WriteU32(2u) ||
	    !w.WriteU32(ticks_16a) ||
	    !w.WriteU32(mac_time_20c) ||
	    !w.WriteU32((uint32_t)rtc_mode) ||
	    !w.WriteU32(rtc_mac_now) ||
	    !w.WriteU64(saved_guest_now_ns) ||
	    !w.WriteBool(vclk_ready) ||
	    !w.WriteBool(desktop_ready)) {
		if (err) *err = "failed writing clock header";
		return false;
	}
	if (vclk_ready && !g_host.virt_clock->SaveState(w)) {
		if (err) *err = "VirtClock::SaveState failed";
		return false;
	}
	if (!w.WriteBool(gclk_armed)) {
		if (err) *err = "failed writing guest_clock flag";
		return false;
	}
	if (gclk_armed && !g_host.guest_clock->SaveState(w)) {
		if (err) *err = "GuestClock::SaveState failed";
		return false;
	}
	*out = w.Data();
	return true;
}

struct DecodedClocksHeader {
	uint32_t ticks_16a = 0;
	uint32_t mac_time_20c = 0;
	int rtc_mode = 0;
	uint32_t rtc_mac_now = 0;
	uint64_t saved_guest_now_ns = 0;
	bool vclk_ready = false;
	bool gclk_armed = false;
	bool guest_desktop_ready = true;
	size_t vclk_offset = 0;
};

static bool PeekClocksHeader(const TlvSection &sec, DecodedClocksHeader *out, std::string *err)
{
	DeviceStateReader r(sec.payload.data(), sec.payload.size());
	uint32_t ver = 0, rtc_mode_u = 0;
	if (!r.ReadU32(&ver) || (ver != 1u && ver != 2u) ||
	    !r.ReadU32(&out->ticks_16a) ||
	    !r.ReadU32(&out->mac_time_20c) ||
	    !r.ReadU32(&rtc_mode_u) ||
	    !r.ReadU32(&out->rtc_mac_now) ||
	    !r.ReadU64(&out->saved_guest_now_ns) ||
	    !r.ReadBool(&out->vclk_ready)) {
		if (err) *err = "malformed kClocks header";
		return false;
	}
	if (ver >= 2u) {
		if (!r.ReadBool(&out->guest_desktop_ready)) {
			if (err) *err = "malformed kClocks desktop_ready";
			return false;
		}
	} else {
		// Backward-compatible default for v1 kClocks bundles captured before
		// explicit desktop_ready persistence: snapshots represent settled desktops.
		out->guest_desktop_ready = true;
	}
	out->rtc_mode = (int)rtc_mode_u;
	out->vclk_offset = r.Position();
	return true;
}

static bool RestoreClocksFromSection(const TlvSection &sec, const DecodedClocksHeader &hdr,
                                     std::string *err)
{
	DeviceStateReader r(sec.payload.data() + hdr.vclk_offset,
	                    sec.payload.size() - hdr.vclk_offset);

	// Locate GuestClock block first by reading VirtClock bytes into a temporary reader if needed:
	// VirtClock::LoadState reads one tagged block ("VCLK"). We restore GuestClock BEFORE
	// VirtClock::LoadState so VirtClock's fresh_host_now_ns anchors to the exact restored
	// GuestClock published_ns when GuestClock drives VirtClock!
	size_t vclk_start = r.Position();
	size_t vclk_end = vclk_start;
	if (hdr.vclk_ready) {
		DeviceStateReader skip;
		if (!r.ReadBlock(0x4B4C4356u /* "VCLK" */, 1u, &skip)) {
			if (err) *err = "malformed VirtClock block in kClocks";
			return false;
		}
		vclk_end = r.Position();
	}

	bool has_gclk = false;
	if (!r.ReadBool(&has_gclk)) {
		if (err) *err = "missing GuestClock flag in kClocks";
		return false;
	}
	if (has_gclk) {
		const bool host_gclk_armed = g_host.guest_clock && g_host.guest_clock_armed &&
		                             g_host.guest_clock_armed();
		if (host_gclk_armed) {
			const uint64_t wall = g_host.guest_clock_wall_ns ? g_host.guest_clock_wall_ns() : 0;
			const uint64_t cpu = g_host.guest_clock_cpu_ns ? g_host.guest_clock_cpu_ns() : 0;
			const uint64_t *units = g_host.guest_clock_work_units ? g_host.guest_clock_work_units() : nullptr;
			if (!g_host.guest_clock->LoadState(r, wall, cpu, units)) {
				if (err) *err = "GuestClock::LoadState failed";
				return false;
			}
		} else {
			// Snapshot captured with GuestClock armed, host running host-clock mode:
			// still validate the block cleanly so malformed state fails closed.
			GuestClock scratch;
			memset(&scratch, 0, sizeof(scratch));
			if (!scratch.LoadState(r, 0, 0, nullptr)) {
				if (err) *err = "malformed GuestClock block in kClocks";
				return false;
			}
		}
	}
	if (!r.ExpectEOF()) {
		if (err) *err = "trailing bytes in kClocks";
		return false;
	}

	if (hdr.vclk_ready) {
		if (!g_host.virt_clock || !VirtClockReady(g_host.virt_clock)) {
			if (err) *err = "host VirtClock not ready for restore";
			return false;
		}
		DeviceStateReader vr(sec.payload.data() + hdr.vclk_offset + vclk_start,
		                     vclk_end - vclk_start);
		const uint64_t fresh_host_now = g_host.virt_clock_raw_now_ns
		    ? g_host.virt_clock_raw_now_ns()
		    : 0;
		if (!g_host.virt_clock->LoadState(vr, fresh_host_now) || !vr.ExpectEOF()) {
			if (err) *err = "VirtClock::LoadState failed";
			return false;
		}
	}
	return true;
}

static bool SerializeDevicesSection(std::vector<uint8_t> *out, std::string *err)
{
	DeviceStateWriter w;
	const NewWorldMachine *nw = g_host.newworld_machine;
	const bool has_gmac = nw->gmac_enabled();
	const bool has_pci = nw->pci_scan_enabled();
	const bool has_pci_agp = nw->agp_topology_enabled();
	const bool has_ati = nw->ati_enabled();

	if (!w.WriteU32(1u)) {
		if (err) *err = "failed writing devices header";
		return false;
	}
	if (!g_host.newworld_machine->SaveState(w)) {
		if (err) *err = "NewWorldMachine::SaveState failed";
		return false;
	}
	if (!w.WriteBool(has_gmac) || (has_gmac && !nw->gmac().SaveState(w))) {
		if (err) *err = "Gmac::SaveState failed";
		return false;
	}
	if (!w.WriteBool(has_pci) || (has_pci && !nw->pci_config().SaveState(w))) {
		if (err) *err = "PciConfigDevice(main)::SaveState failed";
		return false;
	}
	if (!w.WriteBool(has_pci_agp) || (has_pci_agp && !nw->pci_agp_config().SaveState(w))) {
		if (err) *err = "PciConfigDevice(agp)::SaveState failed";
		return false;
	}
	if (!w.WriteBool(has_ati) || (has_ati && !nw->ati_rage128_probe().SaveState(w))) {
		if (err) *err = "AtiRage128ProbeDevice::SaveState failed";
		return false;
	}
	*out = w.Data();
	return true;
}

static bool RestoreDevicesSection(const TlvSection &sec, uint64_t saved_guest_now_ns,
                                  const uint8_t *mac_override, std::string *err)
{
	DeviceStateReader r(sec.payload.data(), sec.payload.size());
	uint32_t ver = 0;
	if (!r.ReadU32(&ver) || ver != 1u) {
		if (err) *err = "unsupported kDevices version";
		return false;
	}
	NewWorldMachine *nw = g_host.newworld_machine;
	if (!nw->LoadState(r, saved_guest_now_ns)) {
		if (err) *err = "NewWorldMachine::LoadState failed";
		return false;
	}

	bool has_gmac = false;
	if (!r.ReadBool(&has_gmac)) {
		if (err) *err = "missing has_gmac flag";
		return false;
	}
	const bool host_has_gmac = nw->gmac_enabled();
	if (has_gmac != host_has_gmac) {
		if (err) *err = "GMAC enablement mismatch between snapshot and runtime";
		return false;
	}
	if (has_gmac && !nw->gmac().LoadState(r, mac_override)) {
		if (err) *err = "Gmac::LoadState failed";
		return false;
	}

	bool has_pci = false;
	if (!r.ReadBool(&has_pci)) {
		if (err) *err = "missing has_pci flag";
		return false;
	}
	const bool host_has_pci = nw->pci_scan_enabled();
	if (has_pci != host_has_pci) {
		if (err) *err = "PCI config enablement mismatch between snapshot and runtime";
		return false;
	}
	if (has_pci && !nw->pci_config().LoadState(r)) {
		if (err) *err = "PciConfigDevice(main)::LoadState failed";
		return false;
	}

	bool has_pci_agp = false;
	if (!r.ReadBool(&has_pci_agp)) {
		if (err) *err = "missing has_pci_agp flag";
		return false;
	}
	const bool host_has_pci_agp = nw->agp_topology_enabled();
	if (has_pci_agp != host_has_pci_agp) {
		if (err) *err = "PCI AGP enablement mismatch between snapshot and runtime";
		return false;
	}
	if (has_pci_agp && !nw->pci_agp_config().LoadState(r)) {
		if (err) *err = "PciConfigDevice(agp)::LoadState failed";
		return false;
	}

	bool has_ati = false;
	if (!r.ReadBool(&has_ati)) {
		if (err) *err = "missing has_ati flag";
		return false;
	}
	const bool host_has_ati = nw->ati_enabled();
	if (has_ati != host_has_ati) {
		if (err) *err = "ATI Rage128 MMIO enablement mismatch between snapshot and runtime";
		return false;
	}
	if (has_ati && !nw->ati_rage128_probe().LoadState(r)) {
		if (err) *err = "AtiRage128ProbeDevice::LoadState failed";
		return false;
	}
	if (!r.ExpectEOF()) {
		if (err) *err = "trailing bytes in kDevices";
		return false;
	}
	// Derive the wire-OR inputs from the restored device models so kDevices
	// v1 stays wire-compatible while avoiding premature IRQ drops on falling
	// edges after restore.
	const bool ati_wires_shared =
	    host_has_ati &&
	    !nw->ati_agp_topology_enabled() &&
	    nw->ati_rage128_probe().irq_fn != nullptr &&
	    nw->ati_rage128_probe().irq_asserted;
	const bool display_asserted =
	    nw->display().irq_asserted || ati_wires_shared;
	const bool usb_asserted = nw->usb_ohci().irq_asserted;
	nw->SyncPciSharedIRQLevels(display_asserted, usb_asserted);
	return true;
}

static bool SerializeHleDriversSection(std::vector<uint8_t> *out, std::string *err)
{
	ByteWriter bw;
	// version 3: keeps MacCursor[68] verbatim in place and appends optional L4
	// VideoCursorImage ("VIDC") trailing sub-block for 32x32 & 1-8-bit cursors
	// (provenance: ibraud/SheepRazor SheepRazor/src/video.cpp, Isaac Braud,
	// 74d93b1250 / HEAD, Tier 3 GPL-2.0-or-later).
	bw.WriteU32LE(3u);

	// Video state
	bw.WriteU32LE((uint32_t)(int32_t)cur_mode);
	bw.WriteU32LE(screen_base);
	bw.WriteU8(video_activated ? 1u : 0u);
	bw.WriteU32LE((uint32_t)(int32_t)display_type);
	for (int i = 0; i < 256; ++i) {
		bw.WriteU8(mac_pal[i].red);
		bw.WriteU8(mac_pal[i].green);
		bw.WriteU8(mac_pal[i].blue);
	}
	for (int i = 0; i < 256; ++i) {
		bw.WriteU8(mac_gamma[i].red);
		bw.WriteU8(mac_gamma[i].green);
		bw.WriteU8(mac_gamma[i].blue);
	}
	VideoCursorImage cursor_image_snap = {};
	uint8 mac_cursor_snap[sizeof(MacCursor)] = {};
	VideoSnapshotCursorState(&cursor_image_snap, mac_cursor_snap);
	bw.WriteBytes(mac_cursor_snap, sizeof(mac_cursor_snap));
	bw.WriteU8(private_data != nullptr ? 1u : 0u);
	if (private_data != nullptr) {
		bw.WriteU16LE(private_data->saveMode);
		bw.WriteU32LE(private_data->saveData);
		bw.WriteU16LE(private_data->savePage);
		bw.WriteU32LE(private_data->saveBaseAddr);
		bw.WriteU32LE(private_data->gammaTable);
		bw.WriteU32LE(private_data->maxGammaTableSize);
		bw.WriteU32LE(private_data->saveVidParms);
		bw.WriteU8(private_data->luminanceMapping ? 1u : 0u);
		bw.WriteU8(private_data->cursorHardware ? 1u : 0u);
		bw.WriteU32LE((uint32_t)private_data->cursorX);
		bw.WriteU32LE((uint32_t)private_data->cursorY);
		bw.WriteU32LE(private_data->cursorVisible);
		bw.WriteU32LE(private_data->cursorSet);
		bw.WriteU8(private_data->cursorHotFlag ? 1u : 0u);
		bw.WriteU8(private_data->cursorHotX);
		bw.WriteU8(private_data->cursorHotY);
		bw.WriteU32LE(private_data->vslServiceID);
		bw.WriteU8(private_data->interruptsEnabled ? 1u : 0u);
		bw.WriteU32LE(private_data->regEntryID);
	}

	// Audio state
	bw.WriteU32LE(AudioStatus.sample_rate);
	bw.WriteU32LE(AudioStatus.sample_size);
	bw.WriteU32LE(AudioStatus.channels);
	bw.WriteU32LE(AudioStatus.mixer);
	bw.WriteU32LE((uint32_t)(int32_t)AudioStatus.num_sources);
	bw.WriteU8(audio_get_main_mute() ? 1u : 0u);
	bw.WriteU32LE(audio_get_main_volume());
	bw.WriteU8(audio_get_speaker_mute() ? 1u : 0u);
	bw.WriteU32LE(audio_get_speaker_volume());
	bw.WriteU32LE(audio_data);
	bw.WriteU8(audio_open ? 1u : 0u);

	// Ether state
	uint8 ether_mac[6] = {};
	EtherGetMacAddress(ether_mac);
	bw.WriteBytes(ether_mac, 6);
	bw.WriteString(NormalizedNetworkMode());
	bw.WriteU8(ether_driver_opened ? 1u : 0u);

	// Lowmem mode (legacy split vs coherent/unified) + S1a low-memory alias state
	const bool emu_coherent = g_host.emu_lowmem_is_coherent ? g_host.emu_lowmem_is_coherent() : true;
	const uint64_t emu_base_u = g_host.emu_lowmem_base ? g_host.emu_lowmem_base() : 0;
	const bool emu_split = !emu_coherent && (emu_base_u != 0);
	const bool s1_armed = g_host.s1_low_armed ? g_host.s1_low_armed() : false;
	bw.WriteU8(emu_split ? 1u : 0u);
	bw.WriteU8(s1_armed ? 1u : 0u);

	// Video NDRV TVector/import state
	uint8_t vid_ndrv[256];
	size_t vid_ndrv_len = 0;
	if (!VideoSaveNdrvSnapshotState(vid_ndrv, sizeof(vid_ndrv), &vid_ndrv_len)) {
		if (err) *err = "VideoSaveNdrvSnapshotState failed";
		return false;
	}
	bw.WriteU32LE((uint32_t)vid_ndrv_len);
	if (vid_ndrv_len > 0)
		bw.WriteBytes(vid_ndrv, vid_ndrv_len);

	// Ether DLPI TVector/stream state
	uint8_t eth_dlpi[512];
	size_t eth_dlpi_len = 0;
	if (!EtherSaveSnapshotState(eth_dlpi, sizeof(eth_dlpi), &eth_dlpi_len)) {
		if (err) *err = "EtherSaveSnapshotState failed";
		return false;
	}
	bw.WriteU32LE((uint32_t)eth_dlpi_len);
	if (eth_dlpi_len > 0)
		bw.WriteBytes(eth_dlpi, eth_dlpi_len);

	// ExtFS dynamic CNID tree
	std::vector<uint8_t> extfs_buf(64u * 1024u);
	size_t extfs_len = 0;
	if (!ss_extfs_save_cnids(extfs_buf.data(), extfs_buf.size(), &extfs_len)) {
		if (extfs_len > extfs_buf.size() && extfs_len <= 16u * 1024u * 1024u) {
			extfs_buf.resize(extfs_len);
			if (!ss_extfs_save_cnids(extfs_buf.data(), extfs_buf.size(), &extfs_len)) {
				if (err) *err = "ss_extfs_save_cnids failed";
				return false;
			}
		} else {
			if (err) *err = "ss_extfs_save_cnids failed";
			return false;
		}
	}
	bw.WriteU32LE((uint32_t)extfs_len);
	if (extfs_len > 0)
		bw.WriteBytes(extfs_buf.data(), extfs_len);

	// S1a 16 KiB displaced private tail [0x00bfc000..0x00c00000) in NATMEM_EMU
	const uint32_t s1a_tail_bytes = (s1_armed && emu_base_u != 0) ? 0x4000u : 0u;
	bw.WriteU32LE(s1a_tail_bytes);
	if (s1a_tail_bytes > 0) {
		const uint8_t *tail_src =
		    reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(emu_base_u + 0x00bfc000ull));
		bw.WriteBytes(tail_src, s1a_tail_bytes);
	}

	// L4 extended cursor state ("VIDC" sub-block). Pre-L4 snapshots omit this tail.
	DeviceStateWriter cw;
	if (!cw.BeginBlock(DeviceStateTag('V', 'I', 'D', 'C'), 1u)) {
		if (err) *err = "failed starting VIDC cursor sub-block";
		return false;
	}
	const bool ext_cursor_valid = cursor_image_snap.valid &&
	                              cursor_image_snap.width > 0 &&
	                              cursor_image_snap.width <= NS_HW_CURSOR_MAX_DIM &&
	                              cursor_image_snap.height > 0 &&
	                              cursor_image_snap.height <= NS_HW_CURSOR_MAX_DIM;
	cw.WriteBool(ext_cursor_valid);
	if (ext_cursor_valid) {
		const uint32_t hx = cursor_image_snap.hot_x < cursor_image_snap.width
		                        ? cursor_image_snap.hot_x
		                        : cursor_image_snap.width - 1u;
		const uint32_t hy = cursor_image_snap.hot_y < cursor_image_snap.height
		                        ? cursor_image_snap.hot_y
		                        : cursor_image_snap.height - 1u;
		cw.WriteU32(cursor_image_snap.width);
		cw.WriteU32(cursor_image_snap.height);
		cw.WriteU32(hx);
		cw.WriteU32(hy);
		cw.WriteBool(cursor_image_snap.has_invert);
		const uint32_t npix = cursor_image_snap.width * cursor_image_snap.height;
		for (uint32_t i = 0; i < npix; ++i)
			cw.WriteU32(cursor_image_snap.pixels[i]);
		if (cursor_image_snap.has_invert)
			cw.WriteBytes(cursor_image_snap.invert_mask, cursor_image_snap.height * 4u);
	}
	if (!cw.EndBlock() || !cw.Finalized()) {
		if (err) *err = "failed finalizing VIDC cursor sub-block";
		return false;
	}
	bw.WriteU32LE((uint32_t)cw.Size());
	bw.WriteBytes(cw.Bytes(), cw.Size());

	*out = bw.TakeBytes();
	return true;
}

static bool RestoreHleDriversSection(const TlvSection &sec, bool *emu_split_out,
                                     bool *s1_armed_out,
                                     std::vector<uint8_t> *s1a_tail_out,
                                     const uint8_t *mac_override, std::string *err)
{
	ByteReader br(sec.payload);
	uint32_t ver = 0;
	uint32_t mode_u = 0, sbase = 0, dtype_u = 0;
	uint8_t vact = 0, has_priv = 0;
	if (!br.ReadU32LE(&ver) || (ver < 1u || ver > 3u) ||
	    !br.ReadU32LE(&mode_u) ||
	    !br.ReadU32LE(&sbase) ||
	    !br.ReadU8(&vact) ||
	    !br.ReadU32LE(&dtype_u)) {
		if (err) *err = "malformed kHleDrivers video header";
		return false;
	}

	rgb_color pal[256];
	rgb_color gamma[256];
	for (int i = 0; i < 256; ++i) {
		if (!br.ReadU8(&pal[i].red) || !br.ReadU8(&pal[i].green) || !br.ReadU8(&pal[i].blue)) {
			if (err) *err = "truncated palette in kHleDrivers";
			return false;
		}
	}
	for (int i = 0; i < 256; ++i) {
		if (!br.ReadU8(&gamma[i].red) || !br.ReadU8(&gamma[i].green) || !br.ReadU8(&gamma[i].blue)) {
			if (err) *err = "truncated gamma in kHleDrivers";
			return false;
		}
	}
	uint8 cursor_buf[68];
	if (!br.ReadBytes(cursor_buf, sizeof(cursor_buf)) || !br.ReadU8(&has_priv)) {
		if (err) *err = "truncated cursor/private_data flag in kHleDrivers";
		return false;
	}
	VidLocals priv = {};
	if (has_priv) {
		uint8_t lm = 0, ch = 0, chf = 0, ie = 0;
		uint32_t cx = 0, cy = 0;
		if (!br.ReadU16LE(&priv.saveMode) ||
		    !br.ReadU32LE(&priv.saveData) ||
		    !br.ReadU16LE(&priv.savePage) ||
		    !br.ReadU32LE(&priv.saveBaseAddr) ||
		    !br.ReadU32LE(&priv.gammaTable) ||
		    !br.ReadU32LE(&priv.maxGammaTableSize) ||
		    !br.ReadU32LE(&priv.saveVidParms) ||
		    !br.ReadU8(&lm) ||
		    !br.ReadU8(&ch) ||
		    !br.ReadU32LE(&cx) ||
		    !br.ReadU32LE(&cy) ||
		    !br.ReadU32LE(&priv.cursorVisible) ||
		    !br.ReadU32LE(&priv.cursorSet) ||
		    !br.ReadU8(&chf) ||
		    !br.ReadU8(&priv.cursorHotX) ||
		    !br.ReadU8(&priv.cursorHotY) ||
		    !br.ReadU32LE(&priv.vslServiceID) ||
		    !br.ReadU8(&ie) ||
		    !br.ReadU32LE(&priv.regEntryID)) {
			if (err) *err = "truncated VidLocals in kHleDrivers";
			return false;
		}
		priv.luminanceMapping = lm != 0;
		priv.cursorHardware = ch != 0;
		priv.cursorX = (int32)cx;
		priv.cursorY = (int32)cy;
		priv.cursorHotFlag = chf != 0;
		priv.interruptsEnabled = ie != 0;
	}

	uint32_t sr = 0, ss = 0, ch = 0, mixer = 0, nsrc_u = 0;
	uint8_t mmute = 0, smute = 0, aopen = 0;
	uint32_t mvol = 0, svol = 0, adata = 0;
	if (!br.ReadU32LE(&sr) || !br.ReadU32LE(&ss) || !br.ReadU32LE(&ch) ||
	    !br.ReadU32LE(&mixer) || !br.ReadU32LE(&nsrc_u) ||
	    !br.ReadU8(&mmute) || !br.ReadU32LE(&mvol) ||
	    !br.ReadU8(&smute) || !br.ReadU32LE(&svol) ||
	    !br.ReadU32LE(&adata) || !br.ReadU8(&aopen)) {
		if (err) *err = "truncated audio state in kHleDrivers";
		return false;
	}

	uint8 ether_mac[6] = {};
	std::string ether_mode;
	uint8_t ether_opened = 0;
	uint8_t emu_split = 0;
	uint8_t s1_armed = 0;
	if (!br.ReadBytes(ether_mac, 6) ||
	    !br.ReadString(&ether_mode, 64) ||
	    !br.ReadU8(&ether_opened) ||
	    !br.ReadU8(&emu_split) ||
	    !br.ReadU8(&s1_armed)) {
		if (err) *err = "malformed ether/lowmem tail in kHleDrivers";
		return false;
	}

	std::vector<uint8_t> vid_ndrv, eth_dlpi, extfs_blob, s1a_tail;
	if (ver >= 2u) {
		uint32_t vid_len = 0, eth_len = 0, ext_len = 0, s1a_len = 0;
		if (!br.ReadU32LE(&vid_len) || vid_len > 65536u) {
			if (err) *err = "malformed video NDRV length in kHleDrivers";
			return false;
		}
		vid_ndrv.resize(vid_len);
		if (vid_len > 0 && !br.ReadBytes(vid_ndrv.data(), vid_len)) {
			if (err) *err = "truncated video NDRV payload in kHleDrivers";
			return false;
		}
		if (!br.ReadU32LE(&eth_len) || eth_len > 65536u) {
			if (err) *err = "malformed ether DLPI length in kHleDrivers";
			return false;
		}
		eth_dlpi.resize(eth_len);
		if (eth_len > 0 && !br.ReadBytes(eth_dlpi.data(), eth_len)) {
			if (err) *err = "truncated ether DLPI payload in kHleDrivers";
			return false;
		}
		if (!br.ReadU32LE(&ext_len) || ext_len > 16u * 1024u * 1024u) {
			if (err) *err = "malformed extfs length in kHleDrivers";
			return false;
		}
		extfs_blob.resize(ext_len);
		if (ext_len > 0 && !br.ReadBytes(extfs_blob.data(), ext_len)) {
			if (err) *err = "truncated extfs payload in kHleDrivers";
			return false;
		}
		if (!br.ReadU32LE(&s1a_len) || (s1a_len != 0u && s1a_len != 0x4000u)) {
			if (err) *err = "malformed S1a tail length in kHleDrivers";
			return false;
		}
		s1a_tail.resize(s1a_len);
		if (s1a_len > 0 && !br.ReadBytes(s1a_tail.data(), s1a_len)) {
			if (err) *err = "truncated S1a tail payload in kHleDrivers";
			return false;
		}
	}
	VideoCursorImage ext_cursor = {};
	if (ver >= 3u) {
		uint32_t ext_cursor_len = 0;
		if (!br.ReadU32LE(&ext_cursor_len) || ext_cursor_len > 16384u) {
			if (err) *err = "malformed VIDC cursor length in kHleDrivers";
			return false;
		}
		std::vector<uint8_t> ext_cursor_buf(ext_cursor_len);
		if (ext_cursor_len > 0 && !br.ReadBytes(ext_cursor_buf.data(), ext_cursor_len)) {
			if (err) *err = "truncated VIDC cursor payload in kHleDrivers";
			return false;
		}
		if (ext_cursor_len > 0) {
			DeviceStateReader cr(ext_cursor_buf.data(), ext_cursor_buf.size());
			DeviceStateReader sub;
			if (!cr.ReadBlock(DeviceStateTag('V', 'I', 'D', 'C'), 1u, &sub) || !cr.ExpectEOF()) {
				if (err) *err = "malformed VIDC cursor sub-block in kHleDrivers";
				return false;
			}
			bool valid = false;
			if (!sub.ReadBool(&valid)) {
				if (err) *err = "truncated VIDC valid flag in kHleDrivers";
				return false;
			}
			if (valid) {
				uint32_t w = 0, h = 0, hx = 0, hy = 0;
				bool has_inv = false;
				if (!sub.ReadU32(&w) || !sub.ReadU32(&h) ||
				    !sub.ReadU32(&hx) || !sub.ReadU32(&hy) ||
				    !sub.ReadBool(&has_inv) ||
				    w == 0 || w > NS_HW_CURSOR_MAX_DIM ||
				    h == 0 || h > NS_HW_CURSOR_MAX_DIM ||
				    hx >= w || hy >= h) {
					if (err) *err = "invalid VIDC cursor dimensions/hotspot in kHleDrivers";
					return false;
				}
				ext_cursor.valid = true;
				ext_cursor.width = w;
				ext_cursor.height = h;
				ext_cursor.hot_x = hx;
				ext_cursor.hot_y = hy;
				ext_cursor.has_invert = has_inv;
				const uint32_t npix = w * h;
				for (uint32_t i = 0; i < npix; ++i) {
					if (!sub.ReadU32(&ext_cursor.pixels[i])) {
						if (err) *err = "truncated VIDC cursor pixels in kHleDrivers";
						return false;
					}
				}
				if (has_inv && !sub.ReadBytes(ext_cursor.invert_mask, h * 4u)) {
					if (err) *err = "truncated VIDC invert mask in kHleDrivers";
					return false;
				}
			}
			if (!sub.ExpectEOF()) {
				if (err) *err = "trailing bytes in VIDC cursor sub-block";
				return false;
			}
		}
	}
	if (!br.AtEnd()) {
		if (err) *err = "trailing bytes in kHleDrivers";
		return false;
	}

	if (ether_mode != NormalizedNetworkMode()) {
		if (err) *err = "network mode mismatch in kHleDrivers";
		return false;
	}

	// Commit video state and switch host display mode BEFORE caller writes vram.bin.
	const int32_t old_mode = cur_mode;
	const int32_t mode_i = (int32_t)mode_u;
	if (mode_i >= 0 && mode_i < NS_VMODES_CAPACITY && VModes[mode_i].viType != DIS_INVALID) {
		cur_mode = mode_i;
		if (cur_mode != old_mode) {
			if (!VideoSwitchToCurrentModeForSnapshot()) {
				if (err) *err = "VideoSwitchToCurrentModeForSnapshot failed";
				return false;
			}
		}
	}
	screen_base = sbase;
	video_activated = (vact != 0);
	display_type = (int32_t)dtype_u;
	memcpy(mac_pal, pal, sizeof(mac_pal));
	memcpy(mac_gamma, gamma, sizeof(mac_gamma));
	VideoCommitCursorState(ext_cursor, cursor_buf);
	if (has_priv) {
		if (!private_data)
			private_data = new VidLocals;
		*private_data = priv;
	} else if (private_data) {
		delete private_data;
		private_data = nullptr;
	}
	if (!vid_ndrv.empty() && !VideoLoadNdrvSnapshotState(vid_ndrv.data(), vid_ndrv.size())) {
		if (err) *err = "VideoLoadNdrvSnapshotState failed";
		return false;
	}
	video_set_palette();
	// The ATI guest drivers never fill mac_gamma, so theirs is all zero. Publishing it
	// would map every presented pixel to black after a restore (#314).
	const std::string adapter = ActiveRuntimeGraphicsAdapter();
	if (adapter != "r100" && adapter != "rage128")
		video_set_gamma(256);
	if (video_can_change_cursor())
		video_set_cursor();

	// Commit audio state (honoring nosound and avoiding redundant SDL reopens).
	const bool nosound = PrefsFindBool("nosound");
	AudioStatus.mixer = mixer;
	AudioStatus.num_sources = (int32_t)nsrc_u;
	audio_data = adata;
	if (!nosound && aopen != 0) {
		if (AudioStatus.sample_rate != sr) {
			for (size_t i = 0; i < audio_sample_rates.size(); ++i) {
				if (audio_sample_rates[i] == sr) {
					audio_set_sample_rate((int)i);
					break;
				}
			}
		}
		if (AudioStatus.sample_size != ss) {
			for (size_t i = 0; i < audio_sample_sizes.size(); ++i) {
				if (audio_sample_sizes[i] == ss) {
					audio_set_sample_size((int)i);
					break;
				}
			}
		}
		if (AudioStatus.channels != ch) {
			for (size_t i = 0; i < audio_channel_counts.size(); ++i) {
				if (audio_channel_counts[i] == ch) {
					audio_set_channels((int)i);
					break;
				}
			}
		}
	} else {
		if (audio_open) {
			AudioExit();
		}
		AudioStatus.sample_rate = sr;
		AudioStatus.sample_size = ss;
		AudioStatus.channels = ch;
		audio_open = false;
	}
	audio_set_main_mute(mmute != 0);
	audio_set_main_volume(mvol);
	audio_set_speaker_mute(smute != 0);
	audio_set_speaker_volume(svol);

	// Commit ether state
	if (!eth_dlpi.empty()) {
		if (!EtherLoadSnapshotState(eth_dlpi.data(), eth_dlpi.size(), mac_override)) {
			if (err) *err = "EtherLoadSnapshotState failed";
			return false;
		}
	}
	if (mac_override)
		EtherSetMacAddress(mac_override);
	else
		EtherSetMacAddress(ether_mac);
	ether_driver_opened = (ether_opened != 0);

	// Commit ExtFS CNID table
	if (!extfs_blob.empty() && !ss_extfs_load_cnids(extfs_blob.data(), extfs_blob.size())) {
		if (err) *err = "ss_extfs_load_cnids failed";
		return false;
	}

	if (emu_split_out)
		*emu_split_out = (emu_split != 0);
	if (s1_armed_out)
		*s1_armed_out = (s1_armed != 0);
	if (s1a_tail_out)
		*s1a_tail_out = std::move(s1a_tail);
	return true;
}

static bool SerializeStorageMetaSection(const std::vector<RuntimeDiskEntry> &disks,
                                        std::vector<uint8_t> *out)
{
	ByteWriter bw;
	bw.WriteU32LE(1u); // version
	bw.WriteU32LE((uint32_t)disks.size());
	for (const auto &d : disks) {
		bw.WriteString(d.role);
		bw.WriteString(d.kind);
		bw.WriteU8(d.read_only ? 1u : 0u);
		bw.WriteU8(d.mounted ? 1u : 0u);
	}
	*out = bw.TakeBytes();
	return true;
}

static bool VerifyStorageMetaSection(const TlvSection &sec,
                                     const std::vector<RuntimeDiskEntry> &runtime_disks,
                                     std::string *err)
{
	ByteReader br(sec.payload);
	uint32_t ver = 0, count = 0;
	if (!br.ReadU32LE(&ver) || ver != 1u || !br.ReadU32LE(&count)) {
		if (err) *err = "malformed kStorageMeta header";
		return false;
	}
	if (count != runtime_disks.size()) {
		if (err) *err = "storage backend count mismatch between snapshot and runtime";
		return false;
	}
	for (uint32_t i = 0; i < count; ++i) {
		std::string role, kind;
		uint8_t ro = 0, mounted = 0;
		if (!br.ReadString(&role, 256) || !br.ReadString(&kind, 256) ||
		    !br.ReadU8(&ro) || !br.ReadU8(&mounted)) {
			if (err) *err = "truncated kStorageMeta entry";
			return false;
		}
		if (role != runtime_disks[i].role || kind != runtime_disks[i].kind ||
		    (ro != 0) != runtime_disks[i].read_only ||
		    (mounted != 0) != runtime_disks[i].mounted) {
			if (err) *err = "storage backend metadata mismatch for role " + role;
			return false;
		}
	}
	if (!br.AtEnd()) {
		if (err) *err = "trailing bytes in kStorageMeta";
		return false;
	}
	return true;
}

static bool SaveSnapshotInternal(const char *output_dir, int clock_policy_mode,
                                 bool preexec_mode,
                                 char *json_out, size_t json_cap)
{
	const auto t0 = std::chrono::steady_clock::now();
	auto fail = [&](const std::string &reason) -> bool {
		fprintf(stderr, "[SNAPSHOT-SAVE] status=refused reason=%s\n", reason.c_str());
		fflush(stderr);
		WriteSaveErrorJson(json_out, json_cap, reason);
		return false;
	};

	if (!output_dir || !output_dir[0])
		return fail("empty output_dir");
	if ((clock_policy_mode & ~3) != 0)
		return fail("invalid clock_policy_mode flags (bit0=resync_rtc, bit1=keep_quiesced)");
#if EMULATED_PPC
	// GPU context and drawable state live in the host process, outside the snapshot.
	if (ns_unclassic_snapshot_blocked())
		return fail("Turn off UnClassic before saving a session.");
	if (const char *reason = ns_host_services().snapshot_block_reason(false))
		return fail(reason);
	if (OpenGLSpikeEnabled())
		return fail("Hosted OpenGL is enabled. Turn it off before saving a session.");
	if (MachineExperimentalCore99G4Enabled())
		return fail("Experimental single-CPU Core99 G4 topology is enabled. Turn it off before saving a session.");
	if (MachineExperimentalTauEnabled())
		return fail("Experimental PowerPC 7400 TAU is enabled. Turn it off before saving a session.");
#endif
	if (const char *os93_startup = getenv("NS_OS93_STARTUP")) {
		if (os93_startup[0] != '\0')
			return fail("Finish 9.3 setup before saving or suspending a session.");
	}
	const bool resync_rtc = (clock_policy_mode & 1) != 0;
	const bool keep_quiesced = (clock_policy_mode & 2) != 0;
	if (!MachineProfileIsNewWorld())
		return fail("Mac snapshot requires a NewWorld machine profile");
	if (!g_host_registered || !g_host.newworld_machine)
		return fail("NewWorld Mac runtime is not registered");
	if (!RAMBaseHost || RAMSize == 0)
		return fail("guest RAM is not mapped");

	bool was_already_sleeping = false;
	bool sleep_acquired = false;
	bool clock_frozen_here = false;

	struct QuiesceGuard {
		bool *sleep_acquired;
		bool *clock_frozen;
		~QuiesceGuard() {
			if (*clock_frozen && g_host.clock_freeze_set)
				g_host.clock_freeze_set(false);
			if (*sleep_acquired && g_host.vm_sleep_set)
				g_host.vm_sleep_set(false, "snapshot-save-done", 5000u);
		}
	} guard{&sleep_acquired, &clock_frozen_here};

	if (!preexec_mode) {
		was_already_sleeping = ns_vm_sleep_is_active();
		if (!was_already_sleeping) {
			if (!g_host.vm_sleep_set || !g_host.vm_sleep_set(true, "snapshot-save", 5000u))
				return fail("failed to quiesce CPU via vm_sleep_set");
			sleep_acquired = true;
		}
		if (g_host.scheduler_drain)
			g_host.scheduler_drain();
		if (ss_ppc_cpu_execute_depth() != 1)
			return fail("CPU is not parked at execute_depth == 1");
		if (g_host.clock_freeze_set) {
			g_host.clock_freeze_set(true);
			clock_frozen_here = true;
		}
	}

	if (g_host.newworld_machine->HasInFlightDMA())
		return fail("refused: NewWorld device has in-flight DMA");
	if (ss_extfs_has_open_handles())
		return fail("refused: ExtFS has open host file handles");

	if (!SysFlushAll())
		return fail("failed to flush writable HLE disk backends");
	if (!g_host.newworld_machine->FlushWritableStorage())
		return fail("failed to flush writable NewWorld storage backends");
	// Advancing the watchdog checkpoint on failure would suppress its retry.
	if (!SaveXPRAM())
		return fail("failed to save XPRAM");
	if (g_host.last_xpram && g_host.last_xpram_size == (size_t)XPRAM_SIZE)
		memcpy(g_host.last_xpram, XPRAM, XPRAM_SIZE);

	// 1. Capture lowmem clock counters & VirtClock/GuestClock FIRST before
	//    ss_ppc_cpu_save() touches VirtClockTB/VirtClockReadDEC counters.
	const uint64_t emu_base_u = g_host.emu_lowmem_base ? g_host.emu_lowmem_base() : 0;
	const uint8_t *emu_lowmem_src = emu_base_u
	    ? reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(emu_base_u))
	    : RAMBaseHost;
	std::vector<uint8_t> emu_lowmem_copy(kEmuLowmemPayloadBytes);
	memcpy(emu_lowmem_copy.data(), emu_lowmem_src, kEmuLowmemPayloadBytes);

	const uint32_t ticks_16a = ReadBE32(emu_lowmem_copy.data() + 0x16au);
	const uint32_t mac_time_20c = ReadBE32(emu_lowmem_copy.data() + 0x20cu);
	const uint64_t saved_guest_now_ns = g_host.virt_clock_guest_now_ns
	    ? g_host.virt_clock_guest_now_ns()
	    : 0;

	std::string sec_err;
	std::vector<uint8_t> clocks_payload;
	if (!SerializeClocksSection(ticks_16a, mac_time_20c, saved_guest_now_ns, &clocks_payload, &sec_err))
		return fail(sec_err);

	// 2. Capture CPU + exc_core via ss_ppc_cpu_capture_struct so we also get
	//    the exact canonical tb_raw without a second VirtClockTB call.
	SsPpcCpuSnapshot cpu_snap;
	if (!ss_ppc_cpu_capture_struct(&cpu_snap))
		return fail("ss_ppc_cpu_capture_struct failed");
	const uint64_t tb_raw = ((uint64_t)cpu_snap.tbu << 32) | (uint64_t)cpu_snap.tbl;

	std::vector<uint8_t> cpu_payload(ss_snapshot_cpu_wire_size());
	size_t cpu_len = 0;
	if (!ss_snapshot_cpu_encode(&cpu_snap, cpu_payload.data(), cpu_payload.size(), &cpu_len))
		return fail("ss_snapshot_cpu_encode failed");
	cpu_payload.resize(cpu_len);

	// 3. Capture MMU + vm_shadow_map + Coherent/HEAVY glue apertures
	size_t mmu_len = 0;
	if (!ss_mmu_save(nullptr, 0, &mmu_len) || mmu_len == 0)
		return fail("ss_mmu_save size query failed");
	std::vector<uint8_t> mmu_raw(mmu_len);
	size_t mmu_written = 0;
	if (!ss_mmu_save(mmu_raw.data(), mmu_raw.size(), &mmu_written) || mmu_written != mmu_len)
		return fail("ss_mmu_save failed");

	std::vector<uint8_t> vmsh_raw(ss_snapshot_vm_shadow_wire_size());
	size_t vmsh_len = 0;
	if (!ss_vm_shadow_save(vmsh_raw.data(), vmsh_raw.size(), &vmsh_len))
		return fail("ss_vm_shadow_save failed");
	vmsh_raw.resize(vmsh_len);

	size_t glue_ap_len = 0;
	if (!ss_snapshot_glue_apertures_save(nullptr, 0, &glue_ap_len) || glue_ap_len == 0)
		return fail("ss_snapshot_glue_apertures_save size query failed");
	std::vector<uint8_t> glue_ap_raw(glue_ap_len);
	size_t glue_ap_written = 0;
	if (!ss_snapshot_glue_apertures_save(glue_ap_raw.data(), glue_ap_raw.size(), &glue_ap_written) ||
	    glue_ap_written != glue_ap_len)
		return fail("ss_snapshot_glue_apertures_save failed");

	ByteWriter mmu_bw;
	mmu_bw.WriteU32LE((uint32_t)mmu_raw.size());
	mmu_bw.WriteBytes(mmu_raw.data(), mmu_raw.size());
	mmu_bw.WriteU32LE((uint32_t)vmsh_raw.size());
	mmu_bw.WriteBytes(vmsh_raw.data(), vmsh_raw.size());
	mmu_bw.WriteU32LE((uint32_t)glue_ap_written);
	mmu_bw.WriteBytes(glue_ap_raw.data(), glue_ap_written);
	std::vector<uint8_t> mmu_payload = mmu_bw.TakeBytes();

	// 4. Capture PseudoKernel state (variable size: query length first)
	size_t pk_len = 0;
	if (!ss_pk_save(nullptr, 0, &pk_len) || pk_len == 0)
		return fail("ss_pk_save size query failed");
	std::vector<uint8_t> pk_payload(pk_len);
	size_t pk_written = 0;
	if (!ss_pk_save(pk_payload.data(), pk_payload.size(), &pk_written) || pk_written != pk_len)
		return fail("ss_pk_save encode failed");

	// 5. Capture NewWorld devices + GMAC + PCI + ATI
	std::vector<uint8_t> devices_payload;
	if (!SerializeDevicesSection(&devices_payload, &sec_err))
		return fail(sec_err);

	// 6. Capture HLE drivers
	std::vector<uint8_t> hle_payload;
	if (!SerializeHleDriversSection(&hle_payload, &sec_err))
		return fail(sec_err);

	// 7. Storage metadata & disk clones / hashes
	std::string disk_error;
	const std::vector<RuntimeDiskEntry> runtime_disks = CollectRuntimeDisks(&disk_error);
	if (!disk_error.empty())
		return fail(disk_error);
	std::vector<uint8_t> storage_payload;
	SerializeStorageMetaSection(runtime_disks, &storage_payload);

	BundleWriteInput input;
	SnapshotManifest &m = input.manifest_template;
	m.format_version = kFormatVersion;
	m.build_id = DefaultBuildId();
	m.profile = MachineProfileName(CurrentMachineProfile());
	m.rom_digest_sha256 = !g_raw_rom_sha256.empty()
	    ? g_raw_rom_sha256
	    : Sha256Hex(ROMBaseHost, ROM_SIZE);
	m.rom_version = ActiveRomVersionString();
	m.machine_form_factor = ActiveMachineFormFactor();
	if (MachineCapabilityIsEnhanced()) {
		m.machine_capability = "enhanced";
	}
	m.pvr = PVR;
	const std::string active_graphics_adapter = ActiveRuntimeGraphicsAdapter();
	if (active_graphics_adapter == "sheepstation") {
		m.graphics_adapter = active_graphics_adapter;
		m.graphics_capability_version =
		    ActiveRuntimeGraphicsCapabilityVersion(active_graphics_adapter);
	}
	m.ram_size_bytes = RAMSize;
	m.ram_page_size = (uint64_t)getpagesize();
	m.ram_offset = RAMBase;

	m.clock_policy.mode = resync_rtc
	    ? ClockPolicyMode::kResyncRtc
	    : ClockPolicyMode::kFrozen;
	m.clock_policy.ticks_16a = ticks_16a;
	m.clock_policy.mac_time_20c = mac_time_20c;
	m.clock_policy.tb_raw = tb_raw;

	if (g_host.newworld_machine && g_host.newworld_machine->gmac_enabled()) {
		memcpy(m.network.mac_address.data(), g_host.newworld_machine->gmac().mac_addr, 6);
	} else {
		uint8 emac[6] = {};
		EtherGetMacAddress(emac);
		memcpy(m.network.mac_address.data(), emac, 6);
	}
	m.network.mode = NormalizedNetworkMode();

	uint8_t *vram_ptr = nullptr;
	size_t vram_size = 0;
	VramDescriptor vram_desc;
	if (!ResolveActiveVramBuffer(&vram_ptr, &vram_size, &vram_desc))
		return fail("active VRAM framebuffer is unavailable");
	m.ram_layout.vram = vram_desc;

	input.ram_data = RAMBaseHost;
	input.ram_size = RAMSize;
	input.emu_lowmem_data = emu_lowmem_copy.data();
	input.emu_lowmem_size = emu_lowmem_copy.size();
	input.pad_emu_lowmem_to_page = true;
	input.nvram_data = XPRAM;
	input.nvram_size = XPRAM_SIZE;
	input.vram_data = vram_ptr;
	input.vram_size = vram_size;

	for (const auto &d : runtime_disks) {
		if (!d.read_only && d.mounted) {
			DiskCloneSpec spec;
			spec.src_host_path = d.host_path;
			// The app swaps a clone into the active image before the engine sees
			// its bytes. Slot zero can change from Work to Library between runs.
			// Match the managed filename in snapshots.rs before that swap, while
			// allowing the enclosing Mac bundle to move. The tag is provenance,
			// not a substitute for checking the image digest at restore.
			std::string suffix;
			if (d.kind == "hle_disk") {
				const std::string name = d.host_path.substr(d.host_path.find_last_of('/') + 1);
				suffix = "-" + Sha256Hex(name.data(), name.size());
			}
			spec.bundle_rel_path = "disks/" + d.role + suffix + ".img";
			spec.role = d.role;
			spec.read_only = false;
			spec.mounted = true;
			input.disk_clones.push_back(std::move(spec));
		} else {
			DiskDescriptor dd;
			dd.role = d.role;
			dd.path = d.host_path;
			dd.read_only = d.read_only;
			dd.mounted = d.mounted;
			if (!Sha256File(d.host_path, &dd.sha256, &dd.size_bytes, &sec_err))
				return fail("failed to hash disk " + d.role + ": " + sec_err);
			m.disks.push_back(std::move(dd));
		}
	}

	std::vector<uint8_t> native_nvram_banks;
	if (!ns_nvram::native_wire_save_banks(&native_nvram_banks))
		return fail("failed to capture Core99 native NVRAM flash banks");

	input.state_sections.emplace_back(SectionId::kCpuPpc, 1u, std::move(cpu_payload));
	input.state_sections.emplace_back(SectionId::kMmuState, 1u, std::move(mmu_payload));
	input.state_sections.emplace_back(SectionId::kNkPk, 1u, std::move(pk_payload));
	input.state_sections.emplace_back(SectionId::kClocks, 1u, std::move(clocks_payload));
	input.state_sections.emplace_back(SectionId::kDevices, 1u, std::move(devices_payload));
	input.state_sections.emplace_back(SectionId::kHleDrivers, 1u, std::move(hle_payload));
	input.state_sections.emplace_back(SectionId::kStorageMeta, 1u, std::move(storage_payload));
	if (!native_nvram_banks.empty()) {
		input.state_sections.emplace_back(SectionId::kNativeNvram, 1u, std::move(native_nvram_banks));
	}

	SnapshotManifest written;
	std::string write_err;
	if (!VmSnapshotWriteBundle(output_dir, input, &written, &write_err))
		return fail(write_err);

	if (keep_quiesced && !preexec_mode) {
		// Leave CPU parked via vm_sleep_set so the guest executes zero more
		// instructions before suspend-to-disk terminates the emulator process.
		sleep_acquired = false;
	}

	const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	    std::chrono::steady_clock::now() - t0).count();
	fprintf(stderr,
	        "[SNAPSHOT-SAVE] status=ok path=%s digest=%s ram_mb=%u disks=%zu clock_policy=%s keep_quiesced=%d ms=%lld\n",
	        output_dir,
	        written.snapshot_digest.c_str(),
	        (unsigned)(RAMSize / (1024u * 1024u)),
	        written.disks.size(),
	        ClockPolicyModeName(written.clock_policy.mode),
	        keep_quiesced ? 1 : 0,
	        (long long)elapsed_ms);
	fflush(stderr);
	WriteSaveOkJson(json_out, json_cap, output_dir, written.snapshot_uuid, written.snapshot_digest);
	return true;
}

static const TlvSection *FindSection(const std::vector<TlvSection> &sections,
                                      SectionId id)
{
	for (const auto &s : sections) {
		if (s.id == id)
			return &s;
	}
	return nullptr;
}

static const TlvSection *RequireSection(const std::vector<TlvSection> &sections,
                                        SectionId id, std::string *err)
{
	if (const TlvSection *s = FindSection(sections, id))
		return s;
	if (err)
		*err = std::string("missing required TLV section: ") + SectionIdName(id);
	return nullptr;
}

static bool CheckSectionSchemaVersions(const std::vector<TlvSection> &sections,
                                       std::string *err)
{
	static const SectionId kRequiredSections[] = {
		SectionId::kCpuPpc,
		SectionId::kMmuState,
		SectionId::kNkPk,
		SectionId::kClocks,
		SectionId::kDevices,
		SectionId::kHleDrivers,
		SectionId::kStorageMeta,
	};
	for (SectionId id : kRequiredSections) {
		const TlvSection *sec = RequireSection(sections, id, err);
		if (!sec)
			return false;
		if (sec->schema_version != 1u) {
			if (err) {
				*err = std::string("unsupported TLV section schema_version for ") +
				       SectionIdName(sec->id) + ": got " +
				       std::to_string(sec->schema_version) + ", expected 1";
			}
			return false;
		}
	}
	if (const TlvSection *nvram_sec = FindSection(sections, SectionId::kNativeNvram)) {
		if (nvram_sec->schema_version != 1u) {
			if (err) {
				*err = std::string("unsupported TLV section schema_version for ") +
				       SectionIdName(nvram_sec->id) + ": got " +
				       std::to_string(nvram_sec->schema_version) + ", expected 1";
			}
			return false;
		}
	}
	return true;
}

static std::atomic<bool> g_was_restore_launch{false};
static std::atomic<bool> g_restore_completed{false};

} // namespace

void ss_snapshot_register_host(const SsSnapshotRuntimeHost *host)
{
	if (!host)
		return;
	g_host = *host;
	g_host_registered = true;
}

extern "C" bool ss_snapshot_is_restoring(void)
{
	return g_cfg.restoring;
}

extern "C" const char *ss_snapshot_restore_dir(void)
{
	return g_cfg.restoring ? g_cfg.restore_dir.c_str() : nullptr;
}

extern "C" const char *ss_snapshot_park_and_resave_dir(void)
{
	return g_cfg.park_and_resave_dir.empty() ? nullptr : g_cfg.park_and_resave_dir.c_str();
}

extern "C" void ss_snapshot_configure_from_cli_and_env(const char *cli_restore_dir)
{
	g_cfg = RuntimeSnapshotConfig();
	g_restore = LoadedRestoreBundle();
	g_was_restore_launch.store(false, std::memory_order_release);
	g_restore_completed.store(false, std::memory_order_release);

	const char *chosen = nullptr;
	if (cli_restore_dir && cli_restore_dir[0] != '\0') {
		chosen = cli_restore_dir;
	} else {
		const char *env_dir = getenv("NS_RESTORE_SNAPSHOT");
		if (env_dir && env_dir[0] != '\0')
			chosen = env_dir;
	}
	if (!chosen)
		return;

	g_cfg.restoring = true;
	g_was_restore_launch.store(true, std::memory_order_release);
	g_cfg.restore_dir = chosen;

	const char *mmap_env = getenv("NS_SNAPSHOT_RAM_MMAP");
	if (mmap_env && strcmp(mmap_env, "0") == 0)
		g_cfg.ram_mmap_requested = false;
	else
		g_cfg.ram_mmap_requested = true;

	const char *rtc_env = getenv("NS_RESTORE_RTC_RESYNC");
	if (rtc_env && rtc_env[0] != '\0') {
		if (strcmp(rtc_env, "1") == 0)
			g_cfg.rtc_resync_override = 1;
		else if (strcmp(rtc_env, "0") == 0)
			g_cfg.rtc_resync_override = 0;
	}

	const char *mac_env = getenv("NS_RESTORE_MAC");
	if (mac_env && mac_env[0] != '\0') {
		g_cfg.has_mac_override = true;
		g_cfg.mac_override_raw = mac_env;
	}

	const char *resave_env = getenv("NS_RESTORE_PARK_AND_RESAVE");
	if (resave_env && resave_env[0] != '\0')
		g_cfg.park_and_resave_dir = resave_env;
}

extern "C" void ss_snapshot_record_raw_rom_digest(const void *rom_data, size_t rom_size)
{
	if (!rom_data || rom_size == 0)
		return;
	g_raw_rom_sha256 = Sha256Hex(rom_data, rom_size);
}

extern "C" bool ss_snapshot_prepare_restore_early(void)
{
	if (!g_cfg.restoring)
		return true;

#if EMULATED_PPC
	if (ns_unclassic_snapshot_blocked()) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=Turn off UnClassic before restoring a session.\n");
		return false;
	}
	if (const char *reason = ns_host_services().snapshot_block_reason(true)) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=%s\n", reason);
		fflush(stderr);
		return false;
	}
	if (OpenGLSpikeEnabled()) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=Hosted OpenGL is enabled. Turn it off before restoring a session.\n");
		fflush(stderr);
		return false;
	}
	if (MachineExperimentalCore99G4Enabled()) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=Experimental single-CPU Core99 G4 topology is enabled. Turn it off before restoring a session.\n");
		fflush(stderr);
		return false;
	}
	if (MachineExperimentalTauEnabled()) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=Experimental PowerPC 7400 TAU is enabled. Turn it off before restoring a session.\n");
		fflush(stderr);
		return false;
	}
#endif

	g_restore.restore_start = std::chrono::steady_clock::now();

	if (g_cfg.has_mac_override) {
		if (!ParseMacAddress(g_cfg.mac_override_raw, &g_cfg.mac_override)) {
			fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=invalid NS_RESTORE_MAC='%s'\n",
			        g_cfg.mac_override_raw.c_str());
			fflush(stderr);
			return false;
		}
	}

	std::string err;
	// Pass verify_bundled_disks=false: the restored emulator never opens
	// bundle/disks/*.img; ss_snapshot_verify_runtime_compat() unconditionally
	// verifies full SHA-256 + size of every attached runtime disk against
	// manifest.disks[i].sha256 (which is itself bound by snapshot_digest), so
	// skipping the unused template copy cuts restore I/O in half without
	// weakening tamper detection.
	if (!VmSnapshotVerifyBundleIntegrity(g_cfg.restore_dir, &g_restore.manifest,
	                                     &g_restore.sections, &err,
	                                     /*verify_bundled_disks=*/false)) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=%s\n", err.c_str());
		fflush(stderr);
		return false;
	}

	g_restore.loaded = true;
	return true;
}

extern "C" bool ss_snapshot_check_ram_geometry(uint64_t ram_size, uint64_t ram_offset)
{
	if (!g_cfg.restoring)
		return true;
	if (!g_restore.loaded) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=bundle not verified before RAM check\n");
		fflush(stderr);
		return false;
	}
	if (ram_size != g_restore.manifest.ram_size_bytes) {
		fprintf(stderr,
		        "[SNAPSHOT-RESTORE] status=refused reason=RAM size mismatch (runtime=%llu snapshot=%llu)\n",
		        (unsigned long long)ram_size,
		        (unsigned long long)g_restore.manifest.ram_size_bytes);
		fflush(stderr);
		return false;
	}
	if (ram_offset != g_restore.manifest.ram_offset) {
		fprintf(stderr,
		        "[SNAPSHOT-RESTORE] status=refused reason=RAM offset mismatch (runtime=0x%llx snapshot=0x%llx)\n",
		        (unsigned long long)ram_offset,
		        (unsigned long long)g_restore.manifest.ram_offset);
		fflush(stderr);
		return false;
	}
	return true;
}

extern "C" bool ss_snapshot_map_ram(void *ram_base_host, size_t ram_size)
{
	if (!g_cfg.restoring)
		return true;
	if (!g_restore.loaded || !ram_base_host || ram_size != g_restore.manifest.ram_size_bytes) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=invalid RAM target for snapshot map\n");
		fflush(stderr);
		return false;
	}

	const std::string ram_path = JoinPath(g_cfg.restore_dir, kRamFilename);
	int fd = open(ram_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=cannot open %s: %s\n",
		        ram_path.c_str(), strerror(errno));
		fflush(stderr);
		return false;
	}

	const size_t page_size = (size_t)getpagesize();
	const bool aligned = (page_size > 0) &&
	                     ((reinterpret_cast<uintptr_t>(ram_base_host) % page_size) == 0) &&
	                     ((ram_size % page_size) == 0);

	if (g_cfg.ram_mmap_requested && aligned) {
#if !EMULATED_PPC
		void *mapped = mmap(ram_base_host, ram_size, PROT_READ | PROT_WRITE | PROT_EXEC,
		                    MAP_PRIVATE | MAP_FIXED, fd, 0);
		if (mapped == MAP_FAILED) {
			mapped = mmap(ram_base_host, ram_size, PROT_READ | PROT_WRITE,
			              MAP_PRIVATE | MAP_FIXED, fd, 0);
		}
#else
		void *mapped = mmap(ram_base_host, ram_size, PROT_READ | PROT_WRITE,
		                    MAP_PRIVATE | MAP_FIXED, fd, 0);
#endif
		close(fd);
		if (mapped != ram_base_host) {
			fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=mmap(MAP_PRIVATE|MAP_FIXED) of ram.bin failed: %s\n",
			        strerror(errno));
			fflush(stderr);
			return false;
		}
		g_restore.used_ram_mmap = true;
		return true;
	}

	std::string err;
	const bool ok = PreadExactAt(fd, ram_base_host, ram_size, 0, &err);
	close(fd);
	if (!ok) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=pread ram.bin failed: %s\n",
		        err.c_str());
		fflush(stderr);
		return false;
	}
	g_restore.used_ram_mmap = false;
	return true;
}

extern "C" bool ss_snapshot_repair_arena_after_map(void *ram_base_host, size_t ram_size,
                                                   uint32_t arena_offset, size_t arena_size)
{
	if (!g_cfg.restoring)
		return true;
	if (!g_restore.loaded || !ram_base_host ||
	    (uint64_t)arena_offset + (uint64_t)arena_size > (uint64_t)ram_size) {
		return true;
	}
	const std::string ram_path = JoinPath(g_cfg.restore_dir, kRamFilename);
	int fd = open(ram_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=cannot reopen ram.bin for arena repair: %s\n",
		        strerror(errno));
		fflush(stderr);
		return false;
	}
	std::string err;
	const bool ok = PreadExactAt(fd, static_cast<uint8_t *>(ram_base_host) + arena_offset,
	                             arena_size, (off_t)arena_offset, &err);
	close(fd);
	if (!ok) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=arena repair pread failed: %s\n",
		        err.c_str());
		fflush(stderr);
		return false;
	}
	return true;
}

extern "C" bool ss_snapshot_verify_runtime_compat(void)
{
	if (!g_cfg.restoring)
		return true;
#if EMULATED_PPC
	if (MachineExperimentalCore99G4Enabled()) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=Experimental single-CPU Core99 G4 topology is enabled. Turn it off before restoring a session.\n");
		fflush(stderr);
		return false;
	}
	if (MachineExperimentalTauEnabled()) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=Experimental PowerPC 7400 TAU is enabled. Turn it off before restoring a session.\n");
		fflush(stderr);
		return false;
	}
#endif
	if (!g_restore.loaded) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=bundle not loaded\n");
		fflush(stderr);
		return false;
	}

	RuntimeCompatExpectation expected;
	expected.build_id = DefaultBuildId();
	expected.require_exact_build_id = false;
	expected.profile = MachineProfileName(CurrentMachineProfile());
	expected.rom_digest_sha256 = !g_raw_rom_sha256.empty()
	    ? g_raw_rom_sha256
	    : Sha256Hex(ROMBaseHost, ROM_SIZE);
	expected.rom_version = ActiveRomVersionString();
	expected.machine_form_factor = ActiveMachineFormFactor();
	expected.machine_capability = MachineCapabilityName(CurrentMachineCapability());
	expected.pvr = PVR;
	expected.ram_size_bytes = RAMSize;
	expected.ram_offset = RAMBase;
	expected.check_ram_offset = true;
	expected.host_page_size = (uint64_t)getpagesize();
	expected.network_mode = NormalizedNetworkMode();
	expected.graphics_adapter = ActiveRuntimeGraphicsAdapter();
	expected.graphics_capability_version =
	    ActiveRuntimeGraphicsCapabilityVersion(expected.graphics_adapter);

	// #169: a classic .Disk volume (the Work Disk) normally enters the runtime
	// only at the idle-seam install, long after this check.  When the snapshot
	// holds one, open the image the launch environment names now so it is
	// counted and hashed like every other disk.  Deliberately NOT done for a
	// snapshot without such a role: a session saved before the first install
	// (settle window) must keep restoring with the image left to that install.
	// If no image is named, nothing is attached and the per-role check below
	// refuses with the missing role's name.  Only one image can be named, so a
	// session saved with two such volumes is refused naming the second role.
	g_restore.hle_disk_bind_role.clear();
	for (const auto &sd : g_restore.manifest.disks) {
		if (sd.role.compare(0, 9, "hle_disk_") != 0)
			continue;
		const int attached = ns_disk_classic_restore_preattach();
		if (attached < 0) {
			// Missing, or held open by another process (the open takes an
			// exclusive lock).  Named here; the generic check would only say
			// the role is missing.
			fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=disk '%s' could not be "
			        "opened (missing, or in use by another process)\n", sd.role.c_str());
			fflush(stderr);
			return false;
		}
		if (attached > 0)
			g_restore.hle_disk_bind_role = sd.role;
		break;
	}

	const std::vector<RuntimeDiskEntry> runtime_disks =
	    CollectRuntimeDisks(/*save_error=*/nullptr);
	for (const auto &d : runtime_disks) {
		DiskDescriptor dd;
		dd.role = d.role;
		dd.path = d.host_path;
		dd.read_only = d.read_only;
		dd.mounted = d.mounted;
		// Leave dd.sha256 empty so VmSnapshotVerifyCompat stats + hashes d.host_path.
		expected.disks.push_back(std::move(dd));
	}

	std::string err;
	if (!VmSnapshotVerifyCompat(g_restore.manifest, expected, &err)) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=%s\n", err.c_str());
		fflush(stderr);
		return false;
	}
	if (g_restore.manifest.build_id != expected.build_id) {
		fprintf(stderr,
		        "[SNAPSHOT-RESTORE] cross_build=1 saved_build_id=%s runtime_build_id=%s\n",
		        g_restore.manifest.build_id.c_str(),
		        expected.build_id.c_str());
		fflush(stderr);
	}
	if (!CheckSectionSchemaVersions(g_restore.sections, &err)) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=%s\n", err.c_str());
		fflush(stderr);
		return false;
	}

	const TlvSection *storage_sec = RequireSection(g_restore.sections, SectionId::kStorageMeta, &err);
	if (!storage_sec || !VerifyStorageMetaSection(*storage_sec, runtime_disks, &err)) {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=%s\n", err.c_str());
		fflush(stderr);
		return false;
	}
	return true;
}

extern "C" bool ss_snapshot_complete_restore_on_cpu_thread(uint32_t *entry_pc_out)
{
	if (!g_cfg.restoring)
		return true;

	auto fail_restore = [&](const std::string &reason) -> bool {
		fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=%s\n", reason.c_str());
		fflush(stderr);
		if (g_host.rpc_exit_server)
			g_host.rpc_exit_server();
		_Exit(2);
		return false;
	};

	if (!g_restore.loaded || !g_host_registered || !g_host.newworld_machine)
		return fail_restore("restore runtime not initialized");

	ss_snapshot_reset_glue_state();

	if (g_host.clock_freeze_set)
		g_host.clock_freeze_set(true);

	std::string err;

	// 1. Restore NVRAM (8192 bytes) and native NVRAM wire ownership if armed
	{
		std::vector<uint8_t> nvram_bytes;
		if (!ReadWholeFile(JoinPath(g_cfg.restore_dir, kNvramFilename), &nvram_bytes, &err) ||
		    nvram_bytes.size() != (size_t)XPRAM_SIZE) {
			return fail_restore("failed to load nvram.bin: " + err);
		}
		memcpy(XPRAM, nvram_bytes.data(), XPRAM_SIZE);
		if (g_host.last_xpram && g_host.last_xpram_size == (size_t)XPRAM_SIZE)
			memcpy(g_host.last_xpram, XPRAM, XPRAM_SIZE);
		const TlvSection *native_nvram_sec =
		    FindSection(g_restore.sections, SectionId::kNativeNvram);
		const uint8_t *nbanks = native_nvram_sec ? native_nvram_sec->payload.data() : nullptr;
		const size_t nlen = native_nvram_sec ? native_nvram_sec->payload.size() : 0u;
		if (!ns_nvram::native_wire_restore_active_bank(nbanks, nlen))
			return fail_restore("native NVRAM wire restore failed");
	}

	// 2. Locate all required TLV sections & decode kClocks header
	const TlvSection *cpu_sec = RequireSection(g_restore.sections, SectionId::kCpuPpc, &err);
	const TlvSection *mmu_sec = RequireSection(g_restore.sections, SectionId::kMmuState, &err);
	const TlvSection *pk_sec = RequireSection(g_restore.sections, SectionId::kNkPk, &err);
	const TlvSection *clocks_sec = RequireSection(g_restore.sections, SectionId::kClocks, &err);
	const TlvSection *devices_sec = RequireSection(g_restore.sections, SectionId::kDevices, &err);
	const TlvSection *hle_sec = RequireSection(g_restore.sections, SectionId::kHleDrivers, &err);
	if (!cpu_sec || !mmu_sec || !pk_sec || !clocks_sec || !devices_sec || !hle_sec)
		return fail_restore(err);

	DecodedClocksHeader clocks_hdr;
	if (!PeekClocksHeader(*clocks_sec, &clocks_hdr, &err))
		return fail_restore(err);

	// 3. Phase-1 clock restore BEFORE devices so VirtClock/GuestClock counters match
	//    saved_guest_now_ns when VIA/Cuda/PMU/EventScheduler compute deadlines.
	if (!RestoreClocksFromSection(*clocks_sec, clocks_hdr, &err))
		return fail_restore(err);

	const uint8_t *mac_override_ptr = g_cfg.has_mac_override ? g_cfg.mac_override.data() : nullptr;

	// 4. Restore NewWorld devices (+ GMAC/PCI/ATI)
	if (!RestoreDevicesSection(*devices_sec, clocks_hdr.saved_guest_now_ns, mac_override_ptr, &err))
		return fail_restore(err);

	if (g_cfg.has_mac_override) {
		if (g_host.newworld_machine && g_host.newworld_machine->gmac_enabled())
			GmacSetMacAddress(&g_host.newworld_machine->gmac(), g_cfg.mac_override.data());
		EtherSetMacAddress(g_cfg.mac_override.data());
		std::string mac_str;
		FormatMacAddress(g_cfg.mac_override, &mac_str);
		fprintf(stderr,
		        "[SNAPSHOT-RESTORE] mac_override=%s note=mac-os-ot-may-cache-boot-mac\n",
		        mac_str.c_str());
		fflush(stderr);
	}

	// 5. Restore HLE drivers (switches SDL display mode BEFORE copying vram.bin)
	bool emu_split = false;
	bool s1_armed = false;
	std::vector<uint8_t> s1a_tail;
	if (!RestoreHleDriversSection(*hle_sec, &emu_split, &s1_armed, &s1a_tail, mac_override_ptr, &err))
		return fail_restore(err);

	// 6. Restore VRAM into active mode-matched framebuffer when vram_size > 0
	if (g_restore.manifest.ram_layout.vram.size_bytes > 0) {
		std::vector<uint8_t> vram_bytes;
		if (!ReadWholeFile(JoinPath(g_cfg.restore_dir, kVramFilename), &vram_bytes, &err))
			return fail_restore("failed to load vram.bin: " + err);
		uint8_t *vram_ptr = nullptr;
		size_t vram_size = 0;
		if (!ResolveActiveVramBuffer(&vram_ptr, &vram_size, nullptr))
			return fail_restore("VRAM framebuffer not mapped for restore");
		if (vram_bytes.size() > vram_size)
			return fail_restore("vram.bin exceeds host framebuffer size");
		memcpy(vram_ptr, vram_bytes.data(), vram_bytes.size());
	}
	if (cur_mode >= 0 && cur_mode < NS_VMODES_CAPACITY && VModes[cur_mode].viType != DIS_INVALID) {
		video_set_dirty_area(0, 0, VModes[cur_mode].viXsize, VModes[cur_mode].viYsize);
	}

	// 7. Restore S1a low-memory alias (+ saved 16 KiB [0x00bfc000..0x00c00000) tail)
	//    or legacy split emu_lowmem.bin ONLY when NATMEM_EMU is not unified/coherent.
	const bool emu_coherent = g_host.emu_lowmem_is_coherent ? g_host.emu_lowmem_is_coherent() : true;
	const uint64_t emu_base_u = g_host.emu_lowmem_base ? g_host.emu_lowmem_base() : 0;
	if (s1_armed && g_host.s1_restore_alias) {
		if (!g_host.s1_restore_alias())
			return fail_restore("failed to restore S1a low-memory alias");
		if (!s1a_tail.empty() && emu_base_u != 0) {
			memcpy(reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(emu_base_u + 0x00bfc000ull)),
			       s1a_tail.data(), s1a_tail.size());
		}
	} else if ((emu_split || !emu_coherent) && emu_base_u != 0) {
		std::vector<uint8_t> emu_bytes;
		if (!ReadWholeFile(JoinPath(g_cfg.restore_dir, kEmuLowmemFilename), &emu_bytes, &err) ||
		    emu_bytes.size() < kEmuLowmemPayloadBytes) {
			return fail_restore("failed to load emu_lowmem.bin: " + err);
		}
		memcpy(reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(emu_base_u)),
		       emu_bytes.data(), kEmuLowmemPayloadBytes);
	}

	// Reconcile the resident 2D QuickDraw bridge after Step 7 maps S1a low memory
	// [0..0x00bfc000) to restored ram.bin pages so video_import_table reads the
	// snapshot's probe_active flag accurately: ACCEL=on -> on re-arms state.active=1,
	// while ACCEL=on -> off keeps the safe resident fast-decline leaf (state.active=0).
	VideoReconcileNdrvSnapshotAfterRamRestore();

	// 8. Canonical CPU / MMU / Shadow / PK / Coherent aperture restore order:
	//    1) ss_ppc_cpu_load (establishes SDR1/BATs/SRs/MSR first)
	//    2) ss_mmu_load + ss_vm_shadow_load + ss_pk_load
	//    3) ss_snapshot_glue_apertures_load (DBAT aliases, DTBASE-APERTURE, lowmem/IRP/KDP/EDP redirects, flushes)
	if (!ss_ppc_cpu_load(cpu_sec->payload.data(), cpu_sec->payload.size()))
		return fail_restore("ss_ppc_cpu_load failed");
	{
		ByteReader br(mmu_sec->payload);
		uint32_t mmu_len = 0, vmsh_len = 0, glue_len = 0;
		if (!br.ReadU32LE(&mmu_len) || br.Remaining() < mmu_len)
			return fail_restore("malformed kMmuState (mmu length)");
		std::vector<uint8_t> mmu_bytes(mmu_len);
		if (!br.ReadBytes(mmu_bytes.data(), mmu_len))
			return fail_restore("malformed kMmuState (mmu bytes)");
		if (!br.ReadU32LE(&vmsh_len) || br.Remaining() < vmsh_len)
			return fail_restore("malformed kMmuState (vm_shadow length)");
		std::vector<uint8_t> vmsh_bytes(vmsh_len);
		if (!br.ReadBytes(vmsh_bytes.data(), vmsh_len))
			return fail_restore("malformed kMmuState (vm_shadow bytes)");
		std::vector<uint8_t> glue_bytes;
		if (!br.AtEnd()) {
			if (!br.ReadU32LE(&glue_len) || br.Remaining() != glue_len)
				return fail_restore("malformed kMmuState (glue aperture length)");
			glue_bytes.resize(glue_len);
			if (glue_len > 0 && !br.ReadBytes(glue_bytes.data(), glue_len))
				return fail_restore("malformed kMmuState (glue aperture bytes)");
		}
		if (!br.AtEnd())
			return fail_restore("trailing bytes in kMmuState");

		/* The NanoKernel KDP identity must exist before translation is re-armed:
		 * the restored SDR1 may be a foreign context's (nk_kdp_identity.h). */
		ss_snapshot_glue_seed_nk_identity(glue_bytes.empty() ? NULL : glue_bytes.data(),
		                                  glue_bytes.size());
		if (!ss_mmu_load(mmu_bytes.data(), mmu_bytes.size()))
			return fail_restore("ss_mmu_load failed");
		if (!ss_vm_shadow_load(vmsh_bytes.data(), vmsh_bytes.size()))
			return fail_restore("ss_vm_shadow_load failed");
		if (!ss_pk_load(pk_sec->payload.data(), pk_sec->payload.size()))
			return fail_restore("ss_pk_load failed");
		if (!glue_bytes.empty() && !ss_snapshot_glue_apertures_load(glue_bytes.data(), glue_bytes.size()))
			return fail_restore("ss_snapshot_glue_apertures_load failed");
	}

	// 9. Phase-2 clock restore AFTER ss_ppc_cpu_load so mtspr_dec_writes,
	//    dec_arm_word, dec_pending, and DEC one-shot survive without clearing
	//    device timers scheduled in step 4.
	if (!RestoreClocksFromSection(*clocks_sec, clocks_hdr, &err))
		return fail_restore(err);

	// 10. Apply effective clock policy (NS_RESTORE_RTC_RESYNC overrides manifest)
	ClockPolicyMode effective_clock_mode = g_restore.manifest.clock_policy.mode;
	if (g_cfg.rtc_resync_override == 1)
		effective_clock_mode = ClockPolicyMode::kResyncRtc;
	else if (g_cfg.rtc_resync_override == 0)
		effective_clock_mode = ClockPolicyMode::kFrozen;

	if (effective_clock_mode == ClockPolicyMode::kResyncRtc) {
		const uint32 now_mac = TimeToMacTime(time(NULL));
		TimerReseedRtc(now_mac);
		if (emu_base_u != 0)
			WriteBE32(reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(emu_base_u)) + 0x20cu, now_mac);
		else
			WriteBE32(RAMBaseHost + 0x20cu, now_mac);
		g_host.newworld_machine->cuda().time_delta = 0;
		PmuResyncRTC(&g_host.newworld_machine->pmu());
	} else {
		TimerReseedRtc(clocks_hdr.rtc_mac_now);
	}

	// #169: reconnect the pre-attached Work Disk to the driver already open in
	// the restored guest.  HERE, before the guest runs and before status=ok, and
	// not at the first idle: an unbound driver answers nsDrvErr for a volume the
	// guest believes is mounted, a park-and-resave below would record the disk
	// as not mounted, and once status=ok is reported the app commits its disk
	// swap and can no longer roll a failure back.  Every failure is therefore
	// fatal to the restore.  No guest instruction has run and no HLE translation
	// scope is open, so the bind reads guest memory through the page-resolving
	// reader (DiskRestoreReadGuest), never ReadMacInt*; the CPU, MMU and address
	// apertures it depends on were restored in step 8.
	if (!g_restore.hle_disk_bind_role.empty()) {
		char why[192];
		if (!ns_disk_classic_restore_bind(why, sizeof(why)))
			return fail_restore("disk '" + g_restore.hle_disk_bind_role +
			                    "' cannot be reconnected to the restored guest: " + why);
	}

	const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	    std::chrono::steady_clock::now() - g_restore.restore_start).count();
	std::string mac_log = "none";
	if (g_cfg.has_mac_override)
		FormatMacAddress(g_cfg.mac_override, &mac_log);

	fprintf(stderr,
	        "[SNAPSHOT-RESTORE] status=ok path=%s digest=%s ram_mmap=%d clock_policy=%s mac_override=%s ms=%lld\n",
	        g_cfg.restore_dir.c_str(),
	        g_restore.manifest.snapshot_digest.c_str(),
	        g_restore.used_ram_mmap ? 1 : 0,
	        ClockPolicyModeName(effective_clock_mode),
	        mac_log.c_str(),
	        (long long)elapsed_ms);
	fflush(stderr);

	// Restore EmulOp desktop-ready latch and RPC readiness before Step 11
	// (NS_RESTORE_PARK_AND_RESAVE) so save -> restore -> park-and-resave
	// preserves canonical kClocks without emitting a spurious [READY] line.
	ns_emul_op_on_snapshot_restore(clocks_hdr.guest_desktop_ready);

	// 11. Diagnostic/witness hook: NS_RESTORE_PARK_AND_RESAVE=<dir>
	//     Right here at pre-execution entry (zero guest instructions executed,
	//     clock frozen, zero producers started), write a fresh canonical bundle
	//     and exit 0 cleanly!
	if (!g_cfg.park_and_resave_dir.empty()) {
		char json_buf[2048];
		const int save_policy = (effective_clock_mode == ClockPolicyMode::kResyncRtc) ? 1 : 0;
		ss_ppc_cpu_set_preexec_resave(true);
		const bool ok = SaveSnapshotInternal(g_cfg.park_and_resave_dir.c_str(),
		                                     save_policy, true,
		                                     json_buf, sizeof(json_buf));
		ss_ppc_cpu_set_preexec_resave(false);
		if (g_host.rpc_exit_server)
			g_host.rpc_exit_server();
		fflush(NULL);
		_Exit(ok ? 0 : 2);
	}

	// 12. Live resume: clear restoring mode so future guest Restart behaves normally,
	//     re-anchor frozen RTC right before unfreeze (prevents NS_RTC_CLOCK=host drift),
	//     unfreeze clock, start producers + tick/NVRAM threads, and hand back restored PC.
	g_cfg.restoring = false;
	if (effective_clock_mode == ClockPolicyMode::kFrozen) {
		TimerReseedRtc(clocks_hdr.rtc_mac_now);
	}
	if (g_host.guest_clock_unsuspend_after_restore)
		g_host.guest_clock_unsuspend_after_restore();
	if (g_host.clock_freeze_set)
		g_host.clock_freeze_set(false);
	if (g_host.start_post_restore_runtime && !g_host.start_post_restore_runtime())
		return fail_restore("failed to start post-restore runtime producers/threads");

	audio_set_vm_sleep_quiet(false);
	ns_guest_agent_configure(MachineGuestAgentArmed(), MachineGuestAgentNonce());
	ns_guest_agent_on_snapshot_restore();
	g_restore_completed.store(true, std::memory_order_release);
	if (entry_pc_out)
		*entry_pc_out = ss_ppc_cpu_current_pc();
	return true;
}

extern "C" bool ss_snapshot_save_to_bundle(const char *output_dir, int clock_policy_mode,
                                           char *json_out, size_t json_cap)
{
	return SaveSnapshotInternal(output_dir, clock_policy_mode, false, json_out, json_cap);
}

extern "C" void ss_snapshot_get_restore_status(bool *restoring_out, bool *completed_out)
{
	// Clients refuse a Mac while it restores, so `restoring` has to end with the restore. It is
	// not "this run was launched as a restore": that stays true until the process exits.
	const bool completed = g_restore_completed.load(std::memory_order_acquire);
	if (restoring_out)
		*restoring_out = g_was_restore_launch.load(std::memory_order_acquire) && !completed;
	if (completed_out)
		*completed_out = completed;
}
