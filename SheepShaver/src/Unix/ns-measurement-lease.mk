# ns-measurement-lease.mk -- hold a plain `make` in src/Unix while a SCORED measurement runs.
#
# WHY (#2064).  `make build-ss`, `make test-jit` and tools/gates.sh already wait on
# ns-measurement-lease.sh, but the build agents actually type -- `make -C
# SheepShaver/src/Unix`, `cd src/Unix && make -j8`, `taskpolicy -b make ...` --
# did not.  On 2026-09-25/26 such builds voided 4 of 12 rounds of the #2051 A/B2,
# 3 of 8 arms of the #2041 VM-on check and 5 of 24 arms of the first clamp
# acceptance.  In plain terms: a compile started while someone else's timed boots
# were running, and their numbers had to be thrown away.
#
# HOW.  The wait runs at PARSE time through $(shell ...), before make builds any
# target.  A prerequisite target would not do: under -j the object files compile
# in parallel with it, so the "wait" would start the compile anyway.  With no live
# `measurement=1` marker the helper prints nothing (--quiet) and the build is
# exactly as before.  The helper's stderr (waiting, released, override banner)
# reaches the terminal live; only its exit status is captured.
#
# BOUNDS AND OVERRIDE (owned by SheepShaver/tools/README-slots.md).
#   NS_MEASUREMENT_WAIT (default NS_HOST_WAIT, 7200 s) bounds the wait; still held at the bound,
#   the build stops with an error and compiles nothing.
#   NS_GATES_IGNORE_MEASUREMENT=1 proceeds; the helper prints a banner and, when a
#   lease IS held, appends a receipt line naming this build to
#   $NS_MEASUREMENT_RECEIPTS (default /tmp/ns-measurement-lease.receipts).
#
# SKIPPED, deliberately:
#   - `make -n`/`-pn` (nothing compiles; SheepShaver/Makefile's
#     ijit-runtime-link-audit runs `make -C src/Unix -pn` inside build-ss);
#   - goals that only delete or inspect: clean distclean depend dep uninstall;
#   - a restart after make regenerated this Makefile (MAKE_RESTARTS) and any sub-make
#     below one that already waited (NS_MEASUREMENT_LEASE_WAITED, exported below);
#   - a checkout without the helper (an old tree, a tarball): noted once, not fatal.
#
# WHAT IT DOES NOT ESTABLISH.  It is cooperative and checked once, at the start of
# the build.  A measurement that begins after this check is not protected from the
# rest of the build, and compiles that do not go through this Makefile (./configure
# run by hand, pytest-only runs, an older checkout) are not held. The machine-layer
# unit tests include it too (src/machine/Makefile, #2081 item 1).
# ns-load-ab's compiler census stays the witness for all of those.

NS_MEASUREMENT_HELPER ?= ../../tools/ns-measurement-lease.sh
NS_MEASUREMENT_EXEMPT_GOALS := clean distclean depend dep uninstall

ns_lease_goals := $(if $(MAKECMDGOALS),$(filter-out $(NS_MEASUREMENT_EXEMPT_GOALS),$(MAKECMDGOALS)),all)
ns_lease_dry := $(findstring n,$(firstword -$(MAKEFLAGS)))

ifeq ($(NS_MEASUREMENT_LEASE_WAITED)$(MAKE_RESTARTS)$(ns_lease_dry),)
ifneq ($(ns_lease_goals),)
ns_lease_rc := $(shell if [ -f '$(NS_MEASUREMENT_HELPER)' ]; then bash '$(NS_MEASUREMENT_HELPER)' wait --quiet --who 'make $(ns_lease_goals) in $(CURDIR) (make pid '"$$PPID"')' >&2; echo $$?; else echo absent; fi)
ifeq ($(ns_lease_rc),absent)
$(info ns-measurement-lease.mk: helper absent ($(NS_MEASUREMENT_HELPER)); this build is NOT held for scored measurements)
else ifneq ($(ns_lease_rc),0)
$(error measurement lease: not building (helper exit $(ns_lease_rc); 3 = a scored measurement still holds the host at NS_MEASUREMENT_WAIT). Retry later, or set NS_GATES_IGNORE_MEASUREMENT=1 and tell the lease owner)
endif
endif
endif

export NS_MEASUREMENT_LEASE_WAITED := 1
