/* #3116: use the real dispatcher, MSR opcodes, DEC latch and resolved NK
 * vector on synthetic RAM. The instruction at the resume address changes a
 * register if it retires before delivery, exposing an off-by-one SRR0. */
static bool ns_test_wp3_line_edges(sheepshaver_cpu *cpu, uint8 *ram, size_t size)
{
	if (size < 0x40000 || !MachineProfileIsNewWorld() || !NkSupervisorEnabled())
		return false;
	constexpr uint32 EE = 0x8000;
	const uint32 base = RAMBase;
	const uint32 handler = base + 0x2c000;
	const uint32 vectors = base + 0x30000;
	auto put = [&](uint32 addr, uint32 word) {
		uint8 *at = ram + (addr - base);
		at[0] = word >> 24;
		at[1] = word >> 16;
		at[2] = word >> 8;
		at[3] = word;
	};
	put(vectors + NK_VECTOR_DEC_SLOT_OFFSET, handler);
	put(handler, 0x38e70001); // addi r7,r7,1: resolved handler liveness
	put(handler + 4, POWERPC_EXEC_RETURN);

	VirtClockInit(&g_virt_clock, 1000000, [](void *) -> uint64_t { return 0; }, nullptr);
	auto *regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
	bool all_ok = true;
	for (bool rfi : {false, true}) {
		for (bool pending : {false, true}) {
			// Distinct JIT cache keys across the four opcode/DEC cases.
			const uint32 prefix = base + 0x20000 + (rfi * 2 + pending) * 0x1000;
			const uint32 edge = prefix + 0x40;
			const uint32 resume = rfi ? edge + 0x40 : edge + 4;
			put(prefix, 0x38a50001); // addi r5,r5,1: dispatcher liveness
			put(prefix + 4, 0x48000000 | (edge - prefix - 4));
			cpu->invalidate_cache();
			cpu->reset_spcflags_for_test();
			cpu->configure_data_mmu_for_test(0, (base + 0x10000) & 0xffff0000u, 0, 0, 0, vectors);
			regs->srr0 = rfi ? resume | 3 : 0;
			regs->srr1 = rfi ? EE : 0;
			for (int i : {5, 6, 7})
				regs->gpr[i] = 0;
			regs->gpr[4] = EE;
			put(edge, rfi ? 0x4c000064 : 0x7c800124); // rfi / mtmsr r4
			put(resume, 0x38c60001);                 // addi r6,r6,1
			put(resume + 4, 0x48000010); // End the decoded block before the sentinel.
			put(resume + 0x14, POWERPC_EXEC_RETURN);
			VirtClockClearDECPending(&g_virt_clock);
			if (pending) {
				VirtClockWriteDEC(&g_virt_clock, 0x7fffffff);
				VirtClockWriteDEC(&g_virt_clock, 0xffffffff);
				if (!VirtClockDECPending(&g_virt_clock)) return false;
			}
			cpu->execute(prefix);

			const bool delivered = regs->gpr[7] == 1 && !VirtClockDECPending(&g_virt_clock);
			const bool control = regs->gpr[7] == 0 && regs->gpr[6] == 1 && (regs->msr & EE) &&
			                     !VirtClockDECPending(&g_virt_clock);
			const bool native = ppc_jit_aarch64_has_block(prefix);
			const bool ok = regs->gpr[5] == 1 && native == MachineEnvFlag("NS_USE_JIT") &&
			                (pending ? delivered && regs->srr0 == resume && regs->gpr[6] == 0 : control);
			fprintf(stderr, "[WP3-LINE-SELFTEST] op=%s pending=%d native-prefix=%d resume=%08x srr0=%08x "
			                "resumed=%u handled=%u latched=%d %s\n",
			        rfi ? "rfi" : "mtmsr", pending, native, resume, regs->srr0,
			        regs->gpr[6], regs->gpr[7], VirtClockDECPending(&g_virt_clock), ok ? "PASS" : "FAIL");
			all_ok &= ok;
		}
	}
	return all_ok;
}

/* The outer EmulOp is represented by test_run_at_depth. The inner TVector
 * call, register restoration, decrement and interrupt polls are real. */
