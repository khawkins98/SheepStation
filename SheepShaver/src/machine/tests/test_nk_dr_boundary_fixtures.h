/*
 * test_nk_dr_boundary_fixtures.h - TEST-ONLY #1053 seam fixture transcription.
 *
 * These lists mirror SheepShaver/tools/nk-dr-seams/v1/v02.27-oracle.json and
 * v02.27.json so the pure state-machine test can replay real observed event
 * sequences without linking a JSON reader, and without putting any PC, opcode,
 * or runtime-admission logic into the production boundary state.
 *
 * tools/test_nk_dr_boundary_state_scope.py re-derives every line below from
 * the JSON and fails if this file drifts. Do not hand-edit: regenerate from the
 * fixtures instead.
 *
 * A scenario here is an OBSERVATION RECORD. Replaying it proves the state
 * machine accepts the observed ordering; it never authorizes a runtime route.
 * The "transaction" strings are lifetime/correlation IDs from the fixture, not
 * live BoundaryTxn IDs -- one correlation ID may span several sequential
 * transactions joined through a committed frame.
 */
#ifndef TEST_NK_DR_BOUNDARY_FIXTURES_H
#define TEST_NK_DR_BOUNDARY_FIXTURES_H

/* NS_FIXTURE_SCENARIO(scenario_id, external_parent_transaction_or_empty) */
#define NS_FIXTURE_SCENARIOS \
	NS_FIXTURE_SCENARIO("dr-fetch-dispatch", "") \
	NS_FIXTURE_SCENARIO("ordinary-jsr-balanced", "") \
	NS_FIXTURE_SCENARIO("exception-entry-rte", "") \
	NS_FIXTURE_SCENARIO("inner-handler-call-return", "exception-0") \
	NS_FIXTURE_SCENARIO("nested-exception-lifo", "") \
	NS_FIXTURE_SCENARIO("mixedmode-portable-call", "") \
	NS_FIXTURE_SCENARIO("startinit-bsr-relocated-return", "") \
	NS_FIXTURE_SCENARIO("fe01-native-return-shadow", "") \
	NS_FIXTURE_SCENARIO("aline-continuation-rts-shadow", "") \
	NS_FIXTURE_SCENARIO("rte-format0-shadow", "") \
	NS_FIXTURE_SCENARIO("contextblock-r1-save-restore", "") \
	/* end */

