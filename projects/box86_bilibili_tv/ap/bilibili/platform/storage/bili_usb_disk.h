/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_USB_DISK_H
#define BILI_USB_DISK_H

#include <stdbool.h>

/* Called by the same worker that owns FATFS. */
int bili_usb_disk_set_enabled(bool enable);
bool bili_usb_disk_enabled(void);

#endif
