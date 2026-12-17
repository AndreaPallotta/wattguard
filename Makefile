.PHONY: help configure build test run release check format clean kmod kmod-test kmod-clean

help: ## Show available commands
	@grep -E '^[a-zA-Z_-]+:.*?## ' $(MAKEFILE_LIST) | awk 'BEGIN {FS = ":.*?## "}; {printf "  \033[36m%-12s\033[0m %s\n", $$1, $$2}'

configure: ## Configure Debug CMake preset (Ninja + ASan/UBSan + compile_commands.json)
	cmake --preset debug

build: ## Build Debug C++20 userspace target (auto-configures if needed)
	@test -f build/build.ninja || cmake --preset debug
	cmake --build --preset debug

test: build ## Build and run all CTest unit tests
	ctest --preset debug

run: build ## Build and run wattguard
	./build/wattguard

release: ## Configure and build Release C++20 target
	@test -f build-release/build.ninja || cmake --preset release
	cmake --build --preset release

check: build ## Run clangd diagnostics across src/ and tests/
	@for f in src/*.cpp tests/*.cpp; do echo "==> clangd $$f"; clangd --check="$$f" 2>&1 | tail -n 1; done

format: ## Format all C++ headers and source files with clang-format
	clang-format -i include/wattguard/*.hpp src/*.cpp tests/*.cpp

kmod: ## Build kmod/wattguard_kmod.ko and generate kmod/compile_commands.json (via bear)
	cd kmod && $(MAKE) clean && bear -- $(MAKE)

kmod-test: kmod build ## Safely load, test /dev/wattguard, inspect dmesg, and unload wattguard_kmod.ko inside KVM (vng -r)
	vng -r -- bash -c 'set -euo pipefail; trap "rmmod wattguard_kmod 2>/dev/null || true" EXIT; insmod kmod/wattguard_kmod.ko; lsmod | grep -q "^wattguard_kmod "; test -c /dev/wattguard; ./build/kmod_smoke_test; rmmod wattguard_kmod; trap - EXIT; dmesg | grep wattguard_kmod; ! dmesg | grep -qE "Oops|BUG:|WARNING:|Call Trace"'

kmod-clean: ## Clean kernel module build artifacts
	cd kmod && $(MAKE) clean && rm -f compile_commands.json

clean: kmod-clean ## Remove all C++ and kernel module build artifacts
	rm -rf build build-release
