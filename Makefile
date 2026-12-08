.PHONY: build clean host plugins pluginstats themes plugin-health help dev run sdk _update_sdk_versions _sync_sdk_versions test test-go-ui-unit build-go-ui-smoke clean-go-ui-smoke smoke smoke-core smoke-perf-baseline test-all test-calculator test-converter test-plugin test-time test-network test-quick test-legacy only_test check_deps release release-continue winget-update chocolatey-update www

ifeq ($(firstword $(MAKECMDGOALS)),smoke)
SMOKE_ARGUMENTS := $(wordlist 2,$(words $(MAKECMDGOALS)),$(MAKECMDGOALS))
SMOKE_CASE_TARGET := $(firstword $(filter-out slow,$(SMOKE_ARGUMENTS)))
SMOKE_CASE := $(if $(strip $(CASE)),$(strip $(CASE)),$(SMOKE_CASE_TARGET))
SMOKE_STEP_DELAY ?= $(if $(filter slow,$(SMOKE_ARGUMENTS)),500ms,)
ifneq ($(SMOKE_CASE_TARGET),)
.PHONY: $(SMOKE_CASE_TARGET)
$(SMOKE_CASE_TARGET):
	@:
endif
ifneq ($(filter slow,$(SMOKE_ARGUMENTS)),)
.PHONY: slow
slow:
	@:
endif
endif

SQLITE_BUILD_TAGS ?= sqlite_fts5

# GNU Make on Windows may choose Git's sh.exe without exposing Git usr/bin to
# recipes or $(shell ...) calls. The root build relies on sed/rm/uname before
# dependency checks run, so normalize PATH here instead of requiring callers to
# launch from a preconfigured MINGW64 shell.
ifeq ($(OS),Windows_NT)
    GIT_USR_BIN := $(patsubst %/bin/sh.exe,%/usr/bin,$(SHELL))
    ifneq ($(GIT_USR_BIN),$(SHELL))
        export PATH := $(GIT_USR_BIN);$(PATH)
    endif
endif

# The previous build always preferred Corepack when the shim existed, but some
# Node/Corepack installs expose the command while `corepack pnpm` still fails at
# runtime. Prefer a working global pnpm first, then fall back to a working
# Corepack shim so dependency checks and nested builds choose an executable CLI.
PNPM ?= $(shell if command -v pnpm >/dev/null 2>&1 && pnpm --version >/dev/null 2>&1; then echo pnpm; elif command -v corepack >/dev/null 2>&1 && corepack pnpm --version >/dev/null 2>&1; then echo "corepack pnpm"; else echo pnpm; fi)
export PNPM

# Version reads use this file's directory instead of the current working directory,
# so nested make invocations from other folders resolve the same paths.
REPO_ROOT := $(abspath $(dir $(firstword $(MAKEFILE_LIST))))

CURRENT_NODEJS_SDK_VERSION := $(shell node -p "require('$(REPO_ROOT)/wox.plugin.nodejs/package.json').version")
CURRENT_PYTHON_SDK_VERSION := $(shell sed -n 's/^version = "\(.*\)"/\1/p' $(REPO_ROOT)/wox.plugin.python/pyproject.toml)
NEXT_NODEJS_SDK_VERSION := $(shell node -e "const parts='$(CURRENT_NODEJS_SDK_VERSION)'.split('.').map(Number); if (parts.length !== 3 || parts.some(Number.isNaN)) process.exit(1); parts[2] += 1; console.log(parts.join('.'))")
NEXT_PYTHON_SDK_VERSION := $(shell node -e "const parts='$(CURRENT_PYTHON_SDK_VERSION)'.split('.').map(Number); if (parts.length !== 3 || parts.some(Number.isNaN)) process.exit(1); parts[2] += 1; console.log(parts.join('.'))")
SYNC_NODEJS_SDK_VERSION ?= $(NEXT_NODEJS_SDK_VERSION)
SYNC_PYTHON_SDK_VERSION ?= $(NEXT_PYTHON_SDK_VERSION)

