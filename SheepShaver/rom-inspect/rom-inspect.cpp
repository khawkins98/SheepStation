/*
 *  rom-inspect.cpp - Standalone Mac ROM inspector for SheepShaver
 *
 *  Reports, for any ROM file, whether SheepShaver's DecodeROM() and PatchROM()
 *  type detection would accept it — WITHOUT launching the emulator.  Shares
 *  the exact decode + type-detection code with the emulator via rom_decode.hpp.
 *
 *  Usage:  rom-inspect <rom-file> [--dump <decoded-out>] [--compat-plan]
 *          rom-inspect --print-build-profile
 *          --dump writes the decoded 4MB image to a file (for offline analysis,
 *          e.g. tools/rom-patch-sizing.py which checks PatchROM byte-patterns).
 *          --compat-plan runs issue #391's stage-2 planner, including the
 *          ROM-contained Trampoline ELF, then applies an accepted plan to an
 *          isolated in-memory image as an atomic transaction check.
 *          --print-build-profile reports the configured host bridge and exits.
 *  Exit:   0 if the requested check passes, 1 if decode/type detection rejects
 *          it or the requested compatibility-plan slice is incomplete, and 2
 *          on usage/IO error.
 *
 *  See docs/archive/2026-06/superpowers/specs/2026-06-03-rom-inspector-design.md
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <set>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>

#include "rom_decode.hpp"
#include "rom_compat_plan.hpp"

#ifndef ROM_INSPECT_EMULATED_PPC
#error ROM_INSPECT_EMULATED_PPC must reflect the active SheepShaver build
#endif

static bool active_build_emulates_ppc(void)
{
	return ROM_INSPECT_EMULATED_PPC != 0;
}

// Render the (possibly non-printable) nanokernel ID bytes for display.
static void print_printable(const uint8_t *p, int n)
{
	for (int i = 0; i < n; i++) {
		int c = p[i];
		putchar(isprint(c) ? c : '.');
	}
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--print-build-profile") == 0) {
		printf("%s\n", active_build_emulates_ppc() ? "emulated-ppc" : "native-ppc");
		return 0;
	}
	if (argc < 2) {
		fprintf(stderr, "usage: %s <rom-file> [--dump <decoded-out>] [--compat-plan] [--classify-rom]\n", argv[0]);
		return 2;
	}
	const char *path = argv[1];
	const char *dump_path = NULL;
	bool compat_plan = false;
	bool classify_rom = false;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc && dump_path == NULL) {
			dump_path = argv[++i];
		} else if (strcmp(argv[i], "--compat-plan") == 0 && !compat_plan) {
			compat_plan = true;
		} else if (strcmp(argv[i], "--classify-rom") == 0 && !classify_rom) {
			classify_rom = true;
		} else {
			fprintf(stderr, "usage: %s <rom-file> [--dump <decoded-out>] [--compat-plan] [--classify-rom]\n", argv[0]);
			return 2;
		}
	}

	// Read the whole file (NOT capped at 4MB — main_unix.cpp caps its read at
	// ROM_SIZE, which would truncate a CHRP file > 4MB; reading in full here is
	// more correct and lets us flag such cases).
	FILE *f = fopen(path, "rb");
	if (!f) { fprintf(stderr, "error: cannot open %s\n", path); return 2; }
	struct stat st;
	if (stat(path, &st) != 0) { fprintf(stderr, "error: cannot stat %s\n", path); fclose(f); return 2; }
	if (st.st_size <= 0) { fprintf(stderr, "error: empty or unreadable %s\n", path); fclose(f); return 2; }
	if (st.st_size > (off_t)UINT32_MAX) {
		fprintf(stderr, "error: ROM container exceeds the 32-bit decoder limit\n");
		fclose(f);
		return 2;
	}
	const size_t fsize = (size_t)st.st_size;

	uint8_t *data = (uint8_t *)malloc(fsize);
	if (!data) { fprintf(stderr, "error: out of memory\n"); fclose(f); return 2; }
	const size_t got = fread(data, 1, fsize, f);
	fclose(f);
	if (got != fsize) { fprintf(stderr, "error: short read (%zu/%zu)\n", got, fsize); free(data); return 2; }

	printf("ROM file:    %s\n", path);
	printf("File size:   %zu bytes (%.2f MB)\n", fsize, fsize / (1024.0 * 1024.0));

	// Decode into a ROM_DECODE_SIZE buffer, exactly as the emulator would.
	uint8_t *decoded = (uint8_t *)calloc(1, ROM_DECODE_SIZE);
	if (!decoded) { fprintf(stderr, "error: out of memory\n"); free(data); return 2; }

	int fmt = ROM_FMT_UNKNOWN;
	bool ok = decode_rom_image(data, (uint32_t)fsize, decoded, ROM_DECODE_SIZE, &fmt);

	if (!ok) {
		printf("Format:      unrecognized (not raw 4MB, not a decodable CHRP image)\n");
		printf("Decode:      FAILED\n");
		printf("Verdict:     UNSUPPORTED — DecodeROM() would return false\n");
		free(decoded);
		free(data);
		return 1;
	}

	printf("Format:      %s\n", rom_format_name(fmt));
	printf("Decode:      ok (%d bytes decoded image)\n", ROM_DECODE_SIZE);

	// Optional: write the decoded image for offline analysis (e.g. patch-pattern sizing).
	if (dump_path) {
		FILE *o = fopen(dump_path, "wb");
		if (!o) { fprintf(stderr, "error: cannot write %s\n", dump_path); free(decoded); free(data); return 2; }
		fwrite(decoded, 1, ROM_DECODE_SIZE, o);
		fclose(o);
		printf("Dumped:      decoded image -> %s\n", dump_path);
	}

	const uint8_t *id = decoded + ROM_NANOKERNEL_ID_OFFSET;
	printf("Nanokernel ID @0x%x: \"", ROM_NANOKERNEL_ID_OFFSET);
	print_printable(id, 16);
	printf("\"\n");

	int type = rom_detect_type(decoded);
	if (type < 0) {
		printf("ROM type:    UNKNOWN\n");
		printf("Verdict:     REJECTED at type-detection — no known nanokernel ID at 0x%x.\n", ROM_NANOKERNEL_ID_OFFSET);
		printf("             PatchROM() returns false here → emulator shows \"Unsupported ROM type\".\n");
		free(decoded);
		free(data);
		return 1;
	}

	printf("ROM type:    %s (ROMTYPE index %d)\n", rom_type_name(type), type);
	if (classify_rom) {
		RomCompatProfile active_profile;
		active_profile.emulated_ppc = active_build_emulates_ppc();
		const RomCompatibilityPlan plan =
			rom_compat_build_stage2_slice6(decoded, ROM_DECODE_SIZE,
			                               data, (size_t)fsize, active_profile);
		const RomCompatPrivateImageResult applied =
			rom_compat_apply_private_image(plan, decoded, ROM_DECODE_SIZE,
			                               data, fsize, active_profile);

		const std::vector<std::string> req_names = rom_compat_slice6_required_sites();
		size_t cat_a = 0, cat_b = 0, cat_c = 0, cat_d = 0;

		struct DiagnosticSiteRecord {
			std::string name;
			char cat;
			std::string space;
			std::string exp_off;
			std::string obs_off;
			std::string exp_pre;
			std::string obs_pre;
			std::string diff;
			std::string via;
			std::string status;
		};

		std::vector<DiagnosticSiteRecord> records;

		// Build map of plan sites for fast lookup
		std::map<std::string, const RomCompatSite*> site_map;
		for (size_t i = 0; i < plan.sites().size(); ++i) {
			site_map[plan.sites()[i].name] = &plan.sites()[i];
		}

		// Helper: return baseline expected v02.27 offset for canonical sites
		auto get_baseline_expected_offset = [](const std::string &site_name, uint32_t resolved_offset) -> std::string {
			if (site_name == "cafpm-call-1") return "0x31f3b8";
			if (site_name == "adb-native-completion") return "0x0098a2";
			if (site_name == "nk-save-fpu") return "0x312f48";
			if (site_name == "nk-restore-fpu-caller") return "0x312c70";
			if (site_name == "nk-68k-exception-mode") return "0x312b44";
			if (site_name == "nk-ppc-exception-mode") return "0x313d3c";
			if (site_name == "emul-dr-interrupt-return") return "0x377840";
			return rom_compat_hex(resolved_offset);
		};

		// Collect global errors (not belonging to an individual site in req_names)
		std::vector<std::string> global_errors;
		std::set<std::string> req_name_set(req_names.begin(), req_names.end());

		for (size_t i = 0; i < plan.errors().size(); ++i) {
			if (req_name_set.find(plan.errors()[i].site) == req_name_set.end()) {
				global_errors.push_back("[" + plan.errors()[i].site + "] " + plan.errors()[i].detail);
			}
		}
		for (size_t i = 0; i < applied.errors().size(); ++i) {
			if (req_name_set.find(applied.errors()[i].site) == req_name_set.end()) {
				global_errors.push_back("[" + applied.errors()[i].site + "] " + applied.errors()[i].detail);
			}
		}

		for (size_t i = 0; i < req_names.size(); ++i) {
			const std::string &name = req_names[i];
			DiagnosticSiteRecord rec;
			rec.name = name;

			auto it = site_map.find(name);
			if (it == site_map.end()) {
				rec.cat = 'c';
				rec.space = "decoded-rom";
				rec.exp_off = "unmapped";
				rec.obs_off = "unmapped";
				rec.exp_pre = "missing";
				rec.obs_pre = "missing";
				rec.diff = "missing-site";
				rec.via = "unmapped-in-plan";
				rec.status = "missing";
				++cat_c;
			} else {
				const RomCompatSite &site = *it->second;
				rec.space = site.address_space;
				rec.exp_off = get_baseline_expected_offset(site.name, site.offset);
				rec.obs_off = rom_compat_hex(site.offset);
				rec.via = site.derivation;

				// Format expected preimage hex
				std::ostringstream exp_ss;
				for (size_t b = 0; b < site.expected_preimage.size(); ++b) {
					exp_ss << std::hex << std::setfill('0') << std::setw(2) << (int)site.expected_preimage[b];
				}
				rec.exp_pre = exp_ss.str();

				// Read observed preimage from the address space that owns the site.
				// Guest-RAM/profile records are derived plan facts, not source bytes;
				// treating them as decoded-ROM ranges made admitted containers report
				// seven false Category-(c) records.
				std::ostringstream obs_ss;
				const uint8_t *observed_source = NULL;
				size_t observed_size = 0;
				if (site.address_space == "decoded-rom") {
					observed_source = decoded;
					observed_size = ROM_DECODE_SIZE;
				} else if (site.address_space == "rom-container") {
					observed_source = data;
					observed_size = fsize;
				}
				const bool source_backed = observed_source != NULL;
				const bool in_bounds = !source_backed ||
					(site.offset <= observed_size &&
					 site.expected_preimage.size() <= observed_size - site.offset);
				if (source_backed && in_bounds) {
					for (size_t b = 0; b < site.expected_preimage.size(); ++b) {
						obs_ss << std::hex << std::setfill('0') << std::setw(2)
						       << (int)observed_source[site.offset + b];
					}
					rec.obs_pre = obs_ss.str();
				} else if (!source_backed) {
					rec.obs_pre = "not-applicable";
				} else {
					rec.obs_pre = "out-of-bounds";
				}

				// Check for errors specific to THIS site only
				bool site_schema_err = false;
				bool site_drift_err = !in_bounds;

				for (size_t j = 0; j < plan.errors().size(); ++j) {
					if (plan.errors()[j].site == name) {
						if (plan.errors()[j].code == ROM_COMPAT_SCHEMA_UNKNOWN ||
						    plan.errors()[j].code == ROM_COMPAT_BRANCH_REACH) {
							site_schema_err = true;
						} else {
							site_drift_err = true;
						}
					}
				}
				for (size_t j = 0; j < applied.errors().size(); ++j) {
					if (applied.errors()[j].site == name) {
						if (applied.errors()[j].code == ROM_COMPAT_SCHEMA_UNKNOWN ||
						    applied.errors()[j].code == ROM_COMPAT_BRANCH_REACH) {
							site_schema_err = true;
						} else {
							site_drift_err = true;
						}
					}
				}

				if (source_backed && rec.exp_pre != rec.obs_pre) {
					site_drift_err = true;
				}

				if (site_schema_err) {
					rec.cat = 'd';
					rec.diff = "schema-error";
					rec.status = "non-derivable";
					++cat_d;
				} else if (site_drift_err) {
					rec.cat = 'c';
					rec.diff = (rec.exp_pre != rec.obs_pre) ? "preimage-mismatch" : "drift-error";
					rec.status = "drifted";
					++cat_c;
				} else if (!source_backed ||
				           site.derivation.find("pattern") != std::string::npos ||
				           site.derivation.find("trap") != std::string::npos ||
				           site.derivation.find("catalogue") != std::string::npos ||
				           site.derivation.find("schema") != std::string::npos ||
				           site.derivation.find("absence") != std::string::npos ||
				           site.derivation.find("resolver") != std::string::npos ||
				           site.derivation.find("bl-decode") != std::string::npos ||
				           site.derivation.find("relocat") != std::string::npos) {
					rec.cat = 'b';
					rec.diff = "match";
					rec.status = "matched";
					++cat_b;
				} else {
					rec.cat = 'a';
					rec.diff = "match";
					rec.status = "matched";
					++cat_a;
				}
			}
			records.push_back(rec);
		}

		printf("\n=== ROM Variant Classification Report (schema: slice16-v1) ===\n");
		printf("Input file:          %s (%zu bytes)\n", path, fsize);
		printf("Decoder format:      %s\n", rom_format_name(fmt));
		printf("Byte sites total:    %lu\n", (unsigned long)req_names.size());
		printf("  Category (a) exact match:       %lu\n", (unsigned long)cat_a);
		printf("  Category (b) derived match:     %lu\n", (unsigned long)cat_b);
		printf("  Category (c) drifted/unmapped:  %lu\n", (unsigned long)cat_c);
		printf("  Category (d) non-derivable:     %lu\n", (unsigned long)cat_d);
		printf("Admission status:    %s\n", (plan.complete() && applied.committed() && cat_c == 0 && cat_d == 0) ? "ADMITTED" : "UN-ADMITTED");
		if (!global_errors.empty()) {
			printf("Global plan errors:  %lu\n", (unsigned long)global_errors.size());
			for (size_t i = 0; i < global_errors.size(); ++i) {
				printf("  global error: %s\n", global_errors[i].c_str());
			}
		}

		printf("\n=== Site-by-Site Classification Details (%lu sites) ===\n", (unsigned long)records.size());
		for (size_t i = 0; i < records.size(); ++i) {
			const DiagnosticSiteRecord &rec = records[i];
			printf("  [%c] site %-30s space=%-13s exp_off=%-10s obs_off=%-10s diff=%-18s via=%s\n",
			       rec.cat, rec.name.c_str(), rec.space.c_str(), rec.exp_off.c_str(), rec.obs_off.c_str(), rec.diff.c_str(), rec.via.c_str());
		}

		free(decoded);
		free(data);
		return (plan.complete() && applied.committed() && cat_c == 0 && cat_d == 0) ? 0 : 5;
	}

	if (compat_plan) {
		if (type != 5) {
			printf("\nCompatibility plan: INCOMPLETE\n");
			printf("  error [profile/schema-unknown]: stage2-slice6 models NewWorld ROMs only\n");
			free(decoded);
			free(data);
			return 1;
		}
		RomCompatProfile active_profile;
		active_profile.emulated_ppc = active_build_emulates_ppc();
		const RomCompatibilityPlan plan =
			rom_compat_build_stage2_slice6(decoded, ROM_DECODE_SIZE,
			                               data, (size_t)fsize, active_profile);
		printf("\nCompatibility plan coverage: %s\n", plan.coverage());
		printf("Modeled sites: %lu/%lu validated\n",
		       (unsigned long)plan.sites().size(),
		       (unsigned long)plan.required_site_count());
		for (size_t i = 0; i < plan.sites().size(); ++i) {
			const RomCompatSite &site = plan.sites()[i];
			printf("  site %-26s space=%-13s offset=0x%06x validate=%lu reserve=%u write(s)=%lu via=%s\n",
			       site.name.c_str(), site.address_space.c_str(), site.offset,
			       (unsigned long)site.expected_preimage.size(),
			       site.reservation_size,
			       (unsigned long)site.writes.size(), site.derivation.c_str());
			for (size_t j = 0; j < site.facts.size(); ++j)
				printf("    %s=%s\n", site.facts[j].name.c_str(), site.facts[j].value.c_str());
			for (size_t j = 0; j < site.publications.size(); ++j)
				printf("    publish %s=0x%08x\n",
				       site.publications[j].name.c_str(), site.publications[j].value);
		}
		for (size_t i = 0; i < plan.errors().size(); ++i) {
			const RomCompatError &error = plan.errors()[i];
			printf("  error [%s/%s]: %s\n", error.site.c_str(),
			       rom_compat_error_name(error.code), error.detail.c_str());
		}
		printf("Plan verdict: %s — input was not modified.\n",
		       plan.complete() ? "COMPLETE" : "INCOMPLETE");
		if (plan.complete())
			printf("Post-plan high-memory mirror FNV-1a-64: %016llx\n",
			       (unsigned long long)plan.expected_high_memory_mirror_fnv1a64());
		if (!plan.complete()) {
			printf("Private apply: NOT ATTEMPTED — the plan was incomplete.\n");
			free(decoded);
			free(data);
			return 1;
		}

		const RomCompatPrivateImageResult applied =
			rom_compat_apply_private_image(plan, decoded, ROM_DECODE_SIZE,
			                               data, fsize, active_profile);
		for (size_t i = 0; i < applied.errors().size(); ++i) {
			const RomCompatError &error = applied.errors()[i];
			printf("  apply error [%s/%s]: %s\n", error.site.c_str(),
			       rom_compat_error_name(error.code), error.detail.c_str());
		}
		printf("Private apply: %s", applied.committed() ? "COMMITTED" : "REFUSED");
		if (applied.committed()) {
			printf(" — %lu writes and 9 runtime publications staged atomically in an isolated %lu-byte image; input unchanged.\n",
			       (unsigned long)applied.applied_write_count(),
			       (unsigned long)applied.image().size());
		} else {
			printf(" — no private image was returned.\n");
		}
		printf("  NOTE: the private image/runtime manifest proves the intended per-ROM transaction;\n");
		printf("  production consumes the same sealed contract for the exact v02.24/v02.27/v02.28\n");
		printf("  supported identities. Exact v02.13 plan/loader admission is implemented, but\n");
		printf("  user support remains pending its qualifying Finder/Cuda lifecycle.\n");
		printf("  The modeled patch_68k path requires production lenient-search mode\n");
		printf("  (the NewWorld slot harness sets NS_ROM_LENIENT=1).\n");
		printf("  NOTE: COMPLETE covers stages 1-2 plus the IRQ-consume-on NewWorld\n");
		printf("  patch_nanokernel(), parcels patch_nanokernel_boot(), and\n");
		printf("  patch_68k_emul(), and current NewWorld acceptance-profile patch_68k() phases;\n");
		printf("  it is NOT a full PatchROM or boot verdict.\n");
		free(decoded);
		free(data);
		return applied.committed() ? 0 : 1;
	}

	printf("\n");
	printf("  NOTE: this tool models DecodeROM() and PatchROM()'s TYPE DETECTION only.\n");
	printf("  PatchROM() then runs patch-space checks and byte-pattern searches\n");
	printf("  (patch_nanokernel_boot/_68k_emul/_nanokernel/_68k). A type-recognized\n");
	printf("  ROM can STILL be rejected there — and the emulator shows the same\n");
	printf("  \"Unsupported ROM type\" alert for ANY PatchROM() failure (main.cpp:162).\n");
	printf("  So 'type-detection OK' means 'not rejected for format/type', NOT\n");
	printf("  'guaranteed to boot'.\n");
	free(decoded);
	free(data);
	return 0;
}
