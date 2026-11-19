# ForgetLSM top-level targets. `make test` is the everyday command.
BUILD_DIR ?= build
# Parallel jobs for make/ninja, ctest and test threads. Default 3: the laptop
# shuts down from heat with all 22 threads, and the session has a 3-CPU quota.
# Override: FL_JOBS=2 make test
FL_JOBS ?= 3
export FL_JOBS
GENERATOR := $(shell command -v ninja >/dev/null 2>&1 && echo Ninja || echo "Unix Makefiles")

.PHONY: all build test t1-full t4-full tsan ci demo clean distclean rocksdb ui-install ui-build ui-test ui-screens

all: build

rocksdb:
	scripts/fetch_rocksdb.sh

build: rocksdb
	cmake -S . -B $(BUILD_DIR) -G "$(GENERATOR)" -DFL_WERROR=ON
	cmake --build $(BUILD_DIR) --parallel $(FL_JOBS)

# Everything except the long T1 and T4 profiles (labels t1_full, t4_full), under nice -n 10.
test: build
	nice -n 10 ctest --test-dir $(BUILD_DIR) --output-on-failure -j $(FL_JOBS) -LE 't1_full|t4_full'

# Full T1 differential profile: seeds 1-60 x 10,000 operations (docs/evaluation.md T1 says 1-100;
# reduced to 1-60 by team decision, docs/decisions.md ADR-7).
# Runs under nice -n 10 so a long run does not starve the machine.
# Batches: T1_SEEDS=1-10 make t1-full runs only seeds 1-10. Threads = FL_JOBS.
t1-full: build
	nice -n 10 ctest --test-dir $(BUILD_DIR) --output-on-failure -V -L t1_full

# ThreadSanitizer: our code and the tests instrumented, in build-tsan/ (RocksDB itself is
# not instrumented; tests/tsan.supp explains the two RocksDB-internal suppressions).
# Runs the store, lock, concurrency, failpoint, T3 and erasure (worker, recheck timer) tests.
# setarch -R turns off address randomization, which TSan needs on newer kernels (also for
# the build: CMake runs the test binary to discover the tests).
TSAN_FILTER ?= Store*:Concurrency*:Failpoint*:StoreFailpoint*:PauseTest*:LockManager*:LockOrder*:ErasureCheck*:Erasure*:T5*:T6*:T16*:T21*:Recheck*:Cancel*:Demo*:RestartFloor*:T7*:T9*:T10*:T18*:Step5*:ConfigsAC*:T19*:T20*:Cleanup*:T8*:Audit*:T14*:T12*:T13*:FileCheck*:T17*:Stats*:Describe*
# Full T4 crash profile: 200 SIGKILL runs, one child process at a time, under nice -n 10.
# T4_RUNS=1-20 make t4-full runs only part of it; scripts/t4_batches.sh runs it in batches.
t4-full: build
	nice -n 10 ctest --test-dir $(BUILD_DIR) --output-on-failure -V -L t4_full

tsan: rocksdb
	cmake -S . -B build-tsan -G "$(GENERATOR)" -DFL_WERROR=ON -DFL_TSAN=ON
	setarch -R cmake --build build-tsan --parallel $(FL_JOBS) --target forgetlsm_tests
	TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1 suppressions=$(CURDIR)/tests/tsan.supp" nice -n 10 setarch -R \
	  build-tsan/tests/forgetlsm_tests --gtest_filter='$(TSAN_FILTER)'

ci:
	scripts/ci.sh

demo: build
	scripts/demo_check.sh

clean:
	rm -rf $(BUILD_DIR) build-tsan

# Also removes the RocksDB checkout and build (refetch takes a few minutes).
distclean: clean
	rm -rf third_party/rocksdb

# ---- console UI (P8b, docs/ui.md). Packages live only in ui/node_modules. ----
ui-install:
	cd ui && npm ci

ui/node_modules:
	cd ui && npm ci

# Type check + production build into ui/dist.
ui-build: ui/node_modules
	cd ui && nice -n 10 npm run build

# Vitest component tests.
ui-test: ui/node_modules
	cd ui && nice -n 10 npx vitest run

# Screenshots of every screen into docs/screens/ against a live bridge + engine.
ui-screens: build ui/node_modules
	cd ui && (test -d .browsers || PLAYWRIGHT_BROWSERS_PATH=$$PWD/.browsers npx playwright install chromium) && scripts/screens.sh

