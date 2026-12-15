/* Project-local overrides for the SDK's LVGL v9.3.0 configuration.
 * Keep the shared SDK untouched; include its full board/port configuration first.
 */
#ifndef BILI_LV_CONF_V9_H
#define BILI_LV_CONF_V9_H

#include "../../../sdk/bk_avdk_smp/ap/components/lvgl/lvgl_v9/lv_conf.h"
#include <os/mem.h>

/* Keep LVGL objects and software JPEG work buffers off the system SRAM heap. */
#undef LV_USE_STDLIB_MALLOC
#define LV_USE_STDLIB_MALLOC LV_STDLIB_BUILTIN
#define LV_MEM_SIZE (6U * 1024U * 1024U)
#define LV_MEM_POOL_ALLOC(size) bili_lvgl_pool
extern void *bili_lvgl_pool;

/* Parse the external LVGL bitmap font once at startup. */
#undef LV_FONT_FMT_TXT_LARGE
#define LV_FONT_FMT_TXT_LARGE 1
#undef LV_USE_FS_MEMFS
#define LV_USE_FS_MEMFS 1
#define LV_FS_MEMFS_LETTER 'M'

/* The project supplies its own startup subset. */
#undef LV_FONT_SOURCE_HAN_SANS_SC_14_CJK
#define LV_FONT_SOURCE_HAN_SANS_SC_14_CJK 0
#undef LV_USE_FONT_PLACEHOLDER
#define LV_USE_FONT_PLACEHOLDER 1

/* Build the bundled TJPGD decoder for background cover decoding. */
#undef LV_USE_TJPGD
#define LV_USE_TJPGD 1

#undef LV_USE_IME_PINYIN
#define LV_USE_IME_PINYIN 1
#undef LV_IME_PINYIN_USE_DEFAULT_DICT
#define LV_IME_PINYIN_USE_DEFAULT_DICT 0
#undef LV_IME_PINYIN_CAND_TEXT_NUM
#define LV_IME_PINYIN_CAND_TEXT_NUM 10
#undef LV_IME_PINYIN_USE_K9_MODE
#define LV_IME_PINYIN_USE_K9_MODE 0

#endif /* BILI_LV_CONF_V9_H */
