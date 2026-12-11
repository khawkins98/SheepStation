/*
 * test_ram_cow_alias.cpp - Decisive macOS dual-alias MAP_PRIVATE +
 *                          mach_vm_remap(copy=FALSE) CoW experiment.
 *
 * SheepShaver on Apple Silicon macOS maps guest RAM at NATMEM_OFFSET
 * (0x400000000000) and builds a second view NATMEM_EMU (0x440000000000) via
 * mach_vm_remap(..., copy=FALSE), then overlays [0..page_size) on NATMEM_EMU
 * with a private 68k low-memory page.
 *
 * For immutable golden snapshot templates, we want multiple guest processes to
 * mmap(MAP_PRIVATE) the SAME read-only ram.bin template and still share
 * writable CoW pages coherently between NATMEM (alias1) and NATMEM_EMU (alias2)
 * inside each process without leaking writes to sibling processes or to the
 * template file on disk.
 *
 * This standalone test empirically proves (or falsifies) whether XNU's
 * mmap(MAP_PRIVATE) + mach_vm_remap(copy=FALSE) + lowmem overlay maintains:
 *   1. Alias1[0x4000] write -> immediately visible at Alias2[0x4000] in Child A.
 *   2. Alias2[0x8000] write -> immediately visible at Alias1[0x8000] in Child A.
 *   3. [0..0x3000) writes via Alias1 vs Alias2 stay isolated from each other
 *      and from Child B.
 *   4. Sibling Child B concurrently sees original template values at 0x4000,
 *      0x8000, and [0..0x3000), and the backing file on disk stays byte-identical.
 */

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>

#if defined(__APPLE__) && defined(__MACH__)

#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

static const uint64_t kNatmemOffset = 0x400000000000ULL;
static const uint64_t kNatmemEmu = 0x440000000000ULL;
static const size_t kRamSize = 1024u * 1024u; // 1 MiB (64 x 16 KiB pages)

static const size_t kLowOff0 = 0x0010u;
static const size_t kLowOff1 = 0x2FF0u;
static const size_t kSharedOff1 = 0x4000u;
static const size_t kSharedOff2 = 0x8000u;
static const size_t kUnreadOff1 = 0xC000u;
static const size_t kUnreadOff2 = 0x10000u;

static uint32_t TemplateWordAt(size_t byte_off)
{
	return 0x544D5000u ^ static_cast<uint32_t>(byte_off * 0x0101u + 0x13579BDFu);
}

static uint32_t Rd32(uint64_t base, size_t off)
{
	return *reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(base + off));
}

static void Wr32(uint64_t base, size_t off, uint32_t val)
{
	*reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(base + off)) = val;
}

static bool WriteBytePipe(int fd, uint8_t b)
{
	for (;;) {
		ssize_t n = ::write(fd, &b, 1);
		if (n == 1) return true;
		if (n < 0 && errno == EINTR) continue;
		return false;
	}
}

static bool ReadBytePipe(int fd, uint8_t *b)
{
	for (;;) {
		ssize_t n = ::read(fd, b, 1);
		if (n == 1) return true;
		if (n < 0 && errno == EINTR) continue;
		return false;
	}
}

struct MappedViews {
	uint64_t alias1;
	uint64_t alias2;
	mem_entry_name_port_t overlay_entry;
	size_t page_size;
	vm_prot_t remap_cur;
	vm_prot_t remap_max;
};

