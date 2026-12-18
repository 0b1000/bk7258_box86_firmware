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
PROJECT_MAKE_FILE := $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
ifeq ($(wildcard $(PROJECT_MAKE_FILE)),)
    $(error "$(PROJECT_MAKE_FILE) not exist, please check sdk directory.")
endif
include $(PROJECT_MAKE_FILE)

.PHONY: prepare-retro-go
$(SOC): prepare-retro-go
prepare-retro-go:
	sh ./prepare_retro_go.sh
endif
