/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_SD_H_
#define BILI_SD_H_

#include <stdbool.h>

#define BILI_SD_PATH "/sd0"
#define BILI_DATA_DIR BILI_SD_PATH "/bilibili"

/* The network worker owns the shared FATFS mount. */
bool bili_sd_present(void);
int bili_sd_mount(void);
int bili_sd_acquire_usb(void);
void bili_sd_release_usb(void);

#endif