static bool MapTemplateDualAlias(const char *path,
                                 bool fixed_va,
                                 bool prefault_read_before_remap,
                                 uint32_t overlay_seed,
                                 MappedViews *out)
{
	std::memset(out, 0, sizeof(*out));
	long ps = ::sysconf(_SC_PAGESIZE);
	if (ps <= 0) {
		std::fprintf(stderr, "  sysconf(_SC_PAGESIZE) failed\n");
		return false;
	}
	out->page_size = static_cast<size_t>(ps);
	if (out->page_size < 0x3000u) {
		// Round overlay size up to cover [0..0x3000) on 4 KiB pages too.
		out->page_size = ((0x3000u + out->page_size - 1u) / out->page_size) * out->page_size;
	}

	int fd = ::open(path, O_RDONLY);
	if (fd < 0) {
		std::fprintf(stderr, "  open(%s) failed: %s\n", path, std::strerror(errno));
		return false;
	}

	void *hint = fixed_va ? reinterpret_cast<void *>(static_cast<uintptr_t>(kNatmemOffset))
	                      : nullptr;
	int flags = MAP_PRIVATE | (fixed_va ? MAP_FIXED : 0);
	void *p1 = ::mmap(hint, kRamSize, PROT_READ | PROT_WRITE, flags, fd, 0);
	int mmap_err = errno;
	::close(fd);
	if (p1 == MAP_FAILED) {
		std::fprintf(stderr, "  mmap(MAP_PRIVATE%s) failed: %s\n",
		             fixed_va ? "|MAP_FIXED" : "", std::strerror(mmap_err));
		return false;
	}
	out->alias1 = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p1));

	if (prefault_read_before_remap) {
		// Force clean read-only page faults on the vnode object before remapping.
		volatile uint32_t sink = Rd32(out->alias1, kSharedOff1) ^ Rd32(out->alias1, kSharedOff2);
		(void)sink;
	}

	mach_vm_address_t dst = fixed_va ? kNatmemEmu : 0;
	vm_prot_t cur = 0, mx = 0;
	kern_return_t kr = mach_vm_remap(
		mach_task_self(), &dst, kRamSize, 0,
		fixed_va ? (VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) : VM_FLAGS_ANYWHERE,
		mach_task_self(), static_cast<mach_vm_address_t>(out->alias1),
		FALSE /*copy*/, &cur, &mx, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		std::fprintf(stderr, "  mach_vm_remap(copy=FALSE) failed: kr=%d (%s)\n",
		             kr, mach_error_string(kr));
		::munmap(p1, kRamSize);
		return false;
	}
	out->alias2 = static_cast<uint64_t>(dst);
	out->remap_cur = cur;
	out->remap_max = mx;

	// Overlay [0..page_size) on alias2 with a private RW named memory entry,
	// mirroring SheepShaver's 68k low-memory overlay idiom.
	memory_object_size_t esz = static_cast<memory_object_size_t>(out->page_size);
	mem_entry_name_port_t ent = MACH_PORT_NULL;
	kr = mach_make_memory_entry_64(
		mach_task_self(), &esz, 0,
		MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
		&ent, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS || esz < out->page_size) {
		std::fprintf(stderr, "  mach_make_memory_entry_64 failed: kr=%d (%s)\n",
		             kr, mach_error_string(kr));
		mach_vm_deallocate(mach_task_self(), dst, kRamSize);
		::munmap(p1, kRamSize);
		return false;
	}
	mach_vm_address_t ov = dst;
	kr = mach_vm_map(mach_task_self(), &ov, out->page_size, 0,
	                 VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                 ent, 0, FALSE,
	                 VM_PROT_READ | VM_PROT_WRITE,
	                 VM_PROT_READ | VM_PROT_WRITE,
	                 VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		std::fprintf(stderr, "  overlay mach_vm_map(OVERWRITE) failed: kr=%d (%s)\n",
		             kr, mach_error_string(kr));
		mach_port_deallocate(mach_task_self(), ent);
		mach_vm_deallocate(mach_task_self(), dst, kRamSize);
		::munmap(p1, kRamSize);
		return false;
	}
	out->overlay_entry = ent;

	Wr32(out->alias2, kLowOff0, overlay_seed);
	Wr32(out->alias2, kLowOff1, overlay_seed ^ 0xFFFF0000u);
	return true;
}

static void UnmapTemplateDualAlias(MappedViews *v)
{
	if (v->alias2)
		mach_vm_deallocate(mach_task_self(), v->alias2, kRamSize);
	if (v->alias1)
		::munmap(reinterpret_cast<void *>(static_cast<uintptr_t>(v->alias1)), kRamSize);
	if (v->overlay_entry != MACH_PORT_NULL)
		mach_port_deallocate(mach_task_self(), v->overlay_entry);
}