# Wox is built for Windows only.
PLATFORM := windows
ARCH ?= amd64

# Same output name as the VS Code Run Wox launch config. Windows LocalDumps is
# registered for __debug_bin_wox.exe.
DEBUG_BIN_NAME := __debug_bin_wox.exe
RELEASE_DIR := release
# Keep package version in sync with the embedded updater constant used by release binaries.
VERSION := $(shell sed -n 's/^const CURRENT_VERSION = "\(.*\)"/\1/p' $(REPO_ROOT)/wox.core/updater/version.go)

help:
	@echo "Usage: make [target]"
	@echo ""
	@echo "Targets:"
	@echo "  help       Show this help message"
	@echo "  dev        Setup development environment"
	@echo "  run        Build and run the VS Code Run Wox debug binary"
	@echo "  test       Run tests"
	@echo "  test-go-ui-unit  Run retained-widget, automation-contract, and driver tests"
	@echo "  smoke      Run all native smoke cases, one package with CASE=perf, or one case with: make smoke launcher/plugin/calculator/001"
	@echo "  smoke-core Run the core native smoke cases in one shared Wox process"
	@echo "  smoke-soak Run the native stability soak (default 200 cycles)"
	@echo "             Add slow to pause 500ms after visible steps; override with SMOKE_STEP_DELAY=1s"
	@echo "  smoke-perf-baseline  Run the perf package 10 times and write JSON artifacts"
	@echo "  build      Build all components"
	@echo "  sdk        Bump SDK patch versions, publish SDKs, sync hosts, then run dev"
	@echo "  plugins    Update plugin store"
	@echo "  pluginstats  Update plugin statistics locally (requires GITHUB_TOKEN or gh auth login)"
	@echo "  themes     Update theme store"
	@echo "  plugin-health  Install store plugins headlessly and probe init/query"
	@echo "  www        Run docs dev server"
	@echo "  clean      Clean release directory"
	@echo "  host       Build plugin hosts, including the .NET flow host on Windows"
	@echo "  release    Create a new release (reads version from CHANGELOG.md)"
	@echo "  release-continue Re-push the existing top CHANGELOG release tag after a failed release run"
	@echo "  winget-update Check the latest stable Wox release and confirm before submitting its winget update"
	@echo "  chocolatey-update Package the latest stable Wox release and confirm before submitting to Chocolatey (CHOCOLATEY_ARGS=--dry-run or --yes)"

_check_deps:
	@echo "Checking required dependencies..."
	@command -v go >/dev/null 2>&1 || { echo "go is required but not installed. Visit https://golang.org/doc/install" >&2; exit 1; }
	@command -v node >/dev/null 2>&1 || { echo "nodejs is required but not installed. Visit https://nodejs.org/" >&2; exit 1; }
	@$(PNPM) --version >/dev/null 2>&1 || { echo "pnpm is required but unavailable. Install pnpm globally or enable Corepack for this Node.js installation." >&2; exit 1; }
	@command -v uv >/dev/null 2>&1 || { echo "uv is required but not installed. Visit https://github.com/astral-sh/uv" >&2; exit 1; }

ifeq ($(PLATFORM),windows)
	@uname -s | grep -q '^MINGW64_NT' || { \
		echo "Please run this command in MINGW64 environment. If you have not installed MINGW64, please install it first. refer to https://www.mingw-w64.org/downloads/ or scoop install mingw" >&2; \
		exit 1; \
	}
endif



clean:
	rm -rf $(RELEASE_DIR)

dev: _check_deps ensure-resources
	$(MAKE) -C wox.core woxmr-build
	$(MAKE) -C wox.core window-hook-build
	$(MAKE) host

