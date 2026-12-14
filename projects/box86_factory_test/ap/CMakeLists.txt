set(incs .
    ./bsp
    ./factory_test
    )

set(srcs
    ap_main.c
    bsp/lcd_box86.c
    bsp/lcd_backlight.c
    bsp/tp_chsc5xxx.c
    factory_test/ft_manager.c
    factory_test/ft_display.c
    factory_test/ft_sdcard.c
    factory_test/ft_power.c
    factory_test/ft_usb_cli.c
    factory_test/ft_audio.c
    factory_test/ft_camera.c
    factory_test/ft_wireless.c
    factory_test/ft_ui.c
    )

set(priv_req
    media_service
    multimedia
    media_utils
    audio_play
    audio_record
    fatfs
    bk_vfs
    bk_usb
    bk_bluetooth
    bk_wifi
    bk_camera
    bk_dvp
    bk_peripheral
)

if ("${ARMINO_SOC}" STREQUAL "bk7258_ap")
list(APPEND priv_req lvgl bk_display bk_cli)
endif()

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-variable -O3)
