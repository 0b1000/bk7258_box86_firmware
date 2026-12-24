set(incs
    .
    ./bsp
)

set(srcs
    ap_main.c
    app_ui.c
    bsp/lcd_box86.c
    bsp/lcd_backlight.c
    bsp/tp_chsc5xxx.c
)

set(priv_req
    media_service
    multimedia
)

if("${ARMINO_SOC}" STREQUAL "bk7258_ap")
    list(APPEND priv_req lvgl bk_display bk_cli bk_usb fatfs bk_vfs)
endif()

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-variable -O3)
