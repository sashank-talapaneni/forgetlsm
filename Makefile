# ForgetLSM top-level targets. `make test` is the everyday command.
BUILD_DIR ?= build
GENERATOR := $(shell command -v ninja >/dev/null 2>&1 && echo Ninja || echo "Unix Makefiles")

.PHONY: all build test t1-full ci demo clean distclean rocksdb

all: build

rocksdb:
	scripts/fetch_rocksdb.sh

build: rocksdb
	cmake -S . -B $(BUILD_DIR) -G "$(GENERATOR)" -DFL_WERROR=ON
	cmake --build $(BUILD_DIR) --parallel

# Everything except the long T1 profile (label t1_full).
test: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure -LE t1_full

# Full T1 differential profile: seeds 1-100 x 10,000 operations (docs/evaluation.md T1).
t1-full: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure -V -L t1_full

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
