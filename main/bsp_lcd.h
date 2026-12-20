/**
 * @file    bsp_lcd.h
 * @brief   AXS15231B QSPI 屏 + AP3032 背光 + LVGL v9 端口（横屏）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "lvgl.h"

/** 背光 PWM 初始化，占空比 0（灭）。必须在屏初始化之前调用。 */
void bsp_lcd_backlight_init(void);

/** 设置背光百分比 0~100（内部受 BSP_BL_MAX_PERCENT 限制） */
void bsp_lcd_backlight_set(uint8_t percent);

/** 百分比渐变，duration_ms 内从当前值过渡到 target */
void bsp_lcd_backlight_ramp(uint8_t target_percent, uint32_t duration_ms);

/** 当前背光百分比 */
uint8_t bsp_lcd_backlight_get(void);

/** 建 QSPI 总线 + panel_io + panel，并做 GPIO 复位 + init。 */
esp_err_t bsp_lcd_init(void);

/** 底层面板句柄 */
esp_lcd_panel_handle_t bsp_lcd_panel(void);

/** 累计刷屏失败/超时次数 */
uint32_t bsp_lcd_draw_fail_count(void);

/** 第一帧是否已经完整推给面板（背光要等它变 true 再点亮） */
bool bsp_lcd_first_frame_done(void);

/** 建 LVGL display（整帧双缓冲，放 PSRAM，转 90°）与刷新任务 */
esp_err_t bsp_lcd_lvgl_init(void);

lv_display_t *bsp_lcd_display(void);

/** LVGL 互斥量（所有 lv_* 调用前必须先 lock） */
bool bsp_lcd_lvgl_lock(int32_t timeout_ms);
void bsp_lcd_lvgl_unlock(void);