# Mirrors Wox.code-workspace "Run Wox": automation-enabled debug build, stable
# binary name, automation info file, and the Windows crash-dump preLaunchTask.
# Optimizations stay disabled so crash stacks match a delve debug launch.
run: ensure-resources
ifeq ($(PLATFORM),windows)
	powershell.exe -NoProfile -Command '$$dumpDir = Join-Path $$env:USERPROFILE ".wox\diagnostics\dumps"; $$key = "HKCU:\Software\Microsoft\Windows\Windows Error Reporting\LocalDumps\__debug_bin_wox.exe"; New-Item -ItemType Directory -Force -Path $$dumpDir | Out-Null; New-Item -Path $$key -Force | Out-Null; New-ItemProperty -Path $$key -Name DumpFolder -PropertyType ExpandString -Value $$dumpDir -Force | Out-Null; New-ItemProperty -Path $$key -Name DumpType -PropertyType DWord -Value 2 -Force | Out-Null; New-ItemProperty -Path $$key -Name DumpCount -PropertyType DWord -Value 5 -Force | Out-Null; Write-Host "Wox crash dumps: $$dumpDir"'
endif
	cd wox.core && CGO_ENABLED=1 go build -tags "$(SQLITE_BUILD_TAGS) wox_automation" -gcflags="all=-N -l" -o "$(DEBUG_BIN_NAME)" .
	cd wox.core && WOX_AUTOMATION_INFO_FILE="$(REPO_ROOT)/wox.core/.wox-automation.json" ./"$(DEBUG_BIN_NAME)"

host:
	$(MAKE) -C wox.plugin.host.nodejs build
	$(MAKE) -C wox.core/plugin/thirdparty/raycast/extension/runtime build
	$(MAKE) -C wox.plugin.host.python build
ifeq ($(PLATFORM),windows)
	$(MAKE) -C wox.core/plugin/thirdparty/flow/dotnet/hostapp build
endif

# SDK releases bump both SDK patch versions before publish because both npm and
# PyPI reject already-published versions. The host dependency update still waits
# until both publishes succeed so bundled hosts never point at an SDK release
# that failed partway through the workflow.
sdk: _update_sdk_versions
	$(MAKE) -C wox.plugin.nodejs publish
	$(MAKE) -C wox.plugin.python publish
	$(MAKE) _sync_sdk_versions SYNC_NODEJS_SDK_VERSION=$(NEXT_NODEJS_SDK_VERSION) SYNC_PYTHON_SDK_VERSION=$(NEXT_PYTHON_SDK_VERSION)

_update_sdk_versions:
	@echo "Updating Node.js SDK version from $(CURRENT_NODEJS_SDK_VERSION) to $(NEXT_NODEJS_SDK_VERSION)"
	# Use direct JSON edits here so the release flow only changes the version field instead of letting a package-manager helper normalize unrelated package.json content.
	cd wox.plugin.nodejs && node -e "const fs=require('fs'); const p='package.json'; const data=JSON.parse(fs.readFileSync(p,'utf8')); data.version='$(NEXT_NODEJS_SDK_VERSION)'; fs.writeFileSync(p, JSON.stringify(data, null, 2) + '\n');"
	@echo "Updating Python SDK version from $(CURRENT_PYTHON_SDK_VERSION) to $(NEXT_PYTHON_SDK_VERSION)"
	cd wox.plugin.python && perl -0pi -e 's/^version = "[^"]+"/version = "$(NEXT_PYTHON_SDK_VERSION)"/m' pyproject.toml

_sync_sdk_versions:
	@echo "Hosts use local SDK sources; skip syncing published SDK versions into host dependencies."
	# Hosts intentionally depend on the in-repo SDK packages so protocol changes are compiled and bundled with the matching host before any SDK release is published.

# Ensure required resource directories exist with dummy files for go:embed
ensure-resources:
	@echo "Ensuring required resource directories exist..."
	@$(MAKE) -C wox.core sync-ai-skills
	@mkdir -p wox.core/resource/hosts
	@touch wox.core/resource/hosts/placeholder
	@mkdir -p wox.core/resource/others
	@touch wox.core/resource/others/placeholder