static bool RunDualProcessExperiment(const char *label,
                                     const char *template_path,
                                     const std::vector<uint8_t> &orig_bytes,
                                     bool fixed_va,
                                     bool prefault_read_before_remap)
{
	std::printf("\n[%s] fixed_va=%d prefault_read=%d\n",
	            label, fixed_va ? 1 : 0, prefault_read_before_remap ? 1 : 0);

	// Synchronization pipes:
	//   a_to_p: Child A signals ready/done-writing
	//   p_to_a: Parent tells Child A to re-verify after Child B writes
	//   p_to_b: Parent tells Child B to read template & write its own values
	//   b_to_p: Child B signals done-writing
	int a_to_p[2], p_to_a[2], p_to_b[2], b_to_p[2];
	if (::pipe(a_to_p) != 0 || ::pipe(p_to_a) != 0 ||
	    ::pipe(p_to_b) != 0 || ::pipe(b_to_p) != 0) {
		std::fprintf(stderr, "  pipe() failed\n");
		return false;
	}

	const uint32_t kOrigLow0 = TemplateWordAt(kLowOff0);
	const uint32_t kOrigLow1 = TemplateWordAt(kLowOff1);
	const uint32_t kOrigShared1 = TemplateWordAt(kSharedOff1);
	const uint32_t kOrigShared2 = TemplateWordAt(kSharedOff2);

	pid_t pid_a = ::fork();
	if (pid_a < 0) {
		std::fprintf(stderr, "  fork(A) failed\n");
		return false;
	}
	if (pid_a == 0) {
		// Child A
		::close(a_to_p[0]); ::close(p_to_a[1]);
		::close(p_to_b[0]); ::close(p_to_b[1]);
		::close(b_to_p[0]); ::close(b_to_p[1]);

		MappedViews mv;
		if (!MapTemplateDualAlias(template_path, fixed_va,
		                          prefault_read_before_remap, 0x36384B41u, &mv)) {
			WriteBytePipe(a_to_p[1], 'E');
			_exit(2);
		}
		std::printf("  Child A mapped alias1=0x%llx alias2=0x%llx cur=%c%c%c max=%c%c%c\n",
		            (unsigned long long)mv.alias1,
		            (unsigned long long)mv.alias2,
		            (mv.remap_cur & VM_PROT_READ) ? 'r' : '-',
		            (mv.remap_cur & VM_PROT_WRITE) ? 'w' : '-',
		            (mv.remap_cur & VM_PROT_EXECUTE) ? 'x' : '-',
		            (mv.remap_max & VM_PROT_READ) ? 'r' : '-',
		            (mv.remap_max & VM_PROT_WRITE) ? 'w' : '-',
		            (mv.remap_max & VM_PROT_EXECUTE) ? 'x' : '-');

		int ok = 1;
		// Initial reads must see template data above overlay.
		if (Rd32(mv.alias1, kSharedOff1) != kOrigShared1 ||
		    Rd32(mv.alias2, kSharedOff1) != kOrigShared1 ||
		    Rd32(mv.alias1, kSharedOff2) != kOrigShared2 ||
		    Rd32(mv.alias2, kSharedOff2) != kOrigShared2) {
			std::fprintf(stderr, "  Child A FAIL: initial template mismatch\n");
			ok = 0;
		}

		// Check 1: write 0x4000 via alias1 -> read via alias2.
		Wr32(mv.alias1, kSharedOff1, 0xA11A5001u);
		const uint32_t seen_a2 = Rd32(mv.alias2, kSharedOff1);
		const bool c1 = (seen_a2 == 0xA11A5001u);
		std::printf("  Child A [C1 alias1->alias2 @0x4000]: wrote=a11a5001 read=%08x -> %s\n",
		            seen_a2, c1 ? "PASS" : "FAIL");
		ok &= c1 ? 1 : 0;

		// Check 2: write 0x8000 via alias2 -> read via alias1.
		Wr32(mv.alias2, kSharedOff2, 0xA11A5002u);
		const uint32_t seen_a1 = Rd32(mv.alias1, kSharedOff2);
		const bool c2 = (seen_a1 == 0xA11A5002u);
		std::printf("  Child A [C2 alias2->alias1 @0x8000]: wrote=a11a5002 read=%08x -> %s\n",
		            seen_a1, c2 ? "PASS" : "FAIL");
		ok &= c2 ? 1 : 0;

		// Check 2b: write-without-prior-read on untouched pages 0xC000 / 0x10000.
		Wr32(mv.alias1, kUnreadOff1, 0xA11A5003u);
		const uint32_t seen_u2 = Rd32(mv.alias2, kUnreadOff1);
		Wr32(mv.alias2, kUnreadOff2, 0xA11A5004u);
		const uint32_t seen_u1 = Rd32(mv.alias1, kUnreadOff2);
		const bool c2b = (seen_u2 == 0xA11A5003u) && (seen_u1 == 0xA11A5004u);
		std::printf("  Child A [C2b unread-page CoW @0xC000/0x10000]: a2=%08x a1=%08x -> %s\n",
		            seen_u2, seen_u1, c2b ? "PASS" : "FAIL");
		ok &= c2b ? 1 : 0;

		// Check 3: [0..0x3000) isolated between alias1 (PPC phys-0) and alias2 (68k lowmem).
		Wr32(mv.alias1, kLowOff0, 0x50504330u);
		Wr32(mv.alias1, kLowOff1, 0x50504331u);
		Wr32(mv.alias2, kLowOff0, 0x36384B30u);
		Wr32(mv.alias2, kLowOff1, 0x36384B31u);
		const bool c3 = (Rd32(mv.alias1, kLowOff0) == 0x50504330u) &&
		                (Rd32(mv.alias1, kLowOff1) == 0x50504331u) &&
		                (Rd32(mv.alias2, kLowOff0) == 0x36384B30u) &&
		                (Rd32(mv.alias2, kLowOff1) == 0x36384B31u);
		std::printf("  Child A [C3 lowmem [0..0x3000) isolated]: a1=%08x/%08x a2=%08x/%08x -> %s\n",
		            Rd32(mv.alias1, kLowOff0), Rd32(mv.alias1, kLowOff1),
		            Rd32(mv.alias2, kLowOff0), Rd32(mv.alias2, kLowOff1),
		            c3 ? "PASS" : "FAIL");
		ok &= c3 ? 1 : 0;

		// Notify parent that Child A has dirtied all target pages; stay alive!
		WriteBytePipe(a_to_p[1], ok ? 'O' : 'F');

		// Wait for Child B to read & write its own distinct values, then verify
		// Child A's pages were NOT clobbered by Child B.
		uint8_t go = 0;
		if (ReadBytePipe(p_to_a[0], &go) && go == 'G') {
			const bool c_still = (Rd32(mv.alias1, kSharedOff1) == 0xA11A5001u) &&
			                     (Rd32(mv.alias2, kSharedOff1) == 0xA11A5001u) &&
			                     (Rd32(mv.alias1, kSharedOff2) == 0xA11A5002u) &&
			                     (Rd32(mv.alias2, kSharedOff2) == 0xA11A5002u) &&
			                     (Rd32(mv.alias1, kLowOff0) == 0x50504330u) &&
			                     (Rd32(mv.alias2, kLowOff0) == 0x36384B30u);
			std::printf("  Child A [C5 unperturbed after Child B writes]: -> %s\n",
			            c_still ? "PASS" : "FAIL");
			ok &= c_still ? 1 : 0;
		} else {
			ok = 0;
		}

		UnmapTemplateDualAlias(&mv);
		_exit(ok ? 0 : 1);
	}

	pid_t pid_b = ::fork();
	if (pid_b < 0) {
		std::fprintf(stderr, "  fork(B) failed\n");
		::kill(pid_a, SIGKILL);
		::waitpid(pid_a, nullptr, 0);
		return false;
	}
	if (pid_b == 0) {
		// Child B
		::close(a_to_p[0]); ::close(a_to_p[1]);
		::close(p_to_a[0]); ::close(p_to_a[1]);
		::close(p_to_b[1]); ::close(b_to_p[0]);

		uint8_t start_sig = 0;
		if (!ReadBytePipe(p_to_b[0], &start_sig) || start_sig != 'G')
			_exit(2);

		MappedViews mv;
		if (!MapTemplateDualAlias(template_path, fixed_va,
		                          prefault_read_before_remap, 0x36384B42u, &mv)) {
			WriteBytePipe(b_to_p[1], 'E');
			_exit(2);
		}

		int ok = 1;
		// Check 4: Child B must see ORIGINAL template values at 0x4000, 0x8000,
		// and alias1 [0..0x3000), and its OWN overlay seed at alias2 [0..0x3000).
		const uint32_t b_s1_a1 = Rd32(mv.alias1, kSharedOff1);
		const uint32_t b_s1_a2 = Rd32(mv.alias2, kSharedOff1);
		const uint32_t b_s2_a1 = Rd32(mv.alias1, kSharedOff2);
		const uint32_t b_s2_a2 = Rd32(mv.alias2, kSharedOff2);
		const uint32_t b_u1_a1 = Rd32(mv.alias1, kUnreadOff1);
		const uint32_t b_u2_a2 = Rd32(mv.alias2, kUnreadOff2);
		const uint32_t b_lo_a1 = Rd32(mv.alias1, kLowOff0);
		const uint32_t b_lo1_a1 = Rd32(mv.alias1, kLowOff1);
		const uint32_t b_lo_a2 = Rd32(mv.alias2, kLowOff0);
		const bool c4 = (b_s1_a1 == kOrigShared1) && (b_s1_a2 == kOrigShared1) &&
		                (b_s2_a1 == kOrigShared2) && (b_s2_a2 == kOrigShared2) &&
		                (b_u1_a1 == TemplateWordAt(kUnreadOff1)) &&
		                (b_u2_a2 == TemplateWordAt(kUnreadOff2)) &&
		                (b_lo_a1 == kOrigLow0) && (b_lo1_a1 == kOrigLow1) &&
		                (b_lo_a2 == 0x36384B42u);
		std::printf("  Child B [C4 sees original template, isolated from A]: "
		            "0x4000=%08x/%08x(exp %08x) 0x8000=%08x/%08x(exp %08x) -> %s\n",
		            b_s1_a1, b_s1_a2, kOrigShared1,
		            b_s2_a1, b_s2_a2, kOrigShared2,
		            c4 ? "PASS" : "FAIL");
		ok &= c4 ? 1 : 0;

		// Child B also writes its own values and proves its own bidirectional coherence.
		Wr32(mv.alias1, kSharedOff1, 0xB22B5001u);
		Wr32(mv.alias2, kSharedOff2, 0xB22B5002u);
		const bool cb_coh = (Rd32(mv.alias2, kSharedOff1) == 0xB22B5001u) &&
		                    (Rd32(mv.alias1, kSharedOff2) == 0xB22B5002u);
		std::printf("  Child B [C4b own alias coherence]: a2@0x4000=%08x a1@0x8000=%08x -> %s\n",
		            Rd32(mv.alias2, kSharedOff1), Rd32(mv.alias1, kSharedOff2),
		            cb_coh ? "PASS" : "FAIL");
		ok &= cb_coh ? 1 : 0;

		WriteBytePipe(b_to_p[1], ok ? 'O' : 'F');
		UnmapTemplateDualAlias(&mv);
		_exit(ok ? 0 : 1);
	}

	// Parent coordinator
	::close(a_to_p[1]); ::close(p_to_a[0]);
	::close(p_to_b[0]); ::close(b_to_p[1]);

	uint8_t a_res = 0, b_res = 0;
	bool a_ready = ReadBytePipe(a_to_p[0], &a_res);
	WriteBytePipe(p_to_b[1], a_ready ? 'G' : 'X');
	bool b_ready = ReadBytePipe(b_to_p[0], &b_res);
	WriteBytePipe(p_to_a[1], (a_ready && b_ready) ? 'G' : 'X');

	::close(a_to_p[0]); ::close(p_to_a[1]);
	::close(p_to_b[1]); ::close(b_to_p[0]);

	int status_a = 0, status_b = 0;
	::waitpid(pid_a, &status_a, 0);
	::waitpid(pid_b, &status_b, 0);

	const bool a_ok = WIFEXITED(status_a) && WEXITSTATUS(status_a) == 0;
	const bool b_ok = WIFEXITED(status_b) && WEXITSTATUS(status_b) == 0;

	// Verify template file on disk is byte-for-byte unchanged!
	bool disk_ok = false;
	int fd = ::open(template_path, O_RDONLY);
	if (fd >= 0) {
		std::vector<uint8_t> on_disk(kRamSize);
		size_t got = 0;
		while (got < on_disk.size()) {
			ssize_t n = ::read(fd, on_disk.data() + got, on_disk.size() - got);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) break;
			got += static_cast<size_t>(n);
		}
		::close(fd);
		disk_ok = (got == orig_bytes.size()) &&
		          (std::memcmp(on_disk.data(), orig_bytes.data(), orig_bytes.size()) == 0);
	}
	std::printf("  Parent  [C6 backing template file byte-for-byte unchanged]: -> %s\n",
	            disk_ok ? "PASS" : "FAIL");

	return a_ok && b_ok && disk_ok;
}

} // namespace