/* NS_FIXTURE_EVENT(scenario_id, alias, event_id, correlation_transaction, ordinal) */
#define NS_FIXTURE_EVENTS \
	NS_FIXTURE_EVENT("dr-fetch-dispatch", "fetch", "dr.fetch.halfword", "fetch-0", 0) \
	NS_FIXTURE_EVENT("dr-fetch-dispatch", "dispatch", "dr.dispatch.branch", "fetch-0", 1) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "producer", "rom.ordinary-call.producer", "ordinary-call-0", 0) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "producer-effect", "dr.call.producer-effect", "ordinary-call-0", 1) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "target-word-0", "dr.call.target-word-0", "ordinary-call-0", 2) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "target-high-insert", "dr.call.target-high-insert", "ordinary-call-0", 3) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "target-low-insert", "dr.call.target-low-insert", "ordinary-call-0", 4) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "target-ctr-install", "dr.call.target-ctr-install", "ordinary-call-0", 5) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "target-lr-install", "dr.call.target-lr-install", "ordinary-call-0", 6) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "target-word-1", "dr.call.target-word-1", "ordinary-call-0", 7) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "return-push", "dr.call.return-push", "ordinary-call-0", 8) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "push-successor", "dr.call.push-successor", "ordinary-call-0", 9) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "rts-target-read", "dr.startinit-bsr.rts-target-read", "ordinary-call-0", 10) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "rts-successor", "dr.startinit-bsr.rts-successor", "ordinary-call-0", 11) \
	NS_FIXTURE_EVENT("ordinary-jsr-balanced", "resumed-continuation", "rom.ordinary-call.continuation", "ordinary-call-0", 12) \
	NS_FIXTURE_EVENT("exception-entry-rte", "bank-save", "dr.exception.bank-save", "exception-0", 0) \
	NS_FIXTURE_EVENT("exception-entry-rte", "bank-load", "dr.exception.bank-load", "exception-0", 1) \
	NS_FIXTURE_EVENT("exception-entry-rte", "frame-start", "dr.exception.frame-start", "exception-0", 2) \
	NS_FIXTURE_EVENT("exception-entry-rte", "saved-pc-store", "dr.exception.saved-pc-store", "exception-0", 3) \
	NS_FIXTURE_EVENT("exception-entry-rte", "vector-select", "dr.exception.vector-select", "exception-0", 4) \
	NS_FIXTURE_EVENT("exception-entry-rte", "handler-target-load", "dr.exception.handler-target-load", "exception-0", 5) \
	NS_FIXTURE_EVENT("exception-entry-rte", "frame-vector-store", "dr.exception.frame-vector-store", "exception-0", 6) \
	NS_FIXTURE_EVENT("exception-entry-rte", "handler-first-fetch", "dr.exception.handler-first-fetch", "exception-0", 7) \
	NS_FIXTURE_EVENT("exception-entry-rte", "entry-successor", "dr.exception.entry-successor", "exception-0", 8) \
	NS_FIXTURE_EVENT("exception-entry-rte", "saved-target-read", "dr.rte.saved-target-read", "exception-0", 9) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-helper-call", "dr.rte.helper-call", "exception-0", 10) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-frame-add4", "dr.rte.frame-add4", "exception-0", 11) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-frame-add8", "dr.rte.frame-add8", "exception-0", 12) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-sr-call", "dr.rte.sr-call", "exception-0", 13) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-sr-load", "dr.rte.sr-load", "exception-0", 14) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-sr-decode", "dr.rte.sr-decode", "exception-0", 15) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-sr-ctr-install", "dr.rte.sr-ctr-install", "exception-0", 16) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-sr-no-change", "dr.rte.sr-no-change", "exception-0", 17) \
	NS_FIXTURE_EVENT("exception-entry-rte", "resumed-first-fetch", "dr.rte.resumed-first-fetch", "exception-0", 18) \
	NS_FIXTURE_EVENT("exception-entry-rte", "rte-entry-successor", "dr.rte.entry-successor", "exception-0", 19) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "inner-producer", "rom.inner-call.producer", "inner-call-0", 0) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "inner-target-word-0", "dr.call.target-word-0", "inner-call-0", 1) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "inner-target-word-1", "dr.call.target-word-1", "inner-call-0", 2) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "inner-return-push", "dr.call.return-push", "inner-call-0", 3) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "inner-target-prefix", "rom.inner-call.target-prefix", "inner-call-0", 4) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "activation-target-read", "dr.activation.saved-target-read", "inner-call-0", 5) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "activation-stack-replacement", "dr.activation.stack-replacement", "inner-call-0", 6) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "activation-first-fetch", "dr.activation.resumed-first-fetch", "inner-call-0", 7) \
	NS_FIXTURE_EVENT("inner-handler-call-return", "activation-fetch-successor", "dr.activation.first-fetch-successor", "inner-call-0", 8) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "outer-frame", "dr.exception.frame-start", "outer-exception-0", 0) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "outer-handler", "dr.exception.handler-first-fetch", "outer-exception-0", 1) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "inner-frame", "dr.exception.frame-start", "inner-exception-0", 2) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "inner-handler", "dr.exception.handler-first-fetch", "inner-exception-0", 3) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "inner-saved-target", "dr.rte.saved-target-read", "inner-exception-0", 4) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "inner-resumed-fetch", "dr.rte.resumed-first-fetch", "inner-exception-0", 5) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "outer-saved-target", "dr.rte.saved-target-read", "outer-exception-0", 6) \
	NS_FIXTURE_EVENT("nested-exception-lifo", "outer-resumed-fetch", "dr.rte.resumed-first-fetch", "outer-exception-0", 7) \
	NS_FIXTURE_EVENT("mixedmode-portable-call", "mixedmode-producer", "rom.mixedmode.producer", "mixedmode-call-0", 0) \
	NS_FIXTURE_EVENT("mixedmode-portable-call", "mixedmode-target-word-0", "dr.call.target-word-0", "mixedmode-call-0", 1) \
	NS_FIXTURE_EVENT("mixedmode-portable-call", "mixedmode-target-word-1", "dr.call.target-word-1", "mixedmode-call-0", 2) \
	NS_FIXTURE_EVENT("mixedmode-portable-call", "mixedmode-return-push", "dr.call.return-push", "mixedmode-call-0", 3) \
	NS_FIXTURE_EVENT("mixedmode-portable-call", "mixedmode-continuation", "rom.mixedmode.continuation", "mixedmode-call-0", 4) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "bsr-producer", "rom.startinit-bsr.producer", "startinit-bsr-0", 0) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "return-push", "dr.startinit-bsr.return-push", "startinit-bsr-0", 1) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "push-successor", "dr.startinit-bsr.push-successor", "startinit-bsr-0", 2) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "relocation-load", "dr.startinit-bsr.relocation-load", "startinit-bsr-0", 3) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "relocation-store", "dr.startinit-bsr.relocation-store", "startinit-bsr-0", 4) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "rts-target-read", "dr.startinit-bsr.rts-target-read", "startinit-bsr-0", 5) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "rts-successor", "dr.startinit-bsr.rts-successor", "startinit-bsr-0", 6) \
	NS_FIXTURE_EVENT("startinit-bsr-relocated-return", "resumed-continuation", "rom.startinit-bsr.continuation", "startinit-bsr-0", 7) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "fe01-add8", "dr.fe01.frame-add8", "fe01-return-0", 0) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "fe01-branch", "dr.fe01.shared-tail-branch", "fe01-return-0", 1) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-add8", "dr.rte.frame-add8", "fe01-return-0", 2) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-sr-call", "dr.rte.sr-call", "fe01-return-0", 3) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-sr-load", "dr.rte.sr-load", "fe01-return-0", 4) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-sr-decode", "dr.rte.sr-decode", "fe01-return-0", 5) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-sr-ctr", "dr.rte.sr-ctr-install", "fe01-return-0", 6) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-no-change", "dr.rte.sr-no-change", "fe01-return-0", 7) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-fetch", "dr.rte.resumed-first-fetch", "fe01-return-0", 8) \
	NS_FIXTURE_EVENT("fe01-native-return-shadow", "tail-successor", "dr.rte.entry-successor", "fe01-return-0", 9) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "cursor-read", "dr.aline.continuation-cursor-read", "aline-retire-0", 0) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "slot-store", "dr.aline.continuation-slot-store", "aline-retire-0", 1) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "slot-successor", "dr.aline.continuation-slot-successor", "aline-retire-0", 2) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "rts-read", "dr.startinit-bsr.rts-target-read", "aline-retire-0", 3) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "rts-successor", "dr.startinit-bsr.rts-successor", "aline-retire-0", 4) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "first-fetch", "dr.aline.rts-first-fetch", "aline-retire-0", 5) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "fetch-successor", "dr.aline.rts-fetch-successor", "aline-retire-0", 6) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "frame-add4", "dr.aline.rts-frame-add4", "aline-retire-0", 7) \
	NS_FIXTURE_EVENT("aline-continuation-rts-shadow", "tail-successor", "dr.aline.rts-tail-successor", "aline-retire-0", 8) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "format-word", "dr.rte.format-word-read", "rte-format0-0", 0) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "table-base", "dr.rte.format-table-base", "rte-format0-0", 1) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "table-select", "dr.rte.format-table-select", "rte-format0-0", 2) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "helper-load", "dr.rte.format-helper-load", "rte-format0-0", 3) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "sr-word", "dr.rte.sr-word-read", "rte-format0-0", 4) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "helper-install", "dr.rte.helper-install", "rte-format0-0", 5) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "saved-target", "dr.rte.saved-target-read", "rte-format0-0", 6) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "helper-call", "dr.rte.helper-call", "rte-format0-0", 7) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "frame-add8", "dr.rte.frame-add8", "rte-format0-0", 8) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "sr-call", "dr.rte.sr-call", "rte-format0-0", 9) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "sr-load", "dr.rte.sr-load", "rte-format0-0", 10) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "sr-decode", "dr.rte.sr-decode", "rte-format0-0", 11) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "sr-ctr", "dr.rte.sr-ctr-install", "rte-format0-0", 12) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "sr-no-change", "dr.rte.sr-no-change", "rte-format0-0", 13) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "fetch", "dr.rte.resumed-first-fetch", "rte-format0-0", 14) \
	NS_FIXTURE_EVENT("rte-format0-shadow", "successor", "dr.rte.entry-successor", "rte-format0-0", 15) \
	NS_FIXTURE_EVENT("contextblock-r1-save-restore", "save-r1", "context.save-r1", "context-save-0", 0) \
	NS_FIXTURE_EVENT("contextblock-r1-save-restore", "save-successor", "context.save-r1-successor", "context-save-0", 1) \
	NS_FIXTURE_EVENT("contextblock-r1-save-restore", "restore-r1", "context.restore-r1", "context-restore-0", 2) \
	NS_FIXTURE_EVENT("contextblock-r1-save-restore", "restore-successor", "context.restore-r1-successor", "context-restore-0", 3) \
	/* end */