# Bug fix: keep the tracked others placeholder because go:embed rejects an
# empty directory, and deleting it after tests makes the next Go build fail.
clean-resources:
	@rm -f wox.core/resource/hosts/placeholder
	@rm -rf wox.core/resource/ai/skills

# Test without rebuilding dependencies (fast)
test: ensure-resources
	@trap '$(MAKE) clean-resources' EXIT; $(MAKE) test-isolated

# Test with custom environment
# Bug fix: let the Go test config choose its per-process sandbox instead of
# forcing one shared /tmp directory. The shared directory lets stateful plugin
# tests leak saved settings, favorites, and histories into later make test
# runs, which makes CI and local reruns fail for reasons unrelated to code.
test-isolated:
	@echo "Compiling wox.core/test (sqlite CGO). No === RUN output until compile finishes; first run or a large converter change can take a few minutes."
	cd wox.core && WOX_TEST_CLEANUP=true go test -tags "$(SQLITE_BUILD_TAGS)" ./test -v

# The fast Go UI layer runs on every relevant change and never opens a native window.
test-go-ui-unit: ensure-resources
	cd wox.core && go test -tags "wox_automation" ./appcontrol ./ui/automation ./ui/runtime ./ui/widget ./ui/launcher ./test/automationdriver ./test/smoke ./test/smokerunner -count=1

GO_UI_SMOKE_BINARY_NAME := wox-go-ui-smoke$(if $(filter windows,$(PLATFORM)),.exe,)
GO_UI_SMOKE_BINARY := $(CURDIR)/wox.core/.tmp/$(GO_UI_SMOKE_BINARY_NAME)
GO_UI_SMOKE_RUNNER ?=

# Keep the smoke binary build reusable by CI, make, and editor launch configurations.
build-go-ui-smoke: ensure-resources
	@mkdir -p wox.core/.tmp
	cd wox.core && go build -tags "$(SQLITE_BUILD_TAGS) wox_automation" -o "$(GO_UI_SMOKE_BINARY)" .

clean-go-ui-smoke:
	@rm -f "$(GO_UI_SMOKE_BINARY)"

# The suite runner compiles the selected smoke packages once, then owns one Wox
# process shared by those packages. Packages still run one at a time so the first
# failure stops the suite before a later case reuses a dirty process.
.PHONY: smoke-soak
smoke-soak: SMOKE_CASE := perf/010
smoke-soak: export WOX_SOAK_TEST := 1
smoke-soak: export WOX_PERF_ARTIFACT_DIR ?= $(CURDIR)/artifacts/perf
smoke-core: SMOKE_SUITE := core
smoke smoke-core smoke-soak: build-go-ui-smoke
	@trap 'rm -f "$(GO_UI_SMOKE_BINARY)"' EXIT; \
		cd wox.core && \
		WOX_GO_UI_SMOKE_BINARY="$(GO_UI_SMOKE_BINARY)" WOX_GO_UI_SMOKE_STEP_DELAY="$(SMOKE_STEP_DELAY)" $(GO_UI_SMOKE_RUNNER) go run ./test/smokerunner -case "$(SMOKE_CASE)" -suite "$(SMOKE_SUITE)"

# Serial perf-package runs collect raw timings and scenario P95s for baseline calibration.
PERF_BASELINE_RUNS ?= 10
smoke-perf-baseline: build-go-ui-smoke
	@mkdir -p artifacts/perf
	@i=1; \
	while [ $$i -le $(PERF_BASELINE_RUNS) ]; do \
		echo "perf baseline run $$i/$(PERF_BASELINE_RUNS)"; \
		WOX_PERF_ARTIFACT_DIR="$(CURDIR)/artifacts/perf/run-$$i" $(MAKE) smoke CASE=perf; \
		i=$$((i + 1)); \
	done