int main()
{
	std::printf("=== test_ram_cow_alias (macOS MAP_PRIVATE + mach_vm_remap CoW proof) ===\n");
	const long ps = ::sysconf(_SC_PAGESIZE);
	std::printf("Host VM page size: %ld bytes\n", ps);

	char tmpl[] = "/tmp/ss-ram-cow-template-XXXXXX";
	int fd = ::mkstemp(tmpl);
	if (fd < 0) {
		std::fprintf(stderr, "mkstemp failed: %s\n", std::strerror(errno));
		return 1;
	}

	std::vector<uint8_t> orig(kRamSize);
	for (size_t off = 0; off < kRamSize; off += 4u) {
		uint32_t w = TemplateWordAt(off);
		std::memcpy(orig.data() + off, &w, 4u);
	}
	size_t written = 0;
	while (written < orig.size()) {
		ssize_t n = ::write(fd, orig.data() + written, orig.size() - written);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			std::fprintf(stderr, "write template failed\n");
			::close(fd);
			::unlink(tmpl);
			return 1;
		}
		written += static_cast<size_t>(n);
	}
	::fsync(fd);
	::close(fd);
	// Make template read-only like an immutable golden snapshot.
	::chmod(tmpl, 0444);

	const bool ok_clean_any = RunDualProcessExperiment(
		"Case 1: untouched pages, VM_FLAGS_ANYWHERE", tmpl, orig, false, false);
	const bool ok_prefault_any = RunDualProcessExperiment(
		"Case 2: prefaulted-read pages before remap, VM_FLAGS_ANYWHERE", tmpl, orig, false, true);
	const bool ok_fixed = RunDualProcessExperiment(
		"Case 3: real SheepShaver geometry NATMEM_OFFSET/NATMEM_EMU (fixed VA)", tmpl, orig, true, false);

	::chmod(tmpl, 0644);
	::unlink(tmpl);

	std::printf("\n=== SUMMARY ===\n");
	std::printf("  Case 1 (untouched, ANYWHERE):        %s\n", ok_clean_any ? "PASS" : "FAIL");
	std::printf("  Case 2 (prefault-read, ANYWHERE):    %s\n", ok_prefault_any ? "PASS" : "FAIL");
	std::printf("  Case 3 (fixed NATMEM/NATMEM_EMU VA): %s\n", ok_fixed ? "PASS" : "INFO/FAIL");

	// Cases 1 and 2 are the decisive VM semantics proofs; Case 3 verifies
	// exact SheepShaver fixed VAs (0x400000000000 / 0x440000000000).
	const bool all_ok = ok_clean_any && ok_prefault_any && ok_fixed;
	std::printf("=== RESULT: %s ===\n", all_ok ? "PASS" : "FAIL");
	return all_ok ? 0 : 1;
}

#else // !__APPLE__

int main()
{
	std::printf("test_ram_cow_alias: SKIP (macOS Mach VM APIs required)\n");
	return 0;
}

#endif
