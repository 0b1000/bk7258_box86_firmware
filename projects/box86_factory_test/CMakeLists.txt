# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)



include($ENV{ARMINO_TOOLS_PATH}/build_tools/cmake/project.cmake)
project(box86_factory_test)

# Upstream bk_usb hid_mouse_lpm.c references legacy gpio_dev_unprotect_unmap when CONFIG_USBD_HID=y
if(TARGET __armino_bk_usb)
    target_compile_definitions(__armino_bk_usb PRIVATE gpio_dev_unprotect_unmap=gpio_dev_unmap)
endif()
