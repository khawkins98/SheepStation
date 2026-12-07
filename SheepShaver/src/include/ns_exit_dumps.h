/*
 *  ns_exit_dumps.h -- make an end-of-run dump impossible to lose SILENTLY.
 *
 *  THE DEFECT THIS EXISTS FOR (measured, repeatedly, and documented in the source
 *  before it was fixed):
 *
 *    main_unix.cpp's [DUMP-DONE] atexit handler calls _exit() on the NS_TERM_DUMP
 *    drain path and on any exit reached off the main thread, because SDL_Quit's Cocoa
 *    teardown is main-thread-only and TRAPS elsewhere (#481).  atexit is LIFO, so
 *    _exit() there DISCARDS every handler registered EARLIER than [DUMP-DONE] -- that
 *    is, everything registered before ns_register_late_atexit_dumps() ran, which is
 *    called from main() right after init_sdl(), before argument parsing and InitAll().
 *
 *    A handler registered at STATIC-INIT time is registered earliest of all, therefore
 *    runs last, therefore is GUARANTEED to be skipped on every NS_TERM_DUMP boot --
 *    which is every diagnostic boot.  Its absent output is then indistinguishable from
 *    "the guest never reached the instrumented point": a MANUFACTURED ZERO, at the exit
 *    path, for free, on the runs most worth reading.  This campaign has recorded ten
 *    instrument defects and several were exactly that shape.  The standing rules are
 *    "a zero proves nothing" and "a zero from a blind lane is a NON-MEASUREMENT".
 *
 *    It had already cost real runs.  Three separate hand-rolled workarounds for it are
 *    (were) in the tree -- ns_m18_cursor_lowmem_report() printing its summary INLINE on
 *    a slow cadence, [ADB-ABS] doing the same, and ppc-cpu.cpp's dw_atexit registering
 *    itself from BOTH static init and the first dispatch behind a once-guard.  Each is a
 *    per-instrument patch for a process-wide bug, and each had to be reinvented by the
 *    next lane that got bitten.  A comment telling people to be careful was already
 *    there.  It did not work.
 *
 *  THE FIX -- interposition, not discipline.
 *
 *  This TU DEFINES `atexit`.  Every atexit call from the emulator's own objects binds
 *  here instead of to libc (libSystem/libc are dylibs; a definition in the executable
 *  wins for the executable's references, and dylib-internal calls -- notably SDL_Init's
 *  own registration of SDL_Quit -- are untouched, which is exactly what we want, since
 *  SDL_Quit is the one handler the bypass MUST keep skipping).  Each registration is
 *  recorded in an ORDERED table and then forwarded to the real atexit, so normal exits
 *  behave exactly as before.
 *
 *  NSExitDumpBarrier() marks the index at which [DUMP-DONE] is about to be registered.
 *  On the bypass path, NSExitDumpRunPreBarrier() runs -- itself, by hand, in libc's LIFO
 *  order -- every handler below that barrier, i.e. precisely the set _exit() used to
 *  throw away, naming each one before it runs it.  Nothing is dropped, and the receipt
 *  says how many there were.
 *
 *  THE RECEIPT IS THE POINT.  NSExitDumpCensus() prints unconditionally on every
 *  atexit path that reaches [DUMP-DONE], so that:
 *    - "nothing was registered"      renders as  intercepted=0            (a measurement)
 *    - "the registry never ran"      renders as  NO [DUMP-REGISTRY] LINE  (not a zero)
 *    - "the barrier was never set"   renders as  barrier=UNSET            (loud)
 *    - "the table overflowed"        renders as  overflow=N NOT-TRACKED   (loud)
 *  A silent skip is no longer expressible on those paths.  It is not a crash-path
 *  reporter: emul_thread_fatal returns the tick thread without exit(), so no atexit
 *  handler runs there and NO [DUMP-REGISTRY] LINE is UNPRINTED, not a zero.
 *
 *  Controlled CPU-thread aborts use a separate explicit-diagnostic-only rescue,
 *  including post-barrier entries. See NSExitDumpRunFatalRegistered below; this
 *  does not turn the generic interposer into a signal-safe teardown chain.
 *
 *  All state is POD and constant-initialised: this file's own machinery must be usable
 *  from the very first static-init atexit call in the program, so it cannot itself have
 *  a dynamic initialiser.
 *
 *  See SheepShaver/docs/DIAGNOSTICS.md "[DUMP-REGISTRY] -- exit-dump census".
 */

#ifndef NS_EXIT_DUMPS_H
#define NS_EXIT_DUMPS_H

