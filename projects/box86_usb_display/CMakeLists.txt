cmake_minimum_required(VERSION 3.5)

include($ENV{ARMINO_TOOLS_PATH}/build_tools/cmake/project.cmake)
project(box86_usb_display)

# The SDK MUSB driver supports high speed through this compile definition.
if(TARGET __armino_bk_usb)
    target_compile_definitions(__armino_bk_usb PRIVATE CONFIG_USB_HS=1)
endif()
