idf_component_register(
    SRCS "main.c"
         "app_ui.c"
         "bsp_i2c.c"
         "bsp_lcd.c"
         "bsp_touch.c"
         "fonts/lv_font_zh16.c"
         "fonts/lv_font_zh20.c"
         "fonts/lv_font_zh24.c"
    INCLUDE_DIRS "." "fonts")