#ifdef __cplusplus
extern "C" {
#endif

/* Mark "everything registered so far is below the barrier". Called once, from
 * ns_register_late_atexit_dumps(), immediately BEFORE the [DUMP-DONE] handler is
 * registered. Idempotent; a second call is reported and ignored. */
void NSExitDumpBarrier(void);

/* Run every pre-barrier handler that _exit() is about to discard, in libc's LIFO order,
 * naming each before it runs. Safe to call more than once (each handler runs at most
 * once). `why` is echoed into the receipt. Call ONLY on a path that is about to _exit();
 * on a path that returns into the real atexit chain, libc still owns these. */
void NSExitDumpRunPreBarrier(const char *why);

/* Rescue ONLY explicit NS_EXIT_DUMP/RegisterNamed diagnostics before a controlled
 * CPU-thread abort, while guest memory is still mapped. Unlike term rescue this
 * includes late registrations and works before the barrier, but never runs bare
 * atexit or foreign-image handlers. Any NoRescue registration vetoes every alias
 * of that function. No signal/crash safety is promised.
 * Call only when abort/_exit follows: libc forwarding is unchanged. Reentry is
 * ignored; each function is claimed before invocation, including duplicate entries.
 * Registration must be quiescent; simultaneous term/libc drain is outside this
 * contract. The existing registry does not synchronize publishing its entries. */
void NSExitDumpRunFatalRegistered(const char *why);

/* True only while the controlled fatal rescue invokes its registered diagnostics.
 * A reason-sensitive writer must not label that callback as a normal exit merely
 * because it also serves libc/term drains. This is context, not proof of signal
 * safety or the eventual process status; the quiescent fatal-drain contract above
 * still applies. It is cleared when the rescue returns, including after reentry. */
int NSExitDumpInFatalRescue(void);

/* Did a manual registry rescue already claim this function? The fatal fixed list
 * uses this to retain unregistered fallbacks without duplicating registered dumps.
 * It describes manual rescue only, not libc's normal atexit execution. */
int NSExitDumpWasRun(void (*fn)(void));

/* Print the census receipt on atexit paths that reach this call.  It is not invoked
 * on emul_thread_fatal's return-from-tick-thread path; absence is then UNPRINTED,
 * a different fact from a zero count. */
void NSExitDumpCensus(const char *tag);

/* Attach a human name to a handler, for the receipt. Optional: unnamed handlers are
 * symbolised with dladdr(), which resolves exported functions but not file-static ones
 * or lambdas. Returns the same value as atexit(). Registers exactly once. */
int  NSExitDumpRegisterNamed(const char *name, void (*fn)(void));

/* Declare that this run's owner expects a later exact-name/function registration. The
 * census prints NOT-REGISTERED only when that exact pair was not subsequently registered
 * through an exact-name API before NSExitDumpBarrier(); it never guesses from dladdr()
 * hints or bare atexit(). `name` must remain valid through NSExitDumpCensus() (the macro
 * stringifies a static literal). Both calls must happen before the barrier, while the
 * registry prefix is immutable; late/event-driven owners cannot use this contract yet. */
int  NSExitDumpExpectNamed(const char *name, void (*fn)(void));

/* Register a handler that must be CENSUSED but never RESCUED -- i.e. the _exit() bypass
 * is required to keep skipping it. The reason is printed next to it in the receipt, so
 * the skip is on the record instead of being an invisible property of link order.
 * Handlers whose code lives in a foreign dylib are detected and held automatically; this
 * is for the cases where our own code registers something with the same hazard. */
int  NSExitDumpRegisterNoRescue(const char *name, const char *why, void (*fn)(void));

/* Test/introspection accessors. Counts only; the ZERO RULE applies to their readers --
 * a 0 from these means "nothing was intercepted", and is only meaningful in a run where
 * NSExitDumpCensus() printed. */
int  NSExitDumpCount(void);        /* handlers intercepted (excludes overflow)          */
int  NSExitDumpPreBarrierCount(void); /* of those, how many sit below the barrier       */
int  NSExitDumpRanCount(void);     /* how many WE ran (term or controlled fatal rescue) */
int  NSExitDumpOverflowCount(void);/* registrations we could not track -- must be 0     */
int  NSExitDumpBarrierIsSet(void); /* 0 = barrier never set (see receipt)               */
int  NSExitDumpNoRescueCount(void);/* held back on purpose, each named in the receipt   */
int  NSExitDumpExpectedCount(void);/* explicit exact-name expectations                    */
int  NSExitDumpMissingExpectedCount(void); /* -1 = UNMEASURED (either table overflowed) */

#ifdef __cplusplus
}
#endif

/* Registration macro for new end-of-run dumps. Prefer it over a bare atexit(): the
 * receipt then names the instrument instead of an address.
 *
 *     NS_EXIT_DUMP(my_report);      // instead of  atexit(my_report);
 */
#define NS_EXIT_DUMP(fn) NSExitDumpRegisterNamed(#fn, (fn))
#define NS_EXIT_DUMP_EXPECT(fn) NSExitDumpExpectNamed(#fn, (fn))

#endif /* NS_EXIT_DUMPS_H */
