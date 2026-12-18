SDK_DIR ?= $(abspath ../../sdk/bk_avdk_smp)
SOC ?= bk7258
LOADER ?= bk_loader
PORT ?=
BAUD ?= 115200
MONITOR ?= python3 $(abspath ../../tools/bk_monitor.py)
MONITOR_FLAGS ?=

PROJECT_NAME := $(notdir $(CURDIR))
FIRMWARE_BIN := build/$(SOC)/$(PROJECT_NAME)/package/all-app.bin

CUSTOM_GOALS := $(filter run tty,$(MAKECMDGOALS))
ifneq ($(CUSTOM_GOALS),)
SDK_GOALS := $(filter-out run tty,$(MAKECMDGOALS))
.PHONY: run tty $(SDK_GOALS)

ifneq ($(SDK_GOALS),)
$(SDK_GOALS):
	@$(MAKE) $@
endif

run: $(SDK_GOALS)
	@if [ ! -f "$(FIRMWARE_BIN)" ]; then \
		echo "Firmware not found, building $(SOC) first..."; \
		$(MAKE) $(SOC); \
	fi
	$(LOADER) download -r -i "$(FIRMWARE_BIN)"$(if $(PORT), -p $(PORT))

tty: $(if $(filter run,$(CUSTOM_GOALS)),run,$(SDK_GOALS))
	$(MONITOR)$(if $(PORT), -p $(PORT)) -b $(BAUD) $(MONITOR_FLAGS)
else
ifneq ($(MAKECMDGOALS),prepare-retro-go)
PROJECT_MAKE_FILE := $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
ifeq ($(wildcard $(PROJECT_MAKE_FILE)),)
    $(error "$(PROJECT_MAKE_FILE) not exist, please check sdk directory.")
endif
include $(PROJECT_MAKE_FILE)

$(SOC): prepare-retro-go
endif

RETRO_GO_DIR := $(abspath ../../third_party/retro-go)
RETRO_GO_SOURCE := build/retro-go-source
RETRO_GO_PATCH := patches/bk7258.patch
RETRO_GO_REVISION := $(shell git -C "$(RETRO_GO_DIR)" rev-parse --verify HEAD 2>/dev/null)
RETRO_GO_HASH := $(word 1,$(shell sha256sum Makefile "$(RETRO_GO_PATCH)" | sha256sum))
RETRO_GO_STAMP := $(RETRO_GO_SOURCE)/.box86-stamp-$(RETRO_GO_REVISION)-$(RETRO_GO_HASH)

.PHONY: prepare-retro-go
prepare-retro-go: $(RETRO_GO_STAMP)

$(RETRO_GO_STAMP):
	@if [ ! -e "$(RETRO_GO_DIR)/.git" ]; then \
		echo "Retro-Go submodule is not initialized. Run git submodule update --init --recursive from the repository root." >&2; \
		exit 1; \
	fi
	@set -eu; \
	mkdir -p build; \
	stage=$$(mktemp -d build/retro-go-stage.XXXXXX); \
	trap 'rm -rf "$$stage"' EXIT; \
	git -C "$(RETRO_GO_DIR)" archive "$(RETRO_GO_REVISION)" > "$$stage/upstream.tar"; \
	mkdir "$$stage/source"; \
	tar -xmf "$$stage/upstream.tar" -C "$$stage/source"; \
	patch -s -d "$$stage/source" -p1 < "$(RETRO_GO_PATCH)"; \
	touch "$$stage/source/$(notdir $(RETRO_GO_STAMP))"; \
	rm -rf "$(RETRO_GO_SOURCE)"; \
	mv "$$stage/source" "$(RETRO_GO_SOURCE)"
endif
