/**
 * @file    bsp_touch.h
 * @brief   AXS15231B 内置触摸（I²C 0x3B）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

/** 读一帧原始数据。返回 false 表示 I²C 读失败。 */
bool bsp_touch_read_raw(uint16_t *raw_x, uint16_t *raw_y, bool *pressed);

/** 注册 LVGL 输入设备。disp 可为 NULL。 */
esp_err_t bsp_touch_init(lv_display_t *disp);

/** 触摸是否被判为离线（连续读失败） */
bool bsp_touch_offline(void);

/** 累计读失败次数 */
uint32_t bsp_touch_fail_count(void);