static bool ns_test_wp3_line_returns(sheepshaver_cpu *cpu, uint8 *ram)
{
	constexpr uint32 EE = 0x8000;
	constexpr uint32 trigger = SPCFLAG_CPU_TRIGGER_INTERRUPT;
	constexpr uint32 handle = SPCFLAG_CPU_HANDLE_INTERRUPT;
	constexpr uint32 terminal = SPCFLAG_CPU_TERMINAL_UNWIND;
	const uint32 base = RAMBase;
	const uint32 routine = base + 0x34000, tvector = base + 0x35000;
	const uint32 stack = base + 0x38000, caller = base + 0x3a000;
	const uint32 vectors = base + 0x30000, handler = base + 0x2c000;
	auto put = [&](uint32 addr, uint32 word) {
		uint8 *at = ram + (addr - base);
		at[0] = word >> 24;
		at[1] = word >> 16;
		at[2] = word >> 8;
		at[3] = word;
	};
	put(routine, 0x38420001);       // addi r2,r2,1
	put(routine + 4, 0x38601234);   // li r3,0x1234
	put(routine + 8, 0x7c6903a6);   // mtctr r3
	put(routine + 12, 0x4e800020);  // blr through the glue's trampoline
	const uint32 bare = routine + 0x40;
	put(bare, POWERPC_EXEC_RETURN);
	put(tvector, routine);
	put(tvector + 4, 0x81234560);
	uintptr win_proc = base + 0x36000, win_data = base + 0x37000;
	NsHostQuitDepthSheepMemWindow::swap(win_proc, win_data);

	auto *regs = static_cast<powerpc_registers *>(cpu->regs_for_jit());
	auto seed = [&](bool pending) {
		cpu->reset_spcflags_for_test();
		cpu->configure_data_mmu_for_test(EE, (base + 0x10000) & 0xffff0000u, 0, 0, 0, vectors);
		VirtClockClearDECPending(&g_virt_clock);
		if (pending) {
			VirtClockWriteDEC(&g_virt_clock, 0x7fffffff);
			VirtClockWriteDEC(&g_virt_clock, 0xffffffff);
		}
		regs->pc = caller;
		regs->lr = caller + 4;
		regs->ctr = caller + 8;
		regs->gpr[1] = stack;
		regs->gpr[2] = 0x12345678;
		regs->gpr[3] = 0xabcdef01;
	};
	auto deliver = [&](uint32 restart) {
		const bool first = cpu->test_check_spcflags_at_depth(1);
		const bool promoted = regs->spcflags.test(handle) && VirtClockDECPending(&g_virt_clock);
		const bool second = cpu->test_check_spcflags_at_depth(1);
		return first && promoted && second && regs->srr0 == restart && regs->pc == handler &&
		       !VirtClockDECPending(&g_virt_clock);
	};
	bool all_ok = true;
	auto check = [&](const char *name, bool ok) {
		fprintf(stderr, "[WP3-LINE-SELFTEST] return=%s %s\n", name, ok ? "PASS" : "FAIL");
		all_ok &= ok;
	};
	for (bool term : {false, true}) {
		seed(true);
		if (term) cpu->request_exec_return();
		const uint32 arg = 0x13572468;
		uint32 result = 0;
		cpu->test_run_at_depth(1, [&] { result = cpu->execute_macos_code(tvector, 1, &arg); });
		const auto flags = regs->spcflags.get();
		const bool restored = result == 0x1234 && regs->pc == caller && regs->lr == caller + 4 &&
		                      regs->ctr == caller + 8 && regs->gpr[1] == stack &&
		                      regs->gpr[2] == 0x12345678 && regs->gpr[3] == 0xabcdef01;
		const bool held = (flags & (trigger | handle)) == trigger && VirtClockDECPending(&g_virt_clock);
		bool ok;
		if (term) {
			ok = (flags & terminal) && !cpu->test_check_spcflags_at_depth(1) &&
			     VirtClockDECPending(&g_virt_clock) && regs->pc == caller &&
			     (regs->spcflags.get() & (terminal | trigger | handle)) == trigger;
		} else {
			ok = deliver(caller) && regs->sprg[1] == stack && regs->sprg[2] == caller + 4;
		}
		check(term ? "terminal-first" : "restored-tvector", restored && held && ok);
	}

	seed(true);
	cpu->test_run_at_depth(2, [&] { (void)cpu->execute_macos_code(tvector, 0, nullptr); });
	check("tagged-3-to-2-keeps-legacy-kick", VirtClockDECPending(&g_virt_clock) &&
	      (regs->spcflags.get() & (trigger | handle)) == trigger);

	// Stand in for the top-level loop, then enter two real execute() frames.
	// Drain the control wake at depth two before the middle call returns,
	// so neither arm can use a stale trigger to pass the depth-one check.
	const uint32 middle = routine + 0x100, middle_tvector = tvector + 8;
	put(middle, POWERPC_EMUL_OP | (wp3_fixture_native_selector << 6) | 2);
	put(middle + 4, POWERPC_EXEC_RETURN);
	put(middle_tvector, middle);
	put(middle_tvector + 4, 0x81234564);

	// Back just the two fixture pages the Execute68k wrapper accesses.
	// A mapping returned elsewhere cannot stand in for those Mac addresses.
	const auto page_size = static_cast<uint32>(getpagesize());
	auto map_fixture_page = [page_size](uint32 guest_address) {
		uint8 *address = Mac2HostAddr(guest_address & ~(page_size - 1));
		void *mapped = mmap(address, page_size, PROT_READ | PROT_WRITE,
		                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (mapped == address)
			return address;
		if (mapped != MAP_FAILED)
			munmap(mapped, page_size);
		return static_cast<uint8 *>(nullptr);
	};
	uint8 *low_page = map_fixture_page(XLM_RUN_MODE);
	uint8 *kdp_page = map_fixture_page(KERNEL_DATA_BASE + 0x1074);
	const uint32 entry_68k = middle + 0x20, dispatch_68k = middle + 0x40;
	put(entry_68k, 0);
	// The test dispatch drops the return address the wrapper pushed.
	// The guest ROM's 68k RTS and F-line bridge are outside this fixture.
	put(dispatch_68k, 0x38210004);  // addi r1,r1,4
	put(dispatch_68k + 4, POWERPC_EXEC_RETURN);
	if (kdp_page)
		WriteMacInt32(KERNEL_DATA_BASE + 0x1074, dispatch_68k);

	enum class Call { TVector, PPC, M68k };
	struct NestedCase {
		Call call;
		uint32 entry;
		const char *control;
		const char *suppressed;
	};
	const NestedCase cases[] = {
		{Call::TVector, tvector, "nested-tvector-control", "nested-tvector-suppressed"},
		{Call::PPC, routine, "nested-ppc-control", "nested-ppc-suppressed"},
		{Call::M68k, entry_68k, "nested-68k-control", "nested-68k-suppressed"},
	};
	struct Sample {
		const NestedCase &test;
		bool suppress;
		bool inner_return = false;
	};
	for (const auto &test : cases) {
		for (const bool suppress : {false, true}) {
			const char *name = suppress ? test.suppressed : test.control;
			if (!low_page || (test.call == Call::M68k && !kdp_page)) {
				check(name, false);
				continue;
			}
			seed(true);
			WriteMacInt32(XLM_RUN_MODE, MODE_EMUL_OP);
			// The legacy handler can pump events, but it must stop before
			// reading any unbacked OS state in this private fixture.
			WriteMacInt32(XLM_IRQ_NEST, 1);
			Sample sample{test, suppress};
			Wp3NestedReturnFixture fixture{
				[](sheepshaver_cpu &cpu, void *context) {
					auto &sample = *static_cast<Sample *>(context);
					auto &state = *static_cast<powerpc_registers *>(cpu.regs_for_jit());
					const uint32 saved_pc = state.pc, saved_lr = state.lr, saved_sp = state.gpr[1];
					const bool at_depth_two = cpu.current_execute_depth() == 2;
					switch (sample.test.call) {
					case Call::TVector:
						cpu.execute_macos_code(sample.test.entry, 0, nullptr);
						break;
					case Call::PPC:
						cpu.execute_ppc(sample.test.entry);
						state.pc = saved_pc;  // The raw helper restores LR only.
						break;
					case Call::M68k: {
						M68kRegisters regs68k{};
						cpu.execute_68k(sample.test.entry, &regs68k);
						break;
					}
					}
					const uint32 wake = state.spcflags.get() &
						(SPCFLAG_CPU_TRIGGER_INTERRUPT | SPCFLAG_CPU_HANDLE_INTERRUPT);
					sample.inner_return = at_depth_two && cpu.current_execute_depth() == 2 &&
						state.pc == saved_pc && state.lr == saved_lr && state.gpr[1] == saved_sp &&
						VirtClockDECPending(&g_virt_clock) &&
						wake == (sample.suppress ? 0 : SPCFLAG_CPU_TRIGGER_INTERRUPT);
					if (wake == SPCFLAG_CPU_TRIGGER_INTERRUPT) {
						const bool promoted = cpu.test_check_spcflags_at_depth(2) &&
							state.spcflags.test(SPCFLAG_CPU_HANDLE_INTERRUPT);
						const bool deferred = cpu.test_check_spcflags_at_depth(2) &&
							VirtClockDECPending(&g_virt_clock);
						sample.inner_return &= promoted && deferred;
					}
					sample.inner_return &= !state.spcflags.test(
						SPCFLAG_CPU_TRIGGER_INTERRUPT | SPCFLAG_CPU_HANDLE_INTERRUPT);
					state.spcflags.set(SPCFLAG_CPU_EXEC_RETURN);
				},
				&sample, suppress,
			};
			s_wp3_nested_return_fixture = &fixture;
			cpu->test_run_at_depth(1, [&] { cpu->execute_macos_code(middle_tvector, 0, nullptr); });
			s_wp3_nested_return_fixture = nullptr;
			const bool restored = regs->pc == caller && regs->lr == caller + 4 &&
				regs->ctr == caller + 8 && regs->gpr[1] == stack;
			const bool pending = VirtClockDECPending(&g_virt_clock) &&
				(regs->spcflags.get() & (trigger | handle)) == trigger;
			check(name, sample.inner_return && restored && pending && deliver(caller) &&
			      regs->sprg[1] == stack && regs->sprg[2] == caller + 4);
		}
	}
	if (low_page)
		munmap(low_page, page_size);
	if (kdp_page)
		munmap(kdp_page, page_size);

	// #3258 item 6: the legacy nested-return re-raise is suppressed at depth 1
	// because execute()'s 2 -> 1 decrement already
	// posted TRIGGER. Both kicks set the same bit, so the spcflags word cannot
	// tell a removed suppression from a kept one; the witness kick count can.
	// Removing the depth guard would produce one extra legacy kick here.
	// The opposite mutant (suppress at every depth) is the 3-to-2 case above.
	// Exercises only the execute_macos_code site; test_wp3_stage1.py pins the
	// common guard and all three callers.
	{
		auto legacy_kicks = [](int depth) {
			uint64_t n = 0;
			for (const char *site : {"execute_68k", "execute_macos_code", "execute_ppc"}) {
				const auto it = ns_wp3_line_witness::cpu.old_kicks.find({site, depth});
				if (it != ns_wp3_line_witness::cpu.old_kicks.end())
					n += it->second;
			}
			return n;
		};
		seed(true);
		const uint64_t before = legacy_kicks(1);
		cpu->test_run_at_depth(1, [&] { (void)cpu->execute_macos_code(tvector, 0, nullptr); });
		const uint64_t posted = legacy_kicks(1) - before;
		// Witness liveness is part of the check: unarmed, old_kick counts nothing
		// and a zero would pass for the wrong reason.
		check("legacy-kick-suppressed-at-depth-1",
		      ns_wp3_line_witness::enabled && posted == 0 &&
		      VirtClockDECPending(&g_virt_clock) &&
		      (regs->spcflags.get() & (trigger | handle)) == trigger);
	}

	for (int outer_depth : {1, 2}) {
		for (bool pending : {false, true}) {
			seed(pending);
			cpu->test_run_at_depth(outer_depth, [&] { cpu->execute(bare); });
			const uint32 irq = regs->spcflags.get() & (trigger | handle);
			const bool eligible = outer_depth == 1 && pending;
			const bool gated = irq == (eligible ? trigger : 0) &&
			                   VirtClockDECPending(&g_virt_clock) == pending;
			check(outer_depth == 2 ? (pending ? "3-to-2-pending" : "3-to-2-empty")
			                       : (pending ? "uncovered-2-to-1-pending" : "2-to-1-empty"),
			      gated && (!eligible || deliver(regs->pc)));
		}
	}
	// Pending with EE already set is not an edge. The real mtmsr retires
	// with no HANDLE publication, even when the stage is armed.
	const uint32 steady = routine + 0x80;
	put(steady, 0x7c800124);
	put(steady + 4, POWERPC_EXEC_RETURN);
	seed(true);
	regs->gpr[4] = EE;
	cpu->execute(steady);
	check("already-enabled-no-edge", VirtClockDECPending(&g_virt_clock) &&
	      !regs->spcflags.test(trigger | handle) && regs->srr0 == 0);

	// Test the actual opcode bridge at depth 2, before polling. The
	// separate execute tests above own the real depth decrement. A HANDLE
	// deferral would fall through to legacy lowmem, absent in this fixture.
	const uint32 nested_edge = routine + 0x100;
	seed(true);
	cpu->set_msr_for_test(0);
	regs->gpr[4] = EE;
	cpu->test_run_at_depth(2, [&] { cpu->jit_interp_one(0x7c800124, nested_edge); });
	check("nested-msr-held", VirtClockDECPending(&g_virt_clock) && regs->srr0 == 0 &&
	      (regs->msr & EE) && regs->pc == nested_edge + 4 &&
	      (regs->spcflags.get() & (trigger | handle)) == trigger);

	// A planted test window identifies the same mtmsr and rfi source PC
	// independently of the resume target. Only mtmsr should latch it.
	const uint32 riser_msr = routine + 0x180, riser_rfi = routine + 0x188;
	const uint32 riser_resume = routine + 0x1c0;
	put(riser_msr, 0x7c800124);
	put(riser_msr + 4, POWERPC_EXEC_RETURN);
	put(riser_rfi, 0x4c000064);
	put(riser_resume, 0x60000000);
	put(riser_resume + 4, 0x48000004);
	put(riser_resume + 8, POWERPC_EXEC_RETURN);
	const ExcRiserWindow saved_window = g_exc_riser_window;
	g_exc_riser_window = {riser_msr, riser_rfi + 4, 0, 0, 1};
	seed(true);
	cpu->set_msr_for_test(0);
	regs->gpr[4] = EE;
	cpu->execute(riser_msr);
	check("mtmsr-riser-passive", g_exc_deferred_ee_edge && VirtClockDECPending(&g_virt_clock) &&
	      !regs->spcflags.test(trigger | handle));
	g_exc_deferred_ee_edge = 0;
	seed(true);
	cpu->set_msr_for_test(0);
	regs->srr0 = riser_resume;
	regs->srr1 = EE;
	cpu->execute(riser_rfi);
	check("rfi-no-passive-latch", !g_exc_deferred_ee_edge && !VirtClockDECPending(&g_virt_clock) &&
	      regs->srr0 == riser_resume);
	g_exc_riser_window = saved_window;

	const uint32 no_edge = routine + 0x200;
	if (!MachineEnvFlag("NS_USE_JIT")) {
		put(no_edge, 0x7c800124);     // mtmsr r4, EE rises with no pending sources
		put(no_edge + 4, 0x38c60001); // addi r6,r6,1
		put(no_edge + 8, 0x48000004); // branch ends the historical block
		put(no_edge + 12, POWERPC_EXEC_RETURN);
		seed(false);
		cpu->set_msr_for_test(0);
		regs->gpr[4] = EE;
		regs->gpr[6] = 0;
		cpu->request_exec_return();
		cpu->execute(no_edge);
		check("empty-msr-keeps-terminal-poll-boundary",
		      regs->gpr[6] == 1 && !regs->spcflags.test(terminal) &&
		      (regs->msr & EE) && !VirtClockDECPending(&g_virt_clock));
	}

	// #3258 item 6: the accepted mtmsr low-bit alias runs in BOTH lanes. The
	// interpreter reaches the exact HANDLE boundary (present_exact_msr_irq);
	// the JIT lane never does (wp3_line_exact_interpreter() is false there) and
	// must reach the same SRR0 through the ordinary TRIGGER kick. Plain terms:
	// the JIT's mtmsr path is held to the same "deliver before the next
	// instruction retires" outcome, by a different route. The harness checks
	// which route each lane took from the witness line-post rows.
	{
		const uint32 alias = routine + 0x280;
		const uint32 resume = alias + 4;
		// X-form decode accepts either low bit for this handler.
		put(alias, 0x7c800125);  // mtmsr r4, accepted low-bit alias
		put(resume, 0x38c60001); // addi r6,r6,1
		put(resume + 4, 0x48000004);
		put(resume + 8, POWERPC_EXEC_RETURN);
		for (bool pending : {false, true}) {
			seed(pending);
			cpu->set_msr_for_test(0);
			regs->gpr[4] = EE;
			regs->gpr[6] = regs->gpr[7] = 0;
			cpu->execute(alias);
			const bool delivered = regs->srr0 == resume && regs->gpr[6] == 0 &&
			                       regs->gpr[7] == 1;
			const bool continued = regs->srr0 == 0 && regs->gpr[6] == 1 &&
			                       regs->gpr[7] == 0 && (regs->msr & EE);
			// The JIT lane must really have compiled the alias block; an
			// interpreter fallback there would re-test the exact route.
			const bool lane = ppc_jit_aarch64_has_block(alias) == MachineEnvFlag("NS_USE_JIT");
			check(pending ? "mtmsr-alias-pending" : "mtmsr-alias-successor",
			      lane && !VirtClockDECPending(&g_virt_clock) &&
			      (pending ? delivered : continued));
		}
	}

	// The competing-TRIGGER case drives present_exact_msr_irq() directly
	// through jit_interp_one, so it exists only where that boundary exists.
	if (!MachineEnvFlag("NS_USE_JIT")) {
		// Keep a pre-existing TRIGGER through a real mtmsr and
		// its exact DEC poll. A separately staged host source
		// then uses that preserved wake to reach the EXT vector.
		const uint32 ext_handler = handler + 0x80;
		put(vectors + NK_VECTOR_EXT_SLOT_OFFSET, ext_handler);
		seed(true);
		cpu->set_msr_for_test(0);
		regs->gpr[4] = EE;
		uint64_t before[7], after[7];
		SheepExcStats(before);
		TriggerInterrupt();
		cpu->test_run_at_depth(1, [&] { cpu->jit_interp_one(0x7c800124, no_edge); });
		const bool both = (regs->spcflags.get() & (trigger | handle)) == (trigger | handle);
		const bool dec = cpu->test_check_spcflags_at_depth(1) &&
		                 regs->srr0 == no_edge + 4 && regs->pc == handler &&
		                 (regs->spcflags.get() & (trigger | handle)) == trigger &&
		                 !VirtClockDECPending(&g_virt_clock);
		SheepExcHostIrqConfigure();
		const bool fresh = SheepExcHostIrqAssert();
		cpu->set_msr_for_test(EE); // Stand in for the handler's return.
		regs->pc = caller;
		const bool promote = cpu->test_check_spcflags_at_depth(1) &&
		                     (regs->spcflags.get() & (trigger | handle)) == handle;
		const bool ext = cpu->test_check_spcflags_at_depth(1) &&
		                 regs->srr0 == caller && regs->pc == ext_handler &&
		                 !SheepExcHostIrqPending() && !regs->spcflags.test(trigger | handle);
		SheepExcStats(after);
		check("competing-trigger-preserved-and-drained",
		      both && dec && fresh && promote && ext &&
		      after[0] == before[0] + 1 && after[6] == before[6] + 1);
	}

	NsHostQuitDepthSheepMemWindow::swap(win_proc, win_data);

	seed(true);
	const auto before = ns_wp3_line_witness::sample(ns_wp3_line_witness::backstops[1]);
	TriggerInterruptBackstop(NsWp3Backstop::wall_dec);
	const auto after = ns_wp3_line_witness::sample(ns_wp3_line_witness::backstops[1]);
	const bool posted = after.posted == before.posted + 1 && after.overlap == before.overlap &&
	                    (regs->spcflags.get() & (trigger | handle)) == trigger;
	check("isolated-backstop-delivery", posted && deliver(caller));
	return all_ok;
}
