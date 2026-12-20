/**
 * @file    bsp_i2c.h
 * @brief   I²C 总线 + 扫描
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

/** 建 I²C 总线（SCL=IO18 / SDA=IO17），并挂上触摸 0x3B */
esp_err_t bsp_i2c_init(void);

i2c_master_bus_handle_t bsp_i2c_bus(void);
i2c_master_dev_handle_t bsp_touch_i2c_dev(void);

/** 只探测两个已知地址（0x3B 触摸 / 0x70 拨码），返回命中数量。
 *  不再全量扫 0x08~0x77：112 个地址 × 20 ms 会让上电多花 2 秒。 */
int bsp_i2c_scan(void);
