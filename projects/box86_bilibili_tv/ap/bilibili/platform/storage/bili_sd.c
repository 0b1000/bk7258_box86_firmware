/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_sd.h"

#include <errno.h>
#include <bk_posix.h>
#include <components/log.h>
#include <driver/gpio.h>

static bool mounted;
static bool shared;

bool bili_sd_present(void)
{
#if CONFIG_SDCARD_CHECK_INSERTION_EN
	return !bk_gpio_get_input(CONFIG_SDCARD_CHECK_INSERTION_GPIO_ID);
#else
	return true;
#endif
}

int bili_sd_mount(void)
{
	struct bk_fatfs_partition partition = {0};
	int ret;

	if (shared) {
		return -EBUSY;
	}
	if (!bili_sd_present()) {
		return -ENODEV;
	}
	if (mounted) {
		return 0;
	}
	partition.part_type = FATFS_DEVICE;
	partition.part_dev.device_name = FATFS_DEV_SDCARD;
	partition.mount_path = BILI_SD_PATH;
	ret = mount("SOURCE_NONE", partition.mount_path, "fatfs", 0, &partition);
	if (ret != 0) {
		BK_LOGE("bili_sd", "FATFS mount %s failed (%d)\r\n", partition.mount_path, ret);
		return -EIO;
	}
	mounted = true;
	return 0;
}

int bili_sd_acquire_usb(void)
{
	if (!bili_sd_present()) {
		return -ENODEV;
	}
	if (mounted && umount(BILI_SD_PATH) != 0) {
		return -EIO;
	}
	mounted = false;
	shared = true;
	return 0;
}

void bili_sd_release_usb(void)
{
	shared = false;
}