# Test without network dependencies
test-offline:
	cd wox.core && WOX_TEST_ENABLE_NETWORK=false go test -tags "$(SQLITE_BUILD_TAGS)" ./test -v

test-verbose:
	cd wox.core && WOX_TEST_VERBOSE=true go test -tags "$(SQLITE_BUILD_TAGS)" ./test -v

# Test with custom directories and no cleanup (for debugging)
test-debug:
	cd wox.core && WOX_TEST_DATA_DIR=/tmp/wox-test-debug WOX_TEST_CLEANUP=false WOX_TEST_VERBOSE=true go test -tags "$(SQLITE_BUILD_TAGS)" ./test -v

%:
	@:


build: clean dev
	$(MAKE) -C wox.core build


release:
	cd ci && go run . release

release-continue:
	@tag=$$(awk '/^## v[0-9]/{ print $$2; exit }' CHANGELOG.md); \
	if [ -z "$$tag" ]; then \
		echo "Unable to read release tag from the top CHANGELOG.md version header." >&2; \
		exit 1; \
	fi; \
	if [ -n "$$(git status --porcelain)" ]; then \
		echo "Please commit/stash your changes before continuing release $$tag." >&2; \
		git status --short; \
		exit 1; \
	fi; \
	if ! git ls-remote --exit-code --tags origin "refs/tags/$$tag" >/dev/null 2>&1; then \
		echo "Remote release tag $$tag does not exist. Run make release first." >&2; \
		exit 1; \
	fi; \
	remote_tag=$$(git ls-remote --tags origin "refs/tags/$$tag" | awk '{ print $$1; exit }'); \
	current_head=$$(git rev-parse --short HEAD); \
	echo ""; \
	echo "============================================================"; \
	echo "Release Continue Review"; \
	echo "============================================================"; \
	echo "Tag:             $$tag"; \
	echo "Current HEAD:    $$current_head"; \
	echo "Remote tag SHA:  $$remote_tag"; \
	echo ""; \
	echo "This will:"; \
	echo "  1. Recreate local annotated tag $$tag at current HEAD"; \
	echo "  2. Force-push $$tag to origin"; \
	echo "  3. Trigger the GitHub Release workflow again"; \
	echo "============================================================"; \
	printf "\nProceed with release continue? (yes/no): "; \
	read input; \
	input=$$(printf "%s" "$$input" | tr '[:upper:]' '[:lower:]'); \
	if [ "$$input" != "yes" ] && [ "$$input" != "y" ]; then \
		echo "Release continue cancelled."; \
		exit 0; \
	fi; \
	echo "Continuing release $$tag from current HEAD $$current_head"; \
	git tag -f -a "$$tag" -m "Release $$tag"; \
	git push origin "refs/tags/$$tag" --force; \
	echo "Re-pushed $$tag."; \

winget-update:
	@node ci/winget-update.mjs

chocolatey-update:
	@node ci/chocolatey-update.mjs $(CHOCOLATEY_ARGS)

plugins:
	cd ci && go run . plugin

pluginstats:
	@token="$${GITHUB_TOKEN:-}"; \
	if [ -z "$$token" ]; then token=$$(gh auth token) || exit 1; fi; \
	GITHUB_TOKEN="$$token" node ci/sync-plugin-stats.mjs

themes:
	cd ci && go run . theme

# PLUGIN and OUT are optional. Example: make plugin-health PLUGIN=Obsidian OUT=plugin-health.json
plugin-health: ensure-resources
	cd ci/pluginhealth && go run -tags "$(SQLITE_BUILD_TAGS)" . \
		-store "$(CURDIR)/store-plugin.json" \
		$(if $(strip $(PLUGIN)),-plugin "$(PLUGIN)",) \
		$(if $(strip $(OUT)),-out "$(OUT)",)

# Keep the docs dev shortcut at the repository root so contributors can discover the website workflow without duplicating the script definition from www/package.json.
www:
	cd www && pnpm docs:dev
