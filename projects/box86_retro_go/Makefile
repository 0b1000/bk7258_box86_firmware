SDK_DIR ?= $(abspath ../../sdk/bk_avdk_smp)
SOC ?= bk7258
LOADER ?= bk_loader
PORT ?=
BAUD ?= 115200
PYTHON ?= python3
MONITOR ?= $(PYTHON) $(abspath ../../tools/bk_monitor.py)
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
RETRO_GO_ONLY_GOALS := apply-patch update-patch
ifneq ($(if $(MAKECMDGOALS),$(filter-out $(RETRO_GO_ONLY_GOALS),$(MAKECMDGOALS)),default),)
PROJECT_MAKE_FILE := $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
ifeq ($(wildcard $(PROJECT_MAKE_FILE)),)
    $(error "$(PROJECT_MAKE_FILE) not exist, please check sdk directory.")
endif
include $(PROJECT_MAKE_FILE)

$(SOC): apply-patch
endif

RETRO_GO_PATCH_SCRIPT := tools/retro_go_patch.py
RETRO_GO_DIR := $(abspath ../../third_party/retro-go)
RETRO_GO_SOURCE := build/retro-go-source
RETRO_GO_PATCH := patches/bk7258.patch

.PHONY: apply-patch update-patch
apply-patch:
	@$(PYTHON) "$(RETRO_GO_PATCH_SCRIPT)" prepare \
		--retro-go-dir "$(RETRO_GO_DIR)" \
		--source-dir "$(RETRO_GO_SOURCE)" \
		--patch-file "$(RETRO_GO_PATCH)" \
		--makefile Makefile

update-patch:
	@$(PYTHON) "$(RETRO_GO_PATCH_SCRIPT)" update-patch \
		--retro-go-dir "$(RETRO_GO_DIR)" \
		--source-dir "$(RETRO_GO_SOURCE)" \
		--patch-file "$(RETRO_GO_PATCH)"
endif
