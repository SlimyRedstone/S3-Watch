# Screen: display bring-up with two drivers, both always compiled in.
# Driver and options: the defines at the top of screen.c (no Kconfig, so
# changing them recompiles screen.c only).

set(srcs
    "screen.c"
    "screen_bsp.c"
    "screen_custom.c"
)

# ESP32-S3 SIMD hooks for LVGL: built whenever LVGL's asm mode is CUSTOM,
# switched on/off at runtime (SCREEN_SIMD in screen.c).
set(use_simd FALSE)
if(CONFIG_LV_DRAW_SW_ASM_CUSTOM AND CONFIG_IDF_TARGET_ESP32S3)
    set(use_simd TRUE)
    list(APPEND srcs
        "simd/screen_simd.c"
        "simd/screen_fill_rgb565_esp32s3.S"
        "simd/screen_fill_argb8888_esp32s3.S"
        "simd/screen_blit_rgb565_esp32s3.S"
    )
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "." "simd"
    REQUIRES esp_lcd
    PRIV_REQUIRES driver esp_driver_spi esp_driver_gpio esp_timer
)

# LVGL includes CONFIG_LV_DRAW_SW_ASM_CUSTOM_INCLUDE ("screen_simd.h") from its
# own sources, so LVGL needs this folder on its include path.
if(CONFIG_LV_DRAW_SW_ASM_CUSTOM)
    idf_build_get_property(build_components BUILD_COMPONENTS)
    if("lvgl__lvgl" IN_LIST build_components)
        set(lvgl_name lvgl__lvgl)
    else()
        set(lvgl_name lvgl)
    endif()
    idf_component_get_property(lvgl_lib ${lvgl_name} COMPONENT_LIB)
    target_include_directories(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/simd")
endif()

# LVGL references the SIMD wrappers, but nothing in this component does:
# force them (and the asm they call) into the link.
if(use_simd)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-u screen_simd_fill_rgb565"
        "-u screen_simd_fill_argb8888"
        "-u screen_simd_blit_rgb565"
    )
endif()
