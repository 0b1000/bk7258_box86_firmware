armino_component_register(
    SRCS "ap_main.c;usb_display.c;usb_panel.c;usb_osd.c;usb_touch.c;usb_audio.c;usb_camera.c;usb_camera_privacy.S;bsp/lcd_box86.c;bsp/lcd_backlight.c;bsp/tp_chsc5xxx.c"
    INCLUDE_DIRS ".;bsp"
    PRIV_REQUIRES "bk_usb;bk_display;media_service;multimedia;audio_play;audio_record;audio_pipeline;bk_cli;bk_camera;bk_dvp"
)

set(privacy_jpeg "${CMAKE_CURRENT_SOURCE_DIR}/assets/usb_camera_privacy.jpg")
set_source_files_properties(usb_camera_privacy.S PROPERTIES
    COMPILE_DEFINITIONS "PRIVACY_JPEG_PATH=\"${privacy_jpeg}\""
    OBJECT_DEPENDS "${privacy_jpeg}"
)

armino_build_set_property(LINK_OPTIONS "-Wl,--wrap=usbd_ep_open,--wrap=usbd_ep_close,--wrap=rb_write,--wrap=rb_read" APPEND)
armino_build_set_property(LINK_OPTIONS "-Wl,--wrap=usbd_event_ep_out_complete_handler" APPEND)