/* NS_FIXTURE_REJECT(reject_id, family) -- never admitted, never replayed. */
#define NS_FIXTURE_REJECTS \
	NS_FIXTURE_REJECT("reject-rtd-rtr", "rtd-rtr") \
	NS_FIXTURE_REJECT("reject-context-save-restore", "context-save-restore") \
	NS_FIXTURE_REJECT("reject-fe01-native-return", "fe01-native-return") \
	NS_FIXTURE_REJECT("reject-fc10-fc11-restore", "fc10-fc11-restore") \
	NS_FIXTURE_REJECT("reject-other-pc-replacement", "other-pc-replacement") \
	NS_FIXTURE_REJECT("reject-unlisted-call-push-forms", "unlisted-call-push-forms") \
	NS_FIXTURE_REJECT("reject-atrap-push-forms", "atrap-push-forms") \
	NS_FIXTURE_REJECT("reject-dr-common-edp-init-observation", "dr-common-edp-init-observation") \
	NS_FIXTURE_REJECT("reject-dr-cache-allocator-observation", "dr-cache-allocator-observation") \
	NS_FIXTURE_REJECT("reject-dr-cache-linker", "dr-cache-linker") \
	/* end */

/* NS_FIXTURE_FAMILY(family_id, status) -- manifest admission families. */
#define NS_FIXTURE_FAMILIES \
	NS_FIXTURE_FAMILY("dr-fetch-dispatch", "conditional-admit") \
	NS_FIXTURE_FAMILY("ordinary-jsr", "conditional-admit") \
	NS_FIXTURE_FAMILY("exception-bank-frame", "conditional-admit") \
	NS_FIXTURE_FAMILY("exception-inherited-current-bank", "conditional-admit") \
	NS_FIXTURE_FAMILY("rte-format0-shadow", "conditional-admit") \
	NS_FIXTURE_FAMILY("rte", "conditional-admit") \
	NS_FIXTURE_FAMILY("fe01-native-return-shadow", "conditional-admit") \
	NS_FIXTURE_FAMILY("aline-continuation-rts-shadow", "conditional-admit") \
	NS_FIXTURE_FAMILY("inner-handler-call", "conditional-admit") \
	NS_FIXTURE_FAMILY("activation-inner-return", "conditional-admit") \
	NS_FIXTURE_FAMILY("activation-pc-relative-jsr-owner", "conditional-admit") \
	NS_FIXTURE_FAMILY("mixedmode-producer-call", "conditional-admit") \
	NS_FIXTURE_FAMILY("startinit-bsr-relocated-return", "conditional-admit") \
	NS_FIXTURE_FAMILY("contextblock-r1-save-restore", "conditional-admit") \
	/* end */

#endif  /* TEST_NK_DR_BOUNDARY_FIXTURES_H */
