/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_FONT_H
#define BILI_FONT_H

#include "lvgl.h"

void bili_font_init(void);
const lv_font_t *bili_font_get(void);

/* Read and close the TF file on the worker before publishing the font. */
void bili_font_load(void);

#endif
