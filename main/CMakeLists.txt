idf_component_register(
    SRCS "main.c"
         "app_ui.c"
         "hjh_splash.c"
         "bsp_i2c.c"
         "bsp_lcd.c"
         "bsp_rs485.c"
         "bsp_touch.c"
         "fonts/lv_font_zh16.c"
         "fonts/lv_font_zh20.c"
         "fonts/lv_font_zh24.c"
         "fonts/lv_font_zh_roles20.c"
    INCLUDE_DIRS "." "fonts"
    REQUIRES nvs_flash)

# ---------------------------------------------------------------------------
# lv_mem_psram.c 必须编进 lvgl 自己的归档，不能留在 main 里
# ---------------------------------------------------------------------------
# sdkconfig 用 CONFIG_LV_USE_CUSTOM_MALLOC=y 后，lv_mem.c.obj / lv_init.c.obj
# 会引用 lv_malloc_core / lv_mem_init 等符号，需要应用提供。
#
# 但这两个 obj 属于 liblvgl__lvgl.a，而最终链接行里 lvgl 出现两次：
#     ... lvgl__lvgl  esp_lcd_touch  esp_lcd_axs15231b  main  ...
#     ... json        lvgl__lvgl  esp_lcd_axs15231b  esp_lcd_touch  esp_lcd ...
# main 只有一份且在第一份 lvgl 之后。真正拉出 lv_mem.c.obj 的是第二份 lvgl，
# 此时 main 已经扫描完毕、不会再回头，于是必然报
#     undefined reference to `lv_malloc_core' / `lv_mem_init'
#
# 把源文件挂到 lvgl 目标上，符号就进了 liblvgl__lvgl.a，变成归档内部引用，
# 与链接顺序无关。idf::heap 提供 esp_heap_caps.h 的头文件路径。
# ---------------------------------------------------------------------------
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)

target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/lv_mem_psram.c")
target_link_libraries(${lvgl_lib} PRIVATE idf::heap)
