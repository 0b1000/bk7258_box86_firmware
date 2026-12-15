set(incs
    .
    ./bsp
    ./bilibili/api
    ./bilibili/platform/net
)

set(srcs
    ap_main.c
    app_ui.c
    bili_wifi_sdk_compat.c
    bsp/lcd_box86.c
    bsp/lcd_backlight.c
    bsp/tp_chsc5xxx.c
    bilibili/ui/bili_font.c
    bilibili/ui/lv_font_bili_ui_zh.c
    bilibili/ui/bili_ui.c
    bilibili/ui/bili_player_view.c
    bilibili/ui/bili_danmaku_view.c
    bilibili/platform/media/bili_cover_decode.c
    bilibili/platform/media/bili_mp4.c
    bilibili/platform/media/bili_player.c
    bilibili/platform/media/bili_danmaku_loader.c
    bilibili/ui/pinyin_dict.c
    bilibili/core/bili_worker.c
    bilibili/platform/net/bili_wifi_bk.c
    bilibili/platform/net/bili_http_bk.c
    bilibili/platform/net/bili_http_parse.c
    bilibili/platform/storage/bili_cover_store.c
    bilibili/platform/storage/bili_cache.c
    bilibili/platform/storage/bili_sd.c
    bilibili/platform/storage/bili_usb_disk.c
    bilibili/platform/storage/bili_settings_store.c
    bilibili/api/bili_api_bk.c
    bilibili/api/bili_danmaku.c
    bilibili/api/bili_parse.c
    bilibili/api/inflate.c
    bilibili/api/json.c
    bilibili/api/md5.c
    bilibili/api/wbi.c
)

include("${CMAKE_CURRENT_LIST_DIR}/bilibili/platform/media/decoder/sources.cmake")
list(APPEND srcs ${BILI_H264_SOURCES})

set(priv_req
    media_service
    multimedia
)

if("${ARMINO_SOC}" STREQUAL "bk7258_ap")
    list(APPEND priv_req app lvgl bk_display bk_cli bk_wifi bk_netif bk_event
        lwip_intf_v2_1 psa_mbedtls bk_vfs bk_usb fatfs audio_play bk_jpeg_decoder)
endif()

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-variable -O3)

# Save AP Flash in UI and command handling while keeping media hot paths at -O3.
set_source_files_properties(
    ap_main.c
    bilibili/platform/storage/bili_cache.c
    bilibili/platform/storage/bili_settings_store.c
    bilibili/platform/storage/bili_cover_store.c
    bilibili/ui/bili_ui.c
    bilibili/ui/bili_player_view.c
    bilibili/core/bili_worker.c
    bilibili/platform/storage/bili_usb_disk.c
    bilibili/api/bili_api_bk.c
    bilibili/api/bili_parse.c
    bilibili/api/inflate.c
    bilibili/api/md5.c
    bilibili/platform/net/bili_http_bk.c
    bilibili/platform/media/bili_mp4.c
    bilibili/ui/bili_font.c
    bilibili/platform/net/bili_wifi_bk.c
    bilibili/platform/media/bili_danmaku_loader.c
    bilibili/api/bili_danmaku.c
    PROPERTIES COMPILE_OPTIONS -Os
)
