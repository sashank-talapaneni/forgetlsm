# ForgetLSM top-level targets. `make test` is the everyday command.
BUILD_DIR ?= build
# Parallel jobs for make/ninja, ctest and test threads. Default 3: the laptop
# shuts down from heat with all 22 threads, and the session has a 3-CPU quota.
# Override: FL_JOBS=2 make test
FL_JOBS ?= 3
export FL_JOBS
GENERATOR := $(shell command -v ninja >/dev/null 2>&1 && echo Ninja || echo "Unix Makefiles")

.PHONY: all build test t1-full ci demo clean distclean rocksdb

all: build

rocksdb:
	scripts/fetch_rocksdb.sh

build: rocksdb
	cmake -S . -B $(BUILD_DIR) -G "$(GENERATOR)" -DFL_WERROR=ON
	cmake --build $(BUILD_DIR) --parallel $(FL_JOBS)

# Everything except the long T1 profile (label t1_full), under nice -n 10.
test: build
	nice -n 10 ctest --test-dir $(BUILD_DIR) --output-on-failure -j $(FL_JOBS) -LE t1_full

# Full T1 differential profile: seeds 1-60 x 10,000 operations (docs/evaluation.md T1 says 1-100;
# reduced to 1-60 by team decision, docs/decisions.md ADR-7).
# Runs under nice -n 10 so a long run does not starve the machine.
# Batches: T1_SEEDS=1-10 make t1-full runs only seeds 1-10. Threads = FL_JOBS.
t1-full: build
	nice -n 10 ctest --test-dir $(BUILD_DIR) --output-on-failure -V -L t1_full

ci:
	scripts/ci.sh

demo:
	@echo "demo not implemented yet"
	@exit 1

clean:
	rm -rf $(BUILD_DIR)

# Also removes the RocksDB checkout and build (refetch takes a few minutes).
distclean: clean
	rm -rf third_party/rocksdb
