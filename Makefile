.PHONY: help configure build test run release check format clean

help: ## Show available commands
	@grep -E '^[a-zA-Z_-]+:.*?## ' $(MAKEFILE_LIST) | awk 'BEGIN {FS = ":.*?## "}; {printf "  \033[36m%-10s\033[0m %s\n", $$1, $$2}'

configure: ## Configure Debug CMake preset (Ninja + ASan/UBSan + compile_commands.json)
	cmake --preset debug

build: ## Build Debug target (auto-configures if needed)
	@test -f build/build.ninja || cmake --preset debug
	cmake --build --preset debug

test: build ## Build and run all CTest unit tests
	ctest --preset debug

run: build ## Build and run wattguard
	./build/wattguard

release: ## Configure and build Release target
	@test -f build-release/build.ninja || cmake --preset release
	cmake --build --preset release

check: build ## Run clangd diagnostics across src/ and tests/
	@for f in src/*.cpp tests/*.cpp; do echo "==> clangd $$f"; clangd --check="$$f" 2>&1 | tail -n 1; done

format: ## Format all C++ headers and source files with clang-format
	clang-format -i include/wattguard/*.hpp src/*.cpp tests/*.cpp

clean: ## Remove build directories
	rm -rf build build-release
