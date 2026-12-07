.PHONY: test-host-integration

ifeq ($(shell uname -s),Darwin)
# Use a separate per-login mutex for DiskImages fixtures. A comprehensive gate
# already holds the global gate lock, so never re-enter it from this recipe.
E2E_HOST_LOCK := /usr/bin/lockf -k -t "$${NS_GATES_LOCK_WAIT:-7200}" "$$(getconf DARWIN_USER_TEMP_DIR)newsheep-e2e-host.lock"
endif

test-host-integration:
	$(MAKE) -C .. e2e/.venv/.installed
	@if [ "$${NS_MEASUREMENT_LEASE_WAITED:-}" != 1 ]; then \
		../tools/ns-measurement-lease.sh wait --quiet --who "e2e host integration" || \
		{ echo "E2E-HOST: UNMEASURED (measurement admission unavailable)"; exit 1; }; \
	fi
	@rc=0; $(E2E_HOST_LOCK) sh -c '\
		if [ "$${NS_MEASUREMENT_LEASE_WAITED:-}" != 1 ]; then \
			../tools/ns-measurement-lease.sh wait --max-wait 0 --quiet --who "e2e host integration launch" || \
			{ echo "E2E-HOST: UNMEASURED (measurement admission changed while waiting for fixture lock)"; exit 1; }; \
		fi; \
		export NS_MEASUREMENT_LEASE_WAITED=1; \
		exec .venv/bin/python -m pytest -q -n 0 --e2e-lane=host' || rc=$$?; \
	if [ "$$rc" -eq 75 ]; then echo "E2E-HOST: UNMEASURED (host fixture lock unavailable)"; fi; \
	exit "$$rc"
