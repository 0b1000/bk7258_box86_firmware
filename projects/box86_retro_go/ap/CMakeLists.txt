set(retro "../build/retro-go-source")
set(common "${retro}/components/retro-go")
set(launcher "${retro}/launcher/main")
set(core "${retro}/retro-core")
set(nes "${core}/components/nofrendo")
set(gb "${core}/components/gnuboy")

set(srcs
    ap_main.c
    bsp/lcd_box86.c
    bsp/lcd_backlight.c
    bsp/box86_touch.c
    retro_go_port/box86_runtime.c
    retro_go_port/box86_save.c
    retro_go_port/box86_display.c
    retro_go_port/box86_audio.c
    retro_go_port/box86_storage.c
    retro_go_port/input/box86_input.c
    retro_go_port/input/usb_gamepad.c
)

foreach(file rg_audio rg_display rg_gui rg_input rg_i2c rg_localization rg_network rg_settings rg_storage rg_surface rg_system rg_utils)
    list(APPEND srcs "${common}/${file}.c")
endforeach()
foreach(file applications bookmarks browser gui images main)
    list(APPEND srcs "${launcher}/${file}.c")
endforeach()
list(APPEND srcs
    "${common}/drivers/audio/dummy.c"
    "${common}/libs/cJSON/cJSON.c"
    "${common}/libs/lodepng/lodepng.c"
    "${common}/libs/miniz/miniz.c"
    "${core}/main/main_gbc.c"
    "${core}/main/main_nes.c"
)
set(incs . bsp retro_go_port retro_go_port/input "${common}"
    "${common}/libs/cJSON" "${common}/libs/lodepng" "${common}/libs/miniz"
    "${gb}" "${nes}")

foreach(dir "${gb}" "${nes}" "${nes}/nes" "${nes}/mappers")
    file(GLOB core_sources RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_LIST_DIR}/${dir}/*.c")
    list(APPEND srcs ${core_sources})
endforeach()
file(GLOB font_sources RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_LIST_DIR}/${common}/fonts/*.c")
list(APPEND srcs ${font_sources})

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}"
    PRIV_REQUIRES bk_display media_service multimedia audio_play fatfs
                  bk_cli os_source bk_rtos bk_usb)

target_compile_definitions(${COMPONENT_LIB} PRIVATE RG_TARGET_BOX86
    RG_PROJECT_APP="launcher" RG_PROJECT_VER="4ced120"
    LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS LODEPNG_NO_COMPILE_ERROR_TEXT MINIZ_NO_TIME MINIZ_NO_ARCHIVE_APIS)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-function -Wno-unused-variable
    -Wno-error=format -Wno-error=char-subscripts -Wno-error=maybe-uninitialized)

set(fast_sources
    retro_go_port/box86_display.c
    retro_go_port/input/box86_input.c
    "${common}/rg_display.c"
    "${common}/rg_surface.c"
    "${gb}/cpu.c"
    "${gb}/hw.c"
    "${gb}/lcd.c"
    "${gb}/sound.c"
    "${gb}/gnuboy.c"
    "${nes}/nes/cpu.c"
    "${nes}/nes/ppu.c"
    "${nes}/nes/apu.c"
    "${nes}/nes/mem.c"
    "${nes}/nes/nes.c"
)
set_source_files_properties(${fast_sources} PROPERTIES COMPILE_OPTIONS "-O3")

foreach(symbol fopen remove rename mkdir rmdir stat)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
