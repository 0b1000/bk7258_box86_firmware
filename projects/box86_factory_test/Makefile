SDK_DIR ?= $(abspath ../../sdk/bk_avdk_smp)
SOC ?= bk7258
LOADER ?= bk_loader
PORT ?=

PROJECT_NAME := $(notdir $(CURDIR))
FIRMWARE_BIN := build/$(SOC)/$(PROJECT_NAME)/package/all-app.bin

ifneq ($(filter run,$(MAKECMDGOALS)),)
OTHER_GOALS := $(filter-out run,$(MAKECMDGOALS))
.PHONY: run $(OTHER_GOALS)

ifneq ($(OTHER_GOALS),)
$(OTHER_GOALS):
	@$(MAKE) $@
endif

run: $(OTHER_GOALS)
	@if [ ! -f "$(FIRMWARE_BIN)" ]; then \
		echo "Firmware not found, building $(SOC) first..."; \
		$(MAKE) $(SOC); \
	fi
	$(LOADER) download -r -i "$(FIRMWARE_BIN)"$(if $(PORT), -p $(PORT))
else
PROJECT_MAKE_FILE := $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
ifeq ($(wildcard $(PROJECT_MAKE_FILE)),)
    $(error "$(PROJECT_MAKE_FILE) not exist, please check sdk directory.")
endif
include $(PROJECT_MAKE_FILE)
endif
