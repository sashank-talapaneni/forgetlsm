# ForgetLSM top-level targets. `make test` is the everyday command.
BUILD_DIR ?= build
GENERATOR := $(shell command -v ninja >/dev/null 2>&1 && echo Ninja || echo "Unix Makefiles")

.PHONY: all build test ci demo clean distclean rocksdb

all: build

rocksdb:
	scripts/fetch_rocksdb.sh

build: rocksdb
	cmake -S . -B $(BUILD_DIR) -G "$(GENERATOR)" -DFL_WERROR=ON
	cmake --build $(BUILD_DIR) --parallel

test: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure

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
